#include "A9CameraWorker.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

/**
 * @brief 构造摄像头 TCP 通信与文件通道工作对象
 * @param parent 父级对象指针
 * @return 无
 * @note 默认将文件落盘路径初始化为系统图片目录下的 A9Camera 子目录
 */
A9CameraWorker::A9CameraWorker(QObject *parent)
    : QObject(parent)
{
    QString defDir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (defDir.isEmpty()) defDir = QDir::currentPath();
    m_fileSaveDir = QDir(defDir).filePath(QStringLiteral("A9Camera"));
}

/**
 * @brief 析构工作对象并断开活动 TCP 会话及关闭未完成的文件流
 * @param 无
 * @return 无
 * @note 调用 disconnectFromCamera() 释放全部网络与文件资源
 */
A9CameraWorker::~A9CameraWorker()
{
    disconnectFromCamera();
}

/**
 * @brief 设置 msgType=8 文件通道落盘保存目录
 * @param dirPath 目标目录路径
 * @return 无
 * @note 供主界面在加载配置或切换保存目录时跨线程同步更新
 */
void A9CameraWorker::setFileSaveDir(const QString &dirPath)
{
    const QString trimmed = dirPath.trimmed();
    if (!trimmed.isEmpty()) {
        m_fileSaveDir = trimmed;
    }
}

/**
 * @brief 预先登记指定 fileId 的文件传输元信息，用于命名与进度计算
 * @param fileId 文件或缩略图编号
 * @param suggestedName 建议保存的文件名（可为空）
 * @param expectedSize 预期文件总字节数（未知时为 0）
 * @param isThumbnail true 表示 2627/2708 缩略图，false 表示 2690 任意文件流
 * @return 无
 * @note 若对应任务已存在则实时补全预期大小，支持先发包后收到 2690 回包的并发场景
 */
void A9CameraWorker::registerFileTransfer(quint64 fileId, const QString &suggestedName, quint64 expectedSize, bool isThumbnail)
{
    if (fileId == 0) return;

    FileMeta meta = m_fileMetas.value(fileId);
    if (!suggestedName.trimmed().isEmpty()) {
        meta.suggestedName = suggestedName.trimmed();
    }
    if (expectedSize > 0) {
        meta.expectedSize = expectedSize;
    }
    meta.isThumbnail = isThumbnail;
    m_fileMetas.insert(fileId, meta);

    auto it = m_fileTasks.find(fileId);
    if (it != m_fileTasks.end()) {
        if (expectedSize > 0) {
            it->expectedSize = expectedSize;
        }
        if (isThumbnail) {
            it->isThumbnail = true;
        }
    }
}

/**
 * @brief 发起到摄像头的 TCP 连接并启动认证超时看门狗
 * @param prekey 控制通道预共享密钥
 * @param device 目标摄像头信息（IP、端口、DID、密钥）
 * @return 无
 * @note 若当前已存在连接，会先安全断开再建立新连接
 */
void A9CameraWorker::connectToCamera(const QByteArray &prekey, const A9Proto::DeviceInfo &device)
{
    disconnectFromCamera();

    if (!m_socket) {
        m_socket = new QTcpSocket(this);
        connect(m_socket, &QTcpSocket::connected, this, &A9CameraWorker::onSocketConnected);
        connect(m_socket, &QTcpSocket::disconnected, this, &A9CameraWorker::onSocketDisconnected);
        connect(m_socket, &QTcpSocket::readyRead, this, &A9CameraWorker::onSocketReadyRead);
        connect(m_socket, QOverload<QAbstractSocket::SocketError>::of(&QAbstractSocket::error),
                this, &A9CameraWorker::onSocketError);
    }
    if (!m_keepaliveTimer) {
        m_keepaliveTimer = new QTimer(this);
        connect(m_keepaliveTimer, &QTimer::timeout, this, &A9CameraWorker::onKeepaliveTick);
    }
    if (!m_watchdogTimer) {
        m_watchdogTimer = new QTimer(this);
        connect(m_watchdogTimer, &QTimer::timeout, this, &A9CameraWorker::onWatchdogTick);
    }

    m_prekey = prekey;
    m_device = device;
    resetSession();
    m_state = State::Connecting;

    emit logMessage(QStringLiteral("[连接] 正在连接 %1:%2 (DID=%3)...")
                        .arg(m_device.ip)
                        .arg(m_device.port)
                        .arg(m_device.did));
    m_socket->connectToHost(m_device.ip, m_device.port);
    m_watchdogTimer->start(10000);
}

/**
 * @brief 主动断开当前 TCP 连接并复位所有会话缓存与活跃文件任务
 * @param 无
 * @return 无
 * @note 断连时临时屏蔽套接字信号避免重复触发 onSocketDisconnected
 */
