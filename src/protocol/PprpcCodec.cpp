#include "PprpcCodec.h"
#include "crypto/Aes256Cbc.h"
#include "crypto/GzipInflate.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>
#include <algorithm>
#include <cstring>

namespace A9Proto {

/**
 * @brief 将无符号 64 位整数编码为 LEB128 Varint 字节序列
 * @param value 待编码的无符号整数
 * @return 编码后的字节数组（1~10 字节）
 * @note 每字节低 7 位存放数据，最高位 0x80 表示后续仍有字节
 */
QByteArray encVarint(quint64 value)
{
    QByteArray out;
    out.reserve(10);
    while (true) {
        quint8 b = static_cast<quint8>(value & 0x7Fu);
        value >>= 7;
        if (value != 0) {
            out.append(static_cast<char>(b | 0x80u));
        } else {
            out.append(static_cast<char>(b));
            break;
        }
    }
    return out;
}

/**
 * @brief 从缓冲区指定位置解码一个 LEB128 Varint 无符号整数
 * @param buf 输入字节缓冲区
 * @param pos 输入/输出读取偏移量，成功时更新为解码后的下一字节索引
 * @param out 输出解码得到的 64 位无符号整数
 * @return 解码成功返回 true，缓冲区越界或位移超过 64 位返回 false
 * @note 广泛用于 PPRPC 帧长、seq、cmd、code 及 Protobuf 字段解码
 */
bool decVarint(const QByteArray &buf, int &pos, quint64 &out)
{
    quint64 val = 0;
    int shift = 0;
    const int n = buf.size();
    while (pos < n) {
        quint8 x = static_cast<quint8>(buf.at(pos++));
        val |= static_cast<quint64>(x & 0x7Fu) << shift;
        if ((x & 0x80u) == 0) {
            out = val;
            return true;
        }
        shift += 7;
        if (shift >= 64) {
            return false;
        }
    }
    return false;
}

/**
 * @brief 编码单个 Protobuf 无符号 Varint 字段 (WireType=0)
 * @param field 字段编号
 * @param value 无符号整型值
 * @return 编码后的 Tag + Varint 字节数组
 * @note 适用于 uint32/uint64/bool 等字段
 */
QByteArray pbVarintField(quint32 field, quint64 value)
{
    return encVarint((static_cast<quint64>(field) << 3) | 0u) + encVarint(value);
}

/**
 * @brief 编码单个 Protobuf 有符号整型 Varint 字段 (WireType=0)
 * @param field 字段编号
 * @param value 有符号 64 位整型值
 * @return 编码后的 Tag + Varint 字节数组
 * @note 负数按 64 位补码直接转为 Varint（符合 Protobuf int32/int64 规范）
 */
QByteArray pbSignedVarintField(quint32 field, qint64 value)
{
    return pbVarintField(field, static_cast<quint64>(value));
}

/**
 * @brief 编码单个 Protobuf 长度前缀字段 (WireType=2)
 * @param field 字段编号
 * @param data 原始字节数据（字符串、bytes 或子消息）
 * @return 编码后的 Tag + Length + Payload 字节数组
 * @note 用于 string、bytes、嵌套 message 及 packed repeated 字段
 */
QByteArray pbBytesField(quint32 field, const QByteArray &data)
{
    return encVarint((static_cast<quint64>(field) << 3) | 2u) + encVarint(static_cast<quint64>(data.size())) + data;
}

/**
 * @brief 以通用容错方式解析 Protobuf 二进制流为字段映射表
 * @param buf 原始 Protobuf 字节数据
 * @return 字段号到值列表的映射表 PbMap
 * @note 支持解析 WireType 0/1/2/5；遇到未知类型或截断即安全停止
 */
PbMap pbParse(const QByteArray &buf)
{
    PbMap out;
    int i = 0;
    const int n = buf.size();
    while (i < n) {
        quint64 tag = 0;
        if (!decVarint(buf, i, tag)) {
            break;
        }
        quint32 field = static_cast<quint32>(tag >> 3);
        int wt = static_cast<int>(tag & 7u);
        PbValue v;
        v.wireType = wt;

        if (wt == 0) {
            if (!decVarint(buf, i, v.u64)) break;
        } else if (wt == 2) {
            quint64 ln = 0;
            if (!decVarint(buf, i, ln)) break;
            if (ln > static_cast<quint64>(n - i)) break;
            v.bytes = buf.mid(i, static_cast<int>(ln));
            i += static_cast<int>(ln);
        } else if (wt == 5) {
            if (i + 4 > n) break;
            quint32 tmp = 0;
            std::memcpy(&tmp, buf.constData() + i, 4);
            v.u64 = qFromLittleEndian(tmp);
            i += 4;
        } else if (wt == 1) {
            if (i + 8 > n) break;
            quint64 tmp = 0;
            std::memcpy(&tmp, buf.constData() + i, 8);
            v.u64 = qFromLittleEndian(tmp);
            i += 8;
        } else {
            break;
        }
        out[field].append(v);
    }
    return out;
}

/**
 * @brief 从 PbMap 提取指定字段的首个无符号整型值
 * @param map Protobuf 字段映射表
 * @param field 字段编号
 * @param defVal 字段缺失或类型不匹配时的默认返回值
 * @return 提取到的无符号 64 位整数或默认值
 * @note 支持 Varint、fixed32 和 fixed64 三种数值 WireType
 */
quint64 pbGetU64(const PbMap &map, quint32 field, quint64 defVal)
{
    auto it = map.constFind(field);
    if (it == map.constEnd() || it.value().isEmpty()) return defVal;
    const PbValue &v = it.value().first();
    return (v.wireType == 0 || v.wireType == 1 || v.wireType == 5) ? v.u64 : defVal;
}

/**
 * @brief 从 PbMap 提取指定字段的首个有符号整型值
 * @param map Protobuf 字段映射表
 * @param field 字段编号
 * @param defVal 字段缺失时的默认返回值
 * @return 提取到的有符号 64 位整数或默认值
 * @note 内部直接调用 pbGetU64() 后执行符号类型转换
 */
qint64 pbGetI64(const PbMap &map, quint32 field, qint64 defVal)
{
    return static_cast<qint64>(pbGetU64(map, field, static_cast<quint64>(defVal)));
}

/**
 * @brief 从 PbMap 提取指定字段的首个 UTF-8 字符串
 * @param map Protobuf 字段映射表
 * @param field 字段编号
 * @return UTF-8 解码后的字符串；字段缺失或非 WireType=2 时返回空串
 * @note 适用于 string 字段提取
 */
QString pbGetString(const PbMap &map, quint32 field)
{
    auto it = map.constFind(field);
    if (it == map.constEnd() || it.value().isEmpty()) return QString();
    const PbValue &v = it.value().first();
    return (v.wireType == 2) ? QString::fromUtf8(v.bytes) : QString();
}

/**
 * @brief 从 PbMap 提取指定字段的首个原始二进制字节数组
 * @param map Protobuf 字段映射表
 * @param field 字段编号
 * @return 原始字节数组；字段缺失或非 WireType=2 时返回空数组
 * @note 适用于 bytes 载荷与嵌套子消息提取
 */
QByteArray pbGetBytes(const PbMap &map, quint32 field)
{
    auto it = map.constFind(field);
    if (it == map.constEnd() || it.value().isEmpty()) return QByteArray();
    const PbValue &v = it.value().first();
    return (v.wireType == 2) ? v.bytes : QByteArray();
}

/**
 * @brief 从 PbMap 提取 repeated 整型字段的所有元素
 * @param map Protobuf 字段映射表
 * @param field 字段编号
 * @return 包含全部整型元素的 QVector<qint64>
 * @note 同时兼容 proto2 逐项编码 (WireType=0) 与 proto3 packed 编码 (WireType=2)
 */
QVector<qint64> pbGetRepeatedI64(const PbMap &map, quint32 field)
{
    QVector<qint64> out;
    auto it = map.constFind(field);
    if (it == map.constEnd()) return out;
    for (const PbValue &v : it.value()) {
        if (v.wireType == 0) {
            out.append(static_cast<qint64>(v.u64));
        } else if (v.wireType == 2) {
            int pos = 0;
            while (pos < v.bytes.size()) {
                quint64 val = 0;
                if (!decVarint(v.bytes, pos, val)) break;
                out.append(static_cast<qint64>(val));
            }
        }
    }
    return out;
}

/**
 * @brief 将 PbMap 格式化为单行可读的字段调试字符串
 * @param map 已解析的 Protobuf 字段映射表
 * @return 可读字符串（形如 "{1:0, 2:\"abc\"}"）
 * @note 可打印 ASCII 字符串直接加引号输出，二进制数据输出前 16 字节十六进制
 */
QString pbDumpReadable(const PbMap &map)
{
    QStringList parts;
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        for (const PbValue &v : it.value()) {
            if (v.wireType == 2) {
                bool printable = !v.bytes.isEmpty();
                for (char c : v.bytes) {
                    unsigned char uc = static_cast<unsigned char>(c);
                    if (uc < 32 || uc > 126) {
                        printable = false;
                        break;
                    }
                }
                if (printable) {
                    parts << QStringLiteral("%1:\"%2\"").arg(it.key()).arg(QString::fromUtf8(v.bytes));
                } else {
                    parts << QStringLiteral("%1:0x%2").arg(it.key()).arg(QString::fromLatin1(v.bytes.toHex().left(32)));
                }
            } else {
                parts << QStringLiteral("%1:%2").arg(it.key()).arg(v.u64);
            }
        }
    }
    return QStringLiteral("{") + parts.join(QStringLiteral(", ")) + QStringLiteral("}");
}

// ---------- 结构化 Protobuf 编解码 ----------

/**
 * @brief 编码 common.Timetask 定时任务结构体为 Protobuf 字节流
 * @param tt 定时任务结构体
 * @return 编码后的字节数组
 * @note 字段映射：1=days, 2=week_day, 3=Timeinfo(start_sec=1,end_sec=2), 4=enable, 5=month_day
 */
QByteArray encodeTimetask(const Timetask &tt)
{
    QByteArray out;
    for (qint32 d : tt.days) {
        out += pbSignedVarintField(1, d);
    }
    for (qint32 wd : tt.weekDays) {
        out += pbSignedVarintField(2, wd);
    }
    for (const TimeInfo &ti : tt.times) {
        QByteArray tb = pbSignedVarintField(1, ti.startSec)
                      + pbSignedVarintField(2, ti.endSec);
        out += pbBytesField(3, tb);
    }
    out += pbSignedVarintField(4, tt.enable);
    for (qint32 md : tt.monthDays) {
        out += pbSignedVarintField(5, md);
    }
    return out;
}

