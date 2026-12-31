#include "MainWindow.h"
#include "ui_MainWindow.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QImage>
#include <QMessageBox>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QSettings>
#include <QStandardPaths>
#include <QTableWidgetItem>
#include <QTime>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <limits>

namespace {
static constexpr int HISTORY_PAGE_SIZE    = 20;   // 固件 2624 单次固定返回上限
static constexpr int HISTORY_MAX_BATCHES  = 200;  // 单日最大防死循环批次数 (200*20=4000条)
static constexpr int HISTORY_BATCH_DELAY  = 30;   // 批次间隔(ms)，避免 RTOS 拥塞
static constexpr int HISTORY_TIMEOUT_MS   = 5000; // 单批回包超时时间(ms)
} // namespace

/**
 * @brief 构造主窗口并完成 UI 装配、工作线程启动、信号绑定与配置恢复
 * @param parent 父级窗口控件指针
 * @return 无
 * @note 将 A9CameraWorker 移入独立子线程运行，避免网络与加解密阻塞界面响应
 */
MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
    , m_discoverer(new A9Discoverer(this))
    , m_workerThread(new QThread(this))
    , m_worker(new A9CameraWorker())
    , m_audioPlayer(new AudioPlayer(this))
    , m_uiTimer(new QTimer(this))
    , m_histFetchTimeoutTimer(new QTimer(this))
    , m_playbackIdleTimer(new QTimer(this))
    , m_exportIdleTimer(new QTimer(this))
{
    qRegisterMetaType<A9Proto::DeviceInfo>("A9Proto::DeviceInfo");
    qRegisterMetaType<A9Proto::SkillInfo>("A9Proto::SkillInfo");
    qRegisterMetaType<A9Proto::CameraStatus>("A9Proto::CameraStatus");

    ui->setupUi(this);
    ui->splitterMain->setStretchFactor(0, 3);
    ui->splitterMain->setStretchFactor(1, 2);

    initComboItemsAndDefaults();
    registerOnlineWidgets();
    connectAllControlSignals();
    loadSettings();

    m_worker->moveToThread(m_workerThread);
    connect(m_workerThread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_workerThread->start();

    connect(m_discoverer, &A9Discoverer::deviceFound, this, &MainWindow::onDeviceFound);
    connect(m_discoverer, &A9Discoverer::discoveryFinished, this, &MainWindow::onDiscoveryFinished);
    connect(m_discoverer, &A9Discoverer::logMessage, this, &MainWindow::appendLog);

    connect(m_worker, &A9CameraWorker::connectedChanged, this, &MainWindow::onWorkerConnectedChanged);
    connect(m_worker, &A9CameraWorker::frameReceived, this, &MainWindow::onFrameReceived);
    connect(m_worker, &A9CameraWorker::audioFrameReceived, this, &MainWindow::onAudioFrameReceived);
    connect(m_worker, &A9CameraWorker::fileTransferFinished, this, &MainWindow::onFileTransferFinished);
    connect(m_worker, &A9CameraWorker::statusUpdated, this, &MainWindow::onStatusUpdated);
    connect(m_worker, &A9CameraWorker::ctrlReplyReceived, this, &MainWindow::onCtrlReplyReceived);
    connect(m_worker, &A9CameraWorker::logMessage, this, &MainWindow::appendLog);
    connect(m_worker, &A9CameraWorker::errorOccurred, this, [this](const QString &err) {
        appendLog(QStringLiteral("[错误] ") + err);
    });

    m_histFetchTimeoutTimer->setSingleShot(true);
    connect(m_histFetchTimeoutTimer, &QTimer::timeout, this, &MainWindow::onHistoryFetchTimeout);

    m_playbackIdleTimer->setSingleShot(true);
    connect(m_playbackIdleTimer, &QTimer::timeout, this, &MainWindow::onPlaybackIdleTimeout);

    m_exportIdleTimer->setSingleShot(true);
    connect(m_exportIdleTimer, &QTimer::timeout, this, &MainWindow::onExportIdleTimeout);

    m_fpsTimer.start();
    connect(m_uiTimer, &QTimer::timeout, this, &MainWindow::onUiTick);
    m_uiTimer->start(250);

    ui->rightTabs->setCurrentIndex(0);
    syncWorkerSaveDir();
    updateButtonStates();
    appendLog(QStringLiteral("[系统] A9 本地客户端 已就绪，配置: %1").arg(configFilePath()));
}

/**
 * @brief 析构主窗口，保存配置、收尾录像文件并安全停止工作线程
 * @param 无
 * @return 无
 * @note 使用 BlockingQueuedConnection 确保线程退出前 TCP 套接字已安全关闭
 */
MainWindow::~MainWindow()
{
    saveSettings();
    if (m_histFetching) {
        finishHistoryFetch(QStringLiteral("程序退出中止拉取"));
    }
    if (m_playbackActive) {
        stopHistoryPlayback(false, QString());
    }
    if (m_exportActive) {
        finishHistoryExport(m_exportFrames > 0, QStringLiteral("程序退出自动收尾"), false);
    }
    if (m_audioPlayer) {
        m_audioPlayer->stop();
    }
    if (m_aviWriter.isOpen()) {
        m_aviWriter.close();
    }
    if (m_workerThread && m_workerThread->isRunning()) {
        QMetaObject::invokeMethod(m_worker, "disconnectFromCamera", Qt::BlockingQueuedConnection);
        m_workerThread->quit();
        m_workerThread->wait(3000);
    }
    delete ui;
}

/**
 * @brief 响应主窗口关闭事件，保存配置并封装正在录制的 AVI 文件
 * @param event Qt 关闭事件对象
 * @return 无
 * @note 在析构之前提前落盘，防止录制/导出中断产生不完整文件
 */
void MainWindow::closeEvent(QCloseEvent *event)
{
    saveSettings();
    if (m_histFetching) {
        finishHistoryFetch(QStringLiteral("窗口关闭中止拉取"));
    }
    if (m_playbackActive) {
        stopHistoryPlayback(false, QString());
    }
    if (m_exportActive) {
        finishHistoryExport(m_exportFrames > 0, QStringLiteral("窗口关闭自动收尾"), false);
    }
    if (m_audioPlayer) {
        m_audioPlayer->stop();
    }
    if (m_aviWriter.isOpen()) {
        m_aviWriter.close();
    }
    QMainWindow::closeEvent(event);
}

/**
 * @brief 计算与可执行程序同级目录的配置文件路径
 * @param 无
 * @return A9CameraClient.ini 完整路径
 * @note 便于绿色免安装部署
 */
QString MainWindow::configFilePath() const
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("A9CameraClient.ini"));
}

/**
 * @brief 获取顶部通道选择器当前的通道编号
 * @param 无
 * @return 无符号 64 位通道号（默认 0）
 * @note 供所有携带 channel (field 1) 字段的 IPC 指令复用
 */
quint64 MainWindow::currentChannel() const
{
    return static_cast<quint64>(ui->channelSpin->value());
}

/**
 * @brief 解析逗号分隔字符串为 32 位有符号整数数组
 * @param text 输入文本（如 "0,1"）
 * @return 合法整数向量
 * @note 自动修剪首尾空白并跳过非法项
 */
QVector<qint32> MainWindow::parseIntList(const QString &text)
{
    QVector<qint32> out;
    const QStringList parts = text.split(QLatin1Char(','), QString::SkipEmptyParts);
    for (const QString &p : parts) {
        bool ok = false;
        const int v = p.trimmed().toInt(&ok);
        if (ok) out.append(v);
    }
    return out;
}

/**
 * @brief 解析逗号分隔字符串为 64 位无符号整数数组
 * @param text 输入文本
 * @return 合法 64 位无符号整数向量
 * @note 主要用于 2628 批量删除录像的 file_id 输入
 */
QVector<quint64> MainWindow::parseU64List(const QString &text)
{
    QVector<quint64> out;
    const QStringList parts = text.split(QLatin1Char(','), QString::SkipEmptyParts);
    for (const QString &p : parts) {
        bool ok = false;
        const quint64 v = p.trimmed().toULongLong(&ok);
        if (ok) out.append(v);
    }
    return out;
}

/**
 * @brief 初始化下拉框条目、默认查询日期以及历史录像表格外观
 * @param 无
 * @return 无
 * @note daysCombo 默认预置当天日期，方便直接点击 2624 查询；2623 回包后会替换为设备实际有录像的日期
 */
void MainWindow::initComboItemsAndDefaults()
{
    ui->resCombo->addItem(QStringLiteral("HD 录制流 (qos=10)"), 10);
    ui->resCombo->addItem(QStringLiteral("UHD 录制流 (qos=15)"), 15);
    ui->resCombo->addItem(QStringLiteral("标清/低码率 (qos=1)"), 1);

    ui->flipCombo->addItem(QStringLiteral("正常 (1)"), 1);
    ui->flipCombo->addItem(QStringLiteral("垂直翻转 (2)"), 2);
    ui->flipCombo->addItem(QStringLiteral("水平镜像 (3)"), 3);
    ui->flipCombo->addItem(QStringLiteral("180度旋转 (4)"), 4);

    const QDate today = QDate::currentDate();
    ui->yearSpin->setValue(today.year());
    ui->monthSpin->setValue(today.month());
    ui->daysCombo->clear();
    ui->daysCombo->addItem(today.toString(QStringLiteral("yyyy-MM-dd")), today);

    ui->histTable->verticalHeader()->setVisible(false);
    ui->histTable->horizontalHeader()->setStretchLastSection(true);
    ui->dlProgressBar->setRange(0, 100);
    ui->dlProgressBar->setValue(0);
    ui->dlProgressBar->setFormat(QStringLiteral("导出录像: %p%"));
    ui->btnViewSkillMain->setEnabled(false);
}

/**
 * @brief 登记所有依赖设备在线连接的界面业务控件
 * @param 无
 * @return 无
 * @note 由 updateButtonStates() 统一控制离线禁用与在线启用，避免未连接时误发指令
 */
void MainWindow::registerOnlineWidgets()
{
    m_onlineWidgets = {
        // 1. 连接与音视频
        ui->btnHello, ui->btnPing,
        ui->btnVidPlay, ui->btnVidPause,
        ui->btnAudPlay, ui->btnAudPause,
        ui->btnTalkPlay, ui->btnTalkPause,
        ui->btnSnapDev, ui->btnChanState,
        ui->resWidget, ui->flipSetW, ui->btnFlipGet, ui->chanW,

        // 2. TF 卡与回放
        ui->btnSdInfo, ui->btnSdFormat,
        ui->btnDays, ui->btnDayList,
        ui->btnHistPlay, ui->btnHistPause, ui->btnHistExport,
        ui->btnThum, ui->btnHistDel,

        // 3. 系统、网络与硬件参数
        ui->btnCfgGet, ui->btnTimeGet, ui->btnTimeSet,
        ui->btnReboot, ui->btnReset, ui->btnOta,
        ui->btnWifiAp, ui->btnWifiGet, ui->btnNetInfo, ui->wifiSetW,
        ui->irSetW, ui->btnIrGet,
        ui->ledSetW, ui->btnLedGet,
        ui->secSetW, ui->btnSecGet,
        ui->volSetW, ui->btnVolGet,
        ui->freqSetW, ui->btnFreqGet
    };
}

/**
 * @brief 连接主页面全部控件的点击与交互信号
 * @param 无
 * @return 无
 * @note 包含连接、音视频、TF 卡全天录像拉取/回放/导出、系统配置、Wi-Fi 与硬件参数控制
 */