void A9CameraWorker::disconnectFromCamera()
{
    if (m_keepaliveTimer) m_keepaliveTimer->stop();
    if (m_watchdogTimer) m_watchdogTimer->stop();

    const bool wasActive = (m_state != State::Disconnected);
    m_state = State::Disconnected;
    resetSession();

    if (m_socket) {
        m_socket->blockSignals(true);
        if (m_socket->state() != QAbstractSocket::UnconnectedState) {
            m_socket->abort();
        }
        m_socket->blockSignals(false);
    }
    if (wasActive) {
        emit connectedChanged(false);
        emit logMessage(QStringLiteral("[连接] 已断开连接"));
    }
}

/**
 * @brief 复位会话密钥、发送序号、接收缓冲、播放状态并关闭未完结文件任务
 * @param 无
 * @return 无
 * @note 每次断连或重连均递增 m_sessionGen 防止旧定时器回调串扰
 */
void A9CameraWorker::resetSession()
{
    closeAllFileTasks(QStringLiteral("会话断开自动收尾"));
    m_sessionKey.clear();
    m_seq = 3;
    m_lastVideoAvSeq = 0;
    ++m_sessionGen;
    m_manualSeqs.clear();
    m_loggedMediaTypes.clear();
    m_rxBuf.clear();
    m_mediaFrags.clear();
    m_mediaFragBytes = 0;
    m_mediaStarted = false;
    m_curMediaSeq = 0;
    m_videoPaused = false;
    m_inPlayback = false;
}

/**
 * @brief 分配新序列号并发送控制帧
 * @param cmd 指令号
 * @param plaintext 明文 Protobuf 载荷
 * @param flag 控制标志字节（默认 0x0C）
 * @return 本次发送分配的序列号 seq
 * @note seq 从 3 开始单调递增
 */
quint64 A9CameraWorker::sendCtrl(quint64 cmd, const QByteArray &plaintext, quint8 flag)
{
    const quint64 usedSeq = m_seq++;
    sendCtrlWithSeq(usedSeq, cmd, plaintext, flag);
    return usedSeq;
}

/**
 * @brief 按指定 seq 加密封包并写入 TCP 套接字
 * @param seq 帧序列号
 * @param cmd 指令号
 * @param plaintext 明文 Protobuf 载荷
 * @param flag 控制标志字节
 * @return 无
 * @note 用于响应摄像头主动请求（保留原 seq）或发送客户端指令
 */
void A9CameraWorker::sendCtrlWithSeq(quint64 seq, quint64 cmd, const QByteArray &plaintext, quint8 flag)
{
    if (!m_socket || m_socket->state() != QAbstractSocket::ConnectedState) {
        return;
    }
    QByteArray frame = A9Proto::buildCtrlFrame(m_prekey, seq, cmd, plaintext, flag);
    m_socket->write(frame);
}

/**
 * @brief 快捷发送画质设置指令 (cmd=2612)
 * @param code 目标画质档位（1/10/15）
 * @return 无
 * @note 默认作用于通道 0
 */
void A9CameraWorker::setResolution(int code)
{
    sendCustomCtrl(A9Proto::CMD_VIDEO_QOS_SET, A9Proto::pbVarintField(1, 0) + A9Proto::pbVarintField(2, static_cast<quint64>(code)));
}

/**
 * @brief 快捷发送夜视红外设置指令 (cmd=2635)
 * @param mode 夜视模式值（1=开，2=关，3=自动）
 * @return 无
 * @note 默认作用于通道 0
 */
void A9CameraWorker::setNightMode(int mode)
{
    sendCustomCtrl(A9Proto::CMD_IRCUT_SET, A9Proto::pbVarintField(1, 0) + A9Proto::pbVarintField(2, static_cast<quint64>(mode)));
}

/**
 * @brief 发送自定义 PPRPC 控制指令并同步更新流控与文件通道状态
 * @param cmdId 目标指令号
 * @param pbPayload 明文 Protobuf 载荷
 * @return 无
 * @note 切换 2610/2625 时清空残余视频分片；发送 2691 (FileStop) 时立即收尾对应文件任务
 */