/**
 * @brief 将二进制字节流解码为 common.Timetask 结构体
 * @param raw Timetask 原始 Protobuf 字节
 * @return 解码后的 Timetask 结构体
 * @note 自动解析重复的时间段子消息与星期/日期列表
 */
Timetask decodeTimetask(const QByteArray &raw)
{
    Timetask tt;
    tt.enable = 0;
    PbMap m = pbParse(raw);
    for (qint64 v : pbGetRepeatedI64(m, 1)) tt.days.append(static_cast<qint32>(v));
    for (qint64 v : pbGetRepeatedI64(m, 2)) tt.weekDays.append(static_cast<qint32>(v));
    if (m.contains(3)) {
        for (const PbValue &v : m[3]) {
            if (v.wireType != 2) continue;
            PbMap tm = pbParse(v.bytes);
            TimeInfo ti;
            ti.startSec = static_cast<qint32>(pbGetI64(tm, 1, 0));
            ti.endSec   = static_cast<qint32>(pbGetI64(tm, 2, 0));
            tt.times.append(ti);
        }
    }
    tt.enable = static_cast<qint32>(pbGetI64(m, 4, 0));
    for (qint64 v : pbGetRepeatedI64(m, 5)) tt.monthDays.append(static_cast<qint32>(v));
    return tt;
}

/**
 * @brief 将当日秒数 (0~86399) 格式化为 HH:mm:ss 字符串
 * @param sec 距当日 00:00:00 的秒数
 * @return 格式化后的时间字符串（如 "23:59:59"）
 * @note 负数会被自动钳位为 0
 */
static QString secToHhMmSs(qint32 sec)
{
    if (sec < 0) sec = 0;
    const int h = sec / 3600;
    const int m = (sec % 3600) / 60;
    const int s = sec % 60;
    return QStringLiteral("%1:%2:%3")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

/**
 * @brief 将 Timetask 结构体格式化为简洁日志文本
 * @param tt 定时任务结构体
 * @return 包含使能标志、星期与时间段的字符串
 * @note 用于录像计划与定时巡航回包日志展示
 */
QString formatTimetask(const Timetask &tt)
{
    QStringList parts;
    parts << QStringLiteral("en=%1").arg(tt.enable);
    if (!tt.weekDays.isEmpty()) {
        QStringList w;
        for (qint32 d : tt.weekDays) w << QString::number(d);
        parts << QStringLiteral("week=[%1]").arg(w.join(QLatin1Char(',')));
    }
    if (!tt.times.isEmpty()) {
        QStringList ts;
        for (const TimeInfo &ti : tt.times) {
            ts << QStringLiteral("%1-%2").arg(secToHhMmSs(ti.startSec), secToHhMmSs(ti.endSec));
        }
        parts << QStringLiteral("time=[%1]").arg(ts.join(QLatin1Char(',')));
    }
    if (!tt.days.isEmpty()) {
        QStringList ds;
        for (qint32 d : tt.days) ds << QString::number(d);
        parts << QStringLiteral("days=[%1]").arg(ds.join(QLatin1Char(',')));
    }
    return QStringLiteral("TT(%1)").arg(parts.join(QStringLiteral(", ")));
}

/**
 * @brief 编码二维坐标点 (x, y) 子消息
 * @param x 横坐标值
 * @param y 纵坐标值
 * @return 编码后的 AxisInfo Protobuf 字节数组
 * @note 内部用于 encodeOsdInfo() 编码水印显示位置
 */
static QByteArray encodeAxisInfo(qint32 x, qint32 y)
{
    return pbSignedVarintField(1, x) + pbSignedVarintField(2, y);
}

/**
 * @brief 将 OsdInfo 水印配置编码为 Protobuf 二进制数据
 * @param osd 水印参数结构体
 * @return 编码后的 OsdInfo 子消息字节数组
 * @note 仅序列化非默认/非空的可选扩展字段以减小报文体积
 */
QByteArray encodeOsdInfo(const OsdInfo &osd)
{
    QByteArray out;
    out += pbSignedVarintField(1, osd.chanNameEnable);
    if (!osd.chanName.isEmpty()) {
        out += pbBytesField(2, osd.chanName.toUtf8());
    }
    if (osd.nameAxisX != 0 || osd.nameAxisY != 0) {
        out += pbBytesField(3, encodeAxisInfo(osd.nameAxisX, osd.nameAxisY));
    }
    out += pbSignedVarintField(4, osd.datetimeEnable);
    if (osd.dtAxisX != 0 || osd.dtAxisY != 0) {
        out += pbBytesField(5, encodeAxisInfo(osd.dtAxisX, osd.dtAxisY));
    }
    if (osd.showFormat != 0) out += pbSignedVarintField(6, osd.showFormat);
    if (osd.hourFormat != 0) out += pbSignedVarintField(7, osd.hourFormat);
    if (osd.showWeek != 0)   out += pbSignedVarintField(8, osd.showWeek);
    if (osd.datetimeAttr != 0) out += pbSignedVarintField(9, osd.datetimeAttr);
    out += pbSignedVarintField(10, osd.custom1Show);
    if (!osd.custom1Str.isEmpty()) {
        out += pbBytesField(11, osd.custom1Str.toUtf8());
    }
    if (osd.custom1AxisX != 0 || osd.custom1AxisY != 0) {
        out += pbBytesField(12, encodeAxisInfo(osd.custom1AxisX, osd.custom1AxisY));
    }
    if (osd.chanNameFontSize > 0) out += pbSignedVarintField(13, osd.chanNameFontSize);
    if (osd.datetimeFontSize > 0) out += pbSignedVarintField(14, osd.datetimeFontSize);
    if (osd.custom1FontSize > 0)  out += pbSignedVarintField(15, osd.custom1FontSize);
    return out;
}

/**
 * @brief 编码移动侦测矩形坐标 XYPoint 子消息
 * @param x1 左上角 X 坐标
 * @param y1 左上角 Y 坐标
 * @param x2 右下角 X 坐标
 * @param y2 右下角 Y 坐标
 * @return 编码后的 XYPoint 字节数组
 * @note 字段号依次为 1=x1, 2=y1, 3=x2, 4=y2
 */
QByteArray encodeXYPoint(qint32 x1, qint32 y1, qint32 x2, qint32 y2)
{
    return pbSignedVarintField(1, x1)
         + pbSignedVarintField(2, y1)
         + pbSignedVarintField(3, x2)
         + pbSignedVarintField(4, y2);
}

/**
 * @brief 编码 PIR 人体感应配置 PirInfo 子消息
 * @param num PIR 通道/编号
 * @param level 灵敏度等级
 * @return 编码后的 PirInfo 字节数组
 * @note 用于 2665 (PirSet) 请求的 field 2
 */
QByteArray encodePirInfo(qint32 num, qint32 level)
{
    return pbSignedVarintField(1, num) + pbSignedVarintField(2, level);
}

/**
 * @brief 编码 common.PpiotCmd IoT 控制指令报文
 * @param did 设备唯一 DID 字符串
 * @param cid IoT 子指令号（BaseCmd.cid）
 * @param pints 整型参数列表（按 proto3 packed 格式编码为 field 2）
 * @param pstrs 字符串参数列表（写入 field 4）
 * @param t 消息方向类型（请求填 0，应答为 1）
 * @param ans 是否需要设备应答
 * @return 编码后的 PpiotCmd 字节数组
 * @note 内部自动构造 BaseCmd 并附带当前秒级 Unix 时间戳
 */
QByteArray encodePpiotCmd(const QString &did, qint32 cid,
                          const QVector<qint64> &pints,
                          const QStringList &pstrs,
                          qint32 t, bool ans)
{
    QByteArray baseCmd = pbSignedVarintField(1, cid);
    if (!pints.isEmpty()) {
        QByteArray packedPints;
        for (qint64 v : pints) {
            packedPints += encVarint(static_cast<quint64>(v));
        }
        baseCmd += pbBytesField(2, packedPints);
    }
    for (const QString &s : pstrs) {
        baseCmd += pbBytesField(4, s.toUtf8());
    }

    QByteArray out = pbSignedVarintField(1, t);
    if (!did.isEmpty()) {
        out += pbBytesField(2, did.toUtf8());
    }
    out += pbBytesField(4, baseCmd);
    out += pbSignedVarintField(6, QDateTime::currentSecsSinceEpoch());
    out += pbVarintField(7, ans ? 1ULL : 0ULL);
    return out;
}

/**
 * @brief 编码 common.TimetaskCmd 定时任务执行指令
 * @param ttid 任务编号
 * @param weekDays 生效星期列表
 * @param startSec 开始秒数
 * @param endSec 结束秒数
 * @param enable 是否启用
 * @param ppiotCmdRaw 嵌套的 PpiotCmd 字节流
 * @param intervalSec 重复间隔秒数（0 表示不传）
 * @return 编码后的 TimetaskCmd 字节数组
 * @note 用于 2781 (ExecTimetaskCMD) 的 field 2
 */
QByteArray encodeTimetaskCmd(qint32 ttid, const QVector<qint32> &weekDays,
                             qint32 startSec, qint32 endSec,
                             bool enable, const QByteArray &ppiotCmdRaw,
                             qint32 intervalSec)
{
    QByteArray out = pbSignedVarintField(1, ttid);
    for (qint32 wd : weekDays) {
        out += pbSignedVarintField(3, wd);
    }
    out += pbSignedVarintField(4, startSec);
    out += pbSignedVarintField(5, endSec);
    if (!ppiotCmdRaw.isEmpty()) {
        out += pbBytesField(6, ppiotCmdRaw);
    }
    out += pbVarintField(7, enable ? 1ULL : 0ULL);
    if (intervalSec > 0) {
        out += pbSignedVarintField(8, intervalSec);
    }
    return out;
}

// ---------- 控制帧加密与封包 ----------

/**
 * @brief 派生控制帧 (msgType=4) 专用的 32 字节 AES-256 密钥
 * @param prekey 设备预共享密钥
 * @param cmd PPRPC 指令号
 * @param seq 帧序号
 * @param rpc RPC 标志（0=请求，1=响应）
 * @return 32 字节小写 MD5 十六进制 ASCII 密钥
 * @note 每条指令、每个 seq 的派生密钥均独立，具备防重放特性
 */
QByteArray ctrlKey(const QByteArray &prekey, quint64 cmd, quint64 seq, quint8 rpc)
{
    QByteArray material = prekey + ",ID:" + QByteArray::number(cmd)
                          + "-SEQ:" + QByteArray::number(seq)
                          + "-RPC:" + QByteArray::number(rpc);
    return QCryptographicHash::hash(material, QCryptographicHash::Md5).toHex().toLower();
}

/**
 * @brief 加密控制帧 Protobuf 明文载荷
 * @param prekey 设备预共享密钥
 * @param cmd PPRPC 指令号
 * @param seq 帧序号
 * @param rpc RPC 标志
 * @param plaintext 待加密明文载荷
 * @return 加密后的密文；若明文为空则直接返回空数组
 * @note 使用 AES-256-CBC + PKCS#7，IV 取密钥前 16 字节
 */
QByteArray ctrlEncrypt(const QByteArray &prekey, quint64 cmd, quint64 seq, quint8 rpc, const QByteArray &plaintext)
{
    if (plaintext.isEmpty()) {
        return QByteArray();
    }
    QByteArray key = ctrlKey(prekey, cmd, seq, rpc);
    if (key.size() != 32) {
        return QByteArray();
    }
    std::vector<uint8_t> ct;
    const auto *kPtr = reinterpret_cast<const uint8_t *>(key.constData());
    const auto *inPtr = reinterpret_cast<const uint8_t *>(plaintext.constData());
    if (!Aes256Cbc::encryptPkcs7(kPtr, kPtr, inPtr, static_cast<size_t>(plaintext.size()), ct)) {
        return QByteArray();
    }
    return QByteArray(reinterpret_cast<const char *>(ct.data()), static_cast<int>(ct.size()));
}

/**
 * @brief 解密控制帧加密载荷
 * @param prekey 设备预共享密钥
 * @param cmd PPRPC 指令号
 * @param seq 帧序号
 * @param rpc RPC 标志
 * @param ciphertext 待解密密文
 * @param plaintext 输出解密后的明文载荷
 * @return 解密并校验 PKCS#7 填充成功返回 true，否则返回 false
 * @note IV 取密钥前 16 字节
 */
bool ctrlDecrypt(const QByteArray &prekey, quint64 cmd, quint64 seq, quint8 rpc, const QByteArray &ciphertext, QByteArray &plaintext)
{
    if (ciphertext.isEmpty() || (ciphertext.size() % 16) != 0) {
        return false;
    }
    QByteArray key = ctrlKey(prekey, cmd, seq, rpc);
    if (key.size() != 32) {
        return false;
    }
    std::vector<uint8_t> pt;
    const auto *kPtr = reinterpret_cast<const uint8_t *>(key.constData());
    const auto *ctPtr = reinterpret_cast<const uint8_t *>(ciphertext.constData());
    if (!Aes256Cbc::decryptPkcs7(kPtr, kPtr, ctPtr, static_cast<size_t>(ciphertext.size()), pt)) {
        return false;
    }
    plaintext = QByteArray(reinterpret_cast<const char *>(pt.data()), static_cast<int>(pt.size()));
    return true;
}

/**
 * @brief 构造完整的 PPRPC 控制帧二进制报文
 * @param prekey 预共享密钥
 * @param seq 帧序列号
 * @param cmd PPRPC 指令号
 * @param plaintext 明文 Protobuf 载荷
 * @param flag 控制标志字节（0x0C=请求，0x0D=响应）
 * @return 完整的 PPRPC 控制帧（以 0x48 开头）
 * @note 当 flag 表示响应 (rpc=1) 时自动写入协议状态码 code=0
 */
QByteArray buildCtrlFrame(const QByteArray &prekey, quint64 seq, quint64 cmd, const QByteArray &plaintext, quint8 flag)
{
    const quint8 rpc = flag & 0x03u;
    QByteArray payload = ctrlEncrypt(prekey, cmd, seq, rpc, plaintext);
    QByteArray exhdr = encVarint(seq) + encVarint(cmd);
    exhdr.append(static_cast<char>(flag));
    if (rpc == 1) {
        exhdr += encVarint(0);
    }
    QByteArray body = exhdr + payload;
    QByteArray frame;
    frame.reserve(1 + 5 + body.size());
    frame.append(static_cast<char>(0x48));
    frame += encVarint(static_cast<quint64>(body.size()));
    frame += body;
    return frame;
}

/**
 * @brief 判断指定指令号是否在当前设备能力表的支持范围内
 * @param cmdId 待检查的 PPRPC 指令编号
 * @return 支持返回 true，不支持返回 false
 * @note 若能力表尚未解析 (valid=false) 则默认全部放行；sdcard=1 时自动放行 2653/2654/2623/2624
 */
bool SkillInfo::isCmdSupported(quint64 cmdId) const
{
    if (!valid) return true;
    if (cmdId == CMD_HELLO || cmdId == CMD_PING) return true;
    if (supportCmds.contains(cmdId)) return true;
    if (hasSdCard && (cmdId == CMD_STORAGE_INFO || cmdId == CMD_STORAGE_FORMAT
                      || cmdId == CMD_HISTORY_DAYS || cmdId == CMD_HISTORY_DAY_LIST)) {
        return true;
    }
    return false;
}

/**
 * @brief 解压并解析发现包中的 GZIP 压缩能力表 JSON (如 INA9_skill.json)
 * @param gzipBytes 原始 GZIP 字节数据
 * @return 解析填充好的 SkillInfo 结构体（失败时 valid=false）
 * @note 内部调用零依赖 GzipInflate 解压并使用 QJsonDocument 解析
 */
SkillInfo parseSkillGzip(const QByteArray &gzipBytes)
{
    SkillInfo sk;
    if (gzipBytes.isEmpty()) return sk;

    QByteArray jsonBytes;
    QString fname;
    if (!GzipInflate::decompress(gzipBytes, jsonBytes, &fname)) {
        return sk;
    }

    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return sk;
    }

    sk.valid = true;
    sk.fileName = fname.isEmpty() ? QStringLiteral("skill.json") : fname;
    sk.rawJson = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));

    const QJsonObject root = doc.object();
    const QJsonObject base = root.value(QStringLiteral("base")).toObject();
    sk.hasTimeTask = base.value(QStringLiteral("time_task")).toInt(0) > 0;
    sk.hasBattery  = base.value(QStringLiteral("battery")).toInt(0) > 0;

    const QJsonArray mconfArr = root.value(QStringLiteral("mconf")).toArray();
    for (const QJsonValue &mv : mconfArr) {
        const QJsonObject mo = mv.toObject();
        const QJsonObject conf = mo.value(QStringLiteral("conf")).toObject();
        if (conf.isEmpty()) continue;
        sk.hasSdCard        = conf.value(QStringLiteral("sdcard")).toInt(0) > 0;
        sk.hasPtz           = conf.value(QStringLiteral("ptz")).toInt(0) > 0;
        sk.hasLocalHttpDown = conf.value(QStringLiteral("local_httpdown")).toInt(0) > 0;
        sk.recordMode       = conf.value(QStringLiteral("record_mode")).toInt(0);
        sk.flip             = conf.value(QStringLiteral("flip")).toInt(0);
        sk.osd              = conf.value(QStringLiteral("osd")).toInt(0);
        sk.chans            = conf.value(QStringLiteral("chans")).toInt(1);
        sk.aspectRatio      = conf.value(QStringLiteral("aspect_ratio")).toString();
        const QJsonObject pir = conf.value(QStringLiteral("pir")).toObject();
        sk.hasPir = pir.value(QStringLiteral("num")).toInt(0) > 0;
        break;
    }

    const QJsonArray supportArr = root.value(QStringLiteral("support_cmds")).toArray();
    for (const QJsonValue &sv : supportArr) {
        const QJsonObject so = sv.toObject();
        const QJsonArray cmds = so.value(QStringLiteral("cmds")).toArray();
        for (const QJsonValue &cv : cmds) {
            const qint64 id = static_cast<qint64>(cv.toDouble(-1));
            if (id < 0) continue;
            const quint64 cid = static_cast<quint64>(id);
            sk.supportCmds.insert(cid);
            if (cid < 1000) {
                sk.supportIotCids.insert(cid);
            }
        }
    }

    int stdCnt = 0;
    for (quint64 c : sk.supportCmds) {
        if (c >= 1000) ++stdCnt;
    }
    sk.summary = QStringLiteral("%1 | 标准指令=%2, IoT子指令=%3 | sdcard=%4 ptz=%5 pir=%6 time_task=%7 httpdown=%8")
                     .arg(sk.fileName)
                     .arg(stdCnt)
                     .arg(sk.supportIotCids.size())
                     .arg(sk.hasSdCard ? 1 : 0)
                     .arg(sk.hasPtz ? 1 : 0)
                     .arg(sk.hasPir ? 1 : 0)
                     .arg(sk.hasTimeTask ? 1 : 0)
                     .arg(sk.hasLocalHttpDown ? 1 : 0);
    return sk;
}