void MainWindow::connectAllControlSignals()
{
    connect(ui->btnClearLog, &QPushButton::clicked, ui->logEdit, &QPlainTextEdit::clear);
    connect(ui->btnViewSkillMain, &QPushButton::clicked, this, &MainWindow::onViewSkillClicked);
    connect(ui->deviceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onDeviceSelectionChanged);

    // 1. 连接与本地拍照录像
    connect(ui->btnDiscover, &QPushButton::clicked, this, &MainWindow::onDiscoverClicked);
    connect(ui->btnConnect, &QPushButton::clicked, this, &MainWindow::onConnectToggled);
    connect(ui->btnHello, &QPushButton::clicked, this, [this]() {
        sendCmd(A9Proto::CMD_HELLO, A9Proto::pbVarintField(1, 1));
    });
    connect(ui->btnPing, &QPushButton::clicked, this, [this]() {
        sendCmd(A9Proto::CMD_PING, A9Proto::pbVarintField(1, static_cast<quint64>(QDateTime::currentMSecsSinceEpoch())));
    });
    connect(ui->btnBrowseDir, &QPushButton::clicked, this, &MainWindow::onBrowseSaveDirClicked);
    connect(ui->btnOpenDir, &QPushButton::clicked, this, &MainWindow::onOpenSaveDirClicked);
    connect(ui->btnSnapshot, &QPushButton::clicked, this, &MainWindow::onSnapshotClicked);
    connect(ui->btnRecord, &QPushButton::clicked, this, &MainWindow::onRecordToggled);

    // 2. 实时音视频
    connect(ui->btnVidPlay, &QPushButton::clicked, this, [this]() {
        if (m_playbackActive && !m_exportActive) {
            stopHistoryPlayback(false, QStringLiteral("手动切回实时直播"));
        }
        m_resumeAudioAfterPlayback = false;
        const quint64 ch = currentChannel();
        sendCmd(A9Proto::CMD_VIDEO_PLAY, ch == 0 ? QByteArray() : A9Proto::pbVarintField(1, ch));
    });
    connect(ui->btnVidPause, &QPushButton::clicked, this, [this]() {
        sendCmd(A9Proto::CMD_VIDEO_PAUSE, A9Proto::pbVarintField(1, currentChannel()));
    });
    connect(ui->btnAudPlay, &QPushButton::clicked, this, [this]() {
        m_resumeAudioAfterPlayback = false;
        sendCmd(A9Proto::CMD_AUDIO_PLAY, A9Proto::pbVarintField(1, currentChannel()));
    });
    connect(ui->btnAudPause, &QPushButton::clicked, this, [this]() {
        m_audioEnabled = false;
        m_resumeAudioAfterPlayback = false;
        if (m_audioPlayer) {
            m_audioPlayer->stop();
        }
        sendCmd(A9Proto::CMD_AUDIO_PAUSE, A9Proto::pbVarintField(1, currentChannel()));
        appendLog(QStringLiteral("[音频] 已停止音频播放"));
    });
    connect(ui->btnTalkPlay, &QPushButton::clicked, this, [this]() {
        sendCmd(A9Proto::CMD_TALKBACK_PLAY, A9Proto::pbVarintField(1, currentChannel()));
    });
    connect(ui->btnTalkPause, &QPushButton::clicked, this, [this]() {
        sendCmd(A9Proto::CMD_TALKBACK_PAUSE, A9Proto::pbVarintField(1, currentChannel()));
    });
    connect(ui->btnSnapDev, &QPushButton::clicked, this, [this]() {
        sendCmd(A9Proto::CMD_SCREENSHOT, A9Proto::pbVarintField(1, currentChannel()));
    });
    connect(ui->btnChanState, &QPushButton::clicked, this, [this]() {
        sendCmd(A9Proto::CMD_CHAN_STATE);
    });
    connect(ui->btnRes, &QPushButton::clicked, this, [this]() {
        QByteArray pl = A9Proto::pbVarintField(1, currentChannel())
                      + A9Proto::pbVarintField(2, static_cast<quint64>(ui->resCombo->currentData().toInt()));
        if (ui->speedSpin->value() > 0) {
            pl += A9Proto::pbVarintField(3, static_cast<quint64>(ui->speedSpin->value()));
        }
        sendCmd(A9Proto::CMD_VIDEO_QOS_SET, pl);
    });
    connect(ui->btnFlipSet, &QPushButton::clicked, this, [this]() {
        QByteArray pl = A9Proto::pbVarintField(1, currentChannel())
                      + A9Proto::pbVarintField(2, static_cast<quint64>(ui->flipCombo->currentData().toInt()));
        sendCmd(A9Proto::CMD_FLIP_SET, pl);
    });
    connect(ui->btnFlipGet, &QPushButton::clicked, this, [this]() {
        sendCmd(A9Proto::CMD_FLIP_GET, A9Proto::pbVarintField(1, currentChannel()));
    });
    connect(ui->btnChanChange, &QPushButton::clicked, this, [this]() {
        QByteArray pl;
        const QVector<qint32> chs = parseIntList(ui->chanEdit->text());
        if (chs.isEmpty()) pl += A9Proto::pbVarintField(1, currentChannel());
        else for (qint32 c : chs) pl += A9Proto::pbSignedVarintField(1, c);
        sendCmd(A9Proto::CMD_VIDEO_CHAN_CHANGE, pl);
    });

    // 3. TF 卡与历史回放/一键导出
    connect(ui->btnSdInfo, &QPushButton::clicked, this, [this]() {
        sendCmd(A9Proto::CMD_STORAGE_INFO, A9Proto::pbVarintField(1, currentChannel()));
    });
    connect(ui->btnSdFormat, &QPushButton::clicked, this, [this]() {
        if (confirmDangerous(A9Proto::CMD_STORAGE_FORMAT, QStringLiteral("格式化摄像头 TF 卡"))) {
            sendCmd(A9Proto::CMD_STORAGE_FORMAT, A9Proto::pbVarintField(1, currentChannel()));
        }
    });
    connect(ui->btnDays, &QPushButton::clicked, this, [this]() {
        QByteArray pl = A9Proto::pbVarintField(1, currentChannel())
                      + A9Proto::pbVarintField(2, static_cast<quint64>(ui->yearSpin->value()))
                      + A9Proto::pbVarintField(3, static_cast<quint64>(ui->monthSpin->value()));
        sendCmd(A9Proto::CMD_HISTORY_DAYS, pl);
    });
    connect(ui->btnDayList, &QPushButton::clicked, this, &MainWindow::onFetchDayHistoryClicked);
    connect(ui->btnHistPlay, &QPushButton::clicked, this, [this]() {
        if (m_exportActive) {
            QMessageBox::information(this, QStringLiteral("正在导出"), QStringLiteral("当前正在导出录像，请先等待完成或点击「停止并保存」。"));
            return;
        }
        const quint64 ch = currentChannel();
        const quint64 fid = ui->tfFileIdEdit->text().trimmed().toULongLong();
        const qint64 st = ui->tfStartTimeEdit->text().trimmed().toLongLong();
        pauseLiveStreamsForPlayback();
        startHistoryPlaybackTracking(fid, st, true);
        const quint64 pbGen = m_playbackSessionGen;
        QTimer::singleShot(150, this, [this, ch, fid, st, pbGen]() {
            if (!m_isConnected || !m_playbackActive || m_playbackSessionGen != pbGen) return;
            QByteArray pl = A9Proto::pbVarintField(1, ch);
            if (fid > 0) pl += A9Proto::pbVarintField(3, fid);
            if (st > 0)  pl += A9Proto::pbSignedVarintField(4, st);
            sendCmd(A9Proto::CMD_HISTORY_PLAY, pl);
        });
    });
    connect(ui->btnHistPause, &QPushButton::clicked, this, [this]() {
        if (m_playbackActive && !m_exportActive) {
            m_playbackPaused = true;
            m_playbackIdleTimer->stop();
            if (m_audioPlayer && !m_audioEnabled) {
                m_audioPlayer->stop();
            }
        }
        QByteArray pl = A9Proto::pbVarintField(1, currentChannel());
        const quint64 fid = ui->tfFileIdEdit->text().trimmed().toULongLong();
        if (fid > 0) pl += A9Proto::pbVarintField(3, fid);
        sendCmd(A9Proto::CMD_HISTORY_PAUSE, pl);
    });
    connect(ui->btnThum, &QPushButton::clicked, this, [this]() {
        const quint64 thumFid = ui->tfThumFidEdit->text().trimmed().toULongLong();
        if (thumFid > 0) {
            syncWorkerSaveDir();
            QMetaObject::invokeMethod(m_worker, "registerFileTransfer", Qt::QueuedConnection,
                                      Q_ARG(quint64, thumFid),
                                      Q_ARG(QString, QString()),
                                      Q_ARG(quint64, 0ULL),
                                      Q_ARG(bool, true));
            ui->lblThumPreview->setPixmap(QPixmap());
            ui->lblThumPreview->setText(QStringLiteral("正在拉取缩略图 %1...").arg(thumFid));
        }
        QByteArray pl = A9Proto::pbVarintField(1, currentChannel())
                      + A9Proto::pbVarintField(4, thumFid);
        sendCmd(A9Proto::CMD_HISTORY_THUM_GET, pl);
    });
    connect(ui->histTable, &QTableWidget::cellClicked, this, &MainWindow::onHistTableItemClicked);
    connect(ui->histTable, &QTableWidget::cellDoubleClicked, this, &MainWindow::onHistTableItemDoubleClicked);
    connect(ui->btnHistExport, &QPushButton::clicked, this, &MainWindow::onExportHistoryClicked);
    connect(ui->btnCancelDl, &QPushButton::clicked, this, &MainWindow::onStopExportClicked);
    connect(ui->btnHistDel, &QPushButton::clicked, this, [this]() {
        if (!confirmDangerous(A9Proto::CMD_HISTORY_DEL, QStringLiteral("删除指定历史录像"))) return;
        QByteArray pl = A9Proto::pbVarintField(1, currentChannel());
        for (quint64 fid : parseU64List(ui->tfFileIdEdit->text())) {
            if (fid > 0) pl += A9Proto::pbVarintField(4, fid);
        }
        sendCmd(A9Proto::CMD_HISTORY_DEL, pl);
    });

    // 4. 系统配置、时间与维护
    connect(ui->btnCfgGet, &QPushButton::clicked, this, [this]() { sendCmd(A9Proto::CMD_CONFIG_GET, A9Proto::pbVarintField(1, currentChannel())); });
    connect(ui->btnTimeGet, &QPushButton::clicked, this, [this]() { sendCmd(A9Proto::CMD_TIME_GET, A9Proto::pbVarintField(1, currentChannel())); });
    connect(ui->btnTimeSet, &QPushButton::clicked, this, [this]() {
        const QDateTime now = QDateTime::currentDateTime();
        QByteArray pl = A9Proto::pbVarintField(1, currentChannel())
                      + A9Proto::pbSignedVarintField(3, now.toMSecsSinceEpoch())
                      + A9Proto::pbBytesField(6, QByteArray("Asia/Shanghai"))
                      + A9Proto::pbSignedVarintField(7, now.isDaylightTime() ? 1 : 0)
                      + A9Proto::pbSignedVarintField(8, now.offsetFromUtc() / 60);
        sendCmd(A9Proto::CMD_TIME_SET, pl);
    });
    connect(ui->btnReboot, &QPushButton::clicked, this, [this]() {
        if (confirmDangerous(A9Proto::CMD_REBOOT, QStringLiteral("重启摄像头"))) {
            sendCmd(A9Proto::CMD_REBOOT, A9Proto::pbVarintField(1, currentChannel()));
        }
    });
    connect(ui->btnReset, &QPushButton::clicked, this, [this]() {
        if (confirmDangerous(A9Proto::CMD_RESET, QStringLiteral("将摄像头恢复出厂设置"))) {
            sendCmd(A9Proto::CMD_RESET, A9Proto::pbVarintField(1, currentChannel()));
        }
    });
    connect(ui->btnOta, &QPushButton::clicked, this, [this]() { sendCmd(A9Proto::CMD_FIRMWARE_NOTIFY, A9Proto::pbVarintField(1, currentChannel())); });

    // 5. 硬件参数设置
    auto wireSimple = [this](QPushButton *bSet, QSpinBox *sp, quint64 setCmd, QPushButton *bGet, quint64 getCmd) {
        connect(bSet, &QPushButton::clicked, this, [this, sp, setCmd]() {
            sendCmd(setCmd, A9Proto::pbVarintField(1, currentChannel()) + A9Proto::pbVarintField(2, static_cast<quint64>(sp->value())));
        });
        connect(bGet, &QPushButton::clicked, this, [this, getCmd]() {
            sendCmd(getCmd, A9Proto::pbVarintField(1, currentChannel()));
        });
    };
    wireSimple(ui->btnIrSet,   ui->irSpin,   A9Proto::CMD_IRCUT_SET,      ui->btnIrGet,   A9Proto::CMD_IRCUT_GET);
    wireSimple(ui->btnLedSet,  ui->ledSpin,  A9Proto::CMD_LED_SET,        ui->btnLedGet,  A9Proto::CMD_LED_GET);
    wireSimple(ui->btnSecSet,  ui->secSpin,  A9Proto::CMD_SECRET_SET,     ui->btnSecGet,  A9Proto::CMD_SECRET_GET);
    wireSimple(ui->btnVolSet,  ui->volSpin,  A9Proto::CMD_VOLUME_SET,     ui->btnVolGet,  A9Proto::CMD_VOLUME_GET);
    wireSimple(ui->btnFreqSet, ui->freqSpin, A9Proto::CMD_POWER_FREQ_SET, ui->btnFreqGet, A9Proto::CMD_POWER_FREQ_GET);

    // 6. Wi-Fi 与网络配置
    connect(ui->btnWifiAp,  &QPushButton::clicked, this, [this]() { sendCmd(A9Proto::CMD_WIFI_AP_GET, A9Proto::pbVarintField(1, currentChannel())); });
    connect(ui->btnWifiGet, &QPushButton::clicked, this, [this]() { sendCmd(A9Proto::CMD_WIFI_GET, A9Proto::pbVarintField(1, currentChannel())); });
    connect(ui->btnNetInfo, &QPushButton::clicked, this, [this]() { sendCmd(A9Proto::CMD_GET_NETWORK_INFO, A9Proto::pbVarintField(1, currentChannel())); });
    connect(ui->btnWifiSet, &QPushButton::clicked, this, [this]() {
        QByteArray pl = A9Proto::pbVarintField(1, currentChannel())
                      + A9Proto::pbBytesField(2, ui->ssidEdit->text().toUtf8())
                      + A9Proto::pbBytesField(3, ui->pwdEdit->text().toUtf8());
        if (!ui->ccEdit->text().trimmed().isEmpty()) pl += A9Proto::pbBytesField(5, ui->ccEdit->text().trimmed().toUtf8());
        sendCmd(A9Proto::CMD_WIFI_SET, pl);
    });
}

