#ifndef PPRPCCODEC_H
#define PPRPCCODEC_H

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QMetaType>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>

namespace A9Proto {

static constexpr quint16 DEFAULT_PORT = 20190;
static constexpr quint64 HB_CONST     = 18446744073709551586ULL;

// 1. 连接、认证与网络
static constexpr quint64 CMD_HELLO            = 106;  // SyncConn.proto
static constexpr quint64 CMD_PING             = 107;  // ConnHB.proto
static constexpr quint64 CMD_DISCOVERY        = 2600;
static constexpr quint64 CMD_WIFI_AP_GET      = 2601;
static constexpr quint64 CMD_WIFI_SET         = 2602;
static constexpr quint64 CMD_WIFI_GET         = 2603;
static constexpr quint64 CMD_LANAUTH          = 2650;
static constexpr quint64 CMD_GET_NETWORK_INFO = 2685;

// 2. 实时音视频与截图
static constexpr quint64 CMD_VIDEO_PLAY        = 2610;
static constexpr quint64 CMD_VIDEO_PAUSE       = 2611;
static constexpr quint64 CMD_VIDEO_QOS_SET     = 2612; // 10=HD, 15=UHD
static constexpr quint64 CMD_FLIP_SET          = 2613;
static constexpr quint64 CMD_AUDIO_PLAY        = 2614;
static constexpr quint64 CMD_AUDIO_PAUSE       = 2615;
static constexpr quint64 CMD_TALKBACK_PLAY     = 2616;
static constexpr quint64 CMD_TALKBACK_PAUSE    = 2617;
static constexpr quint64 CMD_FLIP_GET          = 2649;
static constexpr quint64 CMD_SCREENSHOT        = 2663;
static constexpr quint64 CMD_CHAN_STATE        = 2667;
static constexpr quint64 CMD_VIDEO_CHAN_CHANGE = 2668;

// 3. TF 卡存储与本地录像
static constexpr quint64 CMD_HISTORY_PLAN_SET = 2621;
static constexpr quint64 CMD_HISTORY_PLAN_GET = 2622;
static constexpr quint64 CMD_HISTORY_DAYS     = 2623;
static constexpr quint64 CMD_HISTORY_DAY_LIST = 2624;
static constexpr quint64 CMD_HISTORY_PLAY     = 2625;
static constexpr quint64 CMD_HISTORY_PAUSE    = 2626;
static constexpr quint64 CMD_HISTORY_THUM_GET = 2627;
static constexpr quint64 CMD_HISTORY_DEL      = 2628;
static constexpr quint64 CMD_STORAGE_INFO     = 2653;
static constexpr quint64 CMD_STORAGE_FORMAT   = 2654;
static constexpr quint64 CMD_EVENT_RECORD_GET = 2680;
static constexpr quint64 CMD_EVENT_RECORD_SET = 2681;

// 4. 硬件参数与系统控制
static constexpr quint64 CMD_CONFIG_GET      = 2630;
static constexpr quint64 CMD_TIME_SET        = 2631;
static constexpr quint64 CMD_TIME_GET        = 2632;
static constexpr quint64 CMD_LED_SET         = 2633;
static constexpr quint64 CMD_LED_GET         = 2634;
static constexpr quint64 CMD_IRCUT_SET       = 2635; // 1=开, 2=关
static constexpr quint64 CMD_IRCUT_GET       = 2636;
static constexpr quint64 CMD_SECRET_SET      = 2637;
static constexpr quint64 CMD_SECRET_GET      = 2638;
static constexpr quint64 CMD_REBOOT          = 2647;
static constexpr quint64 CMD_RESET           = 2648;
static constexpr quint64 CMD_VOLUME_SET      = 2657;
static constexpr quint64 CMD_POWER_FREQ_SET  = 2658;
static constexpr quint64 CMD_POWER_FREQ_GET  = 2659;
static constexpr quint64 CMD_VOLUME_GET      = 2660;
static constexpr quint64 CMD_FIRMWARE_NOTIFY = 2670;
static constexpr quint64 CMD_OSD_GET         = 2686;
static constexpr quint64 CMD_OSD_SET         = 2687;

// 5. 侦测告警与通知
static constexpr quint64 CMD_NOTIFY_SET     = 2639;
static constexpr quint64 CMD_NOTIFY_GET     = 2640;
static constexpr quint64 CMD_MOTIONZONE_SET = 2641;
static constexpr quint64 CMD_MOTIONZONE_GET = 2642;
static constexpr quint64 CMD_ALARM_SET      = 2661;
static constexpr quint64 CMD_ALARM_GET      = 2662;
static constexpr quint64 CMD_PIR_SET        = 2665;
static constexpr quint64 CMD_PIR_GET        = 2666;

// 6. 云台与巡航
static constexpr quint64 CMD_PSP_ADD         = 2643;
static constexpr quint64 CMD_PSP_DEL         = 2644;
static constexpr quint64 CMD_PSP_LIST        = 2645;
static constexpr quint64 CMD_PSP_CALL        = 2646;
static constexpr quint64 CMD_TIMEDCRUISE_SET = 2651;
static constexpr quint64 CMD_TIMEDCRUISE_GET = 2652;
static constexpr quint64 CMD_PTZ_CTRL        = 2664;

// 7. 文件传输、目录与扩展指令
static constexpr quint64 CMD_FILE_START        = 2690;
static constexpr quint64 CMD_FILE_STOP         = 2691;
static constexpr quint64 CMD_CUSTOM_CMD        = 2699;
static constexpr quint64 CMD_DIR_CREATE        = 2700;
static constexpr quint64 CMD_DIR_DEL           = 2701;
static constexpr quint64 CMD_DIR_EDIT          = 2702;
static constexpr quint64 CMD_DIR_LIST          = 2703;
static constexpr quint64 CMD_FILE_ADD          = 2704;
static constexpr quint64 CMD_FILE_DEL          = 2705;
static constexpr quint64 CMD_FILE_EDIT         = 2706;
static constexpr quint64 CMD_FILE_THUM_LIST    = 2708;
static constexpr quint64 CMD_FILE_ATTR_SET     = 2709;
static constexpr quint64 CMD_EXEC_IOT_CMD      = 2780;
static constexpr quint64 CMD_EXEC_TIMETASK_CMD = 2781;

// 兼容别名
static constexpr quint64 CMD_DEVINFO   = CMD_DISCOVERY;
static constexpr quint64 CMD_VIDEOPLAY = CMD_VIDEO_PLAY;
static constexpr quint64 CMD_SETRES    = CMD_VIDEO_QOS_SET;
static constexpr quint64 CMD_NIGHT     = CMD_IRCUT_SET;
static constexpr quint64 CMD_SETUP_A   = CMD_STORAGE_INFO;
static constexpr quint64 CMD_SETUP_B   = CMD_PSP_LIST;
static constexpr quint64 CMD_STATUS    = CMD_EXEC_IOT_CMD;

static constexpr const char *DEFAULT_PREKEY = "A2r0i1m1a2M0a1x6toriQue";

struct CmdMeta {
    quint64 cmdId;
    QString name;
    QString zhDesc;
    QString category;
    bool dangerous = false;
    bool defaultEnabled = true;
};

// 获取全部 79 条标准 PPRPC IPC 指令的静态元数据表
const QVector<CmdMeta> &allCommands();

// 根据指令号查询对应的英文协议名称
QString cmdNameById(quint64 cmdId);

struct PbValue {
    int wireType = 0; // 0=varint, 2=bytes, 5=fixed32, 1=fixed64
    quint64 u64  = 0;
    QByteArray bytes;
};

using PbMap = QMap<quint32, QVector<PbValue>>;

struct SkillInfo {
    bool valid = false;
    QString fileName;
    QString rawJson;
    QSet<quint64> supportCmds;
    QSet<quint64> supportIotCids;
    bool hasSdCard = false;
    bool hasPtz = false;
    bool hasPir = false;
    bool hasTimeTask = false;
    bool hasBattery = false;
    bool hasLocalHttpDown = false;
    int recordMode = 0;
    int flip = 0;
    int osd = 0;
    int chans = 1;
    QString aspectRatio;
    QString summary;

