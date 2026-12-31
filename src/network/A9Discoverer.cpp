#include "A9Discoverer.h"
#include <QHostAddress>

/**
 * @brief 构造 UDP 局域网发现器并连接套接字与定时器信号
 * @param parent 父对象指针
 * @return 无
 * @note 采用事件驱动非阻塞模式，不会阻塞主界面线程
 */
A9Discoverer::A9Discoverer(QObject *parent)
    : QObject(parent)
    , m_socket(new QUdpSocket(this))
    , m_timer(new QTimer(this))
{
    connect(m_socket, &QUdpSocket::readyRead, this, &A9Discoverer::onReadyRead);
    connect(m_timer, &QTimer::timeout, this, &A9Discoverer::onRoundTimer);
}

/**
 * @brief 析构发现器并关闭底层 UDP 套接字
 * @param 无
 * @return 无
 * @note 自动停止定时器与套接字监听
 */
A9Discoverer::~A9Discoverer()
{
    stop();
}

/**
 * @brief 绑定本地随机 UDP 端口并启动两轮设备发现探测
 * @param prekey 用于解密回包的预共享密钥
 * @param directIp 可选定向单播探测 IP 地址
 * @param timeoutMs 探测总超时毫秒数
 * @return 无
 * @note 若本地 UDP 端口绑定失败则立即输出错误日志并结束发现流程
 */
void A9Discoverer::startDiscovery(const QByteArray &prekey, const QString &directIp, int timeoutMs)
{
    stop();
    m_prekey = prekey;
    m_directIp = directIp.trimmed();
    m_found.clear();
    m_roundsRemaining = 2;

    if (!m_socket->bind(QHostAddress::AnyIPv4, 0, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        emit logMessage(QStringLiteral("[发现] UDP 绑定失败: %1").arg(m_socket->errorString()));
        emit discoveryFinished({});
        return;
    }

    sendPing();
    m_roundsRemaining--;
    m_timer->start(qMax(500, timeoutMs / 2));
}

/**
 * @brief 停止探测定时器并关闭 UDP 套接字
 * @param 无
 * @return 无
 * @note 可在搜索中途或析构时调用
 */
void A9Discoverer::stop()
{
    m_timer->stop();
    if (m_socket->state() != QAbstractSocket::UnconnectedState) {
        m_socket->close();
    }
}

/**
 * @brief 发送单轮广播及定向单播 UDP 发现包
 * @param 无
 * @return 无
 * @note 报文内容由 A9Proto::buildDiscoveryPing() 生成
 */
void A9Discoverer::sendPing()
{
    const QByteArray ping = A9Proto::buildDiscoveryPing();
    m_socket->writeDatagram(ping, QHostAddress::Broadcast, A9Proto::DEFAULT_PORT);
    if (!m_directIp.isEmpty()) {
        QHostAddress addr(m_directIp);
        if (!addr.isNull()) {
            m_socket->writeDatagram(ping, addr, A9Proto::DEFAULT_PORT);
        }
    }
}

/**
 * @brief 读取全部待处理的 UDP 数据报并解析摄像头信息与能力表
 * @param 无
 * @return 无
 * @note 发现新 DID 设备后立即发射 deviceFound 信号并打印能力表摘要
 */
void A9Discoverer::onReadyRead()
{
    while (m_socket->hasPendingDatagrams()) {
        QByteArray datagram;
        datagram.resize(static_cast<int>(m_socket->pendingDatagramSize()));
        QHostAddress sender;
        quint16 senderPort = 0;
        m_socket->readDatagram(datagram.data(), datagram.size(), &sender, &senderPort);

        QString ipStr = sender.toString();
        if (ipStr.startsWith(QStringLiteral("::ffff:"))) {
            ipStr = ipStr.mid(7);
        }

        A9Proto::DeviceInfo dev = A9Proto::parseDiscoveryReply(m_prekey, datagram, ipStr);
        if (dev.valid) {
            const bool isNew = !m_found.contains(dev.did);
            m_found[dev.did] = dev;
            if (isNew) {
                emit logMessage(QStringLiteral("[发现] 找到摄像头: DID=%1 IP=%2:%3 FW=%4")
                                    .arg(dev.did, dev.ip)
                                    .arg(dev.port)
                                    .arg(dev.firmware));
                if (dev.skill.valid) {
                    emit logMessage(QStringLiteral("[能力表] 自动解析 %1").arg(dev.skill.summary));
                }
                emit deviceFound(dev);
            }
        }
    }
}

/**
 * @brief 轮次定时触发回调，控制补发或收敛结束
 * @param 无
 * @return 无
 * @note 所有探测轮次结束后关闭套接字并通知上层发现完成
 */
void A9Discoverer::onRoundTimer()
{
    if (m_roundsRemaining > 0) {
        sendPing();
        m_roundsRemaining--;
    } else {
        stop();
        emit discoveryFinished(m_found.values());
    }
}