/**
 * @brief 解析 PPRPC 控制帧扩展头并提取协议层状态码 Code 与密文
 * @param body 控制帧体数据
 * @param cmd 输出解析出的指令号
 * @param seq 输出解析出的序列号
 * @param rpc 输出 RPC 标志（0=请求，1=响应）
 * @param code 输出协议层状态码（0 表示成功，非 0 表示设备拒收/错误）
 * @param ciphertext 输出载荷密文切片
 * @return 扩展头完整且合法返回 true，否则返回 false
 * @note 响应帧 (rpc=1) 的 flag 后紧跟 1 个明文 varint 状态码 code
 */
bool parseCtrlExHdr(const QByteArray &body, quint64 &cmd, quint64 &seq, quint8 &rpc, quint64 &code, QByteArray &ciphertext)
{
    code = 0;
    int p = 0;
    if (!decVarint(body, p, seq)) return false;
    if (!decVarint(body, p, cmd)) return false;
    if (p >= body.size()) return false;
    quint8 flag = static_cast<quint8>(body.at(p++));
    rpc = flag & 0x03u;
    if (rpc == 1) {
        if (!decVarint(body, p, code)) return false;
    }
    ciphertext = body.mid(p);
    return true;
}

/**
 * @brief 构造 UDP 20190 局域网发现探测报文
 * @param 无
 * @return 8 字节固定 Discovery (cmd=2600) 探测包
 * @note 前两字节 "Qp" (0x51 0x70) 为 UDP PPRPC 魔数前缀
 */
QByteArray buildDiscoveryPing()
{
    static const unsigned char kPing[8] = {0x51, 0x70, 0x48, 0x04, 0x01, 0xA8, 0x14, 0x0C};
    return QByteArray(reinterpret_cast<const char *>(kPing), sizeof(kPing));
}