void A9CameraWorker::sendCustomCtrl(quint64 cmdId, const QByteArray &pbPayload)
{
    if (m_state != State::Streaming) {
        emit logMessage(QStringLiteral("[控制] 未连接，无法发送指令 cmd=%1 (%2)")
                            .arg(cmdId)
                            .arg(A9Proto::cmdNameById(cmdId)));
        return;
    }
    const quint64 seq = sendCtrl(cmdId, pbPayload);
    m_manualSeqs.insert(seq);
    if (m_manualSeqs.size() > 512) {
        m_manualSeqs.clear();
        m_manualSeqs.insert(seq);
    }
    if (cmdId == A9Proto::CMD_VIDEO_PAUSE || cmdId == A9Proto::CMD_HISTORY_PAUSE) {
        m_videoPaused = true;
    } else if (cmdId == A9Proto::CMD_VIDEO_PLAY) {
        m_videoPaused = false;
        m_inPlayback = false;
        m_mediaFrags.clear();
        m_mediaFragBytes = 0;
        m_mediaStarted = false;
        m_lastMediaTimer.restart();
    } else if (cmdId == A9Proto::CMD_HISTORY_PLAY) {
        m_videoPaused = false;
        m_inPlayback = true;
        m_mediaFrags.clear();
        m_mediaFragBytes = 0;
        m_mediaStarted = false;
        m_lastMediaTimer.restart();
    } else if (cmdId == A9Proto::CMD_FILE_STOP) {
        const A9Proto::PbMap f = A9Proto::pbParse(pbPayload);
        const quint64 fid = A9Proto::pbGetU64(f, 2, 0);
        if (fid > 0 && m_fileTasks.contains(fid)) {
            finalizeFileTask(fid, false, QStringLiteral("已发送 FileStop [2691] 停止传输"));
        }
    }

    emit logMessage(QStringLiteral("[发送] cmd=%1 (%2) seq=%3 payload=%4B hex=%5")
                        .arg(cmdId)
                        .arg(A9Proto::cmdNameById(cmdId))
                        .arg(seq)
                        .arg(pbPayload.size())
                        .arg(pbPayload.isEmpty() ? QStringLiteral("(empty)") : QString::fromLatin1(pbPayload.toHex())));
}

/**
 * @brief TCP 连接建立完成槽函数，下发 LanAuth (2650) 局域网认证报文
 * @param 无
 * @return 无
 * @note 载荷字段为 field 2=DID、field 3=secret
 */
void A9CameraWorker::onSocketConnected()
{
    m_state = State::Authenticating;
    emit logMessage(QStringLiteral("[认证] TCP 已连接，发送 ipc_LanAuth (2650)..."));
    QByteArray authPayload = A9Proto::pbBytesField(2, m_device.did.toUtf8())
                           + A9Proto::pbBytesField(3, m_device.secret);
    sendCtrl(A9Proto::CMD_LANAUTH, authPayload);
}

/**
 * @brief 对端关闭 TCP 连接回调，清理定时器、收尾文件任务并复位会话状态
 * @param 无
 * @return 无
 * @note 通知主窗口更新连接状态并保存正在进行的录制/导出文件
 */
void A9CameraWorker::onSocketDisconnected()
{
    if (m_keepaliveTimer) m_keepaliveTimer->stop();
    if (m_watchdogTimer) m_watchdogTimer->stop();
    if (m_state != State::Disconnected) {
        m_state = State::Disconnected;
        resetSession();
        emit connectedChanged(false);
        emit logMessage(QStringLiteral("[连接] 摄像头主动关闭了 TCP 连接"));
    }
}

/**
 * @brief 处理 TCP 套接字异常事件
 * @param socketError Qt 套接字错误码（未使用，直接读取 errorString）
 * @return 无
 * @note 记录错误日志并执行 disconnectFromCamera() 清理会话
 */
void A9CameraWorker::onSocketError(QAbstractSocket::SocketError)
{
    if (!m_socket) return;
    QString err = m_socket->errorString();
    emit errorOccurred(err);
    emit logMessage(QStringLiteral("[错误] Socket 错误: %1").arg(err));
    disconnectFromCamera();
}

/**
 * @brief 从 TCP 套接字读取可用字节并触发 PPRPC 帧解析
 * @param 无
 * @return 无
 * @note 若接收缓冲超过 MAX_BUF_BYTES 则判定协议失步并主动断连
 */
void A9CameraWorker::onSocketReadyRead()
{
    if (!m_socket) return;
    m_rxBuf.append(m_socket->readAll());
    if (m_rxBuf.size() > MAX_BUF_BYTES) {
        emit errorOccurred(QStringLiteral("接收缓冲区溢出，连接可能失步"));
        disconnectFromCamera();
        return;
    }
    processRxBuffer();
}

/**
 * @brief 循环切分接收缓冲区中的完整 PPRPC 帧并按 msgType 分发处理
 * @param 无
 * @return 无
 * @note msgType=4 走控制通道、msgType=6 走音视频通道、msgType=8 走文件/缩略图传输通道
 */
