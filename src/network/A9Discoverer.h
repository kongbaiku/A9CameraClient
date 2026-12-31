#ifndef A9DISCOVERER_H
#define A9DISCOVERER_H

#include "protocol/PprpcCodec.h"
#include <QMap>
#include <QObject>
#include <QTimer>
#include <QUdpSocket>

class A9Discoverer : public QObject
{
    Q_OBJECT
public:
    // 构造 UDP 20190 局域网摄像头发现器
    explicit A9Discoverer(QObject *parent = nullptr);

    // 析构函数，停止发现流程并释放 UDP 套接字
    ~A9Discoverer() override;

    // 启动两轮局域网 UDP 20190 设备发现探测
    void startDiscovery(const QByteArray &prekey, const QString &directIp = QString(), int timeoutMs = 3000);

    // 停止正在进行的发现探测并关闭 UDP 套接字
    void stop();

signals:
    // 发现新摄像头设备时发出的信号
    void deviceFound(const A9Proto::DeviceInfo &device);

    // 本轮设备发现流程结束时发出的信号
    void discoveryFinished(const QList<A9Proto::DeviceInfo> &devices);

    // 输出发现模块运行日志的信号
    void logMessage(const QString &msg);

private slots:
    // 处理 UDP 套接字可读事件，读取并解析发现响应报文
    void onReadyRead();

    // 轮次定时器超时槽函数，负责补发第二轮探测或结束搜索
    void onRoundTimer();

private:
    // 向广播地址及可选单播 IP 发送一帧 8 字节 UDP 发现探测包
    void sendPing();

    QUdpSocket *m_socket = nullptr;
    QTimer *m_timer = nullptr;
    QByteArray m_prekey;
    QString m_directIp;
    int m_roundsRemaining = 0;
    QMap<QString, A9Proto::DeviceInfo> m_found;
};

#endif // A9DISCOVERER_H
