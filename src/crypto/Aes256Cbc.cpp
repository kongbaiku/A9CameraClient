#include "Aes256Cbc.h"
#include <cstring>

namespace {

static const uint8_t SBOX[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const uint8_t INV_SBOX[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static const uint8_t RCON[11] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
};

/**
 * @brief 计算有限域 GF(2^8) 中元素乘以 2 的结果
 * @param x 待计算的字节元素
 * @return 乘以 2 并模不可约多项式 0x11B 后的字节结果
 * @note AES 列混合运算基础辅助函数
 */
inline uint8_t xtime(uint8_t x)
{
    return static_cast<uint8_t>((x << 1) ^ ((x & 0x80) ? 0x1b : 0x00));
}

/**
 * @brief 计算有限域 GF(2^8) 中两个字节元素的乘法
 * @param a 被乘数
 * @param b 乘数
 * @return 有限域乘法结果字节
 * @note 用于 AES 解密阶段的逆列混合 (invMixColumns) 运算
 */
inline uint8_t mul(uint8_t a, uint8_t b)
{
    uint8_t res = 0;
    while (b) {
        if (b & 1) res ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return res;
}

/**
 * @brief 执行 AES 轮密钥加 (AddRoundKey) 变换
 * @param state 16 字节状态矩阵
 * @param rk 当前轮的 16 字节轮密钥指针
 * @return 无
 * @note 将状态矩阵与轮密钥逐字节异或
 */
inline void addRoundKey(uint8_t state[16], const uint8_t *rk)
{
    for (int i = 0; i < 16; ++i) {
        state[i] ^= rk[i];
    }
}

/**
 * @brief 执行 AES 字节代换 (SubBytes) 变换
 * @param state 16 字节状态矩阵
 * @return 无
 * @note 使用正向 S 盒查找表替换状态矩阵中的每个字节
 */
inline void subBytes(uint8_t state[16])
{
    for (int i = 0; i < 16; ++i) {
        state[i] = SBOX[state[i]];
    }
}

/**
 * @brief 执行 AES 逆字节代换 (InvSubBytes) 变换
 * @param state 16 字节状态矩阵
 * @return 无
 * @note 使用逆向 S 盒查找表还原状态矩阵中的每个字节
 */
inline void invSubBytes(uint8_t state[16])
{
    for (int i = 0; i < 16; ++i) {
        state[i] = INV_SBOX[state[i]];
    }
}

/**
 * @brief 执行 AES 行移位 (ShiftRows) 变换
 * @param s 16 字节列优先状态矩阵
 * @return 无
 * @note 第 0~3 行分别循环左移 0、1、2、3 个字节
 */
inline void shiftRows(uint8_t s[16])
{
    uint8_t t;
    t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
}

/**
 * @brief 执行 AES 逆行移位 (InvShiftRows) 变换
 * @param s 16 字节列优先状态矩阵
 * @return 无
 * @note 第 0~3 行分别循环右移 0、1、2、3 个字节
 */
inline void invShiftRows(uint8_t s[16])
{
    uint8_t t;
    t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
}

/**
 * @brief 执行 AES 列混合 (MixColumns) 变换
 * @param s 16 字节列优先状态矩阵
 * @return 无
 * @note 对状态矩阵的 4 列分别进行有限域线性扩散变换
 */
inline void mixColumns(uint8_t s[16])
{
    for (int c = 0; c < 4; ++c) {
        int i = c * 4;
        uint8_t a0 = s[i], a1 = s[i + 1], a2 = s[i + 2], a3 = s[i + 3];
        uint8_t t = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);
        s[i + 0] ^= static_cast<uint8_t>(t ^ xtime(static_cast<uint8_t>(a0 ^ a1)));
        s[i + 1] ^= static_cast<uint8_t>(t ^ xtime(static_cast<uint8_t>(a1 ^ a2)));
        s[i + 2] ^= static_cast<uint8_t>(t ^ xtime(static_cast<uint8_t>(a2 ^ a3)));
        s[i + 3] ^= static_cast<uint8_t>(t ^ xtime(static_cast<uint8_t>(a3 ^ a0)));
    }
}

/**
 * @brief 执行 AES 逆列混合 (InvMixColumns) 变换
 * @param s 16 字节列优先状态矩阵
 * @return 无
 * @note 对状态矩阵的 4 列分别乘以逆列混合矩阵以还原原始列数据
 */
inline void invMixColumns(uint8_t s[16])
{
    for (int c = 0; c < 4; ++c) {
        int i = c * 4;
        uint8_t a0 = s[i], a1 = s[i + 1], a2 = s[i + 2], a3 = s[i + 3];
        s[i + 0] = static_cast<uint8_t>(mul(a0, 0x0e) ^ mul(a1, 0x0b) ^ mul(a2, 0x0d) ^ mul(a3, 0x09));
        s[i + 1] = static_cast<uint8_t>(mul(a0, 0x09) ^ mul(a1, 0x0e) ^ mul(a2, 0x0b) ^ mul(a3, 0x0d));
        s[i + 2] = static_cast<uint8_t>(mul(a0, 0x0d) ^ mul(a1, 0x09) ^ mul(a2, 0x0e) ^ mul(a3, 0x0b));
        s[i + 3] = static_cast<uint8_t>(mul(a0, 0x0b) ^ mul(a1, 0x0d) ^ mul(a2, 0x09) ^ mul(a3, 0x0e));
    }
}

} // namespace

/**
 * @brief 将 32 字节主密钥扩展为 AES-256 所需的 240 字节轮密钥
 * @param key 32 字节原始密钥
 * @param roundKeys 输出 240 字节（15 组 16 字节）轮密钥数组
 * @return 无
 * @note 遵循 FIPS-197 标准 AES-256 密钥编排算法
 */
void Aes256Cbc::keyExpansion(const uint8_t key[KEY_SIZE], uint8_t roundKeys[240])
{
    std::memcpy(roundKeys, key, 32);
    int bytesGenerated = 32;
    int rconIter = 1;
    uint8_t temp[4];

    while (bytesGenerated < 240) {
        std::memcpy(temp, roundKeys + bytesGenerated - 4, 4);
        if (bytesGenerated % 32 == 0) {
            uint8_t t = temp[0];
            temp[0] = static_cast<uint8_t>(SBOX[temp[1]] ^ RCON[rconIter++]);
            temp[1] = SBOX[temp[2]];
            temp[2] = SBOX[temp[3]];
            temp[3] = SBOX[t];
        } else if (bytesGenerated % 32 == 16) {
            for (int i = 0; i < 4; ++i) {
                temp[i] = SBOX[temp[i]];
            }
        }
        for (int i = 0; i < 4; ++i) {
            roundKeys[bytesGenerated] = static_cast<uint8_t>(roundKeys[bytesGenerated - 32] ^ temp[i]);
            ++bytesGenerated;
        }
    }
}

/**
 * @brief 对单个 16 字节数据块执行 AES-256 加密
 * @param in 输入 16 字节明文块
 * @param out 输出 16 字节密文块
 * @param roundKeys 已扩展的 240 字节轮密钥
 * @return 无
 * @note 末轮（第 14 轮）省略列混合操作
 */
void Aes256Cbc::encryptBlock(const uint8_t in[16], uint8_t out[16], const uint8_t roundKeys[240])
{
    uint8_t state[16];
    std::memcpy(state, in, 16);
    addRoundKey(state, roundKeys);
    for (int round = 1; round < 14; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys + round * 16);
    }
    subBytes(state);
    shiftRows(state);
    addRoundKey(state, roundKeys + 14 * 16);
    std::memcpy(out, state, 16);
}