/**
 * @brief 解析摄像头返回的 UDP 20190 局域网发现响应包
 * @param prekey 预共享密钥 PreKey
 * @param datagram 收到的 UDP 原始数据报
 * @param senderIp UDP 包来源 IP 地址
 * @return 填充完毕的 DeviceInfo 结构体（校验或解密失败时 valid=false）
 * @note 自动解压 field 9 中的 *_skill.json 能力表并存入 info.skill
 */
DeviceInfo parseDiscoveryReply(const QByteArray &prekey, const QByteArray &datagram, const QString &senderIp)
{
    DeviceInfo info;
    if (datagram.size() < 6) return info;
    if (static_cast<quint8>(datagram[0]) != 0x51 || static_cast<quint8>(datagram[1]) != 0x70) return info;
    if (((static_cast<quint8>(datagram[2]) >> 4) & 0x0Fu) != 4) return info;

    int pos = 3;
    quint64 len = 0;
    if (!decVarint(datagram, pos, len)) return info;
    if (len == 0 || pos + static_cast<int>(len) > datagram.size()) return info;

    QByteArray body = datagram.mid(pos, static_cast<int>(len));
    quint64 cmd = 0, seq = 0, code = 0;
    quint8 rpc = 0;
    QByteArray ct;
    if (!parseCtrlExHdr(body, cmd, seq, rpc, code, ct)) return info;

    QByteArray pt;
    if (!ctrlDecrypt(prekey, cmd, seq, rpc, ct, pt)) return info;

    PbMap f = pbParse(pt);
    info.did = pbGetString(f, 1);
    if (info.did.isEmpty()) return info;

    info.reportedIp = pbGetString(f, 2);
    info.ip = senderIp.isEmpty() ? info.reportedIp : senderIp;
    info.netmask = pbGetString(f, 3);
    info.port = static_cast<quint16>(pbGetU64(f, 4, DEFAULT_PORT));
    info.firmware = pbGetString(f, 5);
    info.secret = pbGetBytes(f, 8);
    const QByteArray skillGz = pbGetBytes(f, 9);
    if (!skillGz.isEmpty()) {
        info.skill = parseSkillGzip(skillGz);
    }
    info.valid = true;
    return info;
}

/**
 * @brief 解析媒体分片帧 (msgType=6) 的扩展头部信息
 * @param body 媒体帧体字节数组
 * @param out 输出解析后的 MediaHeader 结构体
 * @return 解析成功返回 true，帧体过短或字段不完整返回 false
 * @note 依次解析 avChannel、avSeq、tt、encLen 及保留 varint，并跳过 2 字节分片标记
 */
bool parseMediaExHdr(const QByteArray &body, MediaHeader &out)
{
    if (body.size() < 2) return false;
    out.isStart = ((static_cast<quint8>(body[0]) >> 7) & 1u) != 0;
    int p = 2;
    quint64 vs[5] = {0, 0, 0, 0, 0};
    for (int k = 0; k < 5; ++k) {
        if (!decVarint(body, p, vs[k])) return false;
    }
    if (p + 2 > body.size()) return false;
    p += 2;

    out.avChannel = vs[0];
    out.avSeq     = vs[1];
    out.tt        = vs[2];
    out.encLen    = vs[3];
    out.payload   = body.mid(p);
    return true;
}

/**
 * @brief 拼接并解密单帧视频的全部分片，输出标准完整 JPEG 图像
 * @param fragments 属于同一帧 (相同 avSeq) 的分片体列表
 * @param sessionKey 认证获得的 32 字节 Session Key
 * @param outLastAvSeq 可选输出参数，返回该帧的 avSeq
 * @param outLastTt 可选输出参数，返回该帧的媒体时间戳 tt（毫秒）
 * @param outIsPlayback 可选输出参数，标识该帧是否为回放流 (+1 字节偏移模式)
 * @return 以 FF D8 FF 开头、FF D9 结尾的完整 JPEG 数据，失败返回空数组
 * @note 优先按实时流 (extraSkip=0) 尝试解密；若首字节为 0x00 且常规解密失败，自动按回放流偏移 +1 重试
 */
QByteArray decryptMediaFrame(const QList<QByteArray> &fragments,
                             const QByteArray &sessionKey,
                             quint64 *outLastAvSeq,
                             quint64 *outLastTt,
                             bool *outIsPlayback)
{
    if (outIsPlayback) *outIsPlayback = false;

    auto tryAssemble = [&](int extraSkip) -> QByteArray {
        QByteArray blob;
        blob.reserve(65536);

        for (const QByteArray &body : fragments) {
            MediaHeader hdr;
            if (!parseMediaExHdr(body, hdr)) {
                continue;
            }
            if (outLastAvSeq) *outLastAvSeq = hdr.avSeq;
            if (outLastTt)    *outLastTt = hdr.tt;

            QByteArray payload = (extraSkip > 0 && hdr.payload.size() > extraSkip)
                                     ? hdr.payload.mid(extraSkip)
                                     : hdr.payload;

            if (hdr.encLen > 0) {
                QByteArray material = sessionKey + ",AVSeq:" + QByteArray::number(hdr.avSeq)
                                      + "-TT:" + QByteArray::number(hdr.tt)
                                      + "-AVChannel:" + QByteArray::number(hdr.avChannel);
                QByteArray key = QCryptographicHash::hash(material, QCryptographicHash::Md5).toHex().toLower();
                if (key.size() != 32) continue;

                const int encAligned = static_cast<int>(hdr.encLen - (hdr.encLen % 16));
                const int dataAligned = payload.size() - (payload.size() % 16);
                const int n = std::min(encAligned, dataAligned);
                if (n > 0) {
                    std::vector<uint8_t> dec;
                    const auto *kPtr = reinterpret_cast<const uint8_t *>(key.constData());
                    const auto *ivPtr = kPtr + 16;
                    const auto *inPtr = reinterpret_cast<const uint8_t *>(payload.constData());
                    if (Aes256Cbc::decryptRaw(kPtr, ivPtr, inPtr, static_cast<size_t>(n), dec)) {
                        blob.append(reinterpret_cast<const char *>(dec.data()), static_cast<int>(dec.size()));
                        blob.append(payload.constData() + n, payload.size() - n);
                    }
                } else {
                    blob.append(payload);
                }
            } else {
                blob.append(payload);
            }
        }

        static const char kEoi[2] = {'\xFF', '\xD9'};
        if (blob.size() < 4
            || static_cast<quint8>(blob[0]) != 0xFF
            || static_cast<quint8>(blob[1]) != 0xD8
            || static_cast<quint8>(blob[2]) != 0xFF) {
            return QByteArray();
        }
        const int eoi = blob.indexOf(QByteArray::fromRawData(kEoi, 2), 2);
        if (eoi < 0) return QByteArray();
        return blob.mid(0, eoi + 2);
    };

    QByteArray jpeg = tryAssemble(0);
    if (!jpeg.isEmpty()) {
        return jpeg;
    }

    if (!fragments.isEmpty()) {
        MediaHeader firstHdr;
        if (parseMediaExHdr(fragments.first(), firstHdr)
            && !firstHdr.payload.isEmpty()
            && firstHdr.payload[0] == '\0') {
            jpeg = tryAssemble(1);
            if (!jpeg.isEmpty() && outIsPlayback) {
                *outIsPlayback = true;
            }
            return jpeg;
        }
    }
    return QByteArray();
}

/**
 * @brief 判断当前 msgType=8 文件分片是否为传输结束标志 ("DNE")
 * @param 无
 * @return 满足 encLen==0 且 payload=="DNE" 时返回 true，否则返回 false
 * @note 摄像头发完最后一个数据分片后会追加该 3 字节结束帧
 */
/**
 * @brief 解码 2614 (AudioPlay) / 2625 (HistoryPlay) 响应中的音频编码与采样参数
 * @param plaintext 解密后的 Protobuf 明文载荷
 * @return 包含 codec、sampleRate、bitsPerSample 与 channels 的 AudioAttrResp 结构体
 * @note 对应 proto 字段：1=code, 5=codec, 6=rate, 7=bit, 8=track
 */
AudioAttrResp decodeAudioAttr(const QByteArray &plaintext)
{
    AudioAttrResp r;
    if (plaintext.isEmpty()) return r;
    PbMap f = pbParse(plaintext);
    r.hasData       = !f.isEmpty();
    r.code          = pbGetI64(f, 1, 0);
    r.codec         = static_cast<int>(pbGetI64(f, 5, 21));
    r.sampleRate    = static_cast<int>(pbGetI64(f, 6, 8000));
    r.bitsPerSample = static_cast<int>(pbGetI64(f, 7, 16));
    r.channels      = static_cast<int>(pbGetI64(f, 8, 1));
    if (r.sampleRate <= 0) r.sampleRate = 8000;
    if (r.bitsPerSample <= 0) r.bitsPerSample = 16;
    if (r.channels <= 0) r.channels = 1;
    return r;
}

/**
 * @brief 获取 PPRPC 音频编码枚举值对应的可读名称
 * @param codec 编码枚举号（20=G.711U, 21=G.711A, 22=AAC, 23=PCM）
 * @return 编码名称字符串
 * @note 实机 A9 BK7252N 音频回包为 codec=21 (G.711A / PCMA)
 */
QString audioCodecName(int codec)
{
    switch (codec) {
    case 20:  return QStringLiteral("G.711U(PCMU)");
    case 21:  return QStringLiteral("G.711A(PCMA)");
    case 22:  return QStringLiteral("AAC");
    case 23:  return QStringLiteral("PCM");
    case 120: return QStringLiteral("G.711U(回放)");
    case 121: return QStringLiteral("PCM16(回放)");
    case 123: return QStringLiteral("PCM16(回放)");
    default:  return QStringLiteral("CODEC_%1").arg(codec);
    }
}

/**
 * @brief 解析并按需解密单帧 PPRPC 音频包 (msgType=6)
 * @param ctrl 外层 PPRPC 控制字节（实机非分片音频为 0x69，分片媒体为 0x6a）
 * @param body 剥离外层 ctrl 与帧长 varint 后的媒体帧体
 * @param sessionKey 认证获得的 32 字节 Session Key（仅 encLen > 0 时使用）
 * @param out 输出解析还原后的 AudioPacket（含 codec、avSeq、tt 与音频载荷）
 * @return 解析成功且载荷非空返回 true，格式非法返回 false
 * @note 实机抓包验证：ctrl=0x69 为非分片帧，5 个 varint 后仅跟 1 字节 0x00，其后为 800 字节原始 G.711A 音频
 */