    // 判断指定 PPRPC 指令号是否受当前设备能力表支持
    bool isCmdSupported(quint64 cmdId) const;
};

struct DeviceInfo {
    QString did;
    QString ip;
    QString reportedIp;
    QString netmask;
    quint16 port = DEFAULT_PORT;
    QString firmware;
    QByteArray secret;
    SkillInfo skill;
    bool valid = false;
};

struct CameraStatus {
    QString did;
    quint64 timestamp = 0;
    int battery = -1;
    int flag0   = -1;
    QString statusHex;
    QStringList infoList;
    bool valid = false;
};

struct MediaHeader {
    bool isStart      = false;
    quint64 avChannel = 0;
    quint64 avSeq     = 0;
    quint64 tt        = 0;
    quint64 encLen    = 0;
    QByteArray payload;
};

struct AudioAttrResp {
    qint64 code          = 0;
    int    codec         = 21;   // 20=G.711U(PCMU), 21=G.711A(PCMA), 23=PCM
    int    sampleRate    = 8000;
    int    bitsPerSample = 16;
    int    channels      = 1;
    bool   hasData       = false;
};

struct AudioPacket {
    quint8     codec            = 21;
    quint64    avChannel        = 0;
    quint64    avSeq            = 0;
    quint64    tt               = 0;
    quint64    streamType       = 1;   // 1=实时流, 2=历史回放流 (紧随额外 historyStartTime varint)
    quint64    historyStartTime = 0;
    bool       isPlayback       = false;
    bool       encrypted        = false;
    quint64    encLen           = 0;
    QByteArray payload;
};

struct FileChunkHeader {
    quint64 fileId = 0;
    quint64 offset = 0;
    quint8  flag   = 0;
    quint64 encLen = 0;
    QByteArray payload;