void A9CameraWorker::processRxBuffer()
{
    while (!m_rxBuf.isEmpty()) {
        quint8 ctrl = static_cast<quint8>(m_rxBuf[0]);
        quint8 msgType = (ctrl >> 4) & 0x0Fu;
        if (msgType < 2 || msgType > 8) {
            m_rxBuf.remove(0, 1);
            continue;
        }
        int pos = 1;
        quint64 remain = 0;
        if (!A9Proto::decVarint(m_rxBuf, pos, remain)) {
            break;
        }
        if (remain > static_cast<quint64>(MAX_FRAME_BYTES)) {
            emit errorOccurred(QStringLiteral("PPRPC 帧长度异常 (%1)").arg(remain));
            disconnectFromCamera();
            return;
        }
        if (pos + static_cast<int>(remain) > m_rxBuf.size()) {
            break;
        }
        QByteArray body = m_rxBuf.mid(pos, static_cast<int>(remain));
        m_rxBuf.remove(0, pos + static_cast<int>(remain));

        if (msgType == 4) {
            handleCtrlFrame(body);
        } else if (msgType == 6) {
            handleMediaFrame(ctrl, body);
        } else if (msgType == 8) {
            handleFileFrame(body);
        }
    }
}

/**
 * @brief 进入流媒体工作态并错峰发送初始查询与实时视频请求
 * @param 无
 * @return 无
 * @note 启动 400ms 心跳与 2s 看门狗，延迟发送 2653/2645/2610 防止 TCP 粘包丢指令
 */
void A9CameraWorker::startVideoSequence()
{
    m_state = State::Streaming;
    m_lastMediaTimer.restart();
    m_keepaliveTimer->start(400);
    m_watchdogTimer->start(2000);
    emit connectedChanged(true);

    const quint64 gen = m_sessionGen;
    sendCtrl(A9Proto::CMD_HELLO, A9Proto::pbVarintField(1, 1));

    QTimer::singleShot(150, this, [this, gen]() {
        if (m_sessionGen != gen || m_state != State::Streaming) return;
        sendCtrl(A9Proto::CMD_STORAGE_INFO, A9Proto::pbVarintField(1, 0));
    });
    QTimer::singleShot(300, this, [this, gen]() {
        if (m_sessionGen != gen || m_state != State::Streaming) return;
        sendCtrl(A9Proto::CMD_PSP_LIST, A9Proto::pbVarintField(1, 0));
    });
    QTimer::singleShot(450, this, [this, gen]() {
        if (m_sessionGen != gen || m_state != State::Streaming) return;
        sendCtrl(A9Proto::CMD_VIDEO_PLAY);
        emit logMessage(QStringLiteral("[直播] 认证成功，已请求视频流 (cmd=2610)"));
    });
}

/**
 * @brief 解析并分发单帧 PPRPC 控制报文 (msgType=4)
 * @param body 控制帧体数据
 * @return 无
 * @note 处理认证密钥、双向心跳回复、2780 状态推送与常规指令回包（含协议层 code）
 */
