#include "GzipInflate.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {

static constexpr int MAX_BITS   = 15;
static constexpr int MAX_LCODES = 286;
static constexpr int MAX_DCODES = 30;
static constexpr int MAX_CODES  = MAX_LCODES + MAX_DCODES;
static constexpr int FIX_LCODES = 288;
static constexpr int MAX_OUT_BYTES = 4 * 1024 * 1024; // 4 MB 解压大小保护上限

struct BitReader {
    const uint8_t *data = nullptr;
    int len = 0;
    int pos = 0;
    uint32_t bitBuf = 0;
    int bitCnt = 0;

    /**
     * @brief 从压缩比特流中按低位优先 (LSB) 读取指定位数
     * @param n 需要读取的比特数（0~24）
     * @param out 输出读取到的无符号整数值
     * @return 数据充足读取成功返回 true，流提前结束返回 false
     * @note RFC 1951 DEFLATE 规范采用小端比特序读取
     */
    bool readBits(int n, uint32_t &out)
    {
        while (bitCnt < n) {
            if (pos >= len) return false;
            bitBuf |= static_cast<uint32_t>(data[pos++]) << bitCnt;
            bitCnt += 8;
        }
        out = bitBuf & ((1u << n) - 1u);
        bitBuf >>= n;
        bitCnt -= n;
        return true;
    }

    /**
     * @brief 丢弃当前字节内剩余未读比特以对齐到下一个字节边界
     * @param 无
     * @return 无
     * @note 用于解析未压缩存储块 (btype=0) 前的字节对齐
     */
    void alignToByte()
    {
        bitBuf = 0;
        bitCnt = 0;
    }
};

struct HuffTree {
    uint16_t count[MAX_BITS + 1];
    uint16_t symbol[FIX_LCODES];

    /**
     * @brief 根据各符号的码长数组构建规范霍夫曼解码表
     * @param lengths 各符号对应的编码长度数组
     * @param numSyms 符号总数
     * @return 码表合法构建成功返回 true，码长超限或过满返回 false
     * @note 允许全 0 码长（例如未使用的距离树）
     */
    bool build(const uint8_t *lengths, int numSyms)
    {
        std::memset(count, 0, sizeof(count));
        for (int i = 0; i < numSyms; ++i) {
            if (lengths[i] > MAX_BITS) return false;
            count[lengths[i]]++;
        }
        if (count[0] == numSyms) {
            return true;
        }

        int left = 1;
        for (int len = 1; len <= MAX_BITS; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }

        uint16_t offs[MAX_BITS + 1];
        offs[1] = 0;
        for (int len = 1; len < MAX_BITS; ++len) {
            offs[len + 1] = static_cast<uint16_t>(offs[len] + count[len]);
        }

        for (int sym = 0; sym < numSyms; ++sym) {
            if (lengths[sym] != 0) {
                symbol[offs[lengths[sym]]++] = static_cast<uint16_t>(sym);
            }
        }
        return true;
    }