/**
 * @brief 更新当前选中设备的能力表缓存与“查看能力表”按钮状态
 * @param skill 当前设备解析出的 SkillInfo 结构体
 * @return 无
 * @note 仅在成功解析到 *_skill.json 时启用查看按钮
 */
void MainWindow::updateSkillDisplay(const A9Proto::SkillInfo &skill)
{
    m_activeSkill = skill;
    ui->btnViewSkillMain->setEnabled(skill.valid);
}

/**
 * @brief 弹窗显示当前设备 *_skill.json 的完整缩进 JSON 文本
 * @param 无
 * @return 无
 * @note 若尚未发现设备或未解出能力表则弹出提示信息框
 */
void MainWindow::onViewSkillClicked()
{
    if (!m_activeSkill.valid) {
        QMessageBox::information(this, QStringLiteral("设备能力表"), QStringLiteral("尚未解析到设备的 *_skill.json，请先点击「搜索 [2600]」。"));
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("设备能力表 - %1").arg(m_activeSkill.fileName));
    dlg.resize(640, 560);
    auto *lay = new QVBoxLayout(&dlg);

    auto *infoLbl = new QLabel(m_activeSkill.summary, &dlg);
    infoLbl->setWordWrap(true);
    infoLbl->setStyleSheet(QStringLiteral("font-weight: bold; color: #1565c0;"));
    lay->addWidget(infoLbl);

    auto *edit = new QPlainTextEdit(&dlg);
    edit->setReadOnly(true);
    edit->setPlainText(m_activeSkill.rawJson);
    lay->addWidget(edit, 1);

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(btns);
    dlg.exec();
}

/**
 * @brief 向后台工作线程异步投递一条 PPRPC 控制指令
 * @param cmdId 目标指令号
 * @param payload 明文 Protobuf 载荷
 * @return 无
 * @note 通过 Qt::QueuedConnection 跨线程安全调用 A9CameraWorker::sendCustomCtrl
 */
void MainWindow::sendCmd(quint64 cmdId, const QByteArray &payload)
{
    QMetaObject::invokeMethod(m_worker, "sendCustomCtrl", Qt::QueuedConnection,
                              Q_ARG(quint64, cmdId),
                              Q_ARG(QByteArray, payload));
}

/**
 * @brief 针对格式化、重启、恢复出厂或删除类指令弹出安全确认框
 * @param cmdId 指令号
 * @param actionDesc 中文操作描述
 * @return 用户确认执行返回 true，取消返回 false
 * @note 默认选项为 No，避免回车误触发
 */
