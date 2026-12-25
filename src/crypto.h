#pragma once
#include "../libsodium-1.0.22-mingw/libsodium-win64/include/sodium.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <stdexcept>
#include <vector>

namespace crypto_ns {

// 会话密钥长度：32 字节（ChaCha20-Poly1305）
static constexpr size_t KEY_BYTES   = crypto_aead_chacha20poly1305_IETF_KEYBYTES;   // 32
static constexpr size_t NONCE_BYTES = crypto_aead_chacha20poly1305_IETF_NPUBBYTES;  // 12
static constexpr size_t MAC_BYTES   = crypto_aead_chacha20poly1305_IETF_ABYTES;     // 16
static constexpr size_t PUB_BYTES   = crypto_kx_PUBLICKEYBYTES;                     // 32
static constexpr size_t SEC_BYTES   = crypto_kx_SECRETKEYBYTES;                     // 32

// 一次性初始化（进程启动调一次）
inline bool init() {
    return sodium_init() >= 0;
}

// 随机字节
inline std::vector<unsigned char> randomBytes(size_t n) {
    std::vector<unsigned char> out(n);
    randombytes_buf(out.data(), n);
    return out;
}

// ============ 密钥对 ============
struct KeyPair {
    std::array<unsigned char, SEC_BYTES> secret{};
    std::array<unsigned char, PUB_BYTES> publicKey{};
};

// 用 X25519 生成密钥对（crypto_kx 就是 X25519）
inline KeyPair generateKeyPair() {
    KeyPair kp;
    crypto_kx_keypair(kp.publicKey.data(), kp.secret.data());
    return kp;
}

struct SessionKeys {
    std::array<unsigned char, KEY_BYTES> rxKey{};
    std::array<unsigned char, KEY_BYTES> txKey{};
};

// isServer: 主动连接方传 false，被动 accept 方传 true
inline SessionKeys deriveSessionKeys(
    const KeyPair& mine,
    const unsigned char* peerPublicKey,
    bool isServer)
{
    SessionKeys keys;
    int rc = isServer
        ? crypto_kx_server_session_keys(
              keys.rxKey.data(), keys.txKey.data(),
              mine.publicKey.data(), mine.secret.data(), peerPublicKey)
        : crypto_kx_client_session_keys(
              keys.rxKey.data(), keys.txKey.data(),
              mine.publicKey.data(), mine.secret.data(), peerPublicKey);
    if (rc != 0) {
        throw std::runtime_error("crypto_kx session key derivation failed");
    }
    return keys;
}

// ============ AEAD 加密 / 解密 ============
// 输出格式: [12字节 nonce][密文 + 16字节 tag]
// 每次加密随机生成 nonce，直接拼在密文前面一起发走，接收方拆开即可
inline std::vector<unsigned char> encrypt(
    const std::array<unsigned char, KEY_BYTES>& key,
    const unsigned char* plaintext,
    size_t len)
{
    std::vector<unsigned char> out(NONCE_BYTES + len + MAC_BYTES);

    unsigned char* nonce = out.data();
    unsigned char* cipher = out.data() + NONCE_BYTES;

    randombytes_buf(nonce, NONCE_BYTES);

    unsigned long long cipherLen = 0;
    if (crypto_aead_chacha20poly1305_ietf_encrypt(
            cipher, &cipherLen,
            plaintext, len,
            nullptr, 0,              // 附加认证数据 AAD（可空）
            nullptr, nonce, key.data()) != 0)
    {
        throw std::runtime_error("AEAD encrypt failed");
    }
    out.resize(NONCE_BYTES + static_cast<size_t>(cipherLen));
    return out;
}

// 解密：输入是 encrypt 的输出格式，返回明文
inline std::vector<unsigned char> decrypt(
    const std::array<unsigned char, KEY_BYTES>& key,
    const unsigned char* ciphertext,
    size_t len)
{
    if (len < NONCE_BYTES + MAC_BYTES) {
        throw std::runtime_error("ciphertext too short");
    }

    const unsigned char* nonce = ciphertext;
    const unsigned char* cipher = ciphertext + NONCE_BYTES;
    size_t cipherLen = len - NONCE_BYTES;

    std::vector<unsigned char> out(cipherLen - MAC_BYTES);
    unsigned long long plainLen = 0;

    if (crypto_aead_chacha20poly1305_ietf_decrypt(
            out.data(), &plainLen,
            nullptr,
            cipher, cipherLen,
            nullptr, 0,
            nonce, key.data()) != 0)
    {
        throw std::runtime_error("AEAD decrypt failed (tampered or wrong key)");
    }
    out.resize(static_cast<size_t>(plainLen));
    return out;
}

// ============ 便捷重载：std::string 版本 ============
inline std::vector<unsigned char> encryptString(
    const std::array<unsigned char, KEY_BYTES>& key,
    const std::string& plaintext)
{
    return encrypt(key,
        reinterpret_cast<const unsigned char*>(plaintext.data()),
        plaintext.size());
}

inline std::string decryptToString(
    const std::array<unsigned char, KEY_BYTES>& key,
    const unsigned char* ciphertext,
    size_t len)
{
    auto plain = decrypt(key, ciphertext, len);
    return std::string(plain.begin(), plain.end());
}

} // namespace crypto_ns