bool parseAndDecryptAudioFrame(quint8 ctrl, const QByteArray &body,
                               const QByteArray &sessionKey, AudioPacket &out)
{
    if (body.size() < 4) return false;
    const quint8 mediaType = static_cast<quint8>(body[0]) & 0x7Fu;
    const quint8 encFlag   = static_cast<quint8>(body[1]);

    int p = 2;
    quint64 vs[5] = {0, 0, 0, 0, 0};
    for (int k = 0; k < 5; ++k) {
        if (!decVarint(body, p, vs[k])) return false;
    }

    // 实机抓包验证：v4=1 为实时流；v4=2 为 2625 历史回放流，紧随 1 个额外 varint (录像起始毫秒时间戳)
    quint64 histStartTs = 0;
    if (vs[4] == 2) {
        if (!decVarint(body, p, histStartTs)) return false;
    }

    // ctrl=0x6a (bit1=1) 携带 2 字节分片尾(fragIdx + 0x00)；ctrl=0x69 (bit1=0) 仅携带 1 字节 0x00
    const int suffixBytes = ((ctrl & 0x02u) != 0) ? 2 : 1;
    if (p + suffixBytes > body.size()) return false;
    p += suffixBytes;

    out.codec            = mediaType;
    out.avChannel        = vs[0];
    out.avSeq            = vs[1];
    out.tt               = vs[2];
    out.streamType       = vs[4];
    out.historyStartTime = histStartTs;
    out.isPlayback       = (mediaType >= 100) || (vs[4] == 2);
    out.encLen           = vs[3];
    out.encrypted        = (vs[3] > 0 && encFlag != 0);

    QByteArray payload = body.mid(p);
    if (payload.isEmpty()) return false;

    if (out.encrypted && !sessionKey.isEmpty()) {
        const QByteArray material = sessionKey + ",AVSeq:" + QByteArray::number(out.avSeq)
                                  + "-TT:" + QByteArray::number(out.tt)
                                  + "-AVChannel:" + QByteArray::number(out.avChannel);
        const QByteArray key = QCryptographicHash::hash(material, QCryptographicHash::Md5).toHex().toLower();
        if (key.size() == 32) {
            const int encAligned  = static_cast<int>(out.encLen - (out.encLen % 16));
            const int dataAligned = payload.size() - (payload.size() % 16);
            const int n = std::min(encAligned, dataAligned);
            if (n > 0) {
                std::vector<uint8_t> dec;
                const auto *kPtr  = reinterpret_cast<const uint8_t *>(key.constData());
                const auto *ivPtr = kPtr + 16;
                const auto *inPtr = reinterpret_cast<const uint8_t *>(payload.constData());
                if (Aes256Cbc::decryptRaw(kPtr, ivPtr, inPtr, static_cast<size_t>(n), dec)) {
                    QByteArray plain;
                    plain.reserve(payload.size());
                    plain.append(reinterpret_cast<const char *>(dec.data()), static_cast<int>(dec.size()));
                    plain.append(payload.constData() + n, payload.size() - n);
                    payload = plain;
                }
            }
        }
    }

    out.payload = payload;
    return true;
}

/**
 * @brief 将 G.711A (PCMA, codec=21) 或 G.711U (PCMU, codec=20) 解码为 16-bit 小端有符号 PCM
 * @param encoded 压缩音频字节流（或 codec=23 原始 PCM）
 * @param codec 音频编码枚举号（21=G.711A, 20=G.711U, 23=原始 PCM）
 * @return 解码后的 16-bit 小端 PCM 字节流（每个 G.711 字节展开为 2 字节 PCM 采样）
 * @note 采用 ITU-T G.711 标准算法并预构建 256 项查表，零外部库依赖且 CPU 占用极低
 */
QByteArray decodeG711ToPcm16(const QByteArray &encoded, int codec)
{
    if (encoded.isEmpty()) return QByteArray();
    // 实机抓包 (5234.pcapng) 确认：2625 历史回放 codec=121 (1600B/100ms) 解密后已是 16-bit 小端原始 PCM，直接透传
    if (codec == 23 || codec == 121 || codec == 123) {
        return encoded;
    }
    const int normCodec = (codec >= 100) ? (codec - 100) : codec;

    static bool tablesInit = false;
    static qint16 alawTable[256];
    static qint16 ulawTable[256];
    if (!tablesInit) {
        for (int i = 0; i < 256; ++i) {
            // ITU-T G.711 A-law (PCMA)
            const int a = i ^ 0x55;
            int t = (a & 0x0F) << 4;
            const int segA = (a & 0x70) >> 4;
            if (segA == 0) {
                t += 8;
            } else if (segA == 1) {
                t += 0x108;
            } else {
                t += 0x108;
                t <<= (segA - 1);
            }
            alawTable[i] = static_cast<qint16>((a & 0x80) ? t : -t);

            // ITU-T G.711 u-law (PCMU)
            const int u = (~i) & 0xFF;
            int tu = ((u & 0x0F) << 3) + 0x84;
            tu <<= (u & 0x70) >> 4;
            ulawTable[i] = static_cast<qint16>((u & 0x80) ? (0x84 - tu) : (tu - 0x84));
        }
        tablesInit = true;
    }

    const qint16 *lut = (normCodec == 20) ? ulawTable : alawTable;
    const int n = encoded.size();
    QByteArray pcm(n * 2, '\0');
    const auto *src = reinterpret_cast<const quint8 *>(encoded.constData());
    auto *dst = reinterpret_cast<quint8 *>(pcm.data());
    for (int i = 0; i < n; ++i) {
        const quint16 s = static_cast<quint16>(lut[src[i]]);
        dst[i * 2]     = static_cast<quint8>(s & 0xFFu);
        dst[i * 2 + 1] = static_cast<quint8>((s >> 8) & 0xFFu);
    }
    return pcm;
}

bool FileChunkHeader::isEndMarker() const
{
    return encLen == 0 && payload == QByteArrayLiteral("DNE");
}

/**
 * @brief 解析 PPRPC 文件通道分片帧 (msgType=8) 扩展头部
 * @param body 文件帧体字节数组
 * @param out 输出解析后的 FileChunkHeader
 * @return 解析成功返回 true，字节不足或 varint 非法返回 false
 * @note 帧头依次为 fileId(varint)、offset(varint)、flag(1B)、encLen(varint) 与剩余载荷
 */
bool parseFileExHdr(const QByteArray &body, FileChunkHeader &out)
{
    int p = 0;
    if (!decVarint(body, p, out.fileId)) return false;
    if (!decVarint(body, p, out.offset)) return false;
    if (p >= body.size()) return false;
    out.flag = static_cast<quint8>(body.at(p++));
    if (!decVarint(body, p, out.encLen)) return false;
    out.payload = body.mid(p);
    return true;
}

/**
 * @brief 对单个 msgType=8 文件分片执行 AES-256-CBC 无填充解密
 * @param prekey 设备预共享密钥 PreKey
 * @param hdr 已解析的文件分片头与密文载荷
 * @return 解密后的完整分片明文；未加密或 encLen==0 时原样返回载荷
 * @note 前 min(encLen向下16字节对齐, payload长度向下16字节对齐) 字节为密文，后续字节为明文
 */
QByteArray decryptFileChunk(const QByteArray &prekey, const FileChunkHeader &hdr)
{
    if (hdr.encLen == 0 || hdr.payload.isEmpty() || hdr.flag == 0) {
        return hdr.payload;
    }

    const QByteArray material = prekey + ",FileID:" + QByteArray::number(hdr.fileId)
                              + "-AMiQ-Offset:" + QByteArray::number(hdr.offset);
    const QByteArray key = QCryptographicHash::hash(material, QCryptographicHash::Md5).toHex().toLower();
    if (key.size() != 32) {
        return QByteArray();
    }

    const int encAligned  = static_cast<int>(hdr.encLen - (hdr.encLen % 16));
    const int dataAligned = hdr.payload.size() - (hdr.payload.size() % 16);
    const int n = std::min(encAligned, dataAligned);
    if (n <= 0) {
        return hdr.payload;
    }

    std::vector<uint8_t> dec;
    const auto *kPtr  = reinterpret_cast<const uint8_t *>(key.constData());
    const auto *inPtr = reinterpret_cast<const uint8_t *>(hdr.payload.constData());
    if (!Aes256Cbc::decryptRaw(kPtr, kPtr, inPtr, static_cast<size_t>(n), dec)) {
        return QByteArray();
    }

    QByteArray out;
    out.reserve(hdr.payload.size());
    out.append(reinterpret_cast<const char *>(dec.data()), static_cast<int>(dec.size()));
    out.append(hdr.payload.constData() + n, hdr.payload.size() - n);
    return out;
}

/**
 * @brief 解码 2690 (FileStart) 响应体的状态码、总字节数与校验哈希
 * @param plaintext 解密后的 Protobuf 明文载荷
 * @return FileStartResp 结构体
 * @note 对应 proto 字段：1=code, 2=total_size, 3=hash
 */
FileStartResp decodeFileStart2690(const QByteArray &plaintext)
{
    FileStartResp r;
    if (plaintext.isEmpty()) return r;
    PbMap f = pbParse(plaintext);
    r.hasData   = !f.isEmpty();
    r.code      = pbGetI64(f, 1, 0);
    r.totalSize = pbGetU64(f, 2, 0);
    r.hash      = pbGetString(f, 3);
    return r;
}

// ---------- 业务回包解码器 ----------

/**
 * @brief 解码设备推送的 2780 状态报文
 * @param plaintext 解密后的 Protobuf 明文
 * @return 解析后的 CameraStatus 结构体（含 DID、电量与文本信息）
 * @note 用于实时刷新界面顶部在线状态栏
 */
CameraStatus decodeStatus2780(const QByteArray &plaintext)
{
    CameraStatus st;
    PbMap f = pbParse(plaintext);
    QByteArray inner = pbGetBytes(f, 1);
    if (inner.isEmpty()) return st;

    PbMap o = pbParse(inner);
    st.did = pbGetString(o, 2);
    st.timestamp = pbGetU64(o, 6, 0);
    QByteArray nested = pbGetBytes(o, 4);
    if (!nested.isEmpty()) {
        PbMap nf = pbParse(nested);
        QByteArray flags = pbGetBytes(nf, 2);
        if (!flags.isEmpty()) {
            st.statusHex = QString::fromLatin1(flags.toHex());
            if (flags.size() >= 1) st.flag0 = static_cast<quint8>(flags[0]);
            if (flags.size() >= 2) st.battery = static_cast<quint8>(flags[1]);
        }
        if (nf.contains(4)) {
            for (const PbValue &v : nf[4]) {
                if (v.wireType == 2 && !v.bytes.isEmpty()) {
                    bool ok = true;
                    for (char c : v.bytes) {
                        unsigned char uc = static_cast<unsigned char>(c);
                        if (uc < 32 || uc >= 127) { ok = false; break; }
                    }
                    if (ok) st.infoList << QString::fromUtf8(v.bytes);
                }
            }
        }
    }
    st.valid = !st.did.isEmpty() || st.battery >= 0;
    return st;
}