    /**
     * @brief 从比特流中逐位解码一个霍夫曼符号
     * @param br 比特流读取器引用
     * @param outSym 输出解码出的符号编号
     * @return 成功匹配符号返回 true，流结束或无有效匹配返回 false
     * @note 采用规范霍夫曼树的紧凑线性查表法
     */
    bool decode(BitReader &br, int &outSym) const
    {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= MAX_BITS; ++len) {
            uint32_t bit = 0;
            if (!br.readBits(1, bit)) return false;
            code |= static_cast<int>(bit);
            int cnt = count[len];
            if (code - cnt < first) {
                outSym = symbol[index + (code - first)];
                return true;
            }
            index += cnt;
            first += cnt;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

/**
 * @brief 解码单个霍夫曼压缩数据块（固定或动态霍夫曼块）
 * @param br 比特流读取器引用
 * @param litLenTree 字面量/长度霍夫曼树
 * @param distTree 回溯距离霍夫曼树
 * @param out 追加输出解压数据的缓冲区
 * @return 成功解码至块结束符 (256) 返回 true，遇到异常返回 false
 * @note 内部处理 LZ77 滑动窗口重叠复制与最大输出字节限制
 */
static bool decodeBlock(BitReader &br, const HuffTree &litLenTree, const HuffTree &distTree, QByteArray &out)
{
    static const uint16_t LEN_BASE[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t LEN_EXTRA[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t DIST_BASE[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
        8193, 12289, 16385, 24577
    };
    static const uint8_t DIST_EXTRA[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    while (true) {
        int sym = 0;
        if (!litLenTree.decode(br, sym)) return false;

        if (sym < 256) {
            if (out.size() >= MAX_OUT_BYTES) return false;
            out.append(static_cast<char>(sym));
        } else if (sym == 256) {
            return true;
        } else {
            int lenIdx = sym - 257;
            if (lenIdx < 0 || lenIdx >= 29) return false;
            uint32_t extra = 0;
            if (LEN_EXTRA[lenIdx] > 0 && !br.readBits(LEN_EXTRA[lenIdx], extra)) return false;
            int length = LEN_BASE[lenIdx] + static_cast<int>(extra);

            int distSym = 0;
            if (!distTree.decode(br, distSym)) return false;
            if (distSym < 0 || distSym >= 30) return false;
            uint32_t distExtra = 0;
            if (DIST_EXTRA[distSym] > 0 && !br.readBits(DIST_EXTRA[distSym], distExtra)) return false;
            int dist = DIST_BASE[distSym] + static_cast<int>(distExtra);

            if (dist <= 0 || dist > out.size()) return false;
            if (out.size() + length > MAX_OUT_BYTES) return false;

            for (int i = 0; i < length; ++i) {
                char ch = out.at(out.size() - dist);
                out.append(ch);
            }
        }
    }
}

/**
 * @brief 计算标准 IEEE 802.3 CRC32 校验值
 * @param data 待校验数据指针
 * @param len 数据字节长度
 * @return 32 位 CRC 校验值
 * @note 用于验证 GZIP 尾部 4 字节 CRC32 完整性
 */
static uint32_t crc32Ieee(const uint8_t *data, int len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

} // namespace

/**
 * @brief 解压原始 DEFLATE (RFC 1951) 压缩流
 * @param src 压缩数据起始指针
 * @param srcLen 压缩数据字节长度
 * @param outData 输出解压后的原始数据
 * @return 解压成功返回 true，失败返回 false
 * @note 循环解析所有数据块直至遇到 BFINAL=1 的末块
 */
bool GzipInflate::inflateRaw(const unsigned char *src, int srcLen, QByteArray &outData)
{
    outData.clear();
    if (!src || srcLen <= 0) return false;

    BitReader br;
    br.data = src;
    br.len = srcLen;

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.readBits(1, bfinal) || !br.readBits(2, btype)) {
            return false;
        }

        if (btype == 0) {
            br.alignToByte();
            if (br.pos + 4 > br.len) return false;
            uint16_t len  = static_cast<uint16_t>(br.data[br.pos] | (br.data[br.pos + 1] << 8));
            uint16_t nlen = static_cast<uint16_t>(br.data[br.pos + 2] | (br.data[br.pos + 3] << 8));
            br.pos += 4;
            if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen) return false;
            if (br.pos + len > br.len) return false;
            if (outData.size() + len > MAX_OUT_BYTES) return false;
            outData.append(reinterpret_cast<const char *>(br.data + br.pos), len);
            br.pos += len;
        } else if (btype == 1) {
            uint8_t litLens[FIX_LCODES];
            for (int i = 0; i <= 143; ++i) litLens[i] = 8;
            for (int i = 144; i <= 255; ++i) litLens[i] = 9;
            for (int i = 256; i <= 279; ++i) litLens[i] = 7;
            for (int i = 280; i <= 287; ++i) litLens[i] = 8;

            uint8_t distLens[MAX_DCODES];
            for (int i = 0; i < MAX_DCODES; ++i) distLens[i] = 5;

            HuffTree litTree, distTree;
            if (!litTree.build(litLens, FIX_LCODES) || !distTree.build(distLens, MAX_DCODES)) {
                return false;
            }
            if (!decodeBlock(br, litTree, distTree, outData)) return false;
        } else if (btype == 2) {
            static const uint8_t CL_ORDER[19] = {
                16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
            };
            uint32_t hlit = 0, hdist = 0, hclen = 0;
            if (!br.readBits(5, hlit) || !br.readBits(5, hdist) || !br.readBits(4, hclen)) {
                return false;
            }
            const int nlit  = static_cast<int>(hlit) + 257;
            const int ndist = static_cast<int>(hdist) + 1;
            const int nclen = static_cast<int>(hclen) + 4;
            if (nlit > MAX_LCODES || ndist > MAX_DCODES) return false;

            uint8_t clLens[19];
            std::memset(clLens, 0, sizeof(clLens));
            for (int i = 0; i < nclen; ++i) {
                uint32_t v = 0;
                if (!br.readBits(3, v)) return false;
                clLens[CL_ORDER[i]] = static_cast<uint8_t>(v);
            }

            HuffTree clTree;
            if (!clTree.build(clLens, 19)) return false;

            uint8_t lengths[MAX_CODES];
            std::memset(lengths, 0, sizeof(lengths));
            int total = nlit + ndist;
            int idx = 0;
            while (idx < total) {
                int sym = 0;
                if (!clTree.decode(br, sym)) return false;
                if (sym < 16) {
                    lengths[idx++] = static_cast<uint8_t>(sym);
                } else {
                    uint8_t repVal = 0;
                    uint32_t extra = 0;
                    int repCnt = 0;
                    if (sym == 16) {
                        if (idx == 0) return false;
                        repVal = lengths[idx - 1];
                        if (!br.readBits(2, extra)) return false;
                        repCnt = 3 + static_cast<int>(extra);
                    } else if (sym == 17) {
                        if (!br.readBits(3, extra)) return false;
                        repCnt = 3 + static_cast<int>(extra);
                    } else if (sym == 18) {
                        if (!br.readBits(7, extra)) return false;
                        repCnt = 11 + static_cast<int>(extra);
                    } else {
                        return false;
                    }
                    if (idx + repCnt > total) return false;
                    for (int k = 0; k < repCnt; ++k) {
                        lengths[idx++] = repVal;
                    }
                }
            }

            HuffTree litTree, distTree;
            if (!litTree.build(lengths, nlit) || !distTree.build(lengths + nlit, ndist)) {
                return false;
            }
            if (!decodeBlock(br, litTree, distTree, outData)) return false;
        } else {
            return false;
        }
    } while (!bfinal);

    return true;
}

/**
 * @brief 解压标准 GZIP (RFC 1952 + RFC 1951 DEFLATE) 数据流
 * @param gzipData 原始 GZIP 压缩字节数组
 * @param outData 输出解压后的原始数据
 * @param outFileName 可选输出参数，提取 GZIP 头部的原始文件名
 * @return 解压且 CRC32/ISIZE 校验通过返回 true，否则返回 false
 * @note 自动解析跳过 FEXTRA/FNAME/FCOMMENT/FHCRC 等可选头字段
 */
bool GzipInflate::decompress(const QByteArray &gzipData, QByteArray &outData, QString *outFileName)
{
    outData.clear();
    if (outFileName) outFileName->clear();
    if (gzipData.size() < 18) return false;

    const auto *d = reinterpret_cast<const uint8_t *>(gzipData.constData());
    const int n = gzipData.size();
    if (d[0] != 0x1Fu || d[1] != 0x8Bu || d[2] != 0x08u) {
        return false;
    }

    const uint8_t flg = d[3];
    int pos = 10;

    if (flg & 0x04u) {
        if (pos + 2 > n) return false;
        int xlen = d[pos] | (d[pos + 1] << 8);
        pos += 2 + xlen;
        if (pos > n) return false;
    }
    if (flg & 0x08u) {
        int start = pos;
        while (pos < n && d[pos] != 0) ++pos;
        if (pos >= n) return false;
        if (outFileName) {
            *outFileName = QString::fromUtf8(reinterpret_cast<const char *>(d + start), pos - start);
        }
        ++pos;
    }
    if (flg & 0x10u) {
        while (pos < n && d[pos] != 0) ++pos;
        if (pos >= n) return false;
        ++pos;
    }
    if (flg & 0x02u) {
        pos += 2;
        if (pos > n) return false;
    }

    if (pos >= n - 8) return false;

    if (!inflateRaw(d + pos, n - pos - 8, outData)) {
        outData.clear();
        return false;
    }

    const uint32_t expectedCrc = static_cast<uint32_t>(d[n - 8])
                               | (static_cast<uint32_t>(d[n - 7]) << 8)
                               | (static_cast<uint32_t>(d[n - 6]) << 16)
                               | (static_cast<uint32_t>(d[n - 5]) << 24);
    const uint32_t expectedSize = static_cast<uint32_t>(d[n - 4])
                                | (static_cast<uint32_t>(d[n - 3]) << 8)
                                | (static_cast<uint32_t>(d[n - 2]) << 16)
                                | (static_cast<uint32_t>(d[n - 1]) << 24);

    const uint32_t actualCrc = crc32Ieee(reinterpret_cast<const uint8_t *>(outData.constData()), outData.size());
    if (actualCrc != expectedCrc || (static_cast<uint32_t>(outData.size()) != expectedSize)) {
        outData.clear();
        return false;
    }
    return true;
}
