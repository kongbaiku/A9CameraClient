#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include "audio/AudioPlayer.h"
#include "network/A9CameraWorker.h"
#include "network/A9Discoverer.h"
#include "protocol/PprpcCodec.h"
#include "recorder/AviMjpegWriter.h"

#include <QDate>
#include <QElapsedTimer>
#include <QMainWindow>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QVector>

namespace Ui {
class MainWindow;
}

class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    // 构造 A9 摄像头本地客户端主窗口
    explicit MainWindow(QWidget *parent = nullptr);

    // 析构主窗口，保存配置并安全关闭录像与后台工作线程
    ~MainWindow() override;

protected:
    // 响应窗口关闭事件，落盘配置并完成音视频文件收尾
    void closeEvent(QCloseEvent *event) override;

private slots:
    // 响应“搜索 [2600]”按钮点击，发起 UDP 20190 局域网发现
    void onDiscoverClicked();

    // 发现新摄像头设备时的回调槽函数
    void onDeviceFound(const A9Proto::DeviceInfo &dev);

    // 本轮局域网设备搜索结束回调槽函数
    void onDiscoveryFinished(const QList<A9Proto::DeviceInfo> &devices);

    // 切换设备下拉框当前选中摄像头时的回调槽函数
    void onDeviceSelectionChanged(int index);

    // 响应“开始直播 [2650] / 断开直播”按钮切换
    void onConnectToggled();

    // 后台 TCP 工作线程连接状态变更回调
    void onWorkerConnectedChanged(bool connected);

    // 接收后台线程解密还原的 JPEG 视频帧并驱动渲染、录制与 2625 导出
    void onFrameReceived(const QByteArray &jpegData, quint64 avSeq, quint64 mediaTs, bool isPlayback);

    // 接收后台线程解析出的音频帧，解码为 PCM16 并同步播放与写入双流 AVI
    void onAudioFrameReceived(const QByteArray &rawAudio, quint8 codec, quint64 avSeq, quint64 mediaTs, bool isPlayback);

    // 接收 msgType=8 文件通道落盘完成通知，刷新状态并自动预览缩略图
    void onFileTransferFinished(quint64 fileId, const QString &savedPath, quint64 totalBytes, bool isImage, bool completedCleanly);

    // 接收设备主动推送的 2780 状态报文并刷新在线信息标签
    void onStatusUpdated(const A9Proto::CameraStatus &status);

    // 处理全部 PPRPC 控制帧回包（含协议层状态码 Code）
    void onCtrlReplyReceived(quint64 cmdId, quint64 seq, quint64 code,
                             const QString &summary, bool emptyPayload,
                             const QByteArray &rawPlaintext);

    // 响应“本地拍照 (JPEG)”按钮，将最新视频帧直接保存为 JPG 图片
    void onSnapshotClicked();

    // 响应“本地录制 (AVI) / 停止录制”按钮，启停当前画面的 AVI 录制
    void onRecordToggled();

    // 弹出目录选择框修改本地照片与视频保存目录
    void onBrowseSaveDirClicked();

    // 使用系统文件资源管理器打开当前保存目录
    void onOpenSaveDirClicked();

    // 弹窗展示当前设备完整格式化后的 *_skill.json 能力表内容
    void onViewSkillClicked();

    // 响应“查当日列表 [2624]”按钮，启动或手动停止全天录像自动循环拉取
    void onFetchDayHistoryClicked();

    // 2624 全天拉取单批响应超时槽函数
    void onHistoryFetchTimeout();

    // 单击 TF 卡录像表格某一行时，自动回填 file_id/thum_fid/start_time
    void onHistTableItemClicked(int row, int col);

    // 双击 TF 卡录像表格某一行时，自动暂停实时流并启动 2625 历史回放
    void onHistTableItemDoubleClicked(int row, int col);

    // 响应“一键导出”按钮，通过 2625 历史回放流自动导出整段 TF 卡录像为本地 AVI
    void onExportHistoryClicked();

    // 响应“停止并保存”按钮，手动结束当前 2625 历史录像导出
    void onStopExportClicked();

    // 2625 历史回放尾帧空闲检测定时器超时槽函数（播完后自动切回直播）
    void onPlaybackIdleTimeout();

    // 2625 历史导出空闲检测定时器超时槽函数
    void onExportIdleTimeout();

    // 250ms 周期定时器回调，刷新画面 OSD 叠加层与录制/导出状态文本
    void onUiTick();