/**
 * @brief 解码 2653 (StorageInfo) TF 卡容量与挂载状态回包
 * @param plaintext 解密后的 Protobuf 明文
 * @return StorageInfoResp 结构体
 * @note totalSize 与 useSize 单位为 MB
 */
StorageInfoResp decodeStorageInfo2653(const QByteArray &plaintext)
{
    StorageInfoResp r;
    if (plaintext.isEmpty()) return r;
    PbMap f = pbParse(plaintext);
    r.hasData = !f.isEmpty();
    r.status = static_cast<int>(pbGetI64(f, 1, 0));
    r.totalSize = pbGetI64(f, 2, 0);
    r.useSize = pbGetI64(f, 3, 0);
    return r;
}

/**
 * @brief 解码 2622 (HistoryPlanGet) 录像计划回包
 * @param plaintext 解密后的 Protobuf 明文
 * @return HistoryPlanResp 结构体
 * @note 提取 recordType、enable 及全部嵌套 Timetask 条目
 */
HistoryPlanResp decodeHistoryPlan2622(const QByteArray &plaintext)
{
    HistoryPlanResp r;
    if (plaintext.isEmpty()) return r;
    PbMap f = pbParse(plaintext);
    r.hasData = !f.isEmpty();
    r.recordType = static_cast<int>(pbGetI64(f, 1, 0));
    if (f.contains(2)) {
        for (const PbValue &v : f[2]) {
            if (v.wireType == 2) {
                if (r.firstTimetaskRaw.isEmpty()) r.firstTimetaskRaw = v.bytes;
                r.timetasks.append(decodeTimetask(v.bytes));
            }
        }
    }
    r.enable = static_cast<int>(pbGetI64(f, 4, 0));
    return r;
}

/**
 * @brief 解码 2680 (EventRecordGet) 事件录像时长配置回包
 * @param plaintext 解密后的 Protobuf 明文
 * @return EventRecordResp 结构体
 * @note duration 单位为秒
 */
EventRecordResp decodeEventRecord2680(const QByteArray &plaintext)
{
    EventRecordResp r;
    if (plaintext.isEmpty()) return r;
    PbMap f = pbParse(plaintext);
    r.hasData = !f.isEmpty();
    r.duration = static_cast<quint32>(pbGetU64(f, 1, 0));
    return r;
}

/**
 * @brief 解码 2623 (HistoryDays) 指定月份内有录像的日期列表回包
 * @param plaintext 解密后的 Protobuf 明文
 * @return HistoryDaysResp 结构体
 * @note field 5 存储当月有录像的日号列表（如 [28]）
 */
HistoryDaysResp decodeHistoryDays2623(const QByteArray &plaintext)
{
    HistoryDaysResp r;
    if (plaintext.isEmpty()) return r;
    PbMap f = pbParse(plaintext);
    r.total = pbGetI64(f, 1, 0);
    for (qint64 d : pbGetRepeatedI64(f, 5)) {
        r.days.append(static_cast<int>(d));
    }
    return r;
}

/**
 * @brief 解码 2624 (HistoryDayList) 指定日期的 TF 卡历史录像列表回包
 * @param plaintext 解密后的 Protobuf 明文
 * @return HistoryDayListResp 结构体
 * @note 同时支持解析按条目返回 (field 2) 与按时间区间返回 (field 3)
 */
HistoryDayListResp decodeHistoryDayList2624(const QByteArray &plaintext)
{
    HistoryDayListResp r;
    if (plaintext.isEmpty()) return r;
    PbMap f = pbParse(plaintext);
    r.total = pbGetI64(f, 1, 0);
    if (f.contains(2)) {
        for (const PbValue &v : f[2]) {
            if (v.wireType != 2) continue;
            PbMap hm = pbParse(v.bytes);
            HistoryInfoItem item;
            item.startTime   = pbGetI64(hm, 1, 0);
            item.channel     = static_cast<int>(pbGetI64(hm, 2, 0));
            item.length      = static_cast<int>(pbGetI64(hm, 3, 0));
            item.fileId      = pbGetU64(hm, 4, 0);
            item.thumFid     = pbGetU64(hm, 5, 0);
            item.historyType = static_cast<int>(pbGetI64(hm, 6, 0));
            item.lock        = static_cast<int>(pbGetI64(hm, 7, 0));
            r.historys.append(item);
        }
    }
    if (f.contains(3)) {
        for (const PbValue &v : f[3]) {
            if (v.wireType != 2) continue;
            PbMap rm = pbParse(v.bytes);
            HistoryTimeRangeItem ri;
            ri.startTime   = pbGetI64(rm, 1, 0);
            ri.length      = static_cast<int>(pbGetI64(rm, 2, 0));
            ri.channel     = static_cast<int>(pbGetI64(rm, 3, 0));
            ri.historyType = static_cast<int>(pbGetI64(rm, 6, 0));
            r.ranges.append(ri);
        }
    }
    return r;
}

/**
 * @brief 解码 2703 (DirList) 目录文件列表回包
 * @param plaintext 解密后的 Protobuf 明文
 * @return DirListResp 结构体
 * @note 解析文件名、类型、大小、file_id 与缩略图编号
 */
DirListResp decodeDirList2703(const QByteArray &plaintext)
{
    DirListResp r;
    if (plaintext.isEmpty()) return r;
    PbMap f = pbParse(plaintext);
    r.total = pbGetI64(f, 1, 0);
    if (f.contains(2)) {
        for (const PbValue &v : f[2]) {
            if (v.wireType != 2) continue;
            PbMap dm = pbParse(v.bytes);
            DirEntryItem item;
            item.name        = pbGetString(dm, 1);
            item.ftype       = static_cast<int>(pbGetI64(dm, 2, 0));
            item.lastTimeSec = pbGetI64(dm, 5, 0);
            item.size        = pbGetI64(dm, 6, 0);
            item.attr        = static_cast<int>(pbGetI64(dm, 8, 0));
            item.videoSec    = static_cast<int>(pbGetI64(dm, 9, 0));
            item.fileId      = pbGetU64(dm, 11, 0);
            item.thumFid     = pbGetU64(dm, 12, 0);
            r.lists.append(item);
        }
    }
    return r;
}

/**
 * @brief 解码 2780 (ExecIOTCMD) 响应中的全部 BaseCmd 子指令
 * @param plaintext 解密后的 2780 明文载荷
 * @return IotCmdResp 结构体
 * @note 完整展开每条子指令的 cid、pint、pstr 与 pbs 字段
 */
IotCmdResp decodeIotCmd2780(const QByteArray &plaintext)
{
    IotCmdResp r;
    if (plaintext.isEmpty()) return r;
    PbMap f = pbParse(plaintext);
    QByteArray inner = pbGetBytes(f, 1);
    if (inner.isEmpty()) return r;

    PbMap pm = pbParse(inner);
    r.t = static_cast<qint32>(pbGetI64(pm, 1, 0));
    r.did = pbGetString(pm, 2);
    r.ans = pbGetU64(pm, 7, 0) != 0;
    if (pm.contains(4)) {
        for (const PbValue &v : pm[4]) {
            if (v.wireType != 2) continue;
            PbMap bm = pbParse(v.bytes);
            IotBaseCmd bc;
            bc.cid = static_cast<qint32>(pbGetI64(bm, 1, 0));
            bc.pints = pbGetRepeatedI64(bm, 2);
            if (bm.contains(4)) {
                for (const PbValue &sv : bm[4]) {
                    if (sv.wireType == 2) {
                        bc.pstrs << QString::fromUtf8(sv.bytes);
                    }
                }
            }
            bc.pbs = pbGetBytes(bm, 5);
            r.cmds.append(bc);
        }
    }
    r.valid = !r.did.isEmpty() || !r.cmds.isEmpty();
    return r;
}

/**
 * @brief 按指令号将控制帧回包明文格式化为可读摘要文本
 * @param cmdId PPRPC 指令编号
 * @param plaintext 解密后的 Protobuf 明文载荷
 * @param fallbackRaw 未匹配专项解析时的回退原始字段字符串
 * @return 适合日志展示的结构化可读文本
 * @note 覆盖常见查询、回放、网络、OSD、告警、云台及 2780 子指令
 */