bool MainWindow::confirmDangerous(quint64 cmdId, const QString &actionDesc)
{
    auto ret = QMessageBox::warning(
        this,
        QStringLiteral("操作确认"),
        QStringLiteral("确定要执行 [%1] %2 吗？该操作可能影响设备运行或清除数据。")
            .arg(cmdId)
            .arg(actionDesc),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    return ret == QMessageBox::Yes;
}

/**
 * @brief 从本地 INI 文件加载常规配置（PreKey、直连 IP、保存目录、通道号）
 * @param 无
 * @return 无
 * @note 首次运行时自动将保存路径指向系统图片目录下的 A9Camera 子目录
 */
void MainWindow::loadSettings()
{
    QSettings s(configFilePath(), QSettings::IniFormat);
    s.setIniCodec("UTF-8");

    s.beginGroup(QStringLiteral("General"));
    ui->prekeyEdit->setText(s.value(QStringLiteral("prekey"), QString::fromLatin1(A9Proto::DEFAULT_PREKEY)).toString());
    ui->ipEdit->setText(s.value(QStringLiteral("directIp"), QStringLiteral("192.168.9.252")).toString());
    QString defaultDir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (defaultDir.isEmpty()) defaultDir = QDir::currentPath();
    defaultDir = QDir(defaultDir).filePath(QStringLiteral("A9Camera"));
    ui->saveDirEdit->setText(s.value(QStringLiteral("saveDir"), defaultDir).toString());
    ui->channelSpin->setValue(s.value(QStringLiteral("channel"), 0).toInt());
    s.endGroup();
}

/**
 * @brief 将当前常规参数持久化写入 A9CameraClient.ini
 * @param 无
 * @return 无
 * @note 强制调用 sync() 确保数据立即写入磁盘
 */
void MainWindow::saveSettings()
{
    QSettings s(configFilePath(), QSettings::IniFormat);
    s.setIniCodec("UTF-8");

    s.beginGroup(QStringLiteral("General"));
    s.setValue(QStringLiteral("prekey"), ui->prekeyEdit->text().trimmed());
    s.setValue(QStringLiteral("directIp"), ui->ipEdit->text().trimmed());
    s.setValue(QStringLiteral("saveDir"), ui->saveDirEdit->text().trimmed());
    s.setValue(QStringLiteral("channel"), ui->channelSpin->value());
    s.endGroup();
    s.sync();
}

/**
 * @brief 向底部共享协议日志窗口追加一条带当前时分秒前缀的日志
 * @param msg 待记录日志字符串
 * @return 无
 * @note 仅在 UI 主线程调用
 */
void MainWindow::appendLog(const QString &msg)
{
    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    ui->logEdit->appendPlainText(QStringLiteral("[%1] %2").arg(ts, msg));
}

/**
 * @brief 根据在线、录制、导出及全天拉取状态统一刷新按钮文字与启用状态
 * @param 无
 * @return 无
 * @note 离线时自动禁用全部设备指令控件；导出中禁用一键导出并启用停止按钮
 */
void MainWindow::updateButtonStates()
{
    ui->btnConnect->setText(m_isConnected ? QStringLiteral("断开直播") : QStringLiteral("开始直播 [2650]"));
    ui->btnSnapshot->setEnabled(m_isConnected && !m_lastJpeg.isEmpty());
    ui->btnRecord->setEnabled((m_isConnected && !m_exportActive) || m_aviWriter.isOpen());
    ui->btnRecord->setText(m_aviWriter.isOpen() ? QStringLiteral("停止录制 (AVI)") : QStringLiteral("本地录制 (AVI)"));

    for (QWidget *w : m_onlineWidgets) {
        if (!w) continue;
        w->setEnabled(m_isConnected);
    }

    if (m_exportActive) {
        ui->btnHistExport->setEnabled(false);
    }
    ui->btnCancelDl->setEnabled(m_exportActive);

    if (m_histFetching) {
        ui->btnDayList->setText(QStringLiteral("停止拉取(%1条)...").arg(m_histItems.size()));
    } else {
        ui->btnDayList->setText(QStringLiteral("查当日列表 [2624]"));
    }
}

/**
 * @brief 清空旧设备列表并启动 UDP 20190 局域网摄像头发现
 * @param 无
 * @return 无
 * @note 使用界面输入的 PreKey 与定向探测 IP，总超时 2800ms
 */
void MainWindow::onDiscoverClicked()
{
    m_devices.clear();
    ui->deviceCombo->clear();
    ui->btnDiscover->setEnabled(false);
    ui->btnDiscover->setText(QStringLiteral("搜索中..."));
    appendLog(QStringLiteral("[发现] 正在向 255.255.255.255 及 %1 发送 UDP 20190 发现包...")
                  .arg(ui->ipEdit->text().trimmed()));
    m_discoverer->startDiscovery(ui->prekeyEdit->text().trimmed().toUtf8(), ui->ipEdit->text().trimmed(), 2800);
}

/**
 * @brief 收到新摄像头发现结果时更新设备下拉框与能力表缓存
 * @param dev 发现的摄像头设备信息
 * @return 无
 * @note 发现首台设备时自动刷新能力表查看按钮
 */
void MainWindow::onDeviceFound(const A9Proto::DeviceInfo &dev)
{
    m_devices.append(dev);
    ui->deviceCombo->addItem(QStringLiteral("%1 (%2)").arg(dev.did, dev.ip));

    if (m_devices.size() == 1) {
        updateSkillDisplay(dev.skill);
    }
}

/**
 * @brief 切换选中的摄像头设备时联动刷新其能力表显示
 * @param index 下拉框选中索引
 * @return 无
 * @note 支持多台不同型号摄像头分别查看各自的能力表
 */
void MainWindow::onDeviceSelectionChanged(int index)
{
    if (index >= 0 && index < m_devices.size()) {
        updateSkillDisplay(m_devices.at(index).skill);
    }
}

/**
 * @brief 搜索流程结束后恢复搜索按钮并按需执行自动连接
 * @param devices 本轮搜索到的全部摄像头
 * @return 无
 * @note 若由“开始直播”触发自动搜索且找到设备，则自动发起 TCP 认证连接
 */
void MainWindow::onDiscoveryFinished(const QList<A9Proto::DeviceInfo> &devices)
{
    ui->btnDiscover->setEnabled(true);
    ui->btnDiscover->setText(QStringLiteral("搜索 [2600]"));

    if (devices.isEmpty()) {
        appendLog(QStringLiteral("[发现] 未收到任何摄像头响应，请确认网络与 PreKey 正确。"));
        m_autoConnectAfterDiscover = false;
        return;
    }

    appendLog(QStringLiteral("[发现] 搜索完成，共发现 %1 台设备").arg(devices.size()));
    if (m_autoConnectAfterDiscover) {
        m_autoConnectAfterDiscover = false;
        onConnectToggled();
    }
}

/**
 * @brief 切换摄像头连接/断开状态
 * @param 无
 * @return 无
 * @note 断开前自动收尾全天拉取、本地录制与 2625 历史导出；未搜索设备时自动先搜索再连接
 */
void MainWindow::onConnectToggled()
{
    if (m_isConnected) {
        if (m_histFetching) {
            finishHistoryFetch(QStringLiteral("用户断开连接"));
        }
        if (m_playbackActive) {
            stopHistoryPlayback(false, QString());
        }
        if (m_exportActive) {
            finishHistoryExport(m_exportFrames > 0, QStringLiteral("断开连接前自动保存"), true);
        }
        if (m_aviWriter.isOpen()) {
            onRecordToggled();
        }
        QMetaObject::invokeMethod(m_worker, "disconnectFromCamera", Qt::QueuedConnection);
        return;
    }

    if (m_devices.isEmpty() || ui->deviceCombo->currentIndex() < 0) {
        m_autoConnectAfterDiscover = true;
        onDiscoverClicked();
        return;
    }

    const A9Proto::DeviceInfo &dev = m_devices.at(ui->deviceCombo->currentIndex());
    const QByteArray prekey = ui->prekeyEdit->text().trimmed().toUtf8();
    syncWorkerSaveDir();
    ui->lblCameraInfo->setText(QStringLiteral("状态: 正在连接 %1 (%2)...").arg(dev.did, dev.ip));
    QMetaObject::invokeMethod(m_worker, "connectToCamera", Qt::QueuedConnection,
                              Q_ARG(QByteArray, prekey),
                              Q_ARG(A9Proto::DeviceInfo, dev));
}

/**
 * @brief 处理后台 TCP 连接上线或断开事件
 * @param connected true 表示已上线，false 表示已断连
 * @return 无
 * @note 意外断连时自动收尾全天拉取并封装保存正在录制或导出的 AVI 文件
 */
void MainWindow::onWorkerConnectedChanged(bool connected)
{
    m_isConnected = connected;
    if (!connected) {
        if (m_histFetching) {
            finishHistoryFetch(QStringLiteral("连接断开，保留已拉取录像"));
        }
        if (m_playbackActive) {
            stopHistoryPlayback(false, QString());
        }
        if (m_exportActive) {
            finishHistoryExport(m_exportFrames > 0, QStringLiteral("连接断开，已自动封装已接收帧"), false);
        }
        m_audioEnabled = false;
        m_resumeAudioAfterPlayback = false;
        if (m_audioPlayer) {
            m_audioPlayer->stop();
        }
        if (m_aviWriter.isOpen()) {
            m_aviWriter.close();
            appendLog(QStringLiteral("[录像] 连接断开，已自动封装保存 AVI 文件"));
        }
        m_lastJpeg.clear();
        ui->videoWidget->clearFrame(QStringLiteral("已断开连接"));
        ui->lblCameraInfo->setText(QStringLiteral("状态: 未连接"));
        ui->lblRecStatus->setText(QStringLiteral("录像状态: 空闲"));
    } else if (ui->deviceCombo->currentIndex() >= 0 && ui->deviceCombo->currentIndex() < m_devices.size()) {
        const A9Proto::DeviceInfo &dev = m_devices.at(ui->deviceCombo->currentIndex());
        ui->lblCameraInfo->setText(QStringLiteral("在线: %1 | %2 | FW %3")
                                       .arg(dev.did, dev.ip, dev.firmware));
    }
    updateButtonStates();
}

/**
 * @brief 处理解密完成的每一帧 JPEG 图像：渲染画面、写入本地录制或推进 2625 历史导出
 * @param jpegData 完整 JPEG 字节流
 * @param avSeq 视频帧序号
 * @param mediaTs 媒体帧时间戳（毫秒）
 * @param isPlayback true 表示回放流帧（+1 字节偏移），false 表示实时直播帧
 * @return 无
 * @note 2625 导出模式下自动过滤切换瞬间的残余直播帧、更新进度条并在播满整段后自动封装保存
 */
void MainWindow::onFrameReceived(const QByteArray &jpegData, quint64, quint64 mediaTs, bool isPlayback)
{
    QImage img = QImage::fromData(jpegData, "JPG");
    if (img.isNull()) return;

    const bool firstFrame = m_lastJpeg.isEmpty();
    m_lastJpeg = jpegData;
    ui->videoWidget->setFrame(img);

    if (m_aviWriter.isOpen()) {
        m_aviWriter.writeFrame(jpegData, img.width(), img.height());
    }

    if (m_exportActive && !m_exportWaiting2625 && m_exportWriter.isOpen()) {
        bool skipResidualLive = false;
        if (m_exportFrames == 0 && !isPlayback && m_exportStartMs > 0 && mediaTs > 0) {
            const qint64 diff = qAbs(static_cast<qint64>(mediaTs) - m_exportStartMs);
            if (diff > 600000LL) {
                skipResidualLive = true;
            }
        }

        if (!skipResidualLive) {
            if (m_exportFrames == 0) {
                m_exportFirstFrameTs = mediaTs;
                m_exportElapsed.restart();
            }
            if (m_exportWriter.writeFrame(jpegData, img.width(), img.height())) {
                ++m_exportFrames;
            }
            m_exportIdleTimer->start(2500);

            qint64 progressedMs = 0;
            if (m_exportFirstFrameTs > 0 && mediaTs >= m_exportFirstFrameTs
                && (mediaTs - m_exportFirstFrameTs) <= static_cast<quint64>(m_exportDurationMs + 30000)) {
                progressedMs = static_cast<qint64>(mediaTs - m_exportFirstFrameTs);
            } else if (m_exportElapsed.isValid()) {
                progressedMs = m_exportElapsed.elapsed();
            }

            if (m_exportDurationMs > 0) {
                const int pct = qBound(0, static_cast<int>((progressedMs * 100) / m_exportDurationMs), 100);
                m_exportPercent = pct;
                ui->dlProgressBar->setRange(0, 100);
                ui->dlProgressBar->setValue(pct);
                ui->dlProgressBar->setFormat(QStringLiteral("导出中: %1/%2s (%p%) [%3帧]")
                                                 .arg(progressedMs / 1000)
                                                 .arg(m_exportDurationMs / 1000)
                                                 .arg(m_exportFrames));
                if (progressedMs >= m_exportDurationMs + 1000) {
                    finishHistoryExport(true, QStringLiteral("整段录像播放完毕，已自动封装"), true);
                }
            } else {
                ui->dlProgressBar->setRange(0, 0);
                ui->dlProgressBar->setFormat(QStringLiteral("导出中: %1 帧").arg(m_exportFrames));
            }
        }
    }

    // 2625 历史回放 OSD 进度追踪与播放完毕自动返回实时直播
    if (m_playbackActive && !m_playbackWaiting2625 && !m_playbackPaused) {
        bool skipResidualLive = false;
        if (m_playbackFrames == 0 && !isPlayback && m_playbackStartMs > 0 && mediaTs > 0) {
            const qint64 diff = qAbs(static_cast<qint64>(mediaTs) - m_playbackStartMs);
            if (diff > 600000LL) {
                skipResidualLive = true;
            }
        }

        // 若已播过回放帧且摄像头自行切回了实时直播流，立即将左上角恢复为 LIVE
        if (!skipResidualLive && !m_exportActive && m_playbackFrames > 0 && !isPlayback) {
            stopHistoryPlayback(false, QStringLiteral("检测到摄像头已切回实时直播流"));
        } else if (!skipResidualLive) {
            if (m_playbackFrames == 0) {
                m_playbackFirstFrameTs = mediaTs;
                m_playbackElapsed.restart();
            }
            ++m_playbackFrames;
            if (!m_exportActive) {
                m_playbackIdleTimer->start(2500);
            }

            qint64 progressedMs = 0;
            if (m_playbackFirstFrameTs > 0 && mediaTs >= m_playbackFirstFrameTs
                && (mediaTs - m_playbackFirstFrameTs) <= static_cast<quint64>(m_playbackTotalMs + 30000)) {
                progressedMs = static_cast<qint64>(mediaTs - m_playbackFirstFrameTs);
            } else if (m_playbackElapsed.isValid()) {
                progressedMs = m_playbackElapsed.elapsed();
            }

            m_playbackCurrentMs = (m_playbackTotalMs > 0) ? qMin(progressedMs, m_playbackTotalMs) : progressedMs;

            if (!m_exportActive && m_playbackTotalMs > 0 && progressedMs >= m_playbackTotalMs + 1000) {
                stopHistoryPlayback(true, QStringLiteral("当前录像回放完毕，自动返回实时直播"));
            }
        }
    }

    m_fpsCounter++;
    if (m_fpsTimer.elapsed() >= 1000) {
        m_currentFps = m_fpsCounter * 1000.0 / m_fpsTimer.elapsed();
        m_fpsCounter = 0;
        m_fpsTimer.restart();
    }

    if (firstFrame) {
        updateButtonStates();
    }
}

/**
 * @brief 根据 2780 状态推送刷新顶部摄像头在线信息栏
 * @param st 解码后的 CameraStatus 结构体
 * @return 无
 * @note 包含设备 DID、电池百分比及固件附加文本
 */
void MainWindow::onStatusUpdated(const A9Proto::CameraStatus &st)
{
    QString info = QStringLiteral("在线: %1").arg(st.did);
    if (st.battery >= 0) info += QStringLiteral(" | 电量: %1%").arg(st.battery);
    if (!st.infoList.isEmpty()) info += QStringLiteral(" | ") + st.infoList.first();
    ui->lblCameraInfo->setText(info);
}

/**
 * @brief 启动或手动中止基于 2624 start_time 游标的全天录像自动循环拉取
 * @param 无
 * @return 无
 * @note 经实机测试，固件依据 start_time 所属自然日检索目录，初始游标必须设为当日 23:59:59（不可设为次日 00:00:00）
 */
void MainWindow::onFetchDayHistoryClicked()
{
    if (!m_isConnected) {
        appendLog(QStringLiteral("[录像列表] 未连接摄像头，无法查询当日录像"));
        return;
    }

    if (m_histFetching) {
        finishHistoryFetch(QStringLiteral("用户手动停止拉取"));
        return;
    }

    QDate targetDate = ui->daysCombo->currentData().toDate();
    if (!targetDate.isValid()) {
        const QString dayStr = ui->daysCombo->currentText().trimmed();
        targetDate = QDate::fromString(dayStr, QStringLiteral("yyyy-MM-dd"));
    }
    if (!targetDate.isValid()) {
        QMessageBox::warning(this, QStringLiteral("查询当日列表 [2624]"),
                             QStringLiteral("请先点击「查有录像日期 [2623]」并选择有效日期。"));
        return;
    }

    m_histFetching = true;
    m_histFetchDate = targetDate;
    m_histDayStartMs = QDateTime(targetDate, QTime(0, 0, 0, 0)).toMSecsSinceEpoch();
    m_histDayEndMs = QDateTime(targetDate, QTime(23, 59, 59, 999)).toMSecsSinceEpoch();
    m_histNextCursorMs = QDateTime(targetDate, QTime(23, 59, 59, 0)).toMSecsSinceEpoch();
    m_histFetchBatchCount = 0;

    m_histSeenFileIds.clear();
    m_histItems.clear();
    ui->histTable->setRowCount(0);
    ui->tfFileIdEdit->setText(QStringLiteral("0"));
    ui->tfThumFidEdit->setText(QStringLiteral("0"));
    ui->tfStartTimeEdit->setText(QStringLiteral("0"));
    ui->grpHist->setTitle(QStringLiteral("TF 卡历史录像查询与回放（正在拉取 %1...）")
                              .arg(targetDate.toString(QStringLiteral("yyyy-MM-dd"))));

    updateButtonStates();
    appendLog(QStringLiteral("[录像列表] 开始循环拉取 %1 全天录像（初始游标 23:59:59=%2，截止 00:00:00=%3）...")
                  .arg(targetDate.toString(QStringLiteral("yyyy-MM-dd")))
                  .arg(m_histNextCursorMs)
                  .arg(m_histDayStartMs));

    requestNextHistoryPage();
}

/**
 * @brief 按当前 start_time 游标下发下一批 2624 (HistoryDayList) 请求
 * @param 无
 * @return 无
 * @note 仅携带经实机验证有效的 field 1 (channel) 与 field 8 (start_time)，并开启 5 秒超时保护
 */
void MainWindow::requestNextHistoryPage()
{
    if (!m_histFetching || !m_isConnected) {
        return;
    }
    if (m_histFetchBatchCount >= HISTORY_MAX_BATCHES) {
        finishHistoryFetch(QStringLiteral("已达到单日最大批次数保护上限"));
        return;
    }

    ++m_histFetchBatchCount;
    QByteArray pl = A9Proto::pbVarintField(1, currentChannel())
                  + A9Proto::pbSignedVarintField(8, m_histNextCursorMs);
    sendCmd(A9Proto::CMD_HISTORY_DAY_LIST, pl);
    m_histFetchTimeoutTimer->start(HISTORY_TIMEOUT_MS);
}

/**
 * @brief 处理单批 2624 回包：过滤当日条目、去重追加表格并判定是否继续前翻游标
 * @param code PPRPC 协议层状态码
 * @param emptyPayload 响应体是否为空
 * @param rawPlaintext 解密后的 Protobuf 明文载荷
 * @param outDisplay 输出供主日志展示的单行摘要
 * @return 无
 * @note 固件按小时目录返回：本小时不足 20 条或到达整点时自动将游标切至上一小时 HH:59:59，直至空包或到达 00:00:00
 */
void MainWindow::handleHistoryDayListBatch(quint64 code, bool emptyPayload,
                                           const QByteArray &rawPlaintext, QString &outDisplay)
{
    m_histFetchTimeoutTimer->stop();

    if (code != 0) {
        finishHistoryFetch(QStringLiteral("设备返回错误状态码 code=%1").arg(code));
        return;
    }
    if (emptyPayload) {
        finishHistoryFetch(QStringLiteral("收到空列表，已到达录像末尾"));
        return;
    }

    const A9Proto::HistoryDayListResp dl = A9Proto::decodeHistoryDayList2624(rawPlaintext);
    const int rawCount = dl.historys.size();
    if (rawCount == 0) {
        outDisplay = QStringLiteral("第%1批: 0条").arg(m_histFetchBatchCount);
        finishHistoryFetch(QStringLiteral("本批返回 0 条录像"));
        return;
    }

    qint64 batchOldestMs = std::numeric_limits<qint64>::max();
    bool reachedBeforeDayStart = false;
    QVector<A9Proto::HistoryInfoItem> accepted;
    accepted.reserve(rawCount);

    for (const A9Proto::HistoryInfoItem &it : dl.historys) {
        const qint64 tsMs = (it.startTime > 100000000000LL) ? it.startTime : (it.startTime * 1000LL);
        if (tsMs > 0 && tsMs < batchOldestMs) {
            batchOldestMs = tsMs;
        }
        if (tsMs < m_histDayStartMs) {
            reachedBeforeDayStart = true;
            continue;
        }
        if (tsMs > m_histDayEndMs) {
            continue;
        }
        const quint64 dedupKey = (it.fileId > 0) ? it.fileId : static_cast<quint64>(tsMs);
        if (!m_histSeenFileIds.contains(dedupKey)) {
            m_histSeenFileIds.insert(dedupKey);
            accepted.append(it);
        }
    }

    appendHistoryTableItems(accepted);
    outDisplay = QStringLiteral("第%1批: 原始=%2条 当日新增=%3条 累计=%4条")
                     .arg(m_histFetchBatchCount)
                     .arg(rawCount)
                     .arg(accepted.size())
                     .arg(m_histItems.size());

    ui->btnDayList->setText(QStringLiteral("停止拉取(%1条)...").arg(m_histItems.size()));

    if (reachedBeforeDayStart || batchOldestMs <= m_histDayStartMs) {
        finishHistoryFetch(QStringLiteral("已到达当日 00:00:00 边界"));
        return;
    }
    if (batchOldestMs == std::numeric_limits<qint64>::max() || batchOldestMs >= m_histNextCursorMs) {
        finishHistoryFetch(QStringLiteral("游标未继续前移，自动停止以防死循环"));
        return;
    }

    // 固件按小时目录分页：单次最多返回当前小时内 20 条，不会自动跨入上一小时
    const QDateTime oldestDt = QDateTime::fromMSecsSinceEpoch(batchOldestMs);
    const qint64 curHourStartMs = QDateTime(oldestDt.date(), QTime(oldestDt.time().hour(), 0, 0, 0)).toMSecsSinceEpoch();
    const qint64 prevHourEndMs = curHourStartMs - 1000LL; // 上一小时 HH:59:59

    qint64 nextCursorMs = batchOldestMs;
    if (rawCount < HISTORY_PAGE_SIZE || batchOldestMs <= curHourStartMs) {
        if (prevHourEndMs < m_histDayStartMs) {
            finishHistoryFetch(QStringLiteral("已遍历至当日 00:00 所在小时，全天拉取完毕"));
            return;
        }
        nextCursorMs = prevHourEndMs;
        outDisplay += QStringLiteral(" -> %1时已完，切至 %2")
                          .arg(oldestDt.time().hour(), 2, 10, QLatin1Char('0'))
                          .arg(QDateTime::fromMSecsSinceEpoch(nextCursorMs).toString(QStringLiteral("HH:mm:ss")));
    }

    if (nextCursorMs >= m_histNextCursorMs) {
        finishHistoryFetch(QStringLiteral("下一游标未前移，自动停止以防死循环"));
        return;
    }

    m_histNextCursorMs = nextCursorMs;
    QTimer::singleShot(HISTORY_BATCH_DELAY, this, [this]() {
        if (m_histFetching && m_isConnected) {
            requestNextHistoryPage();
        }
    });
}

/**
 * @brief 2624 单批拉取超时回调，收尾并保留已拉取到的录像列表
 * @param 无
 * @return 无
 * @note 防止偶发丢包导致界面永久卡在“拉取中”状态
 */
void MainWindow::onHistoryFetchTimeout()
{
    if (!m_histFetching) return;
    finishHistoryFetch(QStringLiteral("等待第 %1 批 2624 回包超时").arg(m_histFetchBatchCount));
}

/**
 * @brief 结束全天 2624 拉取流程，刷新表格标题、选中首行并恢复按钮状态
 * @param reason 拉取结束原因说明
 * @return 无
 * @note 仅在全部拉取完毕后将首条录像信息填入下方输入框，避免干扰拉取过程
 */
void MainWindow::finishHistoryFetch(const QString &reason)
{
    if (!m_histFetching) return;

    m_histFetchTimeoutTimer->stop();
    m_histFetching = false;

    const QString dateStr = m_histFetchDate.isValid()
                                ? m_histFetchDate.toString(QStringLiteral("yyyy-MM-dd"))
                                : QStringLiteral("当日");
    ui->grpHist->setTitle(QStringLiteral("TF 卡历史录像查询与回放（%1: 共 %2 条）")
                              .arg(dateStr)
                              .arg(m_histItems.size()));

    if (!m_histItems.isEmpty()) {
        ui->histTable->selectRow(0);
        onHistTableItemClicked(0, 0);
    }

    updateButtonStates();
    appendLog(QStringLiteral("[录像列表] %1 全天拉取完成 (%2)：共 %3 批，合计 %4 条录像")
                  .arg(dateStr, reason)
                  .arg(m_histFetchBatchCount)
                  .arg(m_histItems.size()));
}

/**
 * @brief 将单批历史录像条目增量追加至缓存与 histTable 表格
 * @param items 本批过滤去重后的历史录像条目列表
 * @return 无
 * @note 单列表格展示 MM-dd HH:mm:ss，完整 file_id/thum_fid/时长通过单元格 ToolTip 呈现
 */
void MainWindow::appendHistoryTableItems(const QVector<A9Proto::HistoryInfoItem> &items)
{
    if (items.isEmpty()) return;

    const int startRow = m_histItems.size();
    m_histItems.reserve(startRow + items.size());
    ui->histTable->setRowCount(startRow + items.size());

    for (int i = 0; i < items.size(); ++i) {
        const A9Proto::HistoryInfoItem &it = items.at(i);
        m_histItems.append(it);

        const qint64 tsMs = (it.startTime > 100000000000LL) ? it.startTime : (it.startTime * 1000LL);
        const QString timeStr = (tsMs > 0)
                                    ? QDateTime::fromMSecsSinceEpoch(tsMs).toString(QStringLiteral("MM-dd HH:mm:ss"))
                                    : QString::number(it.startTime);
        const int durSec = (it.length >= 1000) ? (it.length / 1000) : it.length;

        auto *cell = new QTableWidgetItem(timeStr);
        cell->setToolTip(QStringLiteral("file_id: %1\nthum_fid: %2\n时长: %3s\nstart_time: %4")
                             .arg(it.fileId).arg(it.thumFid).arg(durSec).arg(it.startTime));
        ui->histTable->setItem(startRow + i, 0, cell);
    }
}

/**
 * @brief 分发处理全部控制指令回包，完成结构化解码、界面联动与状态码展示
 * @param cmdId PPRPC 指令编号
 * @param seq 序列号
 * @param code PPRPC 协议层回包状态码（0 表示成功）
 * @param summary 初步摘要文本
 * @param emptyPayload 响应体是否为空
 * @param rawPlaintext 解密后的 Protobuf 明文载荷
 * @return 无
 * @note 自动联动 TF 卡容量、2623 日期列表、2624 全天拉取、2625 导出确认、2627 缩略图与 2663 截图
 */
void MainWindow::onCtrlReplyReceived(quint64 cmdId, quint64 seq, quint64 code,
                                     const QString &summary, bool emptyPayload,
                                     const QByteArray &rawPlaintext)
{
    QString display = emptyPayload ? summary : A9Proto::formatReplyReadable(cmdId, rawPlaintext, summary);

    auto saveBinaryImage = [this](const QString &prefix, const QByteArray &bytes) -> QString {
        QDir dir(ui->saveDirEdit->text().trimmed());
        if (!dir.exists()) dir.mkpath(QStringLiteral("."));
        const QString outPath = dir.filePath(prefix + QStringLiteral(".jpg"));
        QFile out(outPath);
        if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            out.write(bytes);
            out.close();
            return outPath;
        }
        return QString();
    };

    if (cmdId == A9Proto::CMD_AUDIO_PLAY && code == 0) {
        const A9Proto::AudioAttrResp attr = A9Proto::decodeAudioAttr(rawPlaintext);
        if (attr.hasData) {
            m_audioCodec      = attr.codec;
            m_audioSampleRate = attr.sampleRate;
            m_audioBits       = attr.bitsPerSample;
            m_audioChannels   = attr.channels;
        }
        m_audioEnabled = true;
        if (m_audioPlayer && m_audioPlayer->start(m_audioSampleRate, m_audioBits, m_audioChannels)) {
            appendLog(QStringLiteral("[音频] 已开启实时音频播放: %1 %2Hz %3-bit %4声道")
                          .arg(A9Proto::audioCodecName(m_audioCodec))
                          .arg(m_audioSampleRate)
                          .arg(m_audioBits)
                          .arg(m_audioChannels));
        } else {
            appendLog(QStringLiteral("[音频] 启动系统音频输出失败（请检查默认播放设备）"));
        }
    }

    if (cmdId == A9Proto::CMD_HISTORY_PLAY) {
        if (code == 0 && !emptyPayload) {
            const A9Proto::AudioAttrResp attr = A9Proto::decodeAudioAttr(rawPlaintext);
            if (attr.hasData && attr.sampleRate > 0) {
                m_audioCodec      = attr.codec;
                m_audioSampleRate = attr.sampleRate;
                m_audioBits       = attr.bitsPerSample;
                m_audioChannels   = attr.channels;
            }
        }
        if (m_playbackActive && m_playbackWaiting2625) {
            if (code == 0) {
                m_playbackWaiting2625 = false;
                if (!m_exportActive) {
                    m_playbackIdleTimer->start(5000);
                }
            } else if (!m_exportActive) {
                stopHistoryPlayback(false, QStringLiteral("2625 回放启动被设备拒绝 (code=%1)").arg(code));
            }
        }
        if (m_exportActive && m_exportWaiting2625) {
            if (code == 0) {
                m_exportWaiting2625 = false;
                m_exportIdleTimer->start(5000);
                ui->dlProgressBar->setFormat(QStringLiteral("导出中: 已启动回放，等待视频帧..."));
            } else {
                finishHistoryExport(false, QStringLiteral("2625 回放启动被设备拒绝 (code=%1)").arg(code), false);
            }
        }
    }

    if (cmdId == A9Proto::CMD_HISTORY_DAY_LIST) {
        if (m_histFetching) {
            handleHistoryDayListBatch(code, emptyPayload, rawPlaintext, display);
        } else if (code == 0 && !emptyPayload) {
            const A9Proto::HistoryDayListResp dl = A9Proto::decodeHistoryDayList2624(rawPlaintext);
            display = QStringLiteral("total=%1 条目=%2 时间段=%3").arg(dl.total).arg(dl.historys.size()).arg(dl.ranges.size());
        }
    } else if (code == 0 && !emptyPayload) {
        if (cmdId == A9Proto::CMD_STORAGE_INFO) {
            A9Proto::StorageInfoResp si = A9Proto::decodeStorageInfo2653(rawPlaintext);
            if (si.hasData) {
                const qint64 freeMb = si.totalSize - si.useSize;
                const QString info = (si.status == 0)
                                         ? QStringLiteral("总=%1MB 剩余≈%2MB").arg(si.totalSize).arg(freeMb)
                                         : QStringLiteral("未插卡");
                ui->grpSd->setTitle(QStringLiteral("TF 卡存储管理（%1）").arg(info));
                display = info + QStringLiteral(" | raw=") + summary;
            }
        } else if (cmdId == A9Proto::CMD_HISTORY_DAYS) {
            A9Proto::HistoryDaysResp hd = A9Proto::decodeHistoryDays2623(rawPlaintext);
            const int year = ui->yearSpin->value();
            const int month = ui->monthSpin->value();
            QVector<int> sortedDays = hd.days;
            std::sort(sortedDays.begin(), sortedDays.end(), std::greater<int>());

            QStringList dayStrs;
            ui->daysCombo->clear();
            for (int d : sortedDays) {
                dayStrs << QString::number(d);
                const QDate dt(year, month, d);
                if (dt.isValid()) {
                    ui->daysCombo->addItem(dt.toString(QStringLiteral("yyyy-MM-dd")), dt);
                }
            }
            display = QStringLiteral("total=%1 days=[%2]").arg(hd.total).arg(dayStrs.join(QStringLiteral(", ")));
        } else if (cmdId == A9Proto::CMD_HISTORY_THUM_GET) {
            A9Proto::PbMap f = A9Proto::pbParse(rawPlaintext);
            const quint64 fid = A9Proto::pbGetU64(f, 1, 0);
            const QByteArray body = A9Proto::pbGetBytes(f, 2);
            if (body.size() == 2
                && static_cast<quint8>(body[0]) == 0x55
                && static_cast<quint8>(body[1]) == 0xAA) {
                if (fid > 0) {
                    QMetaObject::invokeMethod(m_worker, "registerFileTransfer", Qt::QueuedConnection,
                                              Q_ARG(quint64, fid),
                                              Q_ARG(QString, QString()),
                                              Q_ARG(quint64, 0ULL),
                                              Q_ARG(bool, true));
                }
                display = QStringLiteral("thum_fid=%1 握手确认(0x55aa)，等待 msgType=8 通道推送缩略图...").arg(fid);
            } else if (body.size() > 16) {
                const QString saved = saveBinaryImage(QStringLiteral("THUM_%1").arg(fid), body);
                if (!saved.isEmpty()) {
                    display = QStringLiteral("录像缩略图已保存 %1 (%2B)").arg(saved).arg(body.size());
                    updateThumbnailPreview(saved, fid);
                }
            }
        } else if (cmdId == A9Proto::CMD_SCREENSHOT) {
            A9Proto::PbMap f = A9Proto::pbParse(rawPlaintext);
            const QByteArray body = A9Proto::pbGetBytes(f, 2);
            if (!body.isEmpty()) {
                const QString tag = QStringLiteral("DEV_SNAP_%1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss")));
                const QString saved = saveBinaryImage(tag, body);
                if (!saved.isEmpty()) {
                    display = QStringLiteral("设备截图已保存 %1 (fmt=%2, %3B)")
                                  .arg(saved).arg(A9Proto::pbGetI64(f, 1, 0)).arg(body.size());
                }
            }
        }
    }

    const QString codeTag = (code == 0)
                                ? QStringLiteral("code=0(OK)")
                                : QStringLiteral("code=%1(ERR/不支持)").arg(code);
    appendLog(QStringLiteral("[回包] cmd=%1 (%2) seq=%3 %4 -> %5")
                  .arg(cmdId)
                  .arg(A9Proto::cmdNameById(cmdId))
                  .arg(seq)
                  .arg(codeTag, display));
}

