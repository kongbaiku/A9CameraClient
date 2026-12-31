#include "AviMjpegWriter.h"
#include <QMutexLocker>
#include <QtEndian>
#include <cmath>
#include <cstring>

/**
 * @brief 构造 RIFF AVI (MJPEG + PCM16 双流) 封装写入器
 * @param 无
 * @return 无
 * @note 支持纯视频或音视频双流无缝自适应封装
 */
AviMjpegWriter::AviMjpegWriter() = default;

/**
 * @brief 析构函数，确保未关闭的 AVI 文件被正确封装
 * @param 无
 * @return 无
 * @note 自动调用 close() 写入 idx1 索引与头部信息
 */
AviMjpegWriter::~AviMjpegWriter()
{
    close();
}

/**
 * @brief 向文件写入 4 字节 RIFF FourCC 标识符
 * @param fcc 4 字节标识符数组
 * @return 无
 * @note 直接写入原始 4 字节，不做字节序转换
 */
void AviMjpegWriter::writeFourCC(const char fcc[4])
{
    m_file.write(fcc, 4);
}

/**
 * @brief 以小端字节序向文件写入 16 位无符号整数
 * @param v 待写入数值
 * @return 无
 * @note 使用 qToLittleEndian 确保跨平台字节序一致
 */
void AviMjpegWriter::writeU16(quint16 v)
{
    quint16 le = qToLittleEndian(v);
    m_file.write(reinterpret_cast<const char *>(&le), 2);
}

/**
 * @brief 以小端字节序向文件写入 16 位有符号整数
 * @param v 待写入数值
 * @return 无
 * @note 使用 qToLittleEndian 确保跨平台字节序一致
 */
void AviMjpegWriter::writeI16(qint16 v)
{
    qint16 le = qToLittleEndian(v);
    m_file.write(reinterpret_cast<const char *>(&le), 2);
}

/**
 * @brief 以小端字节序向文件写入 32 位无符号整数
 * @param v 待写入数值
 * @return 无
 * @note 使用 qToLittleEndian 确保跨平台字节序一致
 */
void AviMjpegWriter::writeU32(quint32 v)
{
    quint32 le = qToLittleEndian(v);
    m_file.write(reinterpret_cast<const char *>(&le), 4);
}

/**
 * @brief 以小端字节序向文件写入 32 位有符号整数
 * @param v 待写入数值
 * @return 无
 * @note 使用 qToLittleEndian 确保跨平台字节序一致
 */
void AviMjpegWriter::writeI32(qint32 v)
{
    qint32 le = qToLittleEndian(v);
    m_file.write(reinterpret_cast<const char *>(&le), 4);
}

/**
 * @brief 创建并打开目标 AVI 文件，写入双流占位头并开始计时
 * @param filePath 输出 AVI 文件完整路径
 * @param defaultFps 默认视频帧率（有效范围 1~120，超出时回退为 15.0）
 * @param audioSampleRate 音频采样率（默认 8000 Hz）
 * @param audioBits 音频位深（默认 16-bit）
 * @param audioChannels 音频声道数（默认 1 声道）
 * @return 成功返回 true，无法创建文件返回 false
 * @note 始终预留 102 字节音频 strl 槽位；收尾时若未收到音频自动转为标准 JUNK 块保持单流兼容
 */
bool AviMjpegWriter::open(const QString &filePath, double defaultFps,
                          int audioSampleRate, int audioBits, int audioChannels)
{
    QMutexLocker locker(&m_mutex);
    if (m_file.isOpen()) {
        locker.unlock();
        close();
        locker.relock();
    }

    m_file.setFileName(filePath);
    if (!m_file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }

    m_filePath = filePath;
    m_defaultFps = (defaultFps > 1.0 && defaultFps < 120.0) ? defaultFps : 15.0;
    m_width = 640;
    m_height = 480;
    m_dimsSet = false;
    m_videoFrames = 0;
    m_maxVideoFrameSize = 0;

    m_audioSampleRate = (audioSampleRate >= 4000 && audioSampleRate <= 96000) ? audioSampleRate : 8000;
    m_audioBits       = (audioBits == 8 || audioBits == 16) ? audioBits : 16;
    m_audioChannels   = (audioChannels == 1 || audioChannels == 2) ? audioChannels : 1;
    m_audioTotalBytes = 0;
    m_maxAudioChunkSize = 0;

    m_index.clear();
    m_index.reserve(8192);

    writeHeaderPlaceholder();
    m_timer.start();
    return true;
}

