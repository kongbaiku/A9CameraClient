#ifndef AES256CBC_H
#define AES256CBC_H

#include <cstddef>
#include <cstdint>
#include <vector>

class Aes256Cbc
{
public:
    // 32 字节加密密钥
    static constexpr size_t KEY_SIZE   = 32;

    // 16 字节初始化向量
    static constexpr size_t BLOCK_SIZE = 16;

    // 执行无填充的原始 AES-256-CBC 加密
    static bool encryptRaw(const uint8_t key[KEY_SIZE],
                           const uint8_t iv[BLOCK_SIZE],
                           const uint8_t *in,
                           size_t len,
                           std::vector<uint8_t> &out);

    // 执行无填充的原始 AES-256-CBC 解密
    static bool decryptRaw(const uint8_t key[KEY_SIZE],
                           const uint8_t iv[BLOCK_SIZE],
                           const uint8_t *in,
                           size_t len,
                           std::vector<uint8_t> &out);

    // 执行带 PKCS#7 填充的 AES-256-CBC 加密
    static bool encryptPkcs7(const uint8_t key[KEY_SIZE],
                             const uint8_t iv[BLOCK_SIZE],
                             const uint8_t *in,
                             size_t len,
                             std::vector<uint8_t> &out);

    // 执行带 PKCS#7 去填充校验的 AES-256-CBC 解密
    static bool decryptPkcs7(const uint8_t key[KEY_SIZE],
                             const uint8_t iv[BLOCK_SIZE],
                             const uint8_t *in,
                             size_t len,
                             std::vector<uint8_t> &out);

private:
    // 将 32 字节主密钥扩展为 AES-256 所需的 240 字节轮密钥
    static void keyExpansion(const uint8_t key[KEY_SIZE], uint8_t roundKeys[240]);

    // 对单个 16 字节数据块执行 AES-256 加密
    static void encryptBlock(const uint8_t in[16], uint8_t out[16], const uint8_t roundKeys[240]);

    // 对单个 16 字节数据块执行 AES-256 解密
    static void decryptBlock(const uint8_t in[16], uint8_t out[16], const uint8_t roundKeys[240]);
};

#endif // AES256CBC_H