private:
    // 初始化下拉框选项、默认查询日期与录像表格外观
    void initComboItemsAndDefaults();

    // 登记所有需要在线连接才可交互的设备控制控件
    void registerOnlineWidgets();

    // 绑定主页面全部按钮、表格与下拉框的交互信号槽
    void connectAllControlSignals();

    // 更新当前选中设备的能力表缓存与查看按钮状态
    void updateSkillDisplay(const A9Proto::SkillInfo &skill);

    // 发送下一批 2624 (HistoryDayList) 游标查询请求
    void requestNextHistoryPage();

    // 处理全天拉取模式下收到的单批 2624 响应数据并决定是否继续前翻
    void handleHistoryDayListBatch(quint64 code, bool emptyPayload, const QByteArray &rawPlaintext, QString &outDisplay);

    // 结束全天 2624 拉取流程，刷新表格标题、选中首行并恢复按钮状态
    void finishHistoryFetch(const QString &reason);

    // 将单批有效历史录像条目增量追加至缓存与 histTable 表格
    void appendHistoryTableItems(const QVector<A9Proto::HistoryInfoItem> &items);

    // 将本地已保存的图片文件加载并自适应缩放显示到缩略图预览区
    void updateThumbnailPreview(const QString &filePath, quint64 fileId);

    // 将当前界面配置的本地保存目录同步给后台工作线程 A9CameraWorker
    void syncWorkerSaveDir();

    // 进入 2625 回放或导出前统一暂停实时视频 [2611] 与实时音频 [2615]，并记住恢复标记
    void pauseLiveStreamsForPlayback();

    // 启动 2625 历史回放 OSD 状态追踪（左上角 PLAYBACK 与右上角当前/总时长）
    void startHistoryPlaybackTracking(quint64 fileId, qint64 startTime, bool manageIdleTimer);

    // 退出 2625 历史回放模式并按需自动发送 2610 恢复实时直播（左上角恢复 LIVE）
    void stopHistoryPlayback(bool resumeLive, const QString &reason);

    // 结束当前 2625 历史录像导出，封装 AVI 并恢复按钮状态
    void finishHistoryExport(bool ok, const QString &reason, bool sendPause);

    // 跨线程异步下发任意 PPRPC 控制指令至后台工作对象
    void sendCmd(quint64 cmdId, const QByteArray &payload = QByteArray());

    // 弹出二次确认对话框以防误触高危设备指令
    bool confirmDangerous(quint64 cmdId, const QString &actionDesc);

    // 获取主界面全局默认通道号 (Req.channel=field 1)
    quint64 currentChannel() const;

    // 获取应用程序同级目录下的 INI 配置文件完整路径
    QString configFilePath() const;

    // 从 A9CameraClient.ini 恢复常规界面配置
    void loadSettings();

    // 将当前常规界面配置写入 A9CameraClient.ini
    void saveSettings();

    // 向底部协议与通信日志文本框追加一条带时分秒时间戳的日志
    void appendLog(const QString &msg);

    // 依据当前在线、录制、导出与拉取状态统一刷新按钮文本及可用性
    void updateButtonStates();

    // 将毫秒时长格式化为 mm:ss 或 HH:mm:ss 字符串
    QString formatDuration(qint64 ms) const;

    // 将毫秒时长固定格式化为 HH:mm:ss 字符串（用于回放 OSD 进度展示）
    QString formatHms(qint64 ms) const;

    // 将逗号分隔的文本解析为 32 位有符号整数列表
    static QVector<qint32> parseIntList(const QString &text);

    // 将逗号分隔的文本解析为 64 位无符号整数列表
    static QVector<quint64> parseU64List(const QString &text);

    Ui::MainWindow *ui = nullptr;
    QVector<QWidget *> m_onlineWidgets;

    A9Discoverer *m_discoverer = nullptr;
    QThread *m_workerThread = nullptr;
    A9CameraWorker *m_worker = nullptr;
    AudioPlayer *m_audioPlayer = nullptr;
    AviMjpegWriter m_aviWriter;

    // 音频播放与双流录制参数 (2614 / 2625 回包自动刷新)
    bool m_audioEnabled = false;
    bool m_resumeAudioAfterPlayback = false;
    int m_audioCodec = 21;
    int m_audioSampleRate = 8000;
    int m_audioBits = 16;
    int m_audioChannels = 1;

    QList<A9Proto::DeviceInfo> m_devices;
    A9Proto::SkillInfo m_activeSkill;
    bool m_isConnected = false;
    bool m_autoConnectAfterDiscover = false;

    QByteArray m_lastJpeg;
    QElapsedTimer m_fpsTimer;
    int m_fpsCounter = 0;
    double m_currentFps = 0.0;
    QTimer *m_uiTimer = nullptr;

    // 全天历史录像分页拉取 (2624) 状态
    QVector<A9Proto::HistoryInfoItem> m_histItems;
    QSet<quint64> m_histSeenFileIds;
    QTimer *m_histFetchTimeoutTimer = nullptr;
    bool m_histFetching = false;
    QDate m_histFetchDate;
    qint64 m_histDayStartMs = 0;
    qint64 m_histDayEndMs = 0;
    qint64 m_histNextCursorMs = 0;
    int m_histFetchBatchCount = 0;

    // 2625 历史回放播放状态与 OSD 进度追踪
    QTimer *m_playbackIdleTimer = nullptr;
    QElapsedTimer m_playbackElapsed;
    bool m_playbackActive = false;
    bool m_playbackWaiting2625 = false;
    bool m_playbackPaused = false;
    quint64 m_playbackFileId = 0;
    qint64 m_playbackStartMs = 0;
    qint64 m_playbackTotalMs = 60000;
    qint64 m_playbackCurrentMs = 0;
    quint64 m_playbackFirstFrameTs = 0;
    quint32 m_playbackFrames = 0;
    quint64 m_playbackSessionGen = 0;

    // 2625 一键回放导出状态
    AviMjpegWriter m_exportWriter;
    QTimer *m_exportIdleTimer = nullptr;
    QElapsedTimer m_exportElapsed;
    bool m_exportActive = false;
    bool m_exportWaiting2625 = false;
    quint64 m_exportFileId = 0;
    qint64 m_exportStartMs = 0;
    qint64 m_exportDurationMs = 60000;
    quint64 m_exportFirstFrameTs = 0;
    quint32 m_exportFrames = 0;
    int m_exportPercent = 0;
    QString m_exportFilePath;
};

#endif // MAINWINDOW_H
