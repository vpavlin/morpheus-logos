#pragma once
// The Morpheus-over-Delivery tunnel engine (docs/design-v1.md). Pure C++: no Qt, no transport, no sockets.
// The host feeds it local TCP events (localOpen/localData/localClose) and Delivery messages (onMessage), calls
// tick(now) every ~10-20 ms, and gets back sends (Hooks::send) and socket actions (Hooks::deliver/open/close).
//
// Wire: one Delivery message = {"v":1,"f":[frame…]}, frame = {"c":connId,"k":kind,"s":seq,"b":base64(sealed)}
//   kinds: o open (carries "e" = the consumer's ephemeral X25519 key), d data, x close: one ordered, sealed
//   sequence per direction (open is seq 0, consumer side only);
//   n nack (b = sealed JSON list of missing seqs), h high-water mark (b = sealed highest seq sent):
//   control, sealed in their own nonce spaces so they never collide with the sequence.
// Requests go to the provider's req topic; the provider's replies are batched across ALL its connections into
// one message per flush on res-<shard> (shard = connection-id hash), which is what keeps a provider within an
// RLN budget whatever the number of users.
#include "mlb_crypto.hpp"
#include <nlohmann/json.hpp>
#include <deque>
#include <memory>
#include <zlib.h>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace mlb {

using json = nlohmann::json;

inline std::string b64enc(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o; o.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        uint32_t v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8) | (unsigned char)in[i + 2];
        o += t[v >> 18]; o += t[(v >> 12) & 63]; o += t[(v >> 6) & 63]; o += t[v & 63];
    }
    if (i + 1 == in.size()) { uint32_t v = (unsigned char)in[i] << 16; o += t[v >> 18]; o += t[(v >> 12) & 63]; o += "=="; }
    else if (i + 2 == in.size()) { uint32_t v = ((unsigned char)in[i] << 16) | ((unsigned char)in[i + 1] << 8); o += t[v >> 18]; o += t[(v >> 12) & 63]; o += t[(v >> 6) & 63]; o += '='; }
    return o;
}
inline bool b64dec(const std::string& in, std::string& out) {   // accepts standard and URL-safe alphabets
    auto v = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+' || c == '-') return 62;
        if (c == '/' || c == '_') return 63;
        return -1; };
    out.clear(); uint32_t acc = 0; int bits = 0;
    for (char c : in) {
        if (c == '=') break;
        int x = v(c); if (x < 0) return false;
        acc = (acc << 6) | (uint32_t)x; bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back((char)((acc >> bits) & 0xff)); }
    }
    return true;
}

inline std::string reqTopic(const std::string& provider) { return "/morpheus/1/p-" + provider + "-req/json"; }
inline std::string resTopic(const std::string& provider, int shard) { return "/morpheus/1/p-" + provider + "-res" + std::to_string(shard) + "/json"; }
inline const char* providersTopic() { return "/morpheus/1/providers/json"; }
inline int shardOf(const std::string& connId, int shards) {
    if (shards <= 1) return 0;
    uint32_t h = 2166136261u; for (unsigned char c : connId) { h ^= c; h *= 16777619u; }
    return (int)(h % (uint32_t)shards);
}

struct Params {
    int64_t consumerFlushMs = 30;      // consumer: a request leaves ~immediately
    int64_t firstDataMs = 50;          // provider: the first answer bytes of a connection (time to first token)
    int64_t batchMs = 1000;            // provider: then one multiplexed message per batchMs
    int64_t nackAfterMs = 1500;        // a gap that old gets a NACK
    int64_t hiAfterMs = 2500;          // quiet that long after sending → announce our high-water mark once
    int64_t lingerMs = 30000;          // keep a closed connection around for retransmits
    int64_t openRetryMs = 3000;        // consumer: resend an unanswered open
    int64_t maxOpenAgeMs = 120000;     // provider: refuse opens older (or newer) than this: replays, clock skew
    size_t chunk = 32 * 1024;          // max plaintext per data frame
    size_t maxMessage = 96 * 1024;     // Delivery caps at 150 KiB; the transport base64s our JSON again (×4/3)
    size_t keepSent = 512;             // frames kept per connection for retransmits
    int shards = 1;                    // provider reply topics
    bool measureCompression = false;   // count what per-connection streaming zlib would make of the data (stats only)
};