QString formatReplyReadable(quint64 cmdId, const QByteArray &plaintext, const QString &fallbackRaw)
{
    if (plaintext.isEmpty()) return fallbackRaw;
    PbMap f = pbParse(plaintext);

    switch (cmdId) {
    case CMD_WIFI_AP_GET: {
        QStringList aps;
        if (f.contains(2)) {
            for (const PbValue &v : f[2]) {
                if (v.wireType != 2) continue;
                PbMap wm = pbParse(v.bytes);
                aps << QStringLiteral("%1(qos=%2,enc=%3)")
                           .arg(pbGetString(wm, 1))
                           .arg(pbGetI64(wm, 2, 0))
                           .arg(pbGetI64(wm, 3, 0));
            }
        }
        return QStringLiteral("support=%1 APs(%2)=[%3]")
            .arg(pbGetI64(f, 1, 0)).arg(aps.size()).arg(aps.join(QStringLiteral(", ")));
    }
    case CMD_WIFI_GET:
        return QStringLiteral("support=%1 ssid=\"%2\" qos=%3")
            .arg(pbGetI64(f, 1, 0)).arg(pbGetString(f, 2)).arg(pbGetI64(f, 3, 0));
    case CMD_GET_NETWORK_INFO:
        return QStringLiteral("ssid=\"%1\" qos=%2 ip=%3 mask=%4 gw=%5 dns=%6/%7 mac=%8")
            .arg(pbGetString(f, 2)).arg(pbGetI64(f, 3, 0)).arg(pbGetString(f, 4), pbGetString(f, 5),
                 pbGetString(f, 6), pbGetString(f, 7), pbGetString(f, 8), pbGetString(f, 9));
    case CMD_VIDEO_PLAY:
        return QStringLiteral("code=%1 qos=%2 fps=%3 format=%4 render=%5")
            .arg(pbGetI64(f, 1, 0)).arg(pbGetI64(f, 5, 0)).arg(pbGetI64(f, 6, 0))
            .arg(pbGetI64(f, 7, 0)).arg(pbGetI64(f, 8, 0));
    case CMD_AUDIO_PLAY:
    case CMD_TALKBACK_PLAY:
        return QStringLiteral("code=%1 codec=%2 rate=%3 bit=%4 track=%5")
            .arg(pbGetI64(f, 1, 0)).arg(pbGetI64(f, 5, 0)).arg(pbGetI64(f, 6, 0))
            .arg(pbGetI64(f, 7, 0)).arg(pbGetI64(f, 8, 0));
    case CMD_FLIP_GET:
        return QStringLiteral("flip=%1").arg(pbGetI64(f, 1, 0));
    case CMD_CHAN_STATE: {
        QStringList cs;
        if (f.contains(1)) {
            for (const PbValue &v : f[1]) {
                if (v.wireType != 2) continue;
                PbMap cm = pbParse(v.bytes);
                cs << QStringLiteral("ch%1=%2").arg(pbGetI64(cm, 1, 0)).arg(pbGetI64(cm, 2, 0));
            }
        }
        return QStringLiteral("chans=[%1]").arg(cs.join(QStringLiteral(", ")));
    }
    case CMD_CONFIG_GET: {
        PbMap wm = pbParse(pbGetBytes(f, 1));
        PbMap nm = pbParse(pbGetBytes(f, 6));
        return QStringLiteral("wifi=\"%1\"(qos=%2) flip=%3 led=%4 ircut=%5 secret=%6 notify(st=%7,lv=%8) freq=%9Hz vol=%10 dur=%11s")
            .arg(pbGetString(wm, 2)).arg(pbGetI64(wm, 3, 0))
            .arg(pbGetI64(f, 2, 0)).arg(pbGetI64(f, 3, 0)).arg(pbGetI64(f, 4, 0)).arg(pbGetI64(f, 5, 0))
            .arg(pbGetI64(nm, 1, 0)).arg(pbGetI64(nm, 3, 0))
            .arg(pbGetU64(f, 7, 0)).arg(pbGetU64(f, 8, 0)).arg(pbGetU64(f, 9, 0));
    }
    case CMD_TIME_GET:
        return QStringLiteral("now_time=%1 tz=\"%2\" dst=%3 offset=%4")
            .arg(pbGetI64(f, 3, 0)).arg(pbGetString(f, 6)).arg(pbGetI64(f, 7, 0)).arg(pbGetI64(f, 8, 0));
    case CMD_LED_GET:
    case CMD_IRCUT_GET:
        return QStringLiteral("mode=%1").arg(pbGetI64(f, 1, 0));
    case CMD_SECRET_GET:
        return QStringLiteral("secret=%1").arg(pbGetI64(f, 1, 0));
    case CMD_VOLUME_GET:
        return QStringLiteral("volume=%1").arg(pbGetU64(f, 2, 0));
    case CMD_POWER_FREQ_GET:
        return QStringLiteral("power_freq=%1Hz").arg(pbGetU64(f, 1, 0));
    case CMD_OSD_GET: {
        PbMap om = pbParse(pbGetBytes(f, 1));
        return QStringLiteral("name_en=%1(\"%2\") dt_en=%3 fmt=%4 hr=%5 wk=%6 custom1_en=%7(\"%8\")")
            .arg(pbGetI64(om, 1, 0)).arg(pbGetString(om, 2))
            .arg(pbGetI64(om, 4, 0)).arg(pbGetI64(om, 6, 0)).arg(pbGetI64(om, 7, 0)).arg(pbGetI64(om, 8, 0))
            .arg(pbGetI64(om, 10, 0)).arg(pbGetString(om, 11));
    }
    case CMD_NOTIFY_GET: {
        QByteArray ttRaw = pbGetBytes(f, 2);
        QString ttStr = ttRaw.isEmpty() ? QStringLiteral("none") : formatTimetask(decodeTimetask(ttRaw));
        return QStringLiteral("states=%1 level=%2 %3")
            .arg(pbGetI64(f, 1, 0)).arg(pbGetI64(f, 3, 0)).arg(ttStr);
    }
    case CMD_MOTIONZONE_GET: {
        QStringList pts;
        if (f.contains(2)) {
            for (const PbValue &v : f[2]) {
                if (v.wireType != 2) continue;
                PbMap pm = pbParse(v.bytes);
                pts << QStringLiteral("(%1,%2)-(%3,%4)")
                           .arg(pbGetI64(pm, 1, 0)).arg(pbGetI64(pm, 2, 0))
                           .arg(pbGetI64(pm, 3, 0)).arg(pbGetI64(pm, 4, 0));
            }
        }
        return QStringLiteral("mz=%1B(0x%2) points=[%3]")
            .arg(pbGetBytes(f, 1).size())
            .arg(QString::fromLatin1(pbGetBytes(f, 1).toHex().left(32)))
            .arg(pts.join(QStringLiteral(", ")));
    }
    case CMD_ALARM_GET:
        return QStringLiteral("motion=%1 sound=%2 smoke=%3 shadow=%4")
            .arg(pbGetU64(f, 1, 0)).arg(pbGetI64(f, 2, 0)).arg(pbGetI64(f, 3, 0)).arg(pbGetI64(f, 4, 0));
    case CMD_PIR_GET: {
        QStringList ps;
        if (f.contains(1)) {
            for (const PbValue &v : f[1]) {
                if (v.wireType != 2) continue;
                PbMap pm = pbParse(v.bytes);
                ps << QStringLiteral("num=%1:lv=%2").arg(pbGetI64(pm, 1, 0)).arg(pbGetI64(pm, 2, 0));
            }
        }
        return QStringLiteral("pirs=[%1]").arg(ps.join(QStringLiteral(", ")));
    }
    case CMD_PSP_LIST: {
        QStringList ps;
        if (f.contains(1)) {
            for (const PbValue &v : f[1]) {
                if (v.wireType != 2) continue;
                PbMap pm = pbParse(v.bytes);
                ps << QStringLiteral("#%1\"%2\"(def=%3)")
                          .arg(pbGetI64(pm, 1, 0)).arg(pbGetString(pm, 2)).arg(pbGetU64(pm, 3, 0));
            }
        }
        return QStringLiteral("psps=[%1]").arg(ps.join(QStringLiteral(", ")));
    }
    case CMD_TIMEDCRUISE_GET: {
        QByteArray ttRaw = pbGetBytes(f, 6);
        QString ttStr = ttRaw.isEmpty() ? QStringLiteral("none") : formatTimetask(decodeTimetask(ttRaw));
        return QStringLiteral("states=%1 mode=%2 interval=%3 %4")
            .arg(pbGetI64(f, 2, 0)).arg(pbGetI64(f, 5, 0)).arg(pbGetI64(f, 7, 0)).arg(ttStr);
    }
    case CMD_FILE_START:
        return QStringLiteral("code=%1 total_size=%2 hash=\"%3\"")
            .arg(pbGetI64(f, 1, 0)).arg(pbGetU64(f, 2, 0)).arg(pbGetString(f, 3));
    case CMD_HISTORY_PLAY:
        return QStringLiteral("code=%1 fps=%2 codec=%3 rate=%4 bit=%5 track=%6 render=%7")
            .arg(pbGetI64(f, 1, 0)).arg(pbGetI64(f, 2, 0)).arg(pbGetI64(f, 5, 0))
            .arg(pbGetI64(f, 6, 0)).arg(pbGetI64(f, 7, 0)).arg(pbGetI64(f, 8, 0)).arg(pbGetI64(f, 9, 0));
    case CMD_EXEC_IOT_CMD: {
        IotCmdResp ir = decodeIotCmd2780(plaintext);
        if (!ir.valid) return fallbackRaw;
        QStringList cmdList;
        for (const IotBaseCmd &bc : ir.cmds) {
            QStringList fields;
            fields << QStringLiteral("cid=%1").arg(bc.cid);
            if (!bc.pints.isEmpty()) {
                QStringList ps;
                for (qint64 x : bc.pints) ps << QString::number(x);
                fields << QStringLiteral("pint=[%1]").arg(ps.join(QLatin1Char(',')));
            }
            if (!bc.pstrs.isEmpty()) {
                QStringList ss;
                for (const QString &s : bc.pstrs) ss << QStringLiteral("\"%1\"").arg(s);
                fields << QStringLiteral("pstr=[%1]").arg(ss.join(QLatin1Char(',')));
            }
            if (!bc.pbs.isEmpty()) {
                fields << QStringLiteral("pbs=%1B(0x%2)").arg(bc.pbs.size()).arg(QString::fromLatin1(bc.pbs.toHex().left(64)));
            }
            cmdList << QStringLiteral("{%1}").arg(fields.join(QStringLiteral(", ")));
        }
        return QStringLiteral("t=%1 did=%2 ans=%3 cmds=[%4]")
            .arg(ir.t).arg(ir.did).arg(ir.ans ? 1 : 0).arg(cmdList.join(QStringLiteral("; ")));
    }
    default:
        return fallbackRaw;
    }
}

/**
 * @brief 返回全部 79 条 PPRPC 标准 IPC 指令的只读定义表
 * @param 无
 * @return 指令元数据静态向量常量引用
 * @note 按 7 大功能分类有序排列，用于测试页自动渲染与配置持久化
 */