/**
 * @brief 写入 AVI 文件初始头部占位结构并记录回填偏移
 * @param 无
 * @return 无
 * @note LIST hdrl 总内容固定为 294 字节：4("hdrl") + 64(avih) + 124(视频strl) + 102(音频strl/JUNK)
 */
void AviMjpegWriter::writeHeaderPlaceholder()
{
    writeFourCC("RIFF");
    m_riffSizePos = m_file.pos();
    writeU32(0);
    writeFourCC("AVI ");

    // LIST hdrl: 4 + 64 + 124 + 102 = 294 bytes
    writeFourCC("LIST");
    writeU32(294);
    writeFourCC("hdrl");

    writeFourCC("avih");
    writeU32(56);
    m_avihDataPos = m_file.pos();
    for (int i = 0; i < 14; ++i) writeU32(0);

    // Stream 0: Video LIST strl (total 124B, payload 116B)
    writeFourCC("LIST");
    writeU32(116);
    writeFourCC("strl");

    writeFourCC("strh");
    writeU32(56);
    m_strhDataPos = m_file.pos();
    for (int i = 0; i < 14; ++i) writeU32(0);

    writeFourCC("strf");
    writeU32(40);
    m_strfDataPos = m_file.pos();
    for (int i = 0; i < 10; ++i) writeU32(0);

    // Stream 1: Audio LIST strl placeholder (total 102B: 12 + 64 + 26)
    // 若录制全程无音频，patchHeaders() 将把此 102B 原地改写为 "JUNK" + u32(94) + 94 zero bytes
    m_audioStrlPos = m_file.pos();
    const QByteArray zeros(102, '\0');
    m_file.write(zeros);

    writeFourCC("LIST");
    m_moviSizePos = m_file.pos();
    writeU32(0);
    m_moviListTypePos = m_file.pos();
    writeFourCC("movi");
}

/**
 * @brief 追加写入单帧 JPEG 视频数据并登记索引条目
 * @param jpegData 完整的 JPEG 二进制帧数据
 * @param width 帧像素宽度
 * @param height 帧像素高度
 * @return 写入成功返回 true，未打开、空帧或接近 2GB 上限时返回 false
 * @note 自动原地修正摄像头固件误写的 JFIF 像素宽高比 (如 640:480 -> 1:1)，避免播放器异常拉伸为 16:9
 */
bool AviMjpegWriter::writeFrame(const QByteArray &jpegData, int width, int height)
{
    QMutexLocker locker(&m_mutex);
    if (!m_file.isOpen() || jpegData.isEmpty()) {
        return false;
    }

    if (!m_dimsSet && width > 0 && height > 0) {
        m_width = width;
        m_height = height;
        m_dimsSet = true;
    }

    const qint64 chunkStart = m_file.pos();
    if (chunkStart > 2000000000LL) {
        return false;
    }

    // 修正摄像头固件写入的错误 JFIF 像素宽高比 (如 640:480 -> 1:1)
    QByteArray frameData = jpegData;
    if (frameData.size() >= 18
        && static_cast<quint8>(frameData[0]) == 0xFF
        && static_cast<quint8>(frameData[1]) == 0xD8
        && static_cast<quint8>(frameData[2]) == 0xFF
        && static_cast<quint8>(frameData[3]) == 0xE0
        && frameData.mid(6, 5) == QByteArray("JFIF\0", 5)
        && frameData.at(13) == '\0') {
        if (frameData[14] != frameData[16] || frameData[15] != frameData[17]) {
            frameData[14] = 0x00;
            frameData[15] = 0x01;
            frameData[16] = 0x00;
            frameData[17] = 0x01;
        }
    }

    const quint32 sz = static_cast<quint32>(frameData.size());
    IndexEntry entry;
    std::memcpy(entry.fcc, "00dc", 4);
    entry.offset = static_cast<quint32>(chunkStart - m_moviListTypePos);
    entry.size = sz;
    m_index.append(entry);
    ++m_videoFrames;

    if (sz > m_maxVideoFrameSize) {
        m_maxVideoFrameSize = sz;
    }

    writeFourCC("00dc");
    writeU32(sz);
    m_file.write(frameData);
    if (sz & 1u) {
        char pad = 0;
        m_file.write(&pad, 1);
    }
    return true;
}