void A9CameraWorker::handleCtrlFrame(const QByteArray &body)
{
    quint64 cmd = 0, rseq = 0, code = 0;
    quint8 rpc = 0;
    QByteArray ct;
    if (!A9Proto::parseCtrlExHdr(body, cmd, rseq, rpc, code, ct)) {
        return;
    }

    if (cmd == A9Proto::CMD_LANAUTH && m_state == State::Authenticating) {
        QByteArray pt;
        if (A9Proto::ctrlDecrypt(m_prekey, cmd, rseq, rpc, ct, pt)) {
            A9Proto::PbMap f = A9Proto::pbParse(pt);
            if (f.contains(1) && !f[1].isEmpty() && f[1][0].wireType == 2) {
                m_sessionKey = f[1][0].bytes;
                emit logMessage(QStringLiteral("[认证] 收到 Session Key (%1 字节)").arg(m_sessionKey.size()));
                emit ctrlReplyReceived(cmd, rseq, code, QStringLiteral("SessionKey OK (%1B)").arg(m_sessionKey.size()), false, pt);
                startVideoSequence();
                return;
            }
        }
        emit errorOccurred(QStringLiteral("LanAuth 认证失败（请检查 PreKey 或设备密钥）"));
        disconnectFromCamera();
        return;
    }

    if (rpc == 0 && cmd == A9Proto::CMD_PING) {
        QByteArray pt;
        quint64 echo = 0;
        if (A9Proto::ctrlDecrypt(m_prekey, cmd, rseq, rpc, ct, pt)) {
            A9Proto::PbMap f = A9Proto::pbParse(pt);
            if (f.contains(1) && !f[1].isEmpty() && f[1][0].wireType == 0) {
                echo = f[1][0].u64;
            }
        }
        QByteArray pong = A9Proto::pbVarintField(1, echo)
                        + A9Proto::pbVarintField(2, A9Proto::HB_CONST)
                        + A9Proto::pbVarintField(3, static_cast<quint64>(QDateTime::currentMSecsSinceEpoch()));
        sendCtrlWithSeq(rseq, A9Proto::CMD_PING, pong, 0x0D);
        return;
    }
    if (rpc == 0 && cmd == A9Proto::CMD_HELLO) {
        sendCtrlWithSeq(rseq, A9Proto::CMD_HELLO, A9Proto::pbVarintField(1, 1), 0x0D);
        return;
    }

    if (cmd == A9Proto::CMD_EXEC_IOT_CMD && !ct.isEmpty()) {
        QByteArray pt;
        if (A9Proto::ctrlDecrypt(m_prekey, cmd, rseq, rpc, ct, pt)) {
            A9Proto::CameraStatus st = A9Proto::decodeStatus2780(pt);
            if (st.valid) {
                emit statusUpdated(st);
            }
            if (m_manualSeqs.remove(rseq)) {
                emit ctrlReplyReceived(cmd, rseq, code, A9Proto::pbDumpReadable(A9Proto::pbParse(pt)), false, pt);
            }
        }
        return;
    }

    const bool isManual = m_manualSeqs.remove(rseq);
    if (isManual || (cmd != A9Proto::CMD_PING && cmd != A9Proto::CMD_HELLO)) {
        QByteArray pt;
        QString summary = QStringLiteral("(空载荷)");
        bool empty = ct.isEmpty();
        if (!ct.isEmpty()) {
            if (A9Proto::ctrlDecrypt(m_prekey, cmd, rseq, rpc, ct, pt)) {
                summary = A9Proto::pbDumpReadable(A9Proto::pbParse(pt));
            } else {
                summary = QStringLiteral("(解密失败, %1 字节)").arg(ct.size());
            }
        }
        emit ctrlReplyReceived(cmd, rseq, code, summary, empty, pt);
    }
}

/**
 * @brief 接收并重组视频媒体分片 (msgType=6)，还原后发射完整 JPEG 帧信号
 * @param body 媒体分片体字节数组
 * @return 无
 * @note 仅接收 mediaType=0x04 视频分片并严格校验续片 avSeq 一致，彻底消除音频混入导致的局部花屏
 */
void A9CameraWorker::handleMediaFrame(quint8 ctrl, const QByteArray &body)
{
    if (body.isEmpty() || m_sessionKey.isEmpty()) return;

    m_lastMediaTimer.restart();
    const quint8 b0 = static_cast<quint8>(body[0]);
    const bool isStart = ((b0 >> 7) & 1u) != 0;
    const quint8 mediaType = b0 & 0x7Fu;

    // 音频媒体分流：兼容实时 (20/21/23) 与历史回放 +100 偏移 (120/121/123)，不干扰视频分片缓冲
    const quint8 normType = (mediaType >= 100) ? static_cast<quint8>(mediaType - 100) : mediaType;
    if (normType == 20 || normType == 21 || normType == 23) {
        A9Proto::AudioPacket pkt;
        if (A9Proto::parseAndDecryptAudioFrame(ctrl, body, m_sessionKey, pkt)) {
            if (!m_loggedMediaTypes.contains(mediaType)) {
                m_loggedMediaTypes.insert(mediaType);
                emit logMessage(QStringLiteral("[音频] 检测到音频流: %1 (type=%2, st=%3, enc=%4, %5B/帧)")
                                    .arg(A9Proto::audioCodecName(pkt.codec))
                                    .arg(mediaType)
                                    .arg(pkt.streamType)
                                    .arg(pkt.encLen)
                                    .arg(pkt.payload.size()));
            }
            emit audioFrameReceived(pkt.payload, pkt.codec, pkt.avSeq, pkt.tt, pkt.isPlayback);
        }
        return;
    }

    // 记录其他未知的非视频 mediaType 便于诊断
    if (mediaType != 0x04 && !m_loggedMediaTypes.contains(mediaType)) {
        m_loggedMediaTypes.insert(mediaType);
        emit logMessage(QStringLiteral("[媒体调试] 收到未知非视频帧: ctrl=0x%1 mediaType=%2 b0=0x%3 b1=0x%4 len=%5 head=%6")
                            .arg(ctrl, 2, 16, QLatin1Char('0'))
                            .arg(mediaType)
                            .arg(b0, 2, 16, QLatin1Char('0'))
                            .arg(body.size() > 1 ? static_cast<quint8>(body[1]) : 0, 2, 16, QLatin1Char('0'))
                            .arg(body.size())
                            .arg(QString::fromLatin1(body.left(24).toHex())));
    }

    if (mediaType != 0x04) {
        return;
    }

    A9Proto::MediaHeader hdr;
    if (!A9Proto::parseMediaExHdr(body, hdr)) {
        return;
    }

    if (isStart) {
        if (m_mediaStarted && !m_mediaFrags.isEmpty()) {
            quint64 avSeq = m_lastVideoAvSeq;
            quint64 mediaTs = 0;
            bool isPlayback = false;
            QByteArray jpeg = A9Proto::decryptMediaFrame(m_mediaFrags, m_sessionKey, &avSeq, &mediaTs, &isPlayback);
            m_lastVideoAvSeq = avSeq;
            if (!jpeg.isEmpty()) {
                emit frameReceived(jpeg, avSeq, mediaTs, isPlayback);
            }
        }
        m_mediaFrags.clear();
        m_mediaFragBytes = 0;
        m_mediaFrags.append(body);
        m_mediaFragBytes = body.size();
        m_curMediaSeq = hdr.avSeq;
        m_mediaStarted = true;
    } else if (m_mediaStarted) {
        if (hdr.avSeq != m_curMediaSeq) {
            return;
        }
        if (m_mediaFrags.size() >= MAX_FRAGMENTS || m_mediaFragBytes + body.size() > MAX_FRAME_BYTES) {
            m_mediaFrags.clear();
            m_mediaFragBytes = 0;
            m_mediaStarted = false;
            return;
        }
        m_mediaFrags.append(body);
        m_mediaFragBytes += body.size();
    }
}