const QVector<CmdMeta> &allCommands()
{
    static const QVector<CmdMeta> kList = {
        {106,  QStringLiteral("Hello"),          QStringLiteral("会话就绪握手"),       QStringLiteral("1. 连接、认证与网络"), false, true},
        {107,  QStringLiteral("Ping"),           QStringLiteral("双向心跳保活"),       QStringLiteral("1. 连接、认证与网络"), false, true},
        {2600, QStringLiteral("Discovery"),      QStringLiteral("局域网发现与信息"),   QStringLiteral("1. 连接、认证与网络"), false, true},
        {2650, QStringLiteral("LanAuth"),        QStringLiteral("局域网认证鉴权"),     QStringLiteral("1. 连接、认证与网络"), false, true},
        {2601, QStringLiteral("WifiAPGet"),      QStringLiteral("扫描周围Wi-Fi列表"),  QStringLiteral("1. 连接、认证与网络"), false, true},
        {2602, QStringLiteral("WifiSet"),        QStringLiteral("配置Wi-Fi连接"),      QStringLiteral("1. 连接、认证与网络"), false, true},
        {2603, QStringLiteral("WifiGet"),        QStringLiteral("获取当前Wi-Fi信息"),  QStringLiteral("1. 连接、认证与网络"), false, true},
        {2685, QStringLiteral("GetNetworkInfo"), QStringLiteral("获取设备网络信息"),   QStringLiteral("1. 连接、认证与网络"), false, true},

        {2610, QStringLiteral("VideoPlay"),       QStringLiteral("开启实时视频流"),     QStringLiteral("2. 实时音视频与截图"), false, true},
        {2611, QStringLiteral("VideoPause"),      QStringLiteral("暂停实时视频流"),     QStringLiteral("2. 实时音视频与截图"), false, true},
        {2612, QStringLiteral("VideoQosSet"),     QStringLiteral("设置画质/分辨率"),    QStringLiteral("2. 实时音视频与截图"), false, true},
        {2613, QStringLiteral("FlipSet"),         QStringLiteral("设置画面翻转/镜像"),  QStringLiteral("2. 实时音视频与截图"), false, true},
        {2649, QStringLiteral("FlipGet"),         QStringLiteral("获取画面翻转状态"),   QStringLiteral("2. 实时音视频与截图"), false, true},
        {2614, QStringLiteral("AudioPlay"),       QStringLiteral("开启实时音频流"),     QStringLiteral("2. 实时音视频与截图"), false, true},
        {2615, QStringLiteral("AudioPause"),      QStringLiteral("暂停实时音频流"),     QStringLiteral("2. 实时音视频与截图"), false, true},
        {2616, QStringLiteral("TalkbackPlay"),    QStringLiteral("开启双向语音对讲"),   QStringLiteral("2. 实时音视频与截图"), false, true},
        {2617, QStringLiteral("TalkbackPause"),   QStringLiteral("停止双向语音对讲"),   QStringLiteral("2. 实时音视频与截图"), false, true},
        {2663, QStringLiteral("Screenshot"),      QStringLiteral("设备端远程截图"),     QStringLiteral("2. 实时音视频与截图"), false, true},
        {2667, QStringLiteral("ChanState"),       QStringLiteral("查询音视频通道状态"), QStringLiteral("2. 实时音视频与截图"), false, true},
        {2668, QStringLiteral("VideoChanChange"), QStringLiteral("切换视频通道"),       QStringLiteral("2. 实时音视频与截图"), false, true},

        {2653, QStringLiteral("StorageInfo"),    QStringLiteral("获取TF卡状态/容量"),  QStringLiteral("3. TF卡存储与录像"), false, true},
        {2654, QStringLiteral("StorageFormat"),  QStringLiteral("格式化TF卡"),         QStringLiteral("3. TF卡存储与录像"), true,  true},
        {2621, QStringLiteral("HistoryPlanSet"), QStringLiteral("设置TF卡录像计划"),   QStringLiteral("3. TF卡存储与录像"), false, true},
        {2622, QStringLiteral("HistoryPlanGet"), QStringLiteral("获取TF卡录像计划"),   QStringLiteral("3. TF卡存储与录像"), false, true},
        {2680, QStringLiteral("EventRecordGet"), QStringLiteral("获取事件录像配置"),   QStringLiteral("3. TF卡存储与录像"), false, true},
        {2681, QStringLiteral("EventRecordSet"), QStringLiteral("设置事件录像配置"),   QStringLiteral("3. TF卡存储与录像"), false, true},
        {2623, QStringLiteral("HistoryDays"),    QStringLiteral("查询有录像的日期"),   QStringLiteral("3. TF卡存储与录像"), false, true},
        {2624, QStringLiteral("HistoryDayList"), QStringLiteral("查询指定日录像列表"), QStringLiteral("3. TF卡存储与录像"), false, true},
        {2625, QStringLiteral("HistoryPlay"),    QStringLiteral("播放TF卡历史录像"),   QStringLiteral("3. TF卡存储与录像"), false, true},
        {2626, QStringLiteral("HistoryPause"),   QStringLiteral("暂停历史录像回放"),   QStringLiteral("3. TF卡存储与录像"), false, true},
        {2627, QStringLiteral("HistoryThumGet"), QStringLiteral("获取历史录像缩略图"), QStringLiteral("3. TF卡存储与录像"), false, true},
        {2628, QStringLiteral("HistoryDel"),     QStringLiteral("删除指定历史录像"),   QStringLiteral("3. TF卡存储与录像"), true,  true},

        {2630, QStringLiteral("ConfigGet"),      QStringLiteral("获取设备综合配置"),   QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2631, QStringLiteral("TimeSet"),        QStringLiteral("同步设备系统时间"),   QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2632, QStringLiteral("TimeGet"),        QStringLiteral("获取设备当前时间"),   QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2633, QStringLiteral("LedSet"),         QStringLiteral("设置状态指示灯"),     QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2634, QStringLiteral("LedGet"),         QStringLiteral("获取状态指示灯"),     QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2635, QStringLiteral("IRCutSet"),       QStringLiteral("设置夜视红外模式"),   QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2636, QStringLiteral("IRCutGet"),       QStringLiteral("获取夜视红外状态"),   QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2637, QStringLiteral("SecretSet"),      QStringLiteral("设置隐私/休眠模式"),  QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2638, QStringLiteral("SecretGet"),      QStringLiteral("获取隐私模式状态"),   QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2657, QStringLiteral("VolumeSet"),      QStringLiteral("设置扬声器音量"),     QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2660, QStringLiteral("VolumeGet"),      QStringLiteral("获取扬声器音量"),     QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2658, QStringLiteral("PowerFreqSet"),   QStringLiteral("设置抗闪烁频率"),     QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2659, QStringLiteral("PowerFreqGet"),   QStringLiteral("获取抗闪烁频率"),     QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2686, QStringLiteral("OsdGet"),         QStringLiteral("获取画面水印配置"),   QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2687, QStringLiteral("OsdSet"),         QStringLiteral("设置画面水印配置"),   QStringLiteral("4. 硬件参数与系统控制"), false, true},
        {2647, QStringLiteral("Reboot"),         QStringLiteral("重启摄像头"),         QStringLiteral("4. 硬件参数与系统控制"), true,  true},
        {2648, QStringLiteral("Reset"),          QStringLiteral("恢复出厂设置"),       QStringLiteral("4. 硬件参数与系统控制"), true,  true},
        {2670, QStringLiteral("FirmwareNotify"), QStringLiteral("固件升级OTA通知"),    QStringLiteral("4. 硬件参数与系统控制"), false, true},

        {2639, QStringLiteral("NotifySet"),     QStringLiteral("设置告警推送开关"),   QStringLiteral("5. 侦测告警与通知"), false, true},
        {2640, QStringLiteral("NotifyGet"),     QStringLiteral("获取告警推送配置"),   QStringLiteral("5. 侦测告警与通知"), false, true},
        {2641, QStringLiteral("MotionzoneSet"), QStringLiteral("设置移动侦测区域"),   QStringLiteral("5. 侦测告警与通知"), false, true},
        {2642, QStringLiteral("MotionzoneGet"), QStringLiteral("获取移动侦测区域"),   QStringLiteral("5. 侦测告警与通知"), false, true},
        {2661, QStringLiteral("AlarmSet"),      QStringLiteral("设置告警开关/灵敏度"),QStringLiteral("5. 侦测告警与通知"), false, true},
        {2662, QStringLiteral("AlarmGet"),      QStringLiteral("获取告警配置"),       QStringLiteral("5. 侦测告警与通知"), false, true},
        {2665, QStringLiteral("PirSet"),        QStringLiteral("设置PIR人体红外"),    QStringLiteral("5. 侦测告警与通知"), false, true},
        {2666, QStringLiteral("PirGet"),        QStringLiteral("获取PIR感应配置"),    QStringLiteral("5. 侦测告警与通知"), false, true},

        {2664, QStringLiteral("PtzCtrl"),        QStringLiteral("云台方向控制"),     QStringLiteral("6. 云台与巡航"), false, true},
        {2643, QStringLiteral("PspAdd"),         QStringLiteral("添加云台预置位"),   QStringLiteral("6. 云台与巡航"), false, true},
        {2644, QStringLiteral("PspDel"),         QStringLiteral("删除云台预置位"),   QStringLiteral("6. 云台与巡航"), false, true},
        {2645, QStringLiteral("PspList"),        QStringLiteral("获取预置位列表"),   QStringLiteral("6. 云台与巡航"), false, true},
        {2646, QStringLiteral("PspCall"),        QStringLiteral("转向指定预置位"),   QStringLiteral("6. 云台与巡航"), false, true},
        {2651, QStringLiteral("TimedcruiseSet"), QStringLiteral("设置定时巡航"),     QStringLiteral("6. 云台与巡航"), false, true},
        {2652, QStringLiteral("TimedcruiseGet"), QStringLiteral("获取定时巡航配置"), QStringLiteral("6. 云台与巡航"), false, true},

        {2690, QStringLiteral("FileStart"),       QStringLiteral("开始文件传输"),       QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2691, QStringLiteral("FileStop"),        QStringLiteral("停止文件传输"),       QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2700, QStringLiteral("DirCreate"),       QStringLiteral("创建目录"),           QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2701, QStringLiteral("DirDel"),          QStringLiteral("删除目录"),           QStringLiteral("7. 文件传输、目录与扩展"), true,  true},
        {2702, QStringLiteral("DirEdit"),         QStringLiteral("重命名/编辑目录"),    QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2703, QStringLiteral("DirList"),         QStringLiteral("列出目录内容"),       QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2704, QStringLiteral("FileAdd"),         QStringLiteral("添加/上传文件"),      QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2705, QStringLiteral("FileDel"),         QStringLiteral("删除文件"),           QStringLiteral("7. 文件传输、目录与扩展"), true,  true},
        {2706, QStringLiteral("FileEdit"),        QStringLiteral("重命名/编辑文件"),    QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2708, QStringLiteral("FileThumList"),    QStringLiteral("获取文件缩略图列表"), QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2709, QStringLiteral("FileAttrSet"),     QStringLiteral("设置文件属性"),       QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2699, QStringLiteral("CustomCmd"),       QStringLiteral("厂商自定义透传"),     QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2780, QStringLiteral("ExecIOTCMD"),      QStringLiteral("IoT状态/控制指令"),   QStringLiteral("7. 文件传输、目录与扩展"), false, true},
        {2781, QStringLiteral("ExecTimetaskCMD"), QStringLiteral("执行定时任务指令"),   QStringLiteral("7. 文件传输、目录与扩展"), false, true}
    };
    return kList;
}

/**
 * @brief 按指令号检索对应的英文协议名
 * @param cmdId PPRPC 指令编号
 * @return 指令名称；未在表中定义时返回 "Cmd_<cmdId>"
 * @note 线性遍历 79 条静态指令表，开销可忽略
 */
QString cmdNameById(quint64 cmdId)
{
    for (const CmdMeta &m : allCommands()) {
        if (m.cmdId == cmdId) {
            return m.name;
        }
    }
    return QStringLiteral("Cmd_%1").arg(cmdId);
}

} // namespace A9Proto