struct Stats {
    uint64_t msgsOut = 0, msgsIn = 0, bytesOut = 0, bytesIn = 0;
    uint64_t framesOut = 0, framesIn = 0, retransmits = 0, nacksOut = 0, badFrames = 0, dupFrames = 0;
    uint64_t connsOpened = 0, connsClosed = 0, staleOpens = 0;
    uint64_t dataPlainOut = 0, dataSealedOut = 0, dataZlibOut = 0;   // our data frames: plaintext, sealed, zlib-measured
    json toJson() const {
        return {{"msgsOut", msgsOut}, {"msgsIn", msgsIn}, {"bytesOut", bytesOut}, {"bytesIn", bytesIn}, {"framesOut", framesOut},
                {"framesIn", framesIn}, {"retransmits", retransmits}, {"nacksOut", nacksOut}, {"badFrames", badFrames},
                {"dupFrames", dupFrames}, {"connsOpened", connsOpened}, {"connsClosed", connsClosed}, {"staleOpens", staleOpens},
                {"dataPlainOut", dataPlainOut}, {"dataSealedOut", dataSealedOut}, {"dataZlibOut", dataZlibOut}};
    }
};

class Tunnel {
public:
    enum class Role { Consumer, Provider };
    struct Hooks {
        std::function<void(const std::string& topic, const std::string& bytes)> send;
        std::function<void(const std::string& connId, const std::string& bytes)> deliver;   // write to the local socket
        std::function<void(const std::string& connId)> remoteOpen;                          // provider: dial the P-node
        std::function<void(const std::string& connId)> remoteClose;                         // close the local socket
        std::function<void(const std::string& line)> log;
    };

    Tunnel(Role role, Params p, Hooks h) : m_role(role), m_p(p), m_h(std::move(h)) {}

    // ---- provider ----
    void setProviderKey(const std::string& priv, const std::string& providerAddr) {
        m_staticPriv = priv; m_staticPub = x25519PublicOf(priv); m_provider = providerAddr;
    }
    std::string providerPub() const { return m_staticPub; }
    // the topics we publish on: joined too, so our node is in their shard's relay mesh (on an autosharded network
    // the request and reply topics can live on different shards; publishing outside the mesh is unreliable)
    std::vector<std::string> sendTopics() const {
        std::vector<std::string> t;
        if (m_role == Role::Provider) for (int s = 0; s < m_p.shards; s++) t.push_back(resTopic(m_provider, s));
        else for (auto& r : m_routes) t.push_back(reqTopic(r.provider));
        return t;
    }
    std::vector<std::string> listenTopics() const {
        std::vector<std::string> t;
        if (m_role == Role::Provider) t.push_back(reqTopic(m_provider));
        else for (auto& r : m_routes) for (int s = 0; s < r.shards; s++) t.push_back(resTopic(r.provider, s));
        return t;
    }

    // ---- consumer ----
    // bridgePub may be "" (learned later from a signed announcement): opens fail until setRouteKey
    int addRoute(const std::string& providerAddr, const std::string& bridgePub, int shards) {
        m_routes.push_back({providerAddr, bridgePub, shards < 1 ? 1 : shards});
        return (int)m_routes.size() - 1;
    }
    void setRouteKey(int route, const std::string& bridgePub, int shards) {
        auto& r = m_routes.at(route); r.bridgePub = bridgePub; r.shards = shards < 1 ? 1 : shards;
    }
    bool routeReady(int route) const { return m_routes.at(route).bridgePub.size() == 32; }
    const std::string& routeProvider(int route) const { return m_routes.at(route).provider; }
    size_t routeCount() const { return m_routes.size(); }
    std::string localOpen(int route, int64_t now) {      // consumer: a local client connected
        const auto& r = m_routes.at(route);
        if (r.bridgePub.size() != 32) return {};
        Conn c; c.id = toHex(randomBytes(16)); c.route = route; c.provider = r.provider; c.shards = r.shards;
        KeyPair eph = x25519Generate();
        const std::string shared = x25519(eph.priv, r.bridgePub);
        if (shared.empty()) { log("bad bridge key for " + r.provider); return {}; }
        auto k = deriveKeys(shared, c.id); c.txKey = k.c2p; c.rxKey = k.p2c;
        c.lastRx = now;
        m_stats.connsOpened++;
        c.lastOpen = now;
        auto& ref = m_conns[c.id] = std::move(c);
        // the open carries its time (sealed): a provider refuses opens older than maxOpenAgeMs, so a recorded
        // connection can't be replayed later, e.g. from a Store, after the provider restarted (ADR 0007)
        std::string ts(8, '\0');
        for (int i = 0; i < 8; i++) ts[7 - i] = (char)(((uint64_t)now >> (8 * i)) & 0xff);
        queueSeq(ref, 'o', ts, now, toHex(eph.pub));
        return ref.id;
    }