/**
 * @brief 根据文件元信息与首片明文魔数构造安全的本地输出文件路径
 * @param fileId 文件或缩略图编号
 * @param suggestedName 建议文件名（来自 DirList 或用户输入）
 * @param isThumbnail 是否为缩略图传输
 * @param firstPlainChunk 首个已解密明文分片，用于自动探测文件类型
 * @param outIsJpeg 输出是否为 JPEG 图像
 * @param outIsImage 输出是否为可预览图像格式
 * @return 可直接创建的本地文件绝对路径
 * @note 自动识别 JPG (FF D8 FF)、PNG (89 50 4E 47)、MP4 (ftyp)、AVI (RIFF..AVI ) 魔数
 */
QString A9CameraWorker::buildFileOutputPath(quint64 fileId, const QString &suggestedName,
                                            bool isThumbnail, const QByteArray &firstPlainChunk,
                                            bool &outIsJpeg, bool &outIsImage) const
{
    outIsJpeg = false;
    outIsImage = false;

    QDir dir(m_fileSaveDir);
    if (!dir.exists()) {
        dir.mkpath(QStringLiteral("."));
    }

    QString detectedExt;
    if (firstPlainChunk.size() >= 3
        && static_cast<quint8>(firstPlainChunk[0]) == 0xFF
        && static_cast<quint8>(firstPlainChunk[1]) == 0xD8
        && static_cast<quint8>(firstPlainChunk[2]) == 0xFF) {
        detectedExt = QStringLiteral("jpg");
        outIsJpeg = true;
        outIsImage = true;
    } else if (firstPlainChunk.size() >= 8 && firstPlainChunk.startsWith(QByteArray("\x89PNG\r\n\x1A\n", 8))) {
        detectedExt = QStringLiteral("png");
        outIsImage = true;
    } else if (firstPlainChunk.size() >= 12 && firstPlainChunk.mid(4, 4) == QByteArrayLiteral("ftyp")) {
        detectedExt = QStringLiteral("mp4");
    } else if (firstPlainChunk.size() >= 12
               && firstPlainChunk.startsWith(QByteArrayLiteral("RIFF"))
               && firstPlainChunk.mid(8, 4) == QByteArrayLiteral("AVI ")) {
        detectedExt = QStringLiteral("avi");
    }

    QString safeName = QFileInfo(suggestedName).fileName().trimmed();
    for (const QChar bad : QStringLiteral("\\/:*?\"<>|")) {
        safeName.replace(bad, QLatin1Char('_'));
    }

    if (isThumbnail || (outIsJpeg && safeName.isEmpty())) {
        return dir.filePath(QStringLiteral("THUM_%1.%2")
                                .arg(fileId)
                                .arg(detectedExt.isEmpty() ? QStringLiteral("jpg") : detectedExt));
    }

    if (!safeName.isEmpty()) {
        if (QFileInfo(safeName).suffix().isEmpty()) {
            safeName += QLatin1Char('.') + (detectedExt.isEmpty() ? QStringLiteral("bin") : detectedExt);
        }
        return dir.filePath(QStringLiteral("FILE_%1_%2").arg(fileId).arg(safeName));
    }

    const QString ext = detectedExt.isEmpty() ? QStringLiteral("bin") : detectedExt;
    return dir.filePath(QStringLiteral("FILE_%1_%2.%3")
                            .arg(fileId)
                            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss")))
                            .arg(ext));
}

