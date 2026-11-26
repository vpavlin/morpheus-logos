#pragma once
// Bridge certificates and provider announcements (ADR 0006).
//
// A provider's operator signs, once, with the provider's on-chain key (EIP-191 personal_sign: any wallet,
// `cast wallet sign`, ethers):
//     morpheus-logos bridge certificate v1
//     provider: 0x…            (lowercase)
//     bridge key: <64 hex>     (the bridge's X25519 public key)
//     expires: <unix seconds>
// The bridge never holds that key; it only publishes the certificate. Consumers recover the signer from the
// signature and accept the bridge key only if it is the provider's address, so nobody else can announce a key
// for a provider and read its traffic.
//
// On /morpheus/1/providers/json:
//   {"v":1,"t":"ann","cert":{provider,bridgeKey,expires,sig},"shards":N,"at":ms}   provider: at start, every
//      annIntervalMs, and in answer to a query (at most once per queryAnswerMs)
//   {"v":1,"t":"q","provider":"0x…"}   consumer: "who bridges this provider?", until it learns a key
#include "mlb_crypto.hpp"
#include "mlb_eth.hpp"
#include <nlohmann/json.hpp>
#include <functional>
#include <map>
#include <string>

namespace mlb {

using json = nlohmann::json;

inline std::string certMessage(const std::string& provider, const std::string& bridgeKeyHex, int64_t expires) {
    return "morpheus-logos bridge certificate v1\nprovider: " + provider + "\nbridge key: " + bridgeKeyHex +
           "\nexpires: " + std::to_string(expires);
}

// "" when the certificate is valid at nowSec, else why not
inline std::string verifyCert(const json& c, int64_t nowSec) {
    if (!c.is_object()) return "not an object";
    for (const char* k : {"provider", "bridgeKey", "sig"}) if (!c.contains(k) || !c[k].is_string()) return std::string("missing ") + k;
    if (!c.contains("expires") || !c["expires"].is_number_integer()) return "missing expires";
    std::string provider = c["provider"].get<std::string>();
    for (auto& ch : provider) ch = (char)std::tolower((unsigned char)ch);
    const std::string key = c["bridgeKey"].get<std::string>();
    const int64_t exp = c["expires"].get<int64_t>();
    if (provider.size() != 42 || provider.rfind("0x", 0) != 0) return "bad provider";
    if (fromHex(key).size() != 32 || key != toHex(fromHex(key))) return "bad bridge key (64 lowercase hex)";
    if (exp <= nowSec) return "expired";
    if (exp - nowSec > 400LL * 86400) return "expires too far ahead (max 400 days)";
    std::string sig = c["sig"].get<std::string>();
    if (sig.rfind("0x", 0) == 0) sig = sig.substr(2);
    const std::string who = eth::recoverAddress(eth::personalHash(certMessage(provider, key, exp)), fromHex(sig));
    if (who.empty()) return "bad signature";
    if (who != provider) return "signed by " + who + ", not the provider";
    return "";
}

class Directory {
public:
    struct Entry { std::string bridgePub; int shards = 1; int64_t expires = 0, seenAt = 0; };
    struct Hooks {
        std::function<void(const std::string& topic, const std::string& bytes)> send;
        std::function<void(const std::string& provider, const Entry&)> learned;   // a new or changed key
        std::function<void(const std::string&)> log;
    };
    int64_t annIntervalMs = 300000, queryAnswerMs = 10000, queryRetryMs = 30000;

    explicit Directory(Hooks h) : m_h(std::move(h)) {}

    // provider side: what to announce (empty cert = announce nothing)
    void setOwnCert(const json& cert, int shards) { m_cert = cert; m_shards = shards; m_lastAnn = -1000000000; }
    // consumer side: providers we need a key for
    void want(const std::string& provider) { m_wanted.emplace(provider, -1000000000); }

    void onMessage(const std::string& bytes, int64_t nowMs) {
        json m = json::parse(bytes, nullptr, false);
        if (!m.is_object() || m.value("v", 0) != 1) return;
        const std::string t = m.value("t", "");
        if (t == "q") {
            if (m_cert.is_object() && m.value("provider", "") == m_cert.value("provider", "") && nowMs - m_lastAnswer >= queryAnswerMs) {
                m_lastAnswer = nowMs; announce(nowMs);
            }
        } else if (t == "ann" && m.contains("cert")) {
            const json& c = m["cert"];
            const std::string why = verifyCert(c, nowMs / 1000);
            std::string provider = c.value("provider", "");
            for (auto& ch : provider) ch = (char)std::tolower((unsigned char)ch);
            if (!why.empty()) { m_rejected++; log("announcement for " + provider + " rejected: " + why); return; }
            int shards = m.value("shards", 1);
            if (shards < 1 || shards > 16) shards = 1;
            Entry e{fromHex(c["bridgeKey"].get<std::string>()), shards, c["expires"].get<int64_t>(), nowMs};
            auto it = m_known.find(provider);
            const bool changed = it == m_known.end() || it->second.bridgePub != e.bridgePub || it->second.shards != e.shards;
            if (it != m_known.end() && e.expires < it->second.expires && it->second.bridgePub != e.bridgePub) return;   // an older cert
            m_known[provider] = e;
            if (changed && m_h.learned) m_h.learned(provider, e);
        }
    }

    void tick(int64_t nowMs) {
        if (m_cert.is_object() && nowMs - m_lastAnn >= annIntervalMs) announce(nowMs);
        for (auto& [p, last] : m_wanted) {
            auto k = m_known.find(p);
            if (k != m_known.end() && k->second.expires * 1000 > nowMs) continue;
            if (nowMs - last >= queryRetryMs) {
                last = nowMs;
                send(json{{"v", 1}, {"t", "q"}, {"provider", p}});
            }
        }
    }

    const Entry* lookup(const std::string& provider, int64_t nowMs) const {
        auto it = m_known.find(provider);
        if (it == m_known.end() || it->second.expires * 1000 <= nowMs) return nullptr;
        return &it->second;
    }
    json toJson() const {
        json o = {{"known", json::object()}, {"rejected", m_rejected}, {"announcing", m_cert.is_object()}};
        for (auto& [p, e] : m_known) o["known"][p] = {{"bridgeKey", toHex(e.bridgePub)}, {"shards", e.shards}, {"expires", e.expires}};
        return o;
    }

private:
    void announce(int64_t nowMs) {
        m_lastAnn = nowMs;
        send(json{{"v", 1}, {"t", "ann"}, {"cert", m_cert}, {"shards", m_shards}, {"at", nowMs}});
    }
    void send(const json& m) { if (m_h.send) m_h.send(providersTopicName(), m.dump()); }
    void log(const std::string& s) { if (m_h.log) m_h.log(s); }
    static std::string providersTopicName() { return "/morpheus/1/providers/json"; }

    Hooks m_h;
    json m_cert;
    int m_shards = 1;
    int64_t m_lastAnn = -1000000000, m_lastAnswer = -1000000000;
    std::map<std::string, int64_t> m_wanted;   // provider → last query
    std::map<std::string, Entry> m_known;
    uint64_t m_rejected = 0;
};

}  // namespace mlb