    // ---- both ----
    void localData(const std::string& connId, const std::string& bytes, int64_t now) {
        auto it = m_conns.find(connId);
        if (it == m_conns.end() || it->second.localClosed) return;
        for (size_t off = 0; off < bytes.size(); off += m_p.chunk) queueSeq(it->second, 'd', bytes.substr(off, m_p.chunk), now);
    }
    void localClose(const std::string& connId, int64_t now) {
        auto it = m_conns.find(connId);
        if (it == m_conns.end() || it->second.localClosed) return;
        it->second.localClosed = true;
        queueSeq(it->second, 'x', std::string(), now);
        maybeFinish(it->second, now);
    }

    void onMessage(const std::string& topic, const std::string& bytes, int64_t now) {
        json m = json::parse(bytes, nullptr, false);
        if (!m.is_object() || m.value("v", 0) != 1 || !m.contains("f") || !m["f"].is_array()) return;
        m_stats.msgsIn++; m_stats.bytesIn += bytes.size();
        for (const auto& f : m["f"]) {
            if (!f.is_object() || !f["c"].is_string() || !f["k"].is_string() || !f["s"].is_number_unsigned() || !f["b"].is_string()) { m_stats.badFrames++; continue; }
            Frame fr{f["c"].get<std::string>(), f["k"].get<std::string>(), f["s"].get<uint64_t>(), f.value("e", std::string()), f["b"].get<std::string>()};
            if (fr.k.size() != 1 || fr.c.size() != 32) { m_stats.badFrames++; continue; }
            m_stats.framesIn++;
            onFrame(topic, fr, now);
        }
    }

    void tick(int64_t now) {
        if (!m_canSend) return;
        // NACK old gaps; announce high-water marks after quiet; reap finished connections
        for (auto it = m_conns.begin(); it != m_conns.end();) {
            Conn& c = it->second;
            if (hasGap(c) && now - c.gapSince >= m_p.nackAfterMs && now - c.lastNack >= m_p.nackAfterMs) sendNack(c, now);
            if (c.nextTx > 0 && !c.hiSent && now - c.lastTx >= m_p.hiAfterMs) sendHi(c, now);
            // consumer: the provider can't NACK an open it never got (it has no keys yet) → resend it until it answers
            if (m_role == Role::Consumer && c.nextRx == 0 && !c.finishedAt && c.openTries < 5 && now - c.lastOpen >= (m_p.openRetryMs << c.openTries)) {   // 3, 6, 12, 24, 48 s: a slow P-node isn't a lost open
                auto o = c.sent.find(0);
                if (o != c.sent.end()) { enqueue(txTopic(c), o->second, false, now); m_stats.retransmits++; }
                c.openTries++; c.lastOpen = now;
            }
            if (c.finishedAt && now - c.finishedAt >= m_p.lingerMs) { it = m_conns.erase(it); continue; }
            ++it;
        }
        // frames waiting for an open we haven't seen
        for (auto it = m_orphans.begin(); it != m_orphans.end();) {
            if (now - it->second.since > 10000) { it = m_orphans.erase(it); } else ++it;
        }
        flushIfDue(now);
    }