/**
 * @brief 将当前最新一帧原始 JPEG 数据直接写入本地图片文件
 * @param 无
 * @return 无
 * @note 不经过重新编码，保持摄像头原始画质
 */
void MainWindow::onSnapshotClicked()
{
    if (m_lastJpeg.isEmpty()) return;
    QDir dir(ui->saveDirEdit->text().trimmed());
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        QMessageBox::warning(this, QStringLiteral("拍照失败"), QStringLiteral("无法创建保存目录: ") + dir.path());
        return;
    }
    const QString fileName = QStringLiteral("IMG_%1.jpg")
                                 .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz")));
    const QString fullPath = dir.filePath(fileName);
    QFile f(fullPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, QStringLiteral("拍照失败"), QStringLiteral("无法写入文件: ") + fullPath);
        return;
    }
    f.write(m_lastJpeg);
    f.close();
    appendLog(QStringLiteral("[拍照] 已保存: %1 (%2 KB)").arg(fullPath).arg(m_lastJpeg.size() / 1024.0, 0, 'f', 1));
}

/**
 * @brief 启停实时视频流的本地 AVI 录制
 * @param 无
 * @return 无
 * @note 停止时自动封装 RIFF 头部与 idx1 索引并打印总帧数与时长
 */
void MainWindow::onRecordToggled()
{
    if (m_aviWriter.isOpen()) {
        const QString path = m_aviWriter.filePath();
        const quint32 frames = m_aviWriter.frameCount();
        const quint64 audBytes = m_aviWriter.audioBytes();
        const qint64 ms = m_aviWriter.elapsedMs();
        m_aviWriter.close();
        const QString audTag = (audBytes > 0)
                                   ? QStringLiteral(", 含音轨 %1 KB").arg(audBytes / 1024.0, 0, 'f', 1)
                                   : QStringLiteral(", 无音轨");
        ui->lblRecStatus->setText(QStringLiteral("录像已保存 (%1 帧, %2%3)").arg(frames).arg(formatDuration(ms), audTag));
        appendLog(QStringLiteral("[录像] 已完成保存 AVI: %1 (%2 帧, %3%4)")
                      .arg(path).arg(frames).arg(formatDuration(ms), audTag));
        updateButtonStates();
        return;
    }

    if (m_exportActive) {
        QMessageBox::information(this, QStringLiteral("正在导出录像"), QStringLiteral("当前正在通过 2625 导出 TF 卡录像，请等待完成或先停止导出。"));
        return;
    }

    QDir dir(ui->saveDirEdit->text().trimmed());
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        QMessageBox::warning(this, QStringLiteral("录像失败"), QStringLiteral("无法创建保存目录: ") + dir.path());
        return;
    }
    const QString fileName = QStringLiteral("REC_%1.avi")
                                 .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss")));
    const QString fullPath = dir.filePath(fileName);
    const double initFps = (m_currentFps >= 3.0) ? m_currentFps : 15.0;
    if (!m_aviWriter.open(fullPath, initFps, m_audioSampleRate, m_audioBits, m_audioChannels)) {
        QMessageBox::warning(this, QStringLiteral("录像失败"), QStringLiteral("无法创建 AVI 文件: ") + fullPath);
        return;
    }
    appendLog(QStringLiteral("[录像] 开始录制 AVI: %1").arg(fullPath));
    updateButtonStates();
}

