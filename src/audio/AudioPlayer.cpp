#include "AudioPlayer.h"
#include <QAudioDeviceInfo>
#include <QtGlobal>
#include <cstring>

/**
 * @brief 构造基于 QAudioOutput 的实时音频播放器
 * @param parent 父级 QObject 对象指针
 * @return 无
 * @note 内置 20ms 定时泵送器，防止音频写入阻塞主 UI 线程
 */
AudioPlayer::AudioPlayer(QObject *parent)
    : QObject(parent)
    , m_drainTimer(new QTimer(this))
{
    m_drainTimer->setInterval(20);
    connect(m_drainTimer, &QTimer::timeout, this, &AudioPlayer::drainBuffer);
}

/**
 * @brief 析构播放器并释放音频输出资源
 * @param 无
 * @return 无
 * @note 自动调用 stop() 关闭底层音频设备
 */
AudioPlayer::~AudioPlayer()
{
    stop();
}

/**
 * @brief 按指定音频参数启动系统默认音频输出设备
 * @param sampleRate 源音频采样率（如 8000 Hz）
 * @param bitsPerSample 源音频采样位深（默认 16-bit）
 * @param channels 源音频声道数（1=单声道，2=立体声）
 * @return 启动成功返回 true，无可用音频设备或启动失败返回 false
 * @note 若系统声卡不原生支持 8000Hz 单声道，自动回退至 nearestFormat() 并开启实时线性重采样
 */
bool AudioPlayer::start(int sampleRate, int bitsPerSample, int channels)
{
    const int safeRate = (sampleRate >= 4000 && sampleRate <= 96000) ? sampleRate : 8000;
    const int safeBits = (bitsPerSample == 8 || bitsPerSample == 16) ? bitsPerSample : 16;
    const int safeCh   = (channels == 1 || channels == 2) ? channels : 1;

    if (m_audioOut && m_audioIo && m_inSampleRate == safeRate && m_inChannels == safeCh) {
        return true;
    }

    stop();

    QAudioDeviceInfo dev = QAudioDeviceInfo::defaultOutputDevice();
    if (dev.isNull()) {
        return false;
    }

    QAudioFormat reqFmt;
    reqFmt.setSampleRate(safeRate);
    reqFmt.setChannelCount(safeCh);
    reqFmt.setSampleSize(safeBits);
    reqFmt.setCodec(QStringLiteral("audio/pcm"));
    reqFmt.setByteOrder(QAudioFormat::LittleEndian);
    reqFmt.setSampleType(QAudioFormat::SignedInt);

    QAudioFormat outFmt = reqFmt;
    if (!dev.isFormatSupported(outFmt)) {
        outFmt = dev.nearestFormat(reqFmt);
        outFmt.setCodec(QStringLiteral("audio/pcm"));
        outFmt.setSampleSize(16);
        outFmt.setByteOrder(QAudioFormat::LittleEndian);
        outFmt.setSampleType(QAudioFormat::SignedInt);
        if (outFmt.sampleRate() <= 0) outFmt.setSampleRate(44100);
        if (outFmt.channelCount() <= 0) outFmt.setChannelCount(2);
    }

    m_inSampleRate  = safeRate;
    m_inChannels    = safeCh;
    m_outSampleRate = outFmt.sampleRate();
    m_outChannels   = outFmt.channelCount();

    const int bytesPerSec = m_outSampleRate * m_outChannels * 2;
    m_maxQueueBytes = qMax(6400, (bytesPerSec * 400) / 1000);

    m_audioOut = new QAudioOutput(dev, outFmt, this);
    m_audioOut->setBufferSize(qMax(4096, (bytesPerSec * 300) / 1000));
    m_audioIo = m_audioOut->start();
    if (!m_audioIo) {
        stop();
        return false;
    }

    m_pcmQueue.clear();
    m_drainTimer->start();
    return true;
}

/**
 * @brief 停止音频输出并清空软件缓冲队列
 * @param 无
 * @return 无
 * @note 用于点击停音频、切换回放或断开连接时立即静音
 */
void AudioPlayer::stop()
{
    if (m_drainTimer) {
        m_drainTimer->stop();
    }
    m_audioIo = nullptr;
    if (m_audioOut) {
        m_audioOut->stop();
        m_audioOut->deleteLater();
        m_audioOut = nullptr;
    }
    m_pcmQueue.clear();
}