    void flushAll(int64_t now) { if (m_canSend) flush(now); }
    // The host closes the gate while its node can't publish (no relay mesh yet, or the mesh collapsed): frames
    // queue up and the recovery timers wait instead of firing into a void. Opening it sends what queued.
    void setCanSend(bool can, int64_t now) {
        if (can == m_canSend) return;
        m_canSend = can;
        if (can) { for (auto& [id, c] : m_conns) { c.lastOpen = now; if (hasGap(c)) c.gapSince = now; } flush(now); }
    }
    bool canSend() const { return m_canSend; }
    const Stats& stats() const { return m_stats; }
    size_t pendingBytes() const { return m_pendingBytes; }
    size_t connCount() const { return m_conns.size(); }
    json connsJson() const {
        json a = json::array();
        for (auto& [id, c] : m_conns) a.push_back({{"id", id}, {"provider", c.provider}, {"tx", c.nextTx}, {"rx", c.nextRx},
                                                  {"localClosed", c.localClosed}, {"remoteClosed", c.remoteClosed}});
        return a;
    }

private:
    struct Frame { std::string c, k; uint64_t s; std::string e, b; };
    struct Pending { std::string topic; json frame; bool firstData; };
    struct Conn {
        std::string id, provider; int route = -1, shards = 1;
        std::string txKey, rxKey;
        uint64_t nextTx = 0, nextRx = 0;
        std::map<uint64_t, json> sent;               // seq → frame (for retransmit)
        std::map<uint64_t, std::pair<char, std::string>> rxBuf;  // out-of-order, decrypted
        int64_t gapSince = 0, lastNack = 0, lastTx = 0, lastRx = 0, finishedAt = 0;
        uint64_t nackCtr = 0, hiCtr = 0, knownHi = 0;
        bool hasHi = false;
        std::shared_ptr<z_stream> z;   // measureCompression only
        int openTries = 0; int64_t lastOpen = 0;
        bool hiSent = true, sentData = false, localClosed = false, remoteClosed = false;
    };
    struct Orphan { int64_t since; std::vector<std::pair<std::string, Frame>> frames; };

    // associated data binds every frame to its provider, connection, kind and position
    static std::string ad(const std::string& provider, const std::string& c, char k, uint64_t s) {
        return "mlb/1|" + provider + "|" + c + "|" + k + "|" + std::to_string(s);
    }
    static constexpr uint64_t kNackSpace = 1ull << 63, kHiSpace = 1ull << 62;

    std::string txTopic(const Conn& c) const {
        return m_role == Role::Consumer ? reqTopic(c.provider) : resTopic(m_provider, shardOf(c.id, m_p.shards));
    }
    void log(const std::string& s) { if (m_h.log) m_h.log(s); }

    void queueSeq(Conn& c, char kind, const std::string& plain, int64_t now, const std::string& eph = {}) {
        const uint64_t s = c.nextTx++;
        json f = {{"c", c.id}, {"k", std::string(1, kind)}, {"s", s}, {"b", b64enc(seal(c.txKey, s, plain, ad(c.provider, c.id, kind, s)))}};
        if (!eph.empty()) f["e"] = eph;
        c.sent[s] = f;
        while (c.sent.size() > m_p.keepSent) c.sent.erase(c.sent.begin());
        if (kind == 'd') {
            m_stats.dataPlainOut += plain.size();
            m_stats.dataSealedOut += plain.size() + 16;
            if (m_p.measureCompression) m_stats.dataZlibOut += zlibMeasure(c, plain);
        }
        const bool first = kind == 'd' && !c.sentData;
        if (kind == 'd') c.sentData = true;
        enqueue(txTopic(c), f, first, now);
        c.lastTx = now; c.hiSent = false;
    }
    void enqueue(const std::string& topic, const json& f, bool firstData, int64_t now) {
        if (m_pending.empty()) m_pendingSince = now;
        m_pending.push_back({topic, f, firstData});
        m_pendingBytes += f["b"].get_ref<const std::string&>().size() + 80;
        if (m_pendingBytes >= m_p.maxMessage && m_canSend) flush(now);
    }
    void flushIfDue(int64_t now) {
        if (m_pending.empty()) return;
        int64_t due;
        if (m_role == Role::Consumer) due = m_pendingSince + m_p.consumerFlushMs;
        else {
            bool first = false;
            for (auto& p : m_pending) if (p.firstData) { first = true; break; }
            // the first answer bytes of a connection go out fast (time to first token); everything else, including
            // control frames, rides the batch cadence
            due = first ? m_pendingSince + m_p.firstDataMs : std::max(m_pendingSince, m_lastFlush + m_p.batchMs);
        }
        if (now >= due) flush(now);
    }
    void flush(int64_t now) {
        if (m_pending.empty()) return;
        std::map<std::string, std::vector<json>> byTopic;
        for (auto& p : m_pending) byTopic[p.topic].push_back(std::move(p.frame));
        m_pending.clear(); m_pendingBytes = 0;
        for (auto& [topic, frames] : byTopic) {
            json msg = {{"v", 1}, {"f", json::array()}};
            size_t sz = 0;
            auto emit = [&]() {
                if (msg["f"].empty()) return;
                const std::string out = msg.dump();
                m_stats.msgsOut++; m_stats.bytesOut += out.size(); m_stats.framesOut += msg["f"].size();
                if (m_h.send) m_h.send(topic, out);
                msg["f"] = json::array(); sz = 0;
            };
            for (auto& f : frames) {
                const size_t fs = f["b"].get_ref<const std::string&>().size() + 80;
                if (sz + fs > m_p.maxMessage) emit();
                msg["f"].push_back(std::move(f)); sz += fs;
            }
            emit();
        }
        m_lastFlush = now;
    }