    // 判断当前文件分片是否为 PPRPC 文件传输结束标记帧 ("DNE")
    bool isEndMarker() const;
};

struct FileStartResp {
    qint64  code      = 0;
    quint64 totalSize = 0;
    QString hash;
    bool    hasData   = false;
};

struct TimeInfo {
    qint32 startSec = 0;
    qint32 endSec   = 86399;
};

struct Timetask {
    QVector<qint32> days;
    QVector<qint32> weekDays;
    QVector<TimeInfo> times;
    qint32 enable = 1;
    QVector<qint32> monthDays;
};

struct OsdInfo {
    qint32 chanNameEnable   = 0;
    QString chanName;
    qint32 nameAxisX        = 0;
    qint32 nameAxisY        = 0;
    qint32 datetimeEnable   = 1;
    qint32 dtAxisX          = 0;
    qint32 dtAxisY          = 0;
    qint32 showFormat       = 0;
    qint32 hourFormat       = 0;
    qint32 showWeek         = 0;
    qint32 datetimeAttr     = 0;
    qint32 custom1Show      = 0;
    QString custom1Str;
    qint32 custom1AxisX     = 0;
    qint32 custom1AxisY     = 0;
    qint32 chanNameFontSize = 0;
    qint32 datetimeFontSize = 0;
    qint32 custom1FontSize  = 0;
};

struct StorageInfoResp {
    int status = 0;
    qint64 totalSize = 0;
    qint64 useSize = 0;
    bool hasData = false;
};

struct HistoryPlanResp {
    int recordType = 0;
    QVector<Timetask> timetasks;
    int enable = 0;
    QByteArray firstTimetaskRaw;
    bool hasData = false;
};

struct EventRecordResp {
    quint32 duration = 0;
    bool hasData = false;
};

struct HistoryDaysResp {
    qint64 total = 0;
    QVector<int> days;
};

struct HistoryInfoItem {
    qint64 startTime = 0;
    int channel = 0;
    int length = 0;
    quint64 fileId = 0;
    quint64 thumFid = 0;
    int historyType = 0;
    int lock = 0;
};

struct HistoryTimeRangeItem {
    qint64 startTime = 0;
    int length = 0;
    int channel = 0;
    int historyType = 0;
};

struct HistoryDayListResp {
    qint64 total = 0;
    QVector<HistoryInfoItem> historys;
    QVector<HistoryTimeRangeItem> ranges;
};

struct DirEntryItem {
    QString name;
    int ftype = 0;
    qint64 lastTimeSec = 0;
    qint64 size = 0;
    int attr = 0;
    int videoSec = 0;
    quint64 fileId = 0;
    quint64 thumFid = 0;
};

struct DirListResp {
    qint64 total = 0;
    QVector<DirEntryItem> lists;
};

struct IotBaseCmd {
    qint32 cid = 0;
    QVector<qint64> pints;
    QStringList pstrs;
    QByteArray pbs;
};

struct IotCmdResp {
    qint32 t = 0;
    QString did;
    bool ans = false;
    QVector<IotBaseCmd> cmds;
    bool valid = false;
};

// 将无符号 64 位整数编码为 Protobuf / PPRPC 标准的 LEB128 Varint 字节序列
QByteArray encVarint(quint64 value);

// 从字节缓冲区指定偏移处解码一个 LEB128 Varint 整数
bool decVarint(const QByteArray &buf, int &pos, quint64 &out);

// 编码单个 Protobuf 无符号 Varint 字段 (WireType=0)
QByteArray pbVarintField(quint32 field, quint64 value);

// 编码单个 Protobuf 有符号整型 Varint 字段 (WireType=0)
QByteArray pbSignedVarintField(quint32 field, qint64 value);

// 编码单个 Protobuf 长度前缀字段 (WireType=2)
QByteArray pbBytesField(quint32 field, const QByteArray &data);

// 以容错方式解析任意 Protobuf 二进制载荷为字段映射表
PbMap pbParse(const QByteArray &buf);

// 将解析后的 Protobuf 字段映射表格式化为可读调试字符串
QString pbDumpReadable(const PbMap &map);

// 从 PbMap 中提取指定字段的首个无符号整型值
quint64 pbGetU64(const PbMap &map, quint32 field, quint64 defVal = 0);

// 从 PbMap 中提取指定字段的首个有符号整型值
qint64 pbGetI64(const PbMap &map, quint32 field, qint64 defVal = 0);

// 从 PbMap 中提取指定字段的首个 UTF-8 字符串值
QString pbGetString(const PbMap &map, quint32 field);

// 从 PbMap 中提取指定字段的首个原始字节数组
QByteArray pbGetBytes(const PbMap &map, quint32 field);

// 从 PbMap 中提取指定 repeated 整型字段的全部数值
QVector<qint64> pbGetRepeatedI64(const PbMap &map, quint32 field);

// 将 common.Timetask 结构体编码为 Protobuf 二进制数据
QByteArray encodeTimetask(const Timetask &tt);

// 将二进制数据解码为 common.Timetask 结构体
Timetask decodeTimetask(const QByteArray &raw);

// 将 Timetask 结构体格式化为可读摘要文本
QString formatTimetask(const Timetask &tt);

// 将 OsdInfo 画面水印配置编码为 Protobuf 二进制数据
QByteArray encodeOsdInfo(const OsdInfo &osd);

// 将移动侦测矩形区域坐标编码为 XYPoint 子消息
QByteArray encodeXYPoint(qint32 x1, qint32 y1, qint32 x2, qint32 y2);

// 将 PIR 人体红外感应配置编码为 PirInfo 子消息
QByteArray encodePirInfo(qint32 num, qint32 level);

// 构造 common.PpiotCmd IoT 子指令请求载荷
QByteArray encodePpiotCmd(const QString &did, qint32 cid,
                          const QVector<qint64> &pints = {},
                          const QStringList &pstrs = {},
                          qint32 t = 0, bool ans = true);

// 构造 common.TimetaskCmd 定时执行 IoT 指令载荷
QByteArray encodeTimetaskCmd(qint32 ttid, const QVector<qint32> &weekDays,
                             qint32 startSec, qint32 endSec,
                             bool enable, const QByteArray &ppiotCmdRaw,
                             qint32 intervalSec = 0);

// 派生 PPRPC 控制帧 (msgType=4) 的 32 字节 AES-256 会话密钥
QByteArray ctrlKey(const QByteArray &prekey, quint64 cmd, quint64 seq, quint8 rpc);

// 使用控制帧密钥加密控制指令 Protobuf 明文载荷
QByteArray ctrlEncrypt(const QByteArray &prekey, quint64 cmd, quint64 seq, quint8 rpc, const QByteArray &plaintext);

// 使用控制帧密钥解密设备返回的加密载荷
bool ctrlDecrypt(const QByteArray &prekey, quint64 cmd, quint64 seq, quint8 rpc, const QByteArray &ciphertext, QByteArray &plaintext);

// 构造完整的 PPRPC 控制帧二进制报文（含 0x48 帧头、长度、扩展头与密文）
QByteArray buildCtrlFrame(const QByteArray &prekey, quint64 seq, quint64 cmd, const QByteArray &plaintext = QByteArray(), quint8 flag = 0x0C);

// 解析 PPRPC 控制帧扩展头，提取指令号、序列号、RPC 标志、状态码与密文
bool parseCtrlExHdr(const QByteArray &body, quint64 &cmd, quint64 &seq, quint8 &rpc, quint64 &code, QByteArray &ciphertext);

// 解压并解析 UDP 发现回包中的 GZIP 压缩能力表 (*_skill.json)
SkillInfo parseSkillGzip(const QByteArray &gzipBytes);

// 构造 8 字节 UDP 20190 局域网设备发现探测包 (cmd=2600)
QByteArray buildDiscoveryPing();

// 解析摄像头返回的 UDP 20190 发现响应报文
DeviceInfo parseDiscoveryReply(const QByteArray &prekey, const QByteArray &datagram, const QString &senderIp);

// 解析 PPRPC 媒体分片帧 (msgType=6) 的扩展头部
bool parseMediaExHdr(const QByteArray &body, MediaHeader &out);

// 拼接并解密同一视频帧的全部媒体分片，还原完整 JPEG 图像
QByteArray decryptMediaFrame(const QList<QByteArray> &fragments,
                             const QByteArray &sessionKey,
                             quint64 *outLastAvSeq = nullptr,
                             quint64 *outLastTt = nullptr,
                             bool *outIsPlayback = nullptr);

// 解析 2614 (AudioPlay) / 2625 (HistoryPlay) 回包中的音频编码参数 (codec/rate/bit/track)
AudioAttrResp decodeAudioAttr(const QByteArray &plaintext);

// 获取 PPRPC 音频编码编号的可读名称 (20=G.711U, 21=G.711A, 22=AAC, 23=PCM)
QString audioCodecName(int codec);

// 解析并按需解密单帧 PPRPC 音频媒体包 (msgType=6, ctrl=0x69/0x6a, mediaType=20/21/23)
bool parseAndDecryptAudioFrame(quint8 ctrl, const QByteArray &body,
                               const QByteArray &sessionKey, AudioPacket &out);

// 将 G.711A (codec=21) / G.711U (codec=20) 字节流无损查表解码为 16-bit 小端 PCM
QByteArray decodeG711ToPcm16(const QByteArray &encoded, int codec);

// 解析 PPRPC 文件通道分片帧 (msgType=8, ctrl=0x88) 的扩展头部
bool parseFileExHdr(const QByteArray &body, FileChunkHeader &out);

// 解密单个 PPRPC 文件通道分片 (msgType=8)
QByteArray decryptFileChunk(const QByteArray &prekey, const FileChunkHeader &hdr);

// 解码 2690 (FileStart) 文件传输启动回包
FileStartResp decodeFileStart2690(const QByteArray &plaintext);

// 解码设备主动推送的 2780 状态报文（含设备 DID、电量与文本信息）
CameraStatus decodeStatus2780(const QByteArray &plaintext);

// 解码 2653 (StorageInfo) TF 卡容量与状态回包
StorageInfoResp decodeStorageInfo2653(const QByteArray &plaintext);

// 解码 2622 (HistoryPlanGet) 录像计划回包
HistoryPlanResp decodeHistoryPlan2622(const QByteArray &plaintext);

// 解码 2680 (EventRecordGet) 事件录像时长配置回包
EventRecordResp decodeEventRecord2680(const QByteArray &plaintext);

// 解码 2623 (HistoryDays) 指定月份内有录像的日期列表回包
HistoryDaysResp decodeHistoryDays2623(const QByteArray &plaintext);

// 解码 2624 (HistoryDayList) 指定日期历史录像条目与时间段列表
HistoryDayListResp decodeHistoryDayList2624(const QByteArray &plaintext);

// 解码 2703 (DirList) 设备目录与文件列表回包
DirListResp decodeDirList2703(const QByteArray &plaintext);

// 完整解码 2780 (ExecIOTCMD) 响应体中的所有 BaseCmd 子指令
IotCmdResp decodeIotCmd2780(const QByteArray &plaintext);

// 按指令号将任意 IPC 响应明文格式化为人类可读的结构化摘要
QString formatReplyReadable(quint64 cmdId, const QByteArray &plaintext, const QString &fallbackRaw);

} // namespace A9Proto

Q_DECLARE_METATYPE(A9Proto::DeviceInfo)
Q_DECLARE_METATYPE(A9Proto::SkillInfo)
Q_DECLARE_METATYPE(A9Proto::CameraStatus)

#endif // PPRPCCODEC_H