/**
 * @brief 对单个 16 字节数据块执行 AES-256 解密
 * @param in 输入 16 字节密文块
 * @param out 输出 16 字节明文块
 * @param roundKeys 已扩展的 240 字节轮密钥
 * @return 无
 * @note 逆向执行 14 轮变换，最终轮省略逆列混合
 */
void Aes256Cbc::decryptBlock(const uint8_t in[16], uint8_t out[16], const uint8_t roundKeys[240])
{
    uint8_t state[16];
    std::memcpy(state, in, 16);
    addRoundKey(state, roundKeys + 14 * 16);
    for (int round = 13; round >= 1; --round) {
        invShiftRows(state);
        invSubBytes(state);
        addRoundKey(state, roundKeys + round * 16);
        invMixColumns(state);
    }
    invShiftRows(state);
    invSubBytes(state);
    addRoundKey(state, roundKeys);
    std::memcpy(out, state, 16);
}

/**
 * @brief 执行无填充的原始 AES-256-CBC 加密
 * @param key 32 字节加密密钥
 * @param iv 16 字节初始化向量
 * @param in 待加密明文数据指针
 * @param len 明文长度（必须为 16 字节的整数倍）
 * @param out 输出密文缓冲区
 * @return 成功返回 true，长度未按 16 字节对齐时返回 false
 * @note 按 CBC 模式链式异或前一块密文后逐块加密
 */