/**
 * @brief 在已持有互斥锁的前提下写入单个 "01wb" PCM 音频块并登记索引
 * @param pcmChunk 待写入的 PCM 字节块
 * @return 写入成功返回 true，超过 2GB 文件上限返回 false
 * @note 内部辅助函数，奇数长度自动补 1 字节零对齐
 */
bool AviMjpegWriter::writeAudioChunkLocked(const QByteArray &pcmChunk)
{
    if (pcmChunk.isEmpty()) return true;
    const qint64 chunkStart = m_file.pos();
    if (chunkStart > 2000000000LL) {
        return false;
    }

    const quint32 sz = static_cast<quint32>(pcmChunk.size());
    IndexEntry entry;
    std::memcpy(entry.fcc, "01wb", 4);
    entry.offset = static_cast<quint32>(chunkStart - m_moviListTypePos);
    entry.size = sz;
    m_index.append(entry);

    m_audioTotalBytes += sz;
    if (sz > m_maxAudioChunkSize) {
        m_maxAudioChunkSize = sz;
    }

    writeFourCC("01wb");
    writeU32(sz);
    m_file.write(pcmChunk);
    if (sz & 1u) {
        char pad = 0;
        m_file.write(&pad, 1);
    }
    return true;
}

/**
 * @brief 追加写入一段 16-bit LE PCM 音频数据到 "01wb" 音轨
 * @param pcm16 标准 16-bit 小端有符号 PCM 字节流
 * @return 写入成功返回 true，文件未打开或超上限返回 false
 * @note 若录制中途才开启音频或音频暂停后再恢复，自动补写对应时长的静音帧保持音画同步
 */
bool AviMjpegWriter::writeAudioPcm(const QByteArray &pcm16)
{
    QMutexLocker locker(&m_mutex);
    if (!m_file.isOpen() || pcm16.isEmpty()) {
        return false;
    }

    const int blockAlign = qMax(1, (m_audioChannels * m_audioBits) / 8);
    const quint64 bytesPerSec = static_cast<quint64>(m_audioSampleRate) * static_cast<quint64>(blockAlign);

    // 若音轨时间显著落后于当前录制时间 (> 350ms，如中途开音频或中途暂停后恢复)，自动补齐静音保持音画同步
    if (m_timer.isValid() && bytesPerSec > 0) {
        const qint64 elapsed = m_timer.elapsed();
        if (elapsed > 0) {
            const quint64 expectedEnd = (static_cast<quint64>(elapsed) * bytesPerSec) / 1000ULL;
            const quint64 targetBeforeChunk = (expectedEnd > static_cast<quint64>(pcm16.size()))
                                                  ? (expectedEnd - static_cast<quint64>(pcm16.size()))
                                                  : 0ULL;
            const quint64 gapThreshold = (bytesPerSec * 350ULL) / 1000ULL;
            if (targetBeforeChunk > m_audioTotalBytes + gapThreshold) {
                quint64 silenceBytes = targetBeforeChunk - m_audioTotalBytes;
                silenceBytes = (silenceBytes / static_cast<quint64>(blockAlign)) * static_cast<quint64>(blockAlign);
                // 分块写入静音，避免单块过大
                const quint64 maxSilenceChunk = qMax<quint64>(static_cast<quint64>(blockAlign), bytesPerSec / 2ULL);
                while (silenceBytes > 0) {
                    const quint64 step = qMin(silenceBytes, maxSilenceChunk);
                    QByteArray silence(static_cast<int>(step), '\0');
                    if (!writeAudioChunkLocked(silence)) {
                        return false;
                    }
                    silenceBytes -= step;
                }
            }
        }
    }

    return writeAudioChunkLocked(pcm16);
}