    void sendNack(Conn& c, int64_t now) {
        json missing = json::array();
        uint64_t hi = c.rxBuf.empty() ? c.nextRx : c.rxBuf.rbegin()->first;
        if (c.hasHi && c.knownHi + 1 > hi) hi = c.knownHi + 1;
        for (uint64_t s = c.nextRx; s < hi && missing.size() < 64; s++) if (!c.rxBuf.count(s)) missing.push_back(s);
        if (missing.empty()) return;
        const uint64_t ns = kNackSpace | c.nackCtr++;
        json f = {{"c", c.id}, {"k", "n"}, {"s", ns}, {"b", b64enc(seal(c.txKey, ns, missing.dump(), ad(c.provider, c.id, 'n', ns)))}};
        enqueue(txTopic(c), f, false, now);
        c.lastNack = now; m_stats.nacksOut++;
        if (m_role == Role::Provider && m_canSend) flush(now);   // a stalled consumer stream is worth an off-cadence message
    }
    void sendHi(Conn& c, int64_t now) {
        c.hiSent = true;
        if (c.finishedAt) return;
        const uint64_t hs = kHiSpace | c.hiCtr++;
        json f = {{"c", c.id}, {"k", "h"}, {"s", hs}, {"b", b64enc(seal(c.txKey, hs, std::to_string(c.nextTx - 1), ad(c.provider, c.id, 'h', hs)))}};
        enqueue(txTopic(c), f, false, now);
    }

    void onFrame(const std::string& topic, const Frame& f, int64_t now) {
        auto it = m_conns.find(f.c);
        if (it == m_conns.end()) {
            if (m_role == Role::Provider && f.k == "o") { acceptOpen(topic, f, now); return; }
            if (m_role == Role::Provider && m_seen.count(f.c)) { m_stats.dupFrames++; return; }
            if (m_role == Role::Provider) {   // data before its open (reordered): hold briefly
                auto& o = m_orphans[f.c]; if (o.frames.empty()) o.since = now;
                if (o.frames.size() < 256) o.frames.push_back({topic, f});
            }
            return;
        }
        Conn& c = it->second;
        std::string plain;
        const char k = f.k[0];
        if (k == 'n' || k == 'h') {
            const uint64_t space = k == 'n' ? kNackSpace : kHiSpace;
            if (!(f.s & space) || !open(c.rxKey, f.s, decode(f.b), ad(c.provider, c.id, k, f.s), plain)) { m_stats.badFrames++; return; }
            if (k == 'n') {
                json miss = json::parse(plain, nullptr, false);
                if (!miss.is_array()) return;
                for (auto& s : miss) {
                    if (!s.is_number_unsigned()) continue;
                    auto sf = c.sent.find(s.get<uint64_t>());
                    if (sf != c.sent.end()) { enqueue(txTopic(c), sf->second, false, now); m_stats.retransmits++; }
                }
            } else {
                const uint64_t hi = std::strtoull(plain.c_str(), nullptr, 10);
                if (hi >= c.nextRx && (!c.hasHi || hi > c.knownHi)) {   // the sender is ahead of us: a tail gap
                    if (!hasGap(c)) c.gapSince = now - m_p.nackAfterMs;  // nack right away, the hi already waited
                    c.knownHi = hi; c.hasHi = true;
                }
            }
            return;
        }
        if (f.s < c.nextRx || c.rxBuf.count(f.s)) { m_stats.dupFrames++; return; }
        if (!open(c.rxKey, f.s, decode(f.b), ad(c.provider, c.id, k, f.s), plain)) { m_stats.badFrames++; return; }
        c.lastRx = now;
        if (f.s != c.nextRx) {
            if (!hasGap(c)) c.gapSince = now;
            c.rxBuf[f.s] = {k, std::move(plain)};
            return;
        }
        apply(c, k, plain, now);
        c.nextRx++;
        while (!c.rxBuf.empty() && c.rxBuf.begin()->first == c.nextRx) {
            auto node = c.rxBuf.extract(c.rxBuf.begin());
            apply(c, node.mapped().first, node.mapped().second, now);
            c.nextRx++;
        }
        if (hasGap(c)) c.gapSince = now;   // still a gap, restart its clock
    }