bool Aes256Cbc::encryptRaw(const uint8_t key[KEY_SIZE],
                           const uint8_t iv[BLOCK_SIZE],
                           const uint8_t *in,
                           size_t len,
                           std::vector<uint8_t> &out)
{
    if ((len % BLOCK_SIZE) != 0) {
        return false;
    }
    uint8_t rk[240];
    keyExpansion(key, rk);

    out.resize(len);
    uint8_t prev[BLOCK_SIZE];
    std::memcpy(prev, iv, BLOCK_SIZE);

    uint8_t block[BLOCK_SIZE];
    for (size_t off = 0; off < len; off += BLOCK_SIZE) {
        for (size_t i = 0; i < BLOCK_SIZE; ++i) {
            block[i] = static_cast<uint8_t>(in[off + i] ^ prev[i]);
        }
        encryptBlock(block, out.data() + off, rk);
        std::memcpy(prev, out.data() + off, BLOCK_SIZE);
    }
    return true;
}

/**
 * @brief 执行无填充的原始 AES-256-CBC 解密
 * @param key 32 字节解密密钥
 * @param iv 16 字节初始化向量
 * @param in 待解密密文数据指针
 * @param len 密文长度（必须为 16 字节的整数倍）
 * @param out 输出明文缓冲区
 * @return 成功返回 true，长度未按 16 字节对齐时返回 false
 * @note 解密每块后与前一块密文（首块与 IV）异或得到原始明文
 */
bool Aes256Cbc::decryptRaw(const uint8_t key[KEY_SIZE],
                           const uint8_t iv[BLOCK_SIZE],
                           const uint8_t *in,
                           size_t len,
                           std::vector<uint8_t> &out)
{
    if ((len % BLOCK_SIZE) != 0) {
        return false;
    }
    uint8_t rk[240];
    keyExpansion(key, rk);

    out.resize(len);
    uint8_t prev[BLOCK_SIZE];
    std::memcpy(prev, iv, BLOCK_SIZE);

    uint8_t block[BLOCK_SIZE];
    for (size_t off = 0; off < len; off += BLOCK_SIZE) {
        decryptBlock(in + off, block, rk);
        for (size_t i = 0; i < BLOCK_SIZE; ++i) {
            out[off + i] = static_cast<uint8_t>(block[i] ^ prev[i]);
        }
        std::memcpy(prev, in + off, BLOCK_SIZE);
    }
    return true;
}

/**
 * @brief 执行带 PKCS#7 填充的 AES-256-CBC 加密
 * @param key 32 字节加密密钥
 * @param iv 16 字节初始化向量
 * @param in 待加密明文数据指针
 * @param len 明文长度
 * @param out 输出密文缓冲区
 * @return 加密成功返回 true，失败返回 false
 * @note 即使输入长度为 16 字节倍数也会追加一整块 16 个 0x10 填充字节
 */
bool Aes256Cbc::encryptPkcs7(const uint8_t key[KEY_SIZE],
                             const uint8_t iv[BLOCK_SIZE],
                             const uint8_t *in,
                             size_t len,
                             std::vector<uint8_t> &out)
{
    uint8_t pad = static_cast<uint8_t>(BLOCK_SIZE - (len % BLOCK_SIZE));
    std::vector<uint8_t> padded(len + pad);
    if (len > 0 && in) {
        std::memcpy(padded.data(), in, len);
    }
    std::memset(padded.data() + len, pad, pad);
    return encryptRaw(key, iv, padded.data(), padded.size(), out);
}

/**
 * @brief 执行带 PKCS#7 去填充校验的 AES-256-CBC 解密
 * @param key 32 字节解密密钥
 * @param iv 16 字节初始化向量
 * @param in 待解密密文数据指针
 * @param len 密文长度（必须为非零的 16 字节整数倍）
 * @param out 输出去除填充后的明文缓冲区
 * @return 解密且填充合法返回 true，否则返回 false
 * @note 严格检查末尾全部 pad 字节均等于 pad 值，避免误解密脏数据
 */
bool Aes256Cbc::decryptPkcs7(const uint8_t key[KEY_SIZE],
                             const uint8_t iv[BLOCK_SIZE],
                             const uint8_t *in,
                             size_t len,
                             std::vector<uint8_t> &out)
{
    if (len == 0 || (len % BLOCK_SIZE) != 0) {
        return false;
    }
    std::vector<uint8_t> raw;
    if (!decryptRaw(key, iv, in, len, raw) || raw.empty()) {
        return false;
    }
    uint8_t pad = raw.back();
    if (pad == 0 || pad > BLOCK_SIZE || pad > raw.size()) {
        return false;
    }
    for (size_t i = raw.size() - pad; i < raw.size(); ++i) {
        if (raw[i] != pad) {
            return false;
        }
    }
    raw.resize(raw.size() - pad);
    out.swap(raw);
    return true;
}