/**
 * @brief 查询播放器当前是否处于活跃播放状态
 * @param 无
 * @return 已启动音频输出返回 true，否则返回 false
 * @note 判断依据为 QAudioOutput 与其 QIODevice 指针均有效
 */
bool AudioPlayer::isActive() const
{
    return m_audioOut != nullptr && m_audioIo != nullptr;
}

/**
 * @brief 将输入 16-bit LE PCM 转换为声卡输出采样率与声道数
 * @param srcPcm 源 PCM16 字节数组
 * @return 转换后的目标 PCM16 字节数组；格式一致时零拷贝直接返回
 * @note 采用线性插值重采样与单声道复制，兼容蓝牙耳机/USB 声卡仅支持 48kHz 立体声的场景
 */
QByteArray AudioPlayer::convertPcmToOutputFormat(const QByteArray &srcPcm) const
{
    if (srcPcm.isEmpty()) return srcPcm;
    if (m_inSampleRate == m_outSampleRate && m_inChannels == m_outChannels) {
        return srcPcm;
    }

    const int inFrameBytes = m_inChannels * 2;
    const int inFrames = srcPcm.size() / inFrameBytes;
    if (inFrames <= 0) return QByteArray();

    const int outFrames = qMax(1, static_cast<int>((static_cast<qint64>(inFrames) * m_outSampleRate) / m_inSampleRate));
    QByteArray out(outFrames * m_outChannels * 2, '\0');

    const auto *src = reinterpret_cast<const qint16 *>(srcPcm.constData());
    auto *dst = reinterpret_cast<qint16 *>(out.data());
    const double step = static_cast<double>(inFrames) / static_cast<double>(outFrames);

    for (int i = 0; i < outFrames; ++i) {
        const double pos = i * step;
        const int idx0 = qBound(0, static_cast<int>(pos), inFrames - 1);
        const int idx1 = qMin(idx0 + 1, inFrames - 1);
        const double frac = pos - idx0;

        for (int ch = 0; ch < m_outChannels; ++ch) {
            const int srcCh = (ch < m_inChannels) ? ch : 0;
            const double s0 = static_cast<double>(src[idx0 * m_inChannels + srcCh]);
            const double s1 = static_cast<double>(src[idx1 * m_inChannels + srcCh]);
            const int val = qBound(-32768, static_cast<int>(s0 + (s1 - s0) * frac), 32767);
            dst[i * m_outChannels + ch] = static_cast<qint16>(val);
        }
    }
    return out;
}

/**
 * @brief 送入一帧 16-bit 小端 PCM 音频并立即尝试写入声卡缓冲
 * @param pcm16 标准 16-bit LE PCM 数据
 * @return 无
 * @note 队列超过 m_maxQueueBytes (~400ms) 时自动丢弃最旧样本并按帧对齐，控制端到端低延迟
 */
void AudioPlayer::feedPcm(const QByteArray &pcm16)
{
    if (!m_audioOut || !m_audioIo || pcm16.isEmpty()) {
        return;
    }

    const QByteArray converted = convertPcmToOutputFormat(pcm16);
    if (converted.isEmpty()) return;

    m_pcmQueue.append(converted);
    if (m_pcmQueue.size() > m_maxQueueBytes) {
        const int frameAlign = qMax(2, m_outChannels * 2);
        int drop = m_pcmQueue.size() - m_maxQueueBytes;
        drop = (drop / frameAlign) * frameAlign;
        if (drop > 0) {
            m_pcmQueue.remove(0, drop);
        }
    }
    drainBuffer();
}

/**
 * @brief 将待播队列中的 PCM 数据非阻塞写入底层 QAudioOutput
 * @param 无
 * @return 无
 * @note 每次仅写入不超过 bytesFree() 且按采样帧对齐的字节数
 */
void AudioPlayer::drainBuffer()
{
    if (!m_audioOut || !m_audioIo || m_pcmQueue.isEmpty()) {
        return;
    }
    const int freeBytes = m_audioOut->bytesFree();
    const int frameAlign = qMax(2, m_outChannels * 2);
    const int toWrite = (qMin(freeBytes, m_pcmQueue.size()) / frameAlign) * frameAlign;
    if (toWrite <= 0) {
        return;
    }
    const qint64 written = m_audioIo->write(m_pcmQueue.constData(), toWrite);
    if (written > 0) {
        m_pcmQueue.remove(0, static_cast<int>(written));
    }
}
