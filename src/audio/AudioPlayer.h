#ifndef AUDIOPLAYER_H
#define AUDIOPLAYER_H

#include <QAudioFormat>
#include <QAudioOutput>
#include <QByteArray>
#include <QIODevice>
#include <QObject>
#include <QTimer>

class AudioPlayer : public QObject
{
    Q_OBJECT
public:
    // 构造基于 QtMultimedia 的实时音频播放器（支持 G.711A/U 与 PCM16）
    explicit AudioPlayer(QObject *parent = nullptr);

    // 析构播放器并安全关闭音频输出设备
    ~AudioPlayer() override;

    // 按指定采样率、位深与声道数启动音频输出设备（声卡不原生支持时自动重采样适配）
    bool start(int sampleRate = 8000, int bitsPerSample = 16, int channels = 1);

    // 停止音频播放并清空待播缓冲区
    void stop();

    // 送入标准 16-bit 小端 PCM 音频数据用于实时播放
    void feedPcm(const QByteArray &pcm16);

    // 查询当前音频输出是否处于活跃播放状态
    bool isActive() const;

    // 获取当前配置的输入采样率
    int inputSampleRate() const { return m_inSampleRate; }

    // 获取当前配置的输入声道数
    int inputChannels() const { return m_inChannels; }

private slots:
    // 定时将缓冲队列中的 PCM 数据非阻塞写入 QAudioOutput
    void drainBuffer();

private:
    // 将源格式 (16-bit LE PCM) 重采样/声道转换至目标声卡格式
    QByteArray convertPcmToOutputFormat(const QByteArray &srcPcm) const;

    QAudioOutput *m_audioOut = nullptr;
    QIODevice *m_audioIo = nullptr;
    QTimer *m_drainTimer = nullptr;

    QByteArray m_pcmQueue;
    int m_inSampleRate = 8000;
    int m_inChannels = 1;
    int m_outSampleRate = 8000;
    int m_outChannels = 1;
    int m_maxQueueBytes = 6400; // 约 400ms 上限，超限时丢弃最旧数据防止延迟累积
};

#endif // AUDIOPLAYER_H