/**
 * @brief 写入 idx1 索引表并回填全部 AVI 头部元数据（支持单流与双流自适应）
 * @param 无
 * @return 无
 * @note 存在音轨时自动以音轨实际时长或计时器计算视频 FPS，确保全程音画同步；无音轨时将预留槽改写为 JUNK
 */
void AviMjpegWriter::patchHeaders()
{
    const qint64 moviEndPos = m_file.pos();
    const bool hasAudio = (m_audioTotalBytes > 0);
    const quint32 totalIdxEntries = static_cast<quint32>(m_index.size());

    writeFourCC("idx1");
    writeU32(totalIdxEntries * 16u);
    for (const IndexEntry &e : m_index) {
        writeFourCC(e.fcc);
        writeU32(0x10u);
        writeU32(e.offset);
        writeU32(e.size);
    }

    const qint64 totalFileSize = m_file.pos();

    const quint16 blockAlign = static_cast<quint16>(qMax(1, (m_audioChannels * m_audioBits) / 8));
    const quint32 avgBytesPerSec = static_cast<quint32>(m_audioSampleRate) * blockAlign;
    const quint32 totalAudioSamples = static_cast<quint32>(m_audioTotalBytes / blockAlign);

    double durationSecs = 0.0;
    if (m_timer.isValid()) {
        durationSecs = m_timer.elapsed() / 1000.0;
    }
    if (hasAudio && m_audioSampleRate > 0) {
        const double audioSecs = static_cast<double>(totalAudioSamples) / static_cast<double>(m_audioSampleRate);
        if (audioSecs > 0.2) {
            // 若音轨与计时时长接近，以音轨精确时长校准视频 FPS，彻底消除音画漂移
            if (durationSecs <= 0.2 || std::fabs(audioSecs - durationSecs) < 1.5) {
                durationSecs = audioSecs;
            }
        }
    }

    double fps = m_defaultFps;
    if (m_videoFrames >= 2 && durationSecs > 0.2) {
        fps = static_cast<double>(m_videoFrames) / durationSecs;
        if (fps < 1.0) fps = 1.0;
        if (fps > 60.0) fps = 60.0;
    }

    const quint32 usPerFrame = static_cast<quint32>(std::llround(1000000.0 / fps));
    const quint32 scale = 1000u;
    const quint32 rate = static_cast<quint32>(std::llround(fps * scale));
    const quint32 suggestedVidBuf = (m_maxVideoFrameSize > 0)
                                        ? m_maxVideoFrameSize
                                        : static_cast<quint32>(m_width * m_height);
    const quint32 maxBytesPerSec = static_cast<quint32>(std::llround(suggestedVidBuf * fps))
                                 + (hasAudio ? avgBytesPerSec : 0u);

    m_file.seek(m_riffSizePos);
    writeU32(static_cast<quint32>(totalFileSize - 8));

    // avih (56B)
    m_file.seek(m_avihDataPos);
    writeU32(usPerFrame);
    writeU32(maxBytesPerSec);
    writeU32(0);
    writeU32(0x10u | 0x100u); // AVIF_HASINDEX | AVIF_ISINTERLEAVED
    writeU32(m_videoFrames);
    writeU32(0);
    writeU32(hasAudio ? 2u : 1u);
    writeU32(suggestedVidBuf);
    writeU32(static_cast<quint32>(m_width));
    writeU32(static_cast<quint32>(m_height));
    writeU32(0); writeU32(0); writeU32(0); writeU32(0);

    // Stream 0: Video strh (56B)
    m_file.seek(m_strhDataPos);
    writeFourCC("vids");
    writeFourCC("MJPG");
    writeU32(0);
    writeU16(0);
    writeU16(0);
    writeU32(0);
    writeU32(scale);
    writeU32(rate);
    writeU32(0);
    writeU32(m_videoFrames);
    writeU32(suggestedVidBuf);
    writeU32(0xFFFFFFFFu);
    writeU32(0);
    writeI16(0); writeI16(0);
    writeI16(static_cast<qint16>(m_width));
    writeI16(static_cast<qint16>(m_height));

    // Stream 0: Video strf (40B BITMAPINFOHEADER)
    m_file.seek(m_strfDataPos);
    writeU32(40);
    writeI32(m_width);
    writeI32(m_height);
    writeU16(1);
    writeU16(24);
    writeFourCC("MJPG");
    writeU32(static_cast<quint32>(m_width * m_height * 3));
    writeI32(0); writeI32(0);
    writeU32(0); writeU32(0);

    // Stream 1: Audio LIST strl (102B) 或无音频时改写为 102B JUNK 块
    m_file.seek(m_audioStrlPos);
    if (hasAudio) {
        writeFourCC("LIST");
        writeU32(94); // 4("strl") + 64(strh) + 26(strf)
        writeFourCC("strl");

        writeFourCC("strh");
        writeU32(56);
        writeFourCC("auds");
        writeU32(0); // fccHandler = 0 for PCM
        writeU32(0);
        writeU16(0);
        writeU16(0);
        writeU32(0);
        writeU32(blockAlign);               // dwScale
        writeU32(avgBytesPerSec);           // dwRate (dwRate/dwScale == sampleRate)
        writeU32(0);                        // dwStart
        writeU32(totalAudioSamples);        // dwLength (in samples)
        writeU32(m_maxAudioChunkSize > 0 ? m_maxAudioChunkSize : avgBytesPerSec);
        writeU32(0xFFFFFFFFu);              // dwQuality
        writeU32(blockAlign);               // dwSampleSize
        writeI16(0); writeI16(0); writeI16(0); writeI16(0);

        writeFourCC("strf");
        writeU32(18);                       // WAVEFORMATEX (18 bytes)
        writeU16(0x0001u);                  // wFormatTag = WAVE_FORMAT_PCM
        writeU16(static_cast<quint16>(m_audioChannels));
        writeU32(static_cast<quint32>(m_audioSampleRate));
        writeU32(avgBytesPerSec);
        writeU16(blockAlign);
        writeU16(static_cast<quint16>(m_audioBits));
        writeU16(0);                        // cbSize
    } else {
        writeFourCC("JUNK");
        writeU32(94);
        const QByteArray pad(94, '\0');
        m_file.write(pad);
    }

    m_file.seek(m_moviSizePos);
    writeU32(static_cast<quint32>(moviEndPos - m_moviListTypePos));
}