    void acceptOpen(const std::string& topic, const Frame& f, int64_t now) {
        if (m_seen.count(f.c)) { m_stats.dupFrames++; return; }   // a replayed or duplicate open
        if (topic != reqTopic(m_provider)) { m_stats.badFrames++; return; }
        const std::string eph = fromHex(f.e);
        const std::string shared = x25519(m_staticPriv, eph);
        if (shared.empty() || f.s != 0) { m_stats.badFrames++; return; }
        auto k = deriveKeys(shared, f.c);
        std::string plain;
        if (!open(k.c2p, 0, decode(f.b), ad(m_provider, f.c, 'o', 0), plain)) { m_stats.badFrames++; return; }
        if (plain.size() != 8) { m_stats.badFrames++; return; }
        int64_t at = 0; for (char ch : plain) at = (at << 8) | (unsigned char)ch;
        if (now - at > m_p.maxOpenAgeMs || at - now > m_p.maxOpenAgeMs) { m_stats.staleOpens++; return; }
        Conn c; c.id = f.c; c.provider = m_provider; c.txKey = k.p2c; c.rxKey = k.c2p; c.nextRx = 1; c.lastRx = now;
        m_seen.insert(f.c);
        m_stats.connsOpened++;
        m_conns[c.id] = std::move(c);
        if (m_h.remoteOpen) m_h.remoteOpen(f.c);
        auto o = m_orphans.find(f.c);
        if (o != m_orphans.end()) {
            auto frames = std::move(o->second.frames); m_orphans.erase(o);
            for (auto& [t, fr] : frames) onFrame(t, fr, now);
        }
    }

    void apply(Conn& c, char k, const std::string& plain, int64_t now) {
        if (k == 'd') { if (m_h.deliver && !plain.empty()) m_h.deliver(c.id, plain); }
        else if (k == 'x') {
            c.remoteClosed = true;
            if (m_h.remoteClose) m_h.remoteClose(c.id);
            if (!c.localClosed) { c.localClosed = true; queueSeq(c, 'x', std::string(), now); }
            maybeFinish(c, now);
        }
    }
    void maybeFinish(Conn& c, int64_t now) {
        if (c.localClosed && c.remoteClosed && !c.finishedAt) { c.finishedAt = now; m_stats.connsClosed++; }
    }
    // bytes a per-connection deflate stream (level 6, sync flush per frame) produces for this frame
    static size_t zlibMeasure(Conn& c, const std::string& plain) {
        if (!c.z) {
            c.z = std::shared_ptr<z_stream>(new z_stream{}, [](z_stream* z) { deflateEnd(z); delete z; });
            if (deflateInit(c.z.get(), 6) != Z_OK) { c.z.reset(); return plain.size(); }
        }
        z_stream* z = c.z.get();
        std::string out(deflateBound(z, plain.size()) + 64, '\0');
        z->next_in = reinterpret_cast<Bytef*>(const_cast<char*>(plain.data())); z->avail_in = (uInt)plain.size();
        z->next_out = reinterpret_cast<Bytef*>(&out[0]); z->avail_out = (uInt)out.size();
        deflate(z, Z_SYNC_FLUSH);
        return out.size() - z->avail_out;
    }
    static bool hasGap(const Conn& c) { return !c.rxBuf.empty() || (c.hasHi && c.knownHi >= c.nextRx); }
    static std::string decode(const std::string& b) { std::string o; b64dec(b, o); return o; }

    Role m_role;
    Params m_p;
    Hooks m_h;
    std::string m_staticPriv, m_staticPub, m_provider;
    struct Route { std::string provider, bridgePub; int shards; };
    std::vector<Route> m_routes;
    std::map<std::string, Conn> m_conns;
    std::map<std::string, Orphan> m_orphans;
    std::set<std::string> m_seen;
    std::vector<Pending> m_pending;
    size_t m_pendingBytes = 0;
    int64_t m_pendingSince = 0, m_lastFlush = -1000000;
    bool m_canSend = true;
    Stats m_stats;
};

}  // namespace mlb
