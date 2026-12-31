#ifndef A9CAMERAWORKER_H
#define A9CAMERAWORKER_H

#include "protocol/PprpcCodec.h"
#include <QElapsedTimer>
#include <QFile>
#include <QList>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QTcpSocket>
#include <QTimer>

class A9CameraWorker : public QObject
{
    Q_OBJECT
public:
    // 构造摄像头 TCP 协议通信、媒体解密与文件流落盘工作对象
    explicit A9CameraWorker(QObject *parent = nullptr);

    // 析构函数，确保安全断开 TCP 连接、封装落盘文件并停止定时器
    ~A9CameraWorker() override;

public slots:
    // 发起与指定摄像头的 TCP 连接并执行 LanAuth 鉴权流程
    void connectToCamera(const QByteArray &prekey, const A9Proto::DeviceInfo &device);

    // 主动断开与摄像头的 TCP 连接并清理会话状态
    void disconnectFromCamera();

    // 设置 msgType=8 文件通道（2627/2708 缩略图与 2690 任意文件流）的本地保存目录
    void setFileSaveDir(const QString &dirPath);

    // 预先登记某个 fileId 的文件传输元信息（建议文件名、预期总大小、是否为缩略图）
    void registerFileTransfer(quint64 fileId, const QString &suggestedName, quint64 expectedSize, bool isThumbnail);

    // 快捷下发实时视频画质切换指令 (cmd=2612)
    void setResolution(int code);

    // 快捷下发夜视红外模式切换指令 (cmd=2635)
    void setNightMode(int mode);

    // 发送任意自定义 PPRPC 控制指令 (msgType=4)
    void sendCustomCtrl(quint64 cmdId, const QByteArray &pbPayload);

signals:
    // TCP 鉴权与流媒体连接状态变化信号
    void connectedChanged(bool connected);

    // 成功解密还原一帧完整 JPEG 视频画面时发出的信号
    void frameReceived(const QByteArray &jpegData, quint64 avSeq, quint64 mediaTs, bool isPlayback);

    // 收到一帧解码就绪的音频媒体包 (G.711A/U/PCM) 时发出的信号
    void audioFrameReceived(const QByteArray &rawAudio, quint8 codec, quint64 avSeq, quint64 mediaTs, bool isPlayback);

    // msgType=8 文件通道接收进度更新信号
    void fileTransferProgress(quint64 fileId, quint64 receivedBytes, quint64 expectedBytes);

    // msgType=8 文件或缩略图接收完成并落盘后发出的信号
    void fileTransferFinished(quint64 fileId, const QString &savedPath, quint64 totalBytes, bool isImage, bool completedCleanly);

    // 收到设备主动推送的 2780 状态数据时发出的信号
    void statusUpdated(const A9Proto::CameraStatus &status);

    // 收到任意控制帧响应 (rpc=1) 时发出的信号
    void ctrlReplyReceived(quint64 cmdId, quint64 seq, quint64 code, const QString &summary, bool emptyPayload, const QByteArray &rawPlaintext);

    // 输出后台通信日志信号
    void logMessage(const QString &msg);

    // 发生连接超时、认证失败或套接字异常时发出的错误信号
    void errorOccurred(const QString &err);

private slots:
    // TCP 握手成功回调，立即发送 LanAuth (2650) 鉴权请求
    void onSocketConnected();

    // TCP 连接被对端关闭时的回调
    void onSocketDisconnected();

    // TCP 套接字有新数据可读时的回调
    void onSocketReadyRead();

    // TCP 套接字发生网络错误时的回调
    void onSocketError(QAbstractSocket::SocketError socketError);

    // 400ms 心跳定时器回调，向摄像头发送 ConnHB (107) 保活包
    void onKeepaliveTick();

    // 看门狗定时检查回调，处理认证超时、实时流断帧恢复及文件流空闲收尾
    void onWatchdogTick();

private:
    enum class State {
        Disconnected,
        Connecting,
        Authenticating,
        Streaming
    };

