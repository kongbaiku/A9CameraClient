#ifndef AVIMJPEGWRITER_H
#define AVIMJPEGWRITER_H

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QMutex>
#include <QString>
#include <QVector>

class AviMjpegWriter
{
public:
    // 构造 RIFF AVI (MJPEG + 可选 PCM16 音轨) 封装写入器
    AviMjpegWriter();

    // 析构时自动封装并关闭尚未关闭的 AVI 文件
    ~AviMjpegWriter();

    // 打开目标 AVI 文件并预留视频/音频双流头占位结构
    bool open(const QString &filePath, double defaultFps = 15.0,
              int audioSampleRate = 8000, int audioBits = 16, int audioChannels = 1);

    // 写入一帧 MJPEG 图像块 ("00dc")，自动原地修正摄像头异常 JFIF 宽高比
    bool writeFrame(const QByteArray &jpegData, int width, int height);

    // 写入一段 16-bit LE PCM 音频块 ("01wb")，自动进行音画起始静音对齐
    bool writeAudioPcm(const QByteArray &pcm16);

    // 写入 idx1 索引并回填 avih / strh / strf 头部后关闭文件
    void close();

    // 查询当前 AVI 文件是否处于打开状态
    bool isOpen() const;

    // 获取已写入的视频帧总数
    quint32 frameCount() const;

    // 获取已写入的音频总字节数
    quint64 audioBytes() const;

    // 获取本次录制的已持续毫秒时长
    qint64 elapsedMs() const;

    // 获取当前输出 AVI 文件路径
    QString filePath() const;

private:
    struct IndexEntry {
        char fcc[4];
        quint32 offset;
        quint32 size;
    };

    void writeHeaderPlaceholder();
    void patchHeaders();
    void writeFourCC(const char fcc[4]);
    void writeU16(quint16 v);
    void writeI16(qint16 v);
    void writeU32(quint32 v);
    void writeI32(qint32 v);
    bool writeAudioChunkLocked(const QByteArray &pcmChunk);

    mutable QMutex m_mutex;
    QFile m_file;
    QString m_filePath;
    QElapsedTimer m_timer;

    double m_defaultFps = 15.0;
    int m_width = 640;
    int m_height = 480;
    bool m_dimsSet = false;
    quint32 m_videoFrames = 0;
    quint32 m_maxVideoFrameSize = 0;

    int m_audioSampleRate = 8000;
    int m_audioBits = 16;
    int m_audioChannels = 1;
    quint64 m_audioTotalBytes = 0;
    quint32 m_maxAudioChunkSize = 0;

    qint64 m_riffSizePos = 0;
    qint64 m_avihDataPos = 0;
    qint64 m_strhDataPos = 0;
    qint64 m_strfDataPos = 0;
    qint64 m_audioStrlPos = 0;
    qint64 m_moviSizePos = 0;
    qint64 m_moviListTypePos = 0;

    QVector<IndexEntry> m_index;
};

#endif // AVIMJPEGWRITER_H
