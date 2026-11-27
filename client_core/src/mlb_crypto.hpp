#pragma once
// Sealing for the Morpheus-over-Delivery tunnel (docs/design-v1.md).
// X25519 key agreement, HKDF-SHA256, ChaCha20-Poly1305: OpenSSL 3, no other dependency.
//
// A connection's keys: the consumer makes an ephemeral X25519 key per connection; the provider bridge
// has a static X25519 key it announces. shared = X25519(eph, static).
//   k_c2p = HKDF(shared, salt = connId, info = "mlb/1 c2p"), k_p2c = … "mlb/1 p2c"
// Nonce = 4 zero bytes + the frame's 64-bit sequence number (big-endian), unique per key and direction.
// Associated data = "mlb/1" | provider | connId | kind | seq, so a frame can't be moved to another provider, connection or position.
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>
#include <openssl/core_names.h>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace mlb {

inline std::string randomBytes(size_t n) {
    std::string s(n, '\0');
    if (RAND_bytes(reinterpret_cast<unsigned char*>(&s[0]), (int)n) != 1) throw std::runtime_error("RAND_bytes failed");
    return s;
}

inline std::string toHex(const std::string& b) {
    static const char* h = "0123456789abcdef";
    std::string o; o.reserve(b.size() * 2);
    for (unsigned char c : b) { o.push_back(h[c >> 4]); o.push_back(h[c & 15]); }
    return o;
}
inline std::string fromHex(const std::string& h) {
    auto v = [](char c) -> int { if (c >= '0' && c <= '9') return c - '0'; if (c >= 'a' && c <= 'f') return c - 'a' + 10; if (c >= 'A' && c <= 'F') return c - 'A' + 10; return -1; };
    if (h.size() % 2) return {};
    std::string o; o.reserve(h.size() / 2);
    for (size_t i = 0; i < h.size(); i += 2) { int a = v(h[i]), b = v(h[i + 1]); if (a < 0 || b < 0) return {}; o.push_back((char)(a * 16 + b)); }
    return o;
}

struct KeyPair { std::string priv, pub; };   // 32 raw bytes each

inline KeyPair x25519Generate() {
    EVP_PKEY* k = EVP_PKEY_Q_keygen(nullptr, nullptr, "X25519");
    if (!k) throw std::runtime_error("X25519 keygen failed");
    KeyPair kp; kp.priv.resize(32); kp.pub.resize(32);
    size_t l = 32;
    EVP_PKEY_get_raw_private_key(k, reinterpret_cast<unsigned char*>(&kp.priv[0]), &l);
    l = 32;
    EVP_PKEY_get_raw_public_key(k, reinterpret_cast<unsigned char*>(&kp.pub[0]), &l);
    EVP_PKEY_free(k);
    return kp;
}
inline std::string x25519PublicOf(const std::string& priv) {
    EVP_PKEY* k = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, reinterpret_cast<const unsigned char*>(priv.data()), priv.size());
    if (!k) return {};
    std::string pub(32, '\0'); size_t l = 32;
    EVP_PKEY_get_raw_public_key(k, reinterpret_cast<unsigned char*>(&pub[0]), &l);
    EVP_PKEY_free(k);
    return pub;
}

// X25519(priv, peerPub) -> 32-byte shared secret, "" on failure (e.g. a low-order peer key)
inline std::string x25519(const std::string& priv, const std::string& peerPub) {
    if (priv.size() != 32 || peerPub.size() != 32) return {};
    EVP_PKEY* a = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, reinterpret_cast<const unsigned char*>(priv.data()), 32);
    EVP_PKEY* b = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, reinterpret_cast<const unsigned char*>(peerPub.data()), 32);
    std::string out;
    EVP_PKEY_CTX* ctx = a ? EVP_PKEY_CTX_new(a, nullptr) : nullptr;
    if (ctx && b && EVP_PKEY_derive_init(ctx) == 1 && EVP_PKEY_derive_set_peer(ctx, b) == 1) {
        size_t l = 32; out.resize(32);
        if (EVP_PKEY_derive(ctx, reinterpret_cast<unsigned char*>(&out[0]), &l) != 1 || l != 32) out.clear();
        // an all-zero secret means a low-order point: refuse it
        if (!out.empty() && out.find_first_not_of('\0') == std::string::npos) out.clear();
    }
    EVP_PKEY_CTX_free(ctx); EVP_PKEY_free(a); EVP_PKEY_free(b);
    return out;
}