/**
 * @brief 封装完成并关闭当前 AVI 文件
 * @param 无
 * @return 无
 * @note 若文件未打开则直接返回
 */
void AviMjpegWriter::close()
{
    QMutexLocker locker(&m_mutex);
    if (!m_file.isOpen()) {
        return;
    }
    patchHeaders();
    m_file.flush();
    m_file.close();
}

/**
 * @brief 查询写入器当前是否已打开
 * @param 无
 * @return 已打开返回 true，否则返回 false
 * @note 加锁读取 QFile 状态
 */
bool AviMjpegWriter::isOpen() const
{
    QMutexLocker locker(&m_mutex);
    return m_file.isOpen();
}

/**
 * @brief 获取当前已写入的视频帧总数
 * @param 无
 * @return 视频帧数量
 * @note 加锁读取视频帧计数器
 */
quint32 AviMjpegWriter::frameCount() const
{
    QMutexLocker locker(&m_mutex);
    return m_videoFrames;
}

/**
 * @brief 获取当前已写入的音频总字节数
 * @param 无
 * @return 音频字节总数
 * @note 用于判断是否包含有效音轨
 */
quint64 AviMjpegWriter::audioBytes() const
{
    QMutexLocker locker(&m_mutex);
    return m_audioTotalBytes;
}

/**
 * @brief 获取本次录制的已持续时间
 * @param 无
 * @return 耗时毫秒数，未开始时返回 0
 * @note 加锁读取内部 QElapsedTimer
 */
qint64 AviMjpegWriter::elapsedMs() const
{
    QMutexLocker locker(&m_mutex);
    return m_timer.isValid() ? m_timer.elapsed() : 0;
}

/**
 * @brief 获取当前 AVI 输出文件路径
 * @param 无
 * @return 输出文件完整路径
 * @note 加锁返回文件路径副本
 */
QString AviMjpegWriter::filePath() const
{
    QMutexLocker locker(&m_mutex);
    return m_filePath;
}