/**
 * @brief 弹出系统目录选择对话框更改本地保存路径
 * @param 无
 * @return 无
 * @note 修改后立即同步至后台工作线程并保存至配置文件
 */
void MainWindow::onBrowseSaveDirClicked()
{
    QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("选择照片与 AVI 录像保存目录"),
                                                    ui->saveDirEdit->text().trimmed());
    if (!dir.isEmpty()) {
        ui->saveDirEdit->setText(dir);
        syncWorkerSaveDir();
        saveSettings();
    }
}

/**
 * @brief 打开本地保存目录便于查看已保存的照片、AVI 录像和导出视频
 * @param 无
 * @return 无
 * @note 目录不存在时自动创建
 */
void MainWindow::onOpenSaveDirClicked()
{
    QDir dir(ui->saveDirEdit->text().trimmed());
    if (!dir.exists()) dir.mkpath(QStringLiteral("."));
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir.absolutePath()));
}

/**
 * @brief 250ms 界面刷新回调，更新录像计时与 VideoWidget OSD 徽标
 * @param 无
 * @return 无
 * @note 在 2625 一键导出期间，右上角红点徽标实时显示导出百分比
 */
void MainWindow::onUiTick()
{
    const bool rec = m_aviWriter.isOpen();
    QString badge;
    if (m_exportActive) {
        badge = QStringLiteral("导出 %1%").arg(m_exportPercent);
    } else if (rec) {
        badge = formatDuration(m_aviWriter.elapsedMs());
        ui->lblRecStatus->setText(QStringLiteral("录制中: %1 (%2 帧)").arg(badge).arg(m_aviWriter.frameCount()));
    }
    QString pbTimeText;
    if (m_playbackActive) {
        pbTimeText = QStringLiteral("%1 / %2")
                         .arg(formatHms(m_playbackCurrentMs), formatHms(m_playbackTotalMs));
    }
    ui->videoWidget->setOverlayInfo(m_isConnected, rec || m_exportActive, badge, m_currentFps,
                                    m_playbackActive, pbTimeText);
}