inline std::string hkdf(const std::string& ikm, const std::string& salt, const std::string& info, size_t len = 32) {
    EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    EVP_KDF_CTX* ctx = EVP_KDF_CTX_new(kdf);
    OSSL_PARAM p[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, const_cast<char*>("SHA256"), 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<char*>(ikm.data()), ikm.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, const_cast<char*>(salt.data()), salt.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, const_cast<char*>(info.data()), info.size()),
        OSSL_PARAM_construct_end()};
    std::string out(len, '\0');
    const int ok = EVP_KDF_derive(ctx, reinterpret_cast<unsigned char*>(&out[0]), len, p);
    EVP_KDF_CTX_free(ctx); EVP_KDF_free(kdf);
    if (ok != 1) throw std::runtime_error("HKDF failed");
    return out;
}

inline std::string nonceFor(uint64_t seq) {
    std::string n(12, '\0');
    for (int i = 0; i < 8; i++) n[11 - i] = (char)((seq >> (8 * i)) & 0xff);
    return n;
}

// ChaCha20-Poly1305: returns ciphertext || 16-byte tag
inline std::string seal(const std::string& key, uint64_t seq, const std::string& plain, const std::string& ad) {
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    const std::string nonce = nonceFor(seq);
    std::string out(plain.size() + 16, '\0');
    int l = 0, l2 = 0;
    bool ok = EVP_EncryptInit_ex(c, EVP_chacha20_poly1305(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr) == 1 &&
              EVP_EncryptInit_ex(c, nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.data()), reinterpret_cast<const unsigned char*>(nonce.data())) == 1 &&
              EVP_EncryptUpdate(c, nullptr, &l, reinterpret_cast<const unsigned char*>(ad.data()), (int)ad.size()) == 1 &&
              EVP_EncryptUpdate(c, reinterpret_cast<unsigned char*>(&out[0]), &l, reinterpret_cast<const unsigned char*>(plain.data()), (int)plain.size()) == 1 &&
              EVP_EncryptFinal_ex(c, reinterpret_cast<unsigned char*>(&out[0]) + l, &l2) == 1 &&
              EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_GET_TAG, 16, &out[plain.size()]) == 1;
    EVP_CIPHER_CTX_free(c);
    if (!ok) throw std::runtime_error("seal failed");
    return out;
}

// returns false when the tag doesn't verify (tampered, wrong key, wrong position)
inline bool open(const std::string& key, uint64_t seq, const std::string& sealed, const std::string& ad, std::string& plain) {
    if (sealed.size() < 16) return false;
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    const std::string nonce = nonceFor(seq);
    const size_t n = sealed.size() - 16;
    plain.assign(n, '\0');
    int l = 0, l2 = 0;
    bool ok = EVP_DecryptInit_ex(c, EVP_chacha20_poly1305(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_IVLEN, 12, nullptr) == 1 &&
              EVP_DecryptInit_ex(c, nullptr, nullptr, reinterpret_cast<const unsigned char*>(key.data()), reinterpret_cast<const unsigned char*>(nonce.data())) == 1 &&
              EVP_DecryptUpdate(c, nullptr, &l, reinterpret_cast<const unsigned char*>(ad.data()), (int)ad.size()) == 1 &&
              (n == 0 || EVP_DecryptUpdate(c, reinterpret_cast<unsigned char*>(&plain[0]), &l, reinterpret_cast<const unsigned char*>(sealed.data()), (int)n) == 1) &&
              EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, 16, const_cast<char*>(sealed.data() + n)) == 1 &&
              EVP_DecryptFinal_ex(c, reinterpret_cast<unsigned char*>(&plain[0]) + l, &l2) == 1;
    EVP_CIPHER_CTX_free(c);
    if (!ok) plain.clear();
    return ok;
}

struct ConnKeys { std::string c2p, p2c; };
inline ConnKeys deriveKeys(const std::string& shared, const std::string& connId) {
    return {hkdf(shared, connId, "mlb/1 c2p"), hkdf(shared, connId, "mlb/1 p2c")};
}

}  // namespace mlb