    struct FileMeta {
        QString suggestedName;
        quint64 expectedSize = 0;
        bool isThumbnail = false;
    };

    struct FileRxTask {
        quint64 fileId = 0;
        QFile *file = nullptr;
        QString filePath;
        QString suggestedName;
        quint64 baseOffset = 0;
        bool hasBaseOffset = false;
        quint64 expectedSize = 0;
        quint64 receivedBytes = 0;
        quint64 maxWriteEnd = 0;
        bool isThumbnail = false;
        bool isJpeg = false;
        bool isImage = false;
        QElapsedTimer lastChunkTimer;
        QElapsedTimer lastProgressEmit;
    };

    // 自动递增 seq 并发送一帧 PPRPC 控制报文
    quint64 sendCtrl(quint64 cmd, const QByteArray &plaintext = QByteArray(), quint8 flag = 0x0C);

    // 使用指定序列号 seq 加密封包并发送控制帧
    void sendCtrlWithSeq(quint64 seq, quint64 cmd, const QByteArray &plaintext, quint8 flag);

    // 对 TCP 接收缓冲区执行流式粘包/半包切分并按 msgType 分发
    void processRxBuffer();

    // 处理单帧 PPRPC 控制报文 (msgType=4)
    void handleCtrlFrame(const QByteArray &body);

    // 处理单帧 PPRPC 媒体分片 (msgType=6) 并按 avSeq 拼装解码 JPEG
    void handleMediaFrame(quint8 ctrl, const QByteArray &body);

    // 处理单帧 PPRPC 文件通道分片 (msgType=8)，实时解密并流式写入本地文件
    void handleFileFrame(const QByteArray &body);

    // 根据文件编号、建议名、缩略图标志及首块明文魔数生成安全的本地输出路径
    QString buildFileOutputPath(quint64 fileId, const QString &suggestedName,
                                bool isThumbnail, const QByteArray &firstPlainChunk,
                                bool &outIsJpeg, bool &outIsImage) const;

    // 结束并落盘指定 fileId 的文件接收任务，释放文件句柄并通知主界面
    void finalizeFileTask(quint64 fileId, bool completedCleanly, const QString &reason);

    // 批量收尾并关闭所有尚未结束的文件接收任务
    void closeAllFileTasks(const QString &reason);

    // LanAuth 认证成功后启动错峰初始化请求与实时视频流
    void startVideoSequence();

    // 重置当前会话的密钥、序号、缓冲区、播放状态及未完成文件任务
    void resetSession();

    static constexpr int MAX_FRAME_BYTES = 8 * 1024 * 1024;
    static constexpr int MAX_BUF_BYTES   = 24 * 1024 * 1024;
    static constexpr int MAX_FRAGMENTS   = 4096;

    QTcpSocket *m_socket = nullptr;
    QTimer *m_keepaliveTimer = nullptr;
    QTimer *m_watchdogTimer = nullptr;
    QElapsedTimer m_lastMediaTimer;

    State m_state = State::Disconnected;
    QByteArray m_prekey;
    A9Proto::DeviceInfo m_device;
    QByteArray m_sessionKey;
    quint64 m_seq = 3;
    quint64 m_lastVideoAvSeq = 0;
    quint64 m_sessionGen = 0;
    QSet<quint64> m_manualSeqs;
    QSet<quint8> m_loggedMediaTypes;

    QByteArray m_rxBuf;
    QList<QByteArray> m_mediaFrags;
    int m_mediaFragBytes = 0;
    bool m_mediaStarted = false;
    quint64 m_curMediaSeq = 0;
    bool m_videoPaused = false;
    bool m_inPlayback = false;

    // msgType=8 文件通道接收与流式落盘状态
    QString m_fileSaveDir;
    QMap<quint64, FileMeta> m_fileMetas;
    QMap<quint64, FileRxTask> m_fileTasks;
};

#endif // A9CAMERAWORKER_H
