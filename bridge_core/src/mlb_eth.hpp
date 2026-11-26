#pragma once
// Ethereum-compatible signatures for bridge certificates (ADR 0006): keccak256, EIP-191 personal_sign hashing,
// secp256k1 signing with a recovery id, and address recovery (ecrecover). OpenSSL EC primitives; keccak is
// implemented here so the module doesn't depend on the OpenSSL version shipping KECCAK-256.
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/obj_mac.h>
#include <cstdint>
#include <cstring>
#include <string>

namespace mlb::eth {

// ── keccak256 (the original Keccak padding 0x01, as Ethereum uses; not SHA3-256) ──
inline std::string keccak256(const std::string& in) {
    static const uint64_t RC[24] = {
        0x0000000000000001ULL, 0x0000000000008082ULL, 0x800000000000808aULL, 0x8000000080008000ULL, 0x000000000000808bULL,
        0x0000000080000001ULL, 0x8000000080008081ULL, 0x8000000000008009ULL, 0x000000000000008aULL, 0x0000000000000088ULL,
        0x0000000080008009ULL, 0x000000008000000aULL, 0x000000008000808bULL, 0x800000000000008bULL, 0x8000000000008089ULL,
        0x8000000000008003ULL, 0x8000000000008002ULL, 0x8000000000000080ULL, 0x000000000000800aULL, 0x800000008000000aULL,
        0x8000000080008081ULL, 0x8000000000008080ULL, 0x0000000080000001ULL, 0x8000000080008008ULL};
    static const int R[24] = {1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14, 27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44};
    static const int P[24] = {10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4, 15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1};
    auto rol = [](uint64_t x, int n) { return (x << n) | (x >> (64 - n)); };
    uint64_t st[25] = {0};
    const size_t rate = 136;
    std::string msg = in;
    msg.push_back((char)0x01);
    while (msg.size() % rate) msg.push_back('\0');
    msg.back() = (char)(msg.back() | 0x80);
    for (size_t off = 0; off < msg.size(); off += rate) {
        for (size_t i = 0; i < rate / 8; i++) {
            uint64_t w = 0;
            for (int b = 7; b >= 0; b--) w = (w << 8) | (unsigned char)msg[off + i * 8 + b];
            st[i] ^= w;
        }
        for (int round = 0; round < 24; round++) {
            uint64_t C[5];
            for (int x = 0; x < 5; x++) C[x] = st[x] ^ st[x + 5] ^ st[x + 10] ^ st[x + 15] ^ st[x + 20];
            for (int x = 0; x < 5; x++) { uint64_t D = C[(x + 4) % 5] ^ rol(C[(x + 1) % 5], 1); for (int y = 0; y < 25; y += 5) st[y + x] ^= D; }
            uint64_t t = st[1];
            for (int i = 0; i < 24; i++) { int j = P[i]; uint64_t tmp = st[j]; st[j] = rol(t, R[i]); t = tmp; }
            for (int y = 0; y < 25; y += 5) {
                uint64_t row[5]; for (int x = 0; x < 5; x++) row[x] = st[y + x];
                for (int x = 0; x < 5; x++) st[y + x] = row[x] ^ ((~row[(x + 1) % 5]) & row[(x + 2) % 5]);
            }
            st[0] ^= RC[round];
        }
    }
    std::string out(32, '\0');
    for (int i = 0; i < 32; i++) out[i] = (char)((st[i / 8] >> (8 * (i % 8))) & 0xff);
    return out;
}

// EIP-191 personal_sign digest of a text message
inline std::string personalHash(const std::string& msg) {
    return keccak256("\x19" "Ethereum Signed Message:\n" + std::to_string(msg.size()) + msg);
}

inline EC_GROUP* group() { static EC_GROUP* g = EC_GROUP_new_by_curve_name(NID_secp256k1); return g; }

// "0x" + 40 lowercase hex of keccak256(uncompressed pub without the 0x04 prefix)[12..]
inline std::string addressOfPoint(const EC_POINT* p) {
    unsigned char buf[65];
    BN_CTX* ctx = BN_CTX_new();
    const size_t n = EC_POINT_point2oct(group(), p, POINT_CONVERSION_UNCOMPRESSED, buf, sizeof buf, ctx);
    BN_CTX_free(ctx);
    if (n != 65) return {};
    const std::string h = keccak256(std::string((const char*)buf + 1, 64));
    static const char* hx = "0123456789abcdef";
    std::string a = "0x";
    for (int i = 12; i < 32; i++) { a.push_back(hx[(unsigned char)h[i] >> 4]); a.push_back(hx[(unsigned char)h[i] & 15]); }
    return a;
}

inline std::string addressOfKey(const std::string& priv32) {
    BIGNUM* d = BN_bin2bn((const unsigned char*)priv32.data(), (int)priv32.size(), nullptr);
    EC_POINT* p = EC_POINT_new(group());
    BN_CTX* ctx = BN_CTX_new();
    std::string a;
    if (d && p && EC_POINT_mul(group(), p, d, nullptr, nullptr, ctx) == 1) a = addressOfPoint(p);
    BN_CTX_free(ctx); EC_POINT_free(p); BN_free(d);
    return a;
}

// ecrecover: the address that produced sig (r||s||v, 65 bytes; v 0/1 or 27/28) over a 32-byte digest; "" if invalid
inline std::string recoverAddress(const std::string& digest, const std::string& sig) {
    if (digest.size() != 32 || sig.size() != 65) return {};
    int v = (unsigned char)sig[64];
    if (v >= 27) v -= 27;
    if (v != 0 && v != 1) return {};
    BN_CTX* ctx = BN_CTX_new();
    BIGNUM *r = BN_bin2bn((const unsigned char*)sig.data(), 32, nullptr), *s = BN_bin2bn((const unsigned char*)sig.data() + 32, 32, nullptr);
    BIGNUM *e = BN_bin2bn((const unsigned char*)digest.data(), 32, nullptr), *n = BN_new(), *rinv = BN_new(), *u1 = BN_new(), *u2 = BN_new();
    EC_POINT *R = EC_POINT_new(group()), *Q = EC_POINT_new(group());
    std::string out;
    EC_GROUP_get_order(group(), n, ctx);
    const bool inRange = !BN_is_zero(r) && !BN_is_zero(s) && BN_cmp(r, n) < 0 && BN_cmp(s, n) < 0;
    if (inRange && EC_POINT_set_compressed_coordinates(group(), R, r, v, ctx) == 1 &&
        BN_mod_inverse(rinv, r, n, ctx) &&
        // Q = r^-1 (s R - e G) = (-e r^-1) G + (s r^-1) R
        BN_mod_mul(u1, e, rinv, n, ctx) == 1 && BN_mod_sub(u1, n, u1, n, ctx) == 1 &&
        BN_mod_mul(u2, s, rinv, n, ctx) == 1 &&
        EC_POINT_mul(group(), Q, u1, R, u2, ctx) == 1 && !EC_POINT_is_at_infinity(group(), Q))
        out = addressOfPoint(Q);
    EC_POINT_free(R); EC_POINT_free(Q);
    BN_free(r); BN_free(s); BN_free(e); BN_free(n); BN_free(rinv); BN_free(u1); BN_free(u2);
    BN_CTX_free(ctx);
    return out;
}

// Sign a 32-byte digest: r||s||v (v = 27/28, low-S), as personal_sign wallets produce. For tests and tools; the
// bridge itself never holds the provider's key.
inline std::string sign(const std::string& digest, const std::string& priv32) {
    EC_KEY* k = EC_KEY_new_by_curve_name(NID_secp256k1);
    BIGNUM* d = BN_bin2bn((const unsigned char*)priv32.data(), 32, nullptr);
    EC_POINT* pub = EC_POINT_new(group());
    BN_CTX* ctx = BN_CTX_new();
    EC_POINT_mul(group(), pub, d, nullptr, nullptr, ctx);
    EC_KEY_set_private_key(k, d); EC_KEY_set_public_key(k, pub);
    ECDSA_SIG* es = ECDSA_do_sign((const unsigned char*)digest.data(), 32, k);
    std::string out;
    if (es) {
        const BIGNUM *r0, *s0; ECDSA_SIG_get0(es, &r0, &s0);
        BIGNUM *s = BN_dup(s0), *n = BN_new(), *half = BN_new();
        EC_GROUP_get_order(group(), n, ctx); BN_rshift1(half, n);
        if (BN_cmp(s, half) > 0) BN_sub(s, n, s);   // low-S
        std::string rs(64, '\0');
        BN_bn2binpad(r0, (unsigned char*)&rs[0], 32); BN_bn2binpad(s, (unsigned char*)&rs[32], 32);
        const std::string want = addressOfKey(priv32);
        for (int v = 0; v < 2 && out.empty(); v++) {
            std::string cand = rs + std::string(1, (char)(27 + v));
            if (recoverAddress(digest, cand) == want) out = cand;
        }
        BN_free(s); BN_free(n); BN_free(half); ECDSA_SIG_free(es);
    }
    BN_CTX_free(ctx); EC_POINT_free(pub); BN_free(d); EC_KEY_free(k);
    return out;
}

}  // namespace mlb::eth