/**
 * @brief 将毫秒数值格式化为 mm:ss 或 HH:mm:ss 时长字符串
 * @param ms 持续毫秒数
 * @return 格式化后的时间字符串
 * @note 超过 1 小时自动补充两位小时前缀
 */
QString MainWindow::formatDuration(qint64 ms) const
{
    const qint64 totalSec = ms / 1000;
    const qint64 h = totalSec / 3600;
    const qint64 m = (totalSec % 3600) / 60;
    const qint64 s = totalSec % 60;
    if (h > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(h, 2, 10, QLatin1Char('0'))
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

/**
 * @brief 将毫秒时长固定格式化为 HH:mm:ss 字符串（始终带两位小时前缀）
 * @param ms 持续毫秒数
 * @return 如 "00:00:00" 或 "00:01:00" 的标准时分秒字符串
 * @note 用于 2625 历史回放右上角 "当前时间 / 总时间" 叠加展示
 */
QString MainWindow::formatHms(qint64 ms) const
{
    const qint64 safeMs = qMax<qint64>(0, ms);
    const qint64 totalSec = safeMs / 1000;
    const qint64 h = totalSec / 3600;
    const qint64 m = (totalSec % 3600) / 60;
    const qint64 s = totalSec % 60;
    return QStringLiteral("%1:%2:%3")
        .arg(h, 2, 10, QLatin1Char('0'))
        .arg(m, 2, 10, QLatin1Char('0'))
        .arg(s, 2, 10, QLatin1Char('0'));
}

/**
 * @brief 单击录像表格行时将对应条目的关键编号同步填充至下方输入框
 * @param row 表格行索引
 * @param col 表格列索引（未使用）
 * @return 无
 * @note 同步更新 file_id、thum_fid 与 start_time
 */
void MainWindow::onHistTableItemClicked(int row, int)
{
    if (row < 0 || row >= m_histItems.size()) return;
    const A9Proto::HistoryInfoItem &it = m_histItems.at(row);
    ui->tfFileIdEdit->setText(QString::number(it.fileId));
    ui->tfThumFidEdit->setText(QString::number(it.thumFid));
    ui->tfStartTimeEdit->setText(QString::number(it.startTime));
}

/**
 * @brief 双击录像表格行时先暂停实时流，再自动发送 2625 回放该条历史录像
 * @param row 表格行索引
 * @param col 表格列索引（未使用）
 * @return 无
 * @note 若当前正在执行 2625 一键导出则阻止切换，以免干扰导出流
 */
void MainWindow::onHistTableItemDoubleClicked(int row, int)
{
    if (m_exportActive) {
        QMessageBox::information(this, QStringLiteral("正在导出"), QStringLiteral("当前正在导出录像，请先等待完成或点击「停止并保存」。"));
        return;
    }
    onHistTableItemClicked(row, 0);
    if (!m_isConnected || row < 0 || row >= m_histItems.size()) return;

    const A9Proto::HistoryInfoItem &it = m_histItems.at(row);
    appendLog(QStringLiteral("[回放] 双击录像 file_id=%1，先暂停实时音视频再启动历史回放...").arg(it.fileId));
    pauseLiveStreamsForPlayback();

    const quint64 ch = currentChannel();
    const quint64 fid = it.fileId;
    const qint64 st = it.startTime;
    startHistoryPlaybackTracking(fid, st, true);
    const quint64 pbGen = m_playbackSessionGen;
    QTimer::singleShot(150, this, [this, ch, fid, st, pbGen]() {
        if (!m_isConnected || !m_playbackActive || m_playbackSessionGen != pbGen) return;
        QByteArray pl = A9Proto::pbVarintField(1, ch);
        if (fid > 0) pl += A9Proto::pbVarintField(3, fid);
        if (st > 0)  pl += A9Proto::pbSignedVarintField(4, st);
        sendCmd(A9Proto::CMD_HISTORY_PLAY, pl);
    });
}

/**
 * @brief 启动基于 2625 历史回放流的一键自动导出功能
 * @param 无
 * @return 无
 * @note 自动创建 HIST_<时间>_<fileId>.avi、发送 2611 暂停直播、延时 200ms 发送 2625 开始回放并实时封装写入
 */
void MainWindow::onExportHistoryClicked()
{
    if (!m_isConnected) {
        appendLog(QStringLiteral("[导出] 未连接摄像头，无法导出历史录像"));
        return;
    }
    if (m_exportActive) {
        QMessageBox::information(this, QStringLiteral("正在导出"), QStringLiteral("当前已有录像正在导出，请等待完成或点击「停止并保存」。"));
        return;
    }
    if (m_aviWriter.isOpen()) {
        QMessageBox::warning(this, QStringLiteral("请先停止本地录制"), QStringLiteral("请先停止「本地录制 (AVI)」，再执行 TF 卡录像一键导出。"));
        return;
    }

    const quint64 fid = ui->tfFileIdEdit->text().trimmed().toULongLong();
    qint64 st = ui->tfStartTimeEdit->text().trimmed().toLongLong();
    if (fid == 0) {
        QMessageBox::warning(this, QStringLiteral("一键导出 [2625]"), QStringLiteral("请先点击「查当日列表 [2624]」并选中要导出的录像条目。"));
        return;
    }
    if (st <= 0) {
        st = static_cast<qint64>(fid) * 1000LL;
    }

    qint64 durMs = 60000;
    for (const A9Proto::HistoryInfoItem &it : m_histItems) {
        if (it.fileId == fid) {
            if (it.length > 0) {
                durMs = (it.length >= 1000) ? it.length : (static_cast<qint64>(it.length) * 1000LL);
            }
            if (it.startTime > 0) {
                st = it.startTime;
            }
            break;
        }
    }

    QDir dir(ui->saveDirEdit->text().trimmed());
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法创建保存目录: ") + dir.path());
        return;
    }

    const qint64 tsMs = (st > 100000000000LL) ? st : (st * 1000LL);
    const QString clipTimeTag = (tsMs > 0)
                                    ? QDateTime::fromMSecsSinceEpoch(tsMs).toString(QStringLiteral("yyyyMMdd_HHmmss"))
                                    : QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    m_exportFilePath = dir.filePath(QStringLiteral("HIST_%1_%2.avi").arg(clipTimeTag).arg(fid));

    if (!m_exportWriter.open(m_exportFilePath, 10.0, m_audioSampleRate, m_audioBits, m_audioChannels)) {
        QMessageBox::warning(this, QStringLiteral("导出失败"), QStringLiteral("无法创建本地导出文件: ") + m_exportFilePath);
        return;
    }

    startHistoryPlaybackTracking(fid, st, false);
    m_exportActive = true;
    m_exportWaiting2625 = true;
    m_exportFileId = fid;
    m_exportStartMs = tsMs;
    m_exportDurationMs = durMs;
    m_exportFirstFrameTs = 0;
    m_exportFrames = 0;
    m_exportPercent = 0;
    m_exportElapsed.invalidate();

    ui->dlProgressBar->setRange(0, 100);
    ui->dlProgressBar->setValue(0);
    ui->dlProgressBar->setFormat(QStringLiteral("导出中: 正在请求 2625 回放流..."));
    updateButtonStates();

    appendLog(QStringLiteral("[导出] 开始 2625 一键导出: file_id=%1 时长=%2s -> %3")
                  .arg(fid).arg(durMs / 1000).arg(m_exportFilePath));

    pauseLiveStreamsForPlayback();
    const quint64 ch = currentChannel();
    QTimer::singleShot(200, this, [this, ch, fid, st]() {
        if (!m_isConnected || !m_exportActive) return;
        QByteArray pl = A9Proto::pbVarintField(1, ch)
                      + A9Proto::pbVarintField(3, fid)
                      + A9Proto::pbSignedVarintField(4, st);
        sendCmd(A9Proto::CMD_HISTORY_PLAY, pl);
        m_exportIdleTimer->start(6000);
    });
}

/**
 * @brief 手动点击“停止并保存”结束当前 2625 历史录像导出
 * @param 无
 * @return 无
 * @note 若已写入有效视频帧则正常封装保存，否则删除空文件
 */
void MainWindow::onStopExportClicked()
{
    if (!m_exportActive) return;
    finishHistoryExport(m_exportFrames > 0, QStringLiteral("用户手动停止导出"), true);
}

/**
 * @brief 导出空闲超时回调，自动检测 2625 片段结束或首帧无响应
 * @param 无
 * @return 无
 * @note 已收到帧后连续 2.5 秒无新帧视为本段录像播完，自动封装保存
 */
void MainWindow::onExportIdleTimeout()
{
    if (!m_exportActive) return;
    if (m_exportFrames > 0) {
        finishHistoryExport(true, QStringLiteral("回放流推送结束，已自动封装完成"), true);
    } else {
        finishHistoryExport(false, QStringLiteral("等待 2625 历史回放帧超时（未收到有效视频帧）"), true);
    }
}

/**
 * @brief 收尾当前 2625 历史录像导出，关闭写入器、清理空文件并恢复界面状态
 * @param ok true 表示导出成功保留文件，false 表示导出失败或取消
 * @param reason 结束原因描述文本
 * @param sendPause 是否向摄像头补发 2626 (HistoryPause) 停止回放流
 * @return 无
 * @note 导出完成后保留路径、总帧数及文件大小日志，并重置进度条状态
 */
void MainWindow::finishHistoryExport(bool ok, const QString &reason, bool sendPause)
{
    if (!m_exportActive) return;

    m_exportIdleTimer->stop();
    const quint64 fid = m_exportFileId;
    const quint32 frames = m_exportFrames;
    const QString outPath = m_exportFilePath;

    m_exportActive = false;
    m_exportWaiting2625 = false;
    if (m_playbackActive) {
        stopHistoryPlayback(false, QString());
    }
    m_exportFileId = 0;
    m_exportPercent = 0;

    if (m_exportWriter.isOpen()) {
        m_exportWriter.close();
    }

    qint64 fileSize = 0;
    if (frames == 0 && !outPath.isEmpty()) {
        QFile::remove(outPath);
    }
    if (!outPath.isEmpty() && QFile::exists(outPath)) {
        fileSize = QFile(outPath).size();
    }

    if (sendPause && m_isConnected && fid > 0) {
        QByteArray pl = A9Proto::pbVarintField(1, currentChannel())
                      + A9Proto::pbVarintField(3, fid);
        sendCmd(A9Proto::CMD_HISTORY_PAUSE, pl);
    }

    ui->dlProgressBar->setRange(0, 100);
    ui->dlProgressBar->setValue((ok && frames > 0) ? 100 : 0);
    ui->dlProgressBar->setFormat((ok && frames > 0)
                                     ? QStringLiteral("导出完成 (%1 帧)").arg(frames)
                                     : QStringLiteral("导出录像: %p%"));
    updateButtonStates();

    const quint64 expAudBytes = m_exportWriter.audioBytes();
    const QString expAudTag = (expAudBytes > 0)
                                  ? QStringLiteral(", 含音轨 %1 KB").arg(expAudBytes / 1024.0, 0, 'f', 1)
                                  : QStringLiteral(", 无音轨");
    if (ok && frames > 0) {
        ui->lblRecStatus->setText(QStringLiteral("导出完成 (%1 帧, %2 KB%3)").arg(frames).arg(fileSize / 1024.0, 0, 'f', 1).arg(expAudTag));
        appendLog(QStringLiteral("[导出] 完成 (%1): %2 (%3 帧, %4 KB%5) — 可继续导出其他录像或点「开视频 [2610]」恢复直播")
                      .arg(reason, outPath).arg(frames).arg(fileSize / 1024.0, 0, 'f', 1).arg(expAudTag));
    } else {
        appendLog(QStringLiteral("[导出] 未保存 (%1)").arg(reason));
    }
}

/**
 * @brief 将当前保存目录同步下发至后台工作线程用于 msgType=8 文件通道落盘
 * @param 无
 * @return 无
 * @note 采用 Qt::QueuedConnection 跨线程安全设置目录路径
 */
void MainWindow::syncWorkerSaveDir()
{
    QMetaObject::invokeMethod(m_worker, "setFileSaveDir", Qt::QueuedConnection,
                              Q_ARG(QString, ui->saveDirEdit->text().trimmed()));
}

/**
 * @brief 加载本地图片文件并自适应居中缩放显示到 TF 卡缩略图预览框
 * @param filePath 本地已保存的图片绝对路径
 * @param fileId 关联的缩略图或文件编号
 * @return 无
 * @note 使用 KeepAspectRatio 与 SmoothTransformation 保证预览不拉伸变形
 */
void MainWindow::updateThumbnailPreview(const QString &filePath, quint64 fileId)
{
    QPixmap pix(filePath);
    if (pix.isNull()) {
        ui->lblThumPreview->setPixmap(QPixmap());
        ui->lblThumPreview->setText(QStringLiteral("缩略图 %1 预览加载失败").arg(fileId));
        return;
    }
    const QSize box = ui->lblThumPreview->size() - QSize(8, 8);
    const QSize target = (box.width() > 32 && box.height() > 32) ? box : QSize(240, 136);
    ui->lblThumPreview->setPixmap(pix.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    ui->lblThumPreview->setToolTip(QStringLiteral("缩略图 fid=%1 (%2x%3)\n路径: %4")
                                       .arg(fileId).arg(pix.width()).arg(pix.height()).arg(filePath));
}

/**
 * @brief 响应后台 msgType=8 文件流落盘完成事件，在为图片时即时渲染缩略图预览
 * @param fileId 文件或缩略图编号
 * @param savedPath 本地输出文件完整路径
 * @param totalBytes 最终落盘文件大小（字节）
 * @param isImage true 表示 JPG/PNG 图片，false 表示普通二进制文件
 * @param completedCleanly true 表示收到 DNE 或达到预期长度完整结束
 * @return 无
 * @note 图片类型自动调用 updateThumbnailPreview() 在 TF 卡页预览
 */
void MainWindow::onFileTransferFinished(quint64 fileId, const QString &savedPath,
                                        quint64 totalBytes, bool isImage, bool completedCleanly)
{
    Q_UNUSED(completedCleanly)
    if (totalBytes == 0) {
        ui->lblThumPreview->setPixmap(QPixmap());
        ui->lblThumPreview->setText(QStringLiteral("缩略图 %1 未收到有效数据").arg(fileId));
        return;
    }
    if (isImage) {
        updateThumbnailPreview(savedPath, fileId);
    }
}

/**
 * @brief 启动 2625 历史回放 OSD 状态追踪，切换左上角为 PLAYBACK 并初始化右上角总时长
 * @param fileId 目标回放录像的 file_id
 * @param startTime 目标回放录像的起始时间戳（秒或毫秒）
 * @param manageIdleTimer true 表示普通回放（启用 2.5s 尾帧结束检测），false 表示由 2625 导出流程托管
 * @return 无
 * @note 自动从 m_histItems 缓存检索该片段真实时长（默认 60s 即 00:01:00）
 */
void MainWindow::startHistoryPlaybackTracking(quint64 fileId, qint64 startTime, bool manageIdleTimer)
{
    qint64 durMs = 60000;
    qint64 st = startTime;
    for (const A9Proto::HistoryInfoItem &it : m_histItems) {
        if (fileId > 0 && it.fileId == fileId) {
            if (it.length > 0) {
                durMs = (it.length >= 1000) ? it.length : (static_cast<qint64>(it.length) * 1000LL);
            }
            if (it.startTime > 0) {
                st = it.startTime;
            }
            break;
        }
    }
    if (st <= 0 && fileId > 0) {
        st = static_cast<qint64>(fileId) * 1000LL;
    }

    m_playbackIdleTimer->stop();
    ++m_playbackSessionGen;
    m_playbackActive = true;
    m_playbackWaiting2625 = true;
    m_playbackPaused = false;
    m_playbackFileId = fileId;
    m_playbackStartMs = (st > 100000000000LL) ? st : (st * 1000LL);
    m_playbackTotalMs = durMs;
    m_playbackCurrentMs = 0;
    m_playbackFirstFrameTs = 0;
    m_playbackFrames = 0;
    m_playbackElapsed.invalidate();

    if (manageIdleTimer) {
        m_playbackIdleTimer->start(6000);
    }
    onUiTick();
}

/**
 * @brief 退出 2625 历史回放模式，恢复左上角 LIVE 标识并按需自动恢复实时视频流
 * @param resumeLive true 表示自动发送 2626 停止回放并延时 150ms 发送 2610 恢复直播
 * @param reason 状态变更日志说明（为空时不额外打日志）
 * @return 无
 * @note 递增 m_playbackSessionGen 作废未触发的延迟回调，防止状态竞态
 */
/**
 * @brief 进入 2625 历史回放或一键导出前统一暂停实时视频与实时音频流
 * @param 无
 * @return 无
 * @note 若当前处于开音频状态，自动记录 m_resumeAudioAfterPlayback 以便播完返回直播时自动恢复 2614
 */
void MainWindow::pauseLiveStreamsForPlayback()
{
    const quint64 ch = currentChannel();
    sendCmd(A9Proto::CMD_VIDEO_PAUSE, A9Proto::pbVarintField(1, ch));
    if (m_audioEnabled) {
        m_resumeAudioAfterPlayback = true;
        m_audioEnabled = false;
        sendCmd(A9Proto::CMD_AUDIO_PAUSE, A9Proto::pbVarintField(1, ch));
        appendLog(QStringLiteral("[音频] 进入回放/导出前已自动暂停实时音频 [2615]"));
    }
    if (m_audioPlayer) {
        m_audioPlayer->stop();
    }
}

void MainWindow::stopHistoryPlayback(bool resumeLive, const QString &reason)
{
    m_playbackIdleTimer->stop();
    const bool wasActive = m_playbackActive;
    const quint64 fid = m_playbackFileId;

    ++m_playbackSessionGen;
    m_playbackActive = false;
    m_playbackWaiting2625 = false;
    m_playbackPaused = false;
    m_playbackFileId = 0;
    m_playbackStartMs = 0;
    m_playbackCurrentMs = 0;
    m_playbackFirstFrameTs = 0;
    m_playbackFrames = 0;
    m_playbackElapsed.invalidate();

    if (m_audioPlayer && !m_audioEnabled) {
        m_audioPlayer->stop();
    }

    onUiTick();

    if (wasActive && !reason.isEmpty()) {
        appendLog(QStringLiteral("[回放] %1").arg(reason));
    }

    if (resumeLive && m_isConnected && !m_exportActive) {
        const quint64 ch = currentChannel();
        const bool shouldResumeAudio = m_resumeAudioAfterPlayback;
        m_resumeAudioAfterPlayback = false;
        if (fid > 0) {
            QByteArray pausePl = A9Proto::pbVarintField(1, ch) + A9Proto::pbVarintField(3, fid);
            sendCmd(A9Proto::CMD_HISTORY_PAUSE, pausePl);
        }
        const quint64 gen = m_playbackSessionGen;
        QTimer::singleShot(150, this, [this, ch, gen, shouldResumeAudio]() {
            if (!m_isConnected || m_playbackActive || m_exportActive || m_playbackSessionGen != gen) {
                return;
            }
            sendCmd(A9Proto::CMD_VIDEO_PLAY, ch == 0 ? QByteArray() : A9Proto::pbVarintField(1, ch));
            if (shouldResumeAudio) {
                QTimer::singleShot(150, this, [this, ch, gen]() {
                    if (!m_isConnected || m_playbackActive || m_exportActive || m_playbackSessionGen != gen) {
                        return;
                    }
                    appendLog(QStringLiteral("[音频] 已返回实时直播，自动恢复实时音频 [2614]"));
                    sendCmd(A9Proto::CMD_AUDIO_PLAY, A9Proto::pbVarintField(1, ch));
                });
            }
        });
    }
}

/**
 * @brief 2625 历史回放尾帧空闲检测超时回调，播完后自动结束回放并返回直播
 * @param 无
 * @return 无
 * @note 已收到回放帧后连续 2.5 秒无新帧即判定本段播完，自动切回 LIVE 实时流
 */
void MainWindow::onPlaybackIdleTimeout()
{
    if (!m_playbackActive || m_exportActive || m_playbackPaused) {
        return;
    }
    if (m_playbackFrames > 0) {
        stopHistoryPlayback(true, QStringLiteral("回放流推送结束，自动返回实时直播"));
    } else {
        stopHistoryPlayback(false, QStringLiteral("等待 2625 历史回放视频帧超时"));
    }
}

/**
 * @brief 处理后台线程收到的音频帧：将 G.711A/U 解码为 PCM16，驱动同步播放并写入双流 AVI
 * @param rawAudio 原始压缩音频载荷（实机为 800 字节 G.711A / 100ms）
 * @param codec 音频编码编号（21=G.711A, 20=G.711U, 23=PCM）
 * @param avSeq 音频帧序号
 * @param mediaTs 音频帧媒体时间戳（毫秒）
 * @return 无
 * @note 同时支持实时直播开音频 (2614) 与历史回放随流音频 (2625) 的同步播放和 AVI 录制
 */
void MainWindow::onAudioFrameReceived(const QByteArray &rawAudio, quint8 codec, quint64, quint64 mediaTs, bool isPlayback)
{
    if (rawAudio.isEmpty()) return;

    // 严格隔离实时音频 (mediaType=21, v4=1) 与回放音频 (mediaType=121, v4=2)
    const bool inHistoryMode = m_playbackActive || m_exportActive;
    if (inHistoryMode && !isPlayback) {
        return; // 回放或导出期间直接丢弃残余实时音频帧，即使录像距今不足 1 分钟也不会串声
    }
    if (!inHistoryMode && isPlayback) {
        return; // 已切回实时模式后丢弃滞后到达的残余回放音频帧
    }

    // 额外时间戳兜底：过滤与目标录像起点偏差超过 10 分钟的异常帧
    const qint64 refStartMs = m_exportActive ? m_exportStartMs : (m_playbackActive ? m_playbackStartMs : 0);
    if (inHistoryMode && refStartMs > 1000000000000LL && mediaTs > 0) {
        const qint64 tsMs = (mediaTs > 100000000000LL) ? static_cast<qint64>(mediaTs)
                                                       : (static_cast<qint64>(mediaTs) * 1000LL);
        if (tsMs > 1000000000000LL && qAbs(tsMs - refStartMs) > 600000LL) {
            return;
        }
    }

    const QByteArray pcm16 = A9Proto::decodeG711ToPcm16(rawAudio, static_cast<int>(codec));
    if (pcm16.isEmpty()) return;

    // 1. 实时播放：实时模式已开 2614，或历史回放已确认启动且非暂停/非导出时自动出声
    const bool shouldPlay = (!inHistoryMode && m_audioEnabled)
                            || (m_playbackActive && !m_playbackWaiting2625 && !m_playbackPaused && !m_exportActive);
    if (shouldPlay && m_audioPlayer) {
        if (!m_audioPlayer->isActive()) {
            m_audioPlayer->start(m_audioSampleRate, m_audioBits, m_audioChannels);
        }
        m_audioPlayer->feedPcm(pcm16);
    }

    // 2. 本地录制双流写入 ("01wb" 音轨)
    if (m_aviWriter.isOpen()) {
        m_aviWriter.writeAudioPcm(pcm16);
    }

    // 3. 2625 一键导出双流写入 ("01wb" 音轨)
    if (m_exportActive && !m_exportWaiting2625 && m_exportWriter.isOpen()) {
        m_exportWriter.writeAudioPcm(pcm16);
    }
}