/**
 * @brief 处理单帧 PPRPC 文件通道报文 (msgType=8)，按偏移解密并流式写入磁盘
 * @param body 文件通道帧体数据
 * @return 无
 * @note 收到 "DNE" 结束标志时立即触发 finalizeFileTask() 封装落盘，支持大文件零内存堆积
 */
void A9CameraWorker::handleFileFrame(const QByteArray &body)
{
    A9Proto::FileChunkHeader hdr;
    if (!A9Proto::parseFileExHdr(body, hdr)) {
        return;
    }

    if (hdr.isEndMarker()) {
        if (m_fileTasks.contains(hdr.fileId)) {
            finalizeFileTask(hdr.fileId, true, QStringLiteral("收到 DNE 结束标记"));
        } else {
            emit logMessage(QStringLiteral("[文件通道] 收到独立结束帧 fid=%1 offset=%2 (DNE)")
                                .arg(hdr.fileId).arg(hdr.offset));
        }
        return;
    }

    const QByteArray plain = A9Proto::decryptFileChunk(m_prekey, hdr);
    if (plain.isEmpty()) {
        emit logMessage(QStringLiteral("[文件通道] 分片解密失败 fid=%1 offset=%2 encLen=%3")
                            .arg(hdr.fileId).arg(hdr.offset).arg(hdr.encLen));
        return;
    }

    auto it = m_fileTasks.find(hdr.fileId);
    if (it == m_fileTasks.end()) {
        FileRxTask task;
        task.fileId = hdr.fileId;
        task.baseOffset = hdr.offset;
        task.hasBaseOffset = true;

        const FileMeta meta = m_fileMetas.value(hdr.fileId);
        task.suggestedName = meta.suggestedName;
        task.expectedSize = meta.expectedSize;
        task.isThumbnail = meta.isThumbnail;

        task.filePath = buildFileOutputPath(hdr.fileId, task.suggestedName,
                                            task.isThumbnail, plain,
                                            task.isJpeg, task.isImage);
        task.file = new QFile(task.filePath, this);
        if (!task.file->open(QIODevice::ReadWrite | QIODevice::Truncate)) {
            emit logMessage(QStringLiteral("[文件通道] 无法创建本地文件: %1").arg(task.filePath));
            task.file->deleteLater();
            return;
        }
        task.lastChunkTimer.start();
        task.lastProgressEmit.start();
        it = m_fileTasks.insert(hdr.fileId, task);

        emit logMessage(QStringLiteral("[文件通道] 开始接收 msgType=8 数据流 fid=%1 (offset=%2, flag=0x%3, enc=%4) -> %5")
                            .arg(hdr.fileId)
                            .arg(hdr.offset)
                            .arg(hdr.flag, 2, 16, QLatin1Char('0'))
                            .arg(hdr.encLen)
                            .arg(task.filePath));
    }

    FileRxTask &task = it.value();
    const quint64 relOffset = (hdr.offset >= task.baseOffset) ? (hdr.offset - task.baseOffset) : hdr.offset;
    if (task.file && task.file->isOpen()) {
        task.file->seek(static_cast<qint64>(relOffset));
        const qint64 written = task.file->write(plain);
        if (written > 0) {
            task.receivedBytes += static_cast<quint64>(written);
            const quint64 endPos = relOffset + static_cast<quint64>(written);
            if (endPos > task.maxWriteEnd) {
                task.maxWriteEnd = endPos;
            }
        }
    }
    task.lastChunkTimer.restart();

    if (!task.lastProgressEmit.isValid() || task.lastProgressEmit.elapsed() >= 100) {
        task.lastProgressEmit.restart();
        emit fileTransferProgress(task.fileId, task.receivedBytes, task.expectedSize);
    }
}

/**
 * @brief 收尾指定 fileId 的文件接收任务：裁剪 JPEG 尾填充、刷盘关闭并发射完成信号
 * @param fileId 目标文件编号
 * @param completedCleanly 是否正常完整结束
 * @param reason 结束原因描述
 * @return 无
 * @note 实机验证缩略图末尾会多出 5 字节协议尾 (00 4b 2f 00 00)，裁剪至 FF D9 可保证标准 JPG 完整性
 */
void A9CameraWorker::finalizeFileTask(quint64 fileId, bool completedCleanly, const QString &reason)
{
    auto it = m_fileTasks.find(fileId);
    if (it == m_fileTasks.end()) return;

    FileRxTask task = it.value();
    m_fileTasks.erase(it);
    m_fileMetas.remove(fileId);

    quint64 finalSize = 0;
    if (task.file) {
        task.file->flush();

        // 对 JPEG 文件裁剪 FF D9 之后的尾部填充字节（仅限 <= 4MB，避免扫描超大非图片文件）
        if (task.isJpeg && task.file->size() > 4 && task.file->size() <= 4 * 1024 * 1024) {
            const qint64 sz = task.file->size();
            const qint64 scanLen = qMin<qint64>(sz, 4096);
            task.file->seek(sz - scanLen);
            const QByteArray tail = task.file->read(scanLen);
            static const char kEoi[2] = {'\xFF', '\xD9'};
            const int relEoi = tail.lastIndexOf(QByteArray::fromRawData(kEoi, 2));
            if (relEoi >= 0) {
                const qint64 trimmedSize = (sz - scanLen) + relEoi + 2;
                if (trimmedSize > 0 && trimmedSize < sz) {
                    task.file->resize(trimmedSize);
                }
            }
        }

        finalSize = static_cast<quint64>(qMax<qint64>(0, task.file->size()));
        task.file->close();
        if (finalSize == 0) {
            task.file->remove();
        }
        task.file->deleteLater();
        task.file = nullptr;
    }

    emit fileTransferProgress(fileId, finalSize, task.expectedSize > 0 ? task.expectedSize : finalSize);
    emit logMessage(QStringLiteral("[文件通道] 落盘完成 (%1): fid=%2 -> %3 (%4 KB)")
                        .arg(reason)
                        .arg(fileId)
                        .arg(task.filePath)
                        .arg(finalSize / 1024.0, 0, 'f', 1));
    emit fileTransferFinished(fileId, task.filePath, finalSize, task.isImage, completedCleanly);
}

/**
 * @brief 关闭并收尾所有处于活跃状态的 msgType=8 文件流任务
 * @param reason 关闭原因描述
 * @return 无
 * @note 在断连或会话重置时统一调用，防止文件句柄泄漏
 */
void A9CameraWorker::closeAllFileTasks(const QString &reason)
{
    const QList<quint64> fids = m_fileTasks.keys();
    for (quint64 fid : fids) {
        finalizeFileTask(fid, false, reason);
    }
    m_fileMetas.clear();
}

/**
 * @brief 定时发送 107 心跳包以维持摄像头 TCP 长连接
 * @param 无
 * @return 无
 * @note 仅在 State::Streaming 状态下发送
 */
void A9CameraWorker::onKeepaliveTick()
{
    if (m_state != State::Streaming) return;
    QByteArray pingPayload = A9Proto::pbVarintField(1, static_cast<quint64>(QDateTime::currentMSecsSinceEpoch()))
                           + A9Proto::pbVarintField(4, m_lastVideoAvSeq);
    sendCtrl(A9Proto::CMD_PING, pingPayload);
}

/**
 * @brief 定时检查连接/鉴权超时、实时流断帧恢复以及文件通道空闲自动收尾
 * @param 无
 * @return 无
 * @note 若文件流已达到预期大小并空闲 1.2s 或普通空闲 3.5s 未收到 "DNE"，则自动完成落盘
 */
void A9CameraWorker::onWatchdogTick()
{
    if (m_state == State::Connecting || m_state == State::Authenticating) {
        emit errorOccurred(QStringLiteral("连接或认证超时"));
        disconnectFromCamera();
        return;
    }

    if (m_state == State::Streaming) {
        // 检查活跃 msgType=8 文件传输是否空闲结束（兼容部分不发送 DNE 的固件）
        const QList<quint64> activeFids = m_fileTasks.keys();
        for (quint64 fid : activeFids) {
            const FileRxTask &t = m_fileTasks.value(fid);
            if (!t.lastChunkTimer.isValid()) continue;
            const qint64 idleMs = t.lastChunkTimer.elapsed();
            if (t.expectedSize > 0 && t.receivedBytes >= t.expectedSize && idleMs >= 1200) {
                finalizeFileTask(fid, true, QStringLiteral("已达到预期总字节数"));
            } else if (idleMs >= 3500) {
                finalizeFileTask(fid, false, QStringLiteral("文件通道 3.5 秒无新分片自动收尾"));
            }
        }

        if (!m_videoPaused && !m_inPlayback && m_fileTasks.isEmpty()
            && m_lastMediaTimer.isValid() && m_lastMediaTimer.elapsed() > 8000) {
            emit logMessage(QStringLiteral("[警告] 超过 8 秒未收到视频帧，尝试重新请求视频流..."));
            sendCtrl(A9Proto::CMD_VIDEO_PLAY);
            m_lastMediaTimer.restart();
        }
    }
}
