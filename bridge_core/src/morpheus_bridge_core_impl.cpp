#include "morpheus_bridge_core_impl.h"
#include "logos_sdk.h"
#include "logos_lp_client.h"
#include "loam/delivery_transport.hpp"
#include "mlb_bridge.hpp"
#include <QTimer>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <set>
#include <filesystem>
#include <fstream>
#include <sys/stat.h>

using mlb::json;
using DT = loam::delivery::DeliveryTransport<LogosMap>;

static const char* kVersion = "0.2.0";

// Config (configure(), persisted as <data>/config.json; MORPHEUS_BRIDGE_CONFIG = JSON text or @file overrides at start):
// {
//   "role": "provider" | "consumer",
//   "network": { delivery node options; default logos.test without RLN },  "rln": false,
//   "batchMs": 1000, "shards": 1, "peerlessSeconds": 30,
//   "provider": { "address": "0x…", "pnode": "127.0.0.1:3334" },
//   "routes":   [ { "provider": "0x…", "bridgeKey": "<hex>", "listen": 3989, "shards": 1 } ]
// }
struct MorpheusBridgeCoreImpl::State {
    std::string dataDir;
    json cfg = json::object();
    std::string keyPriv;
    std::string status = "Not configured";
    std::string lastError;
    std::unique_ptr<logos::LpClient> raw;
    std::vector<logos::LpSubscription> subs;
    std::unique_ptr<DT> t;
    std::string netKey;   // the network config the transport was made with
    bool ready = false;
    int64_t failedAt = 0; int failures = 0;
    mlb::Bridge* bridge = nullptr;
    std::string addrs, peerId;
    int64_t lastStat = 0;
    // the transport subscribes messageReceived twice (once more after ready, for an old SDK bug), so every
    // message arrives twice: drop repeats by message hash
    std::set<std::string> seen; std::deque<std::string> seenOrder;
    bool firstSight(const std::string& h) {
        if (h.empty()) return true;
        if (!seen.insert(h).second) return false;
        seenOrder.push_back(h);
        if (seenOrder.size() > 4096) { seen.erase(seenOrder.front()); seenOrder.pop_front(); }
        return true;
    }
    uint64_t dupMsgs = 0;
    int64_t lastTick = 0;
    int meshPeers = -1; bool metricsSeen = false;
    bool rxHistory = false;   // set around the transport's synchronous onFrame for a Store replay
    std::set<std::string> joined;
};

static int64_t nowMs() { return mlb::Bridge::now(); }
static void mlbLog(const std::string& s) { std::fprintf(stderr, "[morpheus_bridge] %s\n", s.c_str()); }

static std::string homeDir() { const char* h = std::getenv("HOME"); return h ? h : "/tmp"; }
static bool writePrivate(const std::string& path, const std::string& data) {
    const std::string tmp = path + ".tmp";
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); if (!f) return false; f << data; if (!f) return false; }
    ::chmod(tmp.c_str(), 0600);
    std::error_code ec; std::filesystem::rename(tmp, path, ec);
    return !ec;
}
static std::string readFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary); if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static std::string lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
static bool isAddr(const std::string& a) {
    if (a.size() != 42 || a[0] != '0' || (a[1] != 'x' && a[1] != 'X')) return false;
    for (size_t i = 2; i < a.size(); i++) if (!std::isxdigit((unsigned char)a[i])) return false;
    return true;
}

// Validate and normalise a config; "" on success, else the reason.
static std::string checkConfig(json& c) {
    if (!c.is_object()) return "config must be a JSON object";
    const std::string role = c.value("role", "");
    if (role != "provider" && role != "consumer") return "role must be \"provider\" or \"consumer\"";
    if (c.contains("network") && !c["network"].is_object()) return "network must be an object";
    if (c.contains("batchMs") && (!c["batchMs"].is_number_integer() || c["batchMs"].get<int64_t>() < 50 || c["batchMs"].get<int64_t>() > 10000)) return "batchMs: 50..10000";
    if (c.contains("shards") && (!c["shards"].is_number_integer() || c["shards"].get<int>() < 1 || c["shards"].get<int>() > 16)) return "shards: 1..16";
    if (role == "provider") {
        auto& p = c["provider"];
        if (!p.is_object() || !isAddr(p.value("address", ""))) return "provider.address must be the provider's 0x address";
        p["address"] = lower(p["address"].get<std::string>());
        const std::string pn = p.value("pnode", "127.0.0.1:3334");
        if (pn.rfind(':') == std::string::npos) return "provider.pnode must be host:port";
        p["pnode"] = pn;
    } else {
        if (!c["routes"].is_array() || c["routes"].empty()) return "routes: at least one {provider, listen[, bridgeKey]}";
        for (auto& r : c["routes"]) {
            if (!r.is_object() || !isAddr(r.value("provider", ""))) return "route.provider must be a 0x address";
            r["provider"] = lower(r["provider"].get<std::string>());
            if (r.contains("bridgeKey") && mlb::fromHex(r.value("bridgeKey", "")).size() != 32) return "route.bridgeKey must be 32 bytes hex (or left out: learned from the provider's signed announcement)";
            if (!r["listen"].is_number_integer() || r["listen"].get<int>() < 1 || r["listen"].get<int>() > 65535) return "route.listen must be a port";
        }
    }
    return "";
}

MorpheusBridgeCoreImpl::~MorpheusBridgeCoreImpl() {
    if (m_life) { std::lock_guard<std::mutex> g(m_life->mu); m_life->self = nullptr; }
    if (m_s) { delete m_s->bridge; m_s->bridge = nullptr; m_s->subs.clear(); m_s->t.reset(); }
    if (m_timer) { m_timer->stop(); delete m_timer; m_timer = nullptr; }
}

void MorpheusBridgeCoreImpl::withSelf(const std::shared_ptr<Life>& life, std::function<void(MorpheusBridgeCoreImpl*)> fn) {
    if (!life) return;
    QTimer* timer = nullptr;
    { std::lock_guard<std::mutex> g(life->mu); if (!life->self) return; timer = life->self->m_timer; }
    if (!timer) return;
    QMetaObject::invokeMethod(timer, [life, fn] {
        MorpheusBridgeCoreImpl* s = nullptr;
        { std::lock_guard<std::mutex> g(life->mu); s = life->self; }
        if (s) { std::lock_guard<std::recursive_mutex> lk(s->m_mtx); fn(s); }
    }, Qt::QueuedConnection);
}

void MorpheusBridgeCoreImpl::onContextReady() {
    m_life = std::make_shared<Life>(); m_life->self = this;
    m_s = std::make_shared<State>();
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    std::string dir;
    if (const char* ov = std::getenv("MORPHEUS_BRIDGE_DATA")) dir = ov;
    if (dir.empty()) { try { dir = instancePersistencePath(); } catch (...) {} }
    if (dir.empty()) dir = homeDir() + "/.morpheus_bridge";
    std::error_code ec; std::filesystem::create_directories(dir, ec);
    ::chmod(dir.c_str(), 0700);
    m_s->dataDir = dir;
    loadKey();
    loadConfig();
    mlbLog("data " + dir + ", bridge key " + mlb::toHex(mlb::x25519PublicOf(m_s->keyPriv)) + ", role " + m_s->cfg.value("role", "(none)"));
    // calls to other modules are refused inside onContextReady (Basecamp 0.3): the timer starts them
    m_timer = new QTimer();
    QObject::connect(m_timer, &QTimer::timeout, [this] { std::lock_guard<std::recursive_mutex> lk2(m_mtx); tick(); });
    m_timer->start(1000);
}

void MorpheusBridgeCoreImpl::loadKey() {
    const std::string path = m_s->dataDir + "/bridge_key.hex";
    std::string k = mlb::fromHex(readFile(path).substr(0, 64));
    if (k.size() != 32) {
        k = mlb::x25519Generate().priv;
        writePrivate(path, mlb::toHex(k));
    }
    m_s->keyPriv = k;
}

void MorpheusBridgeCoreImpl::loadConfig() {
    std::string text;
    if (const char* ov = std::getenv("MORPHEUS_BRIDGE_CONFIG")) text = (ov[0] == '@') ? readFile(ov + 1) : std::string(ov);
    if (text.empty()) text = readFile(m_s->dataDir + "/config.json");
    if (text.empty()) return;
    json c = json::parse(text, nullptr, false);
    const std::string why = checkConfig(c);
    if (!why.empty()) { m_s->lastError = "config: " + why; mlbLog(m_s->lastError); return; }
    m_s->cfg = c;
    m_s->status = "Starting";
}

void MorpheusBridgeCoreImpl::tick() {
    auto& s = *m_s;
    if (s.cfg.empty()) return;
    if (!s.t) {
        const int64_t backoff = std::min<int64_t>(60000, 5000LL << std::min(s.failures, 4));
        if (s.failures == 0 || nowMs() - s.failedAt >= backoff) startTransport();
        return;
    }
    if (!s.t->ready() && s.t->status().rfind("error", 0) == 0) {   // a node that failed to start: replace it
        stopAll(false);
        return;
    }
    if (nowMs() - s.lastTick >= 3000) { s.lastTick = nowMs(); s.t->tick(nowMs()); }   // polls metrics: every 3 s
    if (s.ready && !s.t->ready()) { s.ready = false; s.status = "Reconnecting"; }
    if (s.bridge && nowMs() - s.lastStat >= 30000) {
        s.lastStat = nowMs();
        mlbLog("stat " + s.bridge->tunnel().stats().toJson().dump());
    }
}

void MorpheusBridgeCoreImpl::startTransport() {
    auto& s = *m_s;
    auto life = m_life;
    auto hop = [life](std::function<void(MorpheusBridgeCoreImpl*)> fn) {
        withSelf(life, [fn](MorpheusBridgeCoreImpl* self) { if (self->m_s && self->m_s->t) fn(self); });
    };
    auto res = [hop](DT::Cb cb) { return [hop, cb](StdLogosResult r) { hop([cb, r](MorpheusBridgeCoreImpl*) { cb(r.success, r.error); }); }; };
    auto text = [hop](std::function<void(bool, const std::string&)> cb) {
        return [hop, cb](StdLogosResult r) {
            const std::string v = r.value.is_string() ? r.value.get<std::string>() : r.value.dump();
            hop([cb, r, v](MorpheusBridgeCoreImpl*) { cb(r.success, v); });
        };
    };
    s.raw = std::make_unique<logos::LpClient>("delivery_module", "morpheus_bridge_core");
    State* st = m_s.get();
    DT::Ops ops;
    ops.createNode = [this, res](const std::string& cfg, DT::Cb cb) { modules().delivery_module.createNodeAsync(cfg, res(cb)); };
    ops.start = [this, res](DT::Cb cb) { modules().delivery_module.startAsync(res(cb)); };
    ops.stop = [this, res](DT::Cb cb) { modules().delivery_module.stopAsync(res(cb)); };
    ops.subscribe = [this, res](const std::string& t, DT::Cb cb) { modules().delivery_module.subscribeAsync(t, res(cb)); };
    // delivery_module 0.4: send takes raw bytes. The transport hands us its payload form (an array of byte values,
    // or a string): pass those bytes on unchanged, so the wire stays what both bridges decode.
    ops.sendRaw = [this, res](const std::string& t, const LogosMap& p, DT::Cb cb) {
        std::vector<uint8_t> bytes;
        if (p.is_array()) { bytes.reserve(p.size()); for (auto& v : p) bytes.push_back((uint8_t)v.get<unsigned>()); }
        else if (p.is_string()) { const std::string str = p.get<std::string>(); bytes.assign(str.begin(), str.end()); }
        modules().delivery_module.sendAsync(t, bytes, [res, cb](StdLogosResult r) {
            if (!r.success) mlbLog("send failed: " + r.error);
            res(cb)(r);
        });
    };
    // the transport polls metrics for peers; we also read the gossipsub mesh from them: the tunnel only sends
    // while the node has mesh peers (before that, publishes go nowhere; ADR 0005)
    ops.metrics = [this, text](std::function<void(bool, const std::string&)> cb) {
        modules().delivery_module.getNodeInfoAsync("Metrics", text([this, cb](bool ok, const std::string& v) {
            if (ok) onMetrics(v);
            cb(ok, v);
        }));
    };
    ops.connectionStatus = [this, text](std::function<void(bool, const std::string&)> cb) { modules().delivery_module.getConnectionStatusAsync(text(cb)); };
    // RAW messageReceived: [hash, contentTopic, payload, (source,) ts]; the payload untouched
    ops.onMessage = [st, hop](DT::RecvCb rcb) {
        auto sub = st->raw->subscribe("messageReceived", [hop, rcb](nlohmann::json a) {
            if (!a.is_array() || a.size() < 4) return;
            const std::string topic = a.at(1).is_string() ? a.at(1).get<std::string>() : std::string();
            const int64_t ts = a.back().is_number() ? (int64_t)a.back().get<double>() : 0;
            const std::string hash = a.at(0).is_string() ? a.at(0).get<std::string>() : a.at(0).dump();
            // delivery v0.3: [hash, topic, payload, source, ts]; source "history" = replayed from a Store
            const bool history = a.size() >= 5 && a.at(3).is_string() && a.at(3).get<std::string>() == "history";
            LogosMap payload = a.at(2);
            hop([rcb, topic, payload, ts, hash, history](MorpheusBridgeCoreImpl* self) {
                if (!self->m_s->firstSight(hash)) { self->m_s->dupMsgs++; return; }
                self->m_s->rxHistory = history;
                rcb(topic, "", payload, ts);
                self->m_s->rxHistory = false;
            });
        });
        if (sub.valid()) st->subs.push_back(std::move(sub));
    };
    ops.onNodeStarted = [st, hop](std::function<void(bool, const std::string&)> cb) {
        auto sub = st->raw->subscribe("nodeStarted", [hop, cb](nlohmann::json a) {
            if (!a.is_array() || a.empty()) return;
            const bool ok = a.at(0).is_boolean() && a.at(0).get<bool>();
            const std::string msg = (a.size() > 1 && a.at(1).is_string()) ? a.at(1).get<std::string>() : std::string();
            hop([cb, ok, msg](MorpheusBridgeCoreImpl*) { cb(ok, msg); });
        });
        if (sub.valid()) st->subs.push_back(std::move(sub));
    };
    DT::Config cfg;
    json net = s.cfg.contains("network") ? s.cfg["network"] : json{{"preset", "logos.test"}};
    s.netKey = net.dump();
    cfg.nodeConfigJson = loam::delivery::nodeConfig<LogosMap>(LogosMap(net), s.cfg.value("rln", false)).dump();
    cfg.rln = s.cfg.value("rln", false);
    cfg.useChannels = false;   // plain relay: the tunnel does its own NACK/retransmit
    // the transport restarts a node that sits at 0 peers (re-dials the entry nodes); on a private network whose
    // peers dial US that would change our peer id under them: "peerlessSeconds": 0 turns it off
    cfg.peerlessSeconds = s.cfg.value("peerlessSeconds", 30);
    cfg.senderId = "mlb-" + mlb::toHex(mlb::randomBytes(4));
    mlbLog("delivery node config " + cfg.nodeConfigJson);
    s.t = std::make_unique<DT>(std::move(ops), std::move(cfg));
    s.t->onFrame = [this](const loam::delivery::Frame& f) {
        if (m_s->bridge) m_s->bridge->onMessage(f.topic, f.bytes, m_s->rxHistory);
    };
    s.t->onReady = [this, text] {
        auto& s2 = *m_s;
        s2.ready = true; s2.failures = 0; s2.status = "Running";
        mlbLog("delivery node ready");
        if (!s2.bridge) startBridge();
        joinTopics();
        modules().delivery_module.getNodeInfoAsync("MyMultiaddresses", text([this](bool ok, const std::string& v) { if (ok) m_s->addrs = v; }));
        modules().delivery_module.getNodeInfoAsync("MyPeerId", text([this](bool ok, const std::string& v) { if (ok) m_s->peerId = v; }));
    };
    s.t->onError = [this](const std::string& e) {
        m_s->failures++; m_s->failedAt = nowMs();
        m_s->lastError = "node: " + e; m_s->status = "Node error";
        mlbLog("node error: " + e);
    };
    s.t->onWarning = [](const std::string& w) { mlbLog("transport: " + w); };
    s.status = "Connecting";
    s.t->start();
}

void MorpheusBridgeCoreImpl::startBridge() {
    auto& s = *m_s;
    const bool provider = s.cfg.value("role", "") == "provider";
    mlb::Params p;
    p.batchMs = s.cfg.value("batchMs", (int64_t)1000);
    p.shards = s.cfg.value("shards", 1);
    p.measureCompression = s.cfg.value("measureCompression", false);
    State* st = m_s.get();
    auto send = [st](const std::string& topic, const std::string& bytes) {
        if (st->t && !st->t->send(topic, bytes)) mlbLog("dropped a message on " + topic + " (node not ready)");
    };
    s.bridge = new mlb::Bridge(provider ? mlb::Tunnel::Role::Provider : mlb::Tunnel::Role::Consumer, p, send, mlbLog);
    if (provider) {
        const std::string pn = s.cfg["provider"]["pnode"].get<std::string>();
        const auto c = pn.rfind(':');
        s.bridge->setProvider(s.keyPriv, s.cfg["provider"]["address"].get<std::string>(),
                              QString::fromStdString(pn.substr(0, c)), (quint16)std::stoi(pn.substr(c + 1)));
        applyCert();
    } else {
        for (auto& r : s.cfg["routes"]) {
            std::string err;
            if (!s.bridge->addRoute(r["provider"].get<std::string>(), mlb::fromHex(r.value("bridgeKey", "")),
                                    r.value("shards", 1), (quint16)r["listen"].get<int>(), &err)) {
                s.lastError = "listen " + std::to_string(r["listen"].get<int>()) + ": " + err;
                mlbLog(s.lastError);
            }
        }
    }
    s.bridge->onTopicsChanged = [this] { joinTopics(); };
    s.bridge->setCanSend(meshOk());
    mlbLog(std::string("bridge started as ") + (provider ? "provider" : "consumer"));
}

void MorpheusBridgeCoreImpl::joinTopics() {
    auto& s = *m_s;
    if (!s.t || !s.bridge) return;
    for (auto& t : s.bridge->topics()) if (s.joined.insert(t).second) s.t->join(t);
}

// Sum of libp2p_gossipsub_peers_per_topic_mesh; -1 when the metric isn't reported (then we don't gate)
static int meshPeersOf(const std::string& metrics) {
    int total = -1; size_t pos = 0;
    const std::string key = "libp2p_gossipsub_peers_per_topic_mesh";
    while ((pos = metrics.find(key, pos)) != std::string::npos) {
        const size_t eol = metrics.find('\n', pos);
        const std::string line = metrics.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos += key.size();
        if (line.size() > key.size() && (line[key.size()] == '{' || line[key.size()] == ' ')) {
            const size_t sp = line.rfind(' ');
            if (sp == std::string::npos) continue;
            if (total < 0) total = 0;
            total += (int)std::atof(line.c_str() + sp + 1);
        }
    }
    return total;
}

// hold sends until metrics were read once; then send while the mesh has peers (a node that doesn't report the
// metric, -1, isn't gated)
bool MorpheusBridgeCoreImpl::meshOk() const { return m_s->metricsSeen && m_s->meshPeers != 0; }

void MorpheusBridgeCoreImpl::onMetrics(const std::string& v) {
    auto& s = *m_s;
    const int mesh = meshPeersOf(v);
    if (mesh != s.meshPeers) mlbLog("relay mesh peers: " + std::to_string(mesh) + (mesh == 0 ? " (holding sends)" : ""));
    s.meshPeers = mesh; s.metricsSeen = true;
    if (s.bridge) s.bridge->setCanSend(meshOk());
}

// provider: the signed bridge certificate from config ("provider.cert") or <data>/cert.json
void MorpheusBridgeCoreImpl::applyCert() {
    auto& s = *m_s;
    if (!s.bridge) return;
    json cert = s.cfg["provider"].contains("cert") ? s.cfg["provider"]["cert"] : json::parse(readFile(s.dataDir + "/cert.json"), nullptr, false);
    if (!cert.is_object()) { mlbLog("no bridge certificate: not announcing (consumers need this bridge key configured by hand)"); return; }
    const std::string why = s.bridge->setCert(cert, s.cfg.value("shards", 1));
    if (!why.empty()) { s.lastError = "certificate: " + why; mlbLog(s.lastError); return; }
    mlbLog("announcing the bridge certificate (expires " + std::to_string(cert["expires"].get<int64_t>()) + ")");
}

void MorpheusBridgeCoreImpl::stopAll(bool keepTransport) {
    auto& s = *m_s;
    if (s.bridge) { s.bridge->deleteLater(); s.bridge = nullptr; }
    if (!keepTransport) { s.subs.clear(); s.t.reset(); s.raw.reset(); s.ready = false; s.joined.clear(); s.meshPeers = -1; s.metricsSeen = false; }
}

// ── public API ──────────────────────────────────────────────────────────────────────────────────

std::string MorpheusBridgeCoreImpl::about() {
    return json{{"name", "morpheus_bridge_core"}, {"version", kVersion},
                {"what", "Tunnels Morpheus proxy-router connections (C-node <-> P-node) over Logos Delivery: sealed, provider replies multiplexed"},
                {"wire", "mlb/1"}}.dump();
}

std::string MorpheusBridgeCoreImpl::status() {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s) return json{{"status", "Starting"}}.dump();
    auto& s = *m_s;
    json o = {{"version", kVersion}, {"status", s.status}, {"ready", s.ready}, {"role", s.cfg.value("role", "")},
              {"bridgeKey", mlb::toHex(mlb::x25519PublicOf(s.keyPriv))}, {"dataDir", s.dataDir}};
    if (!s.lastError.empty()) o["error"] = s.lastError;
    if (s.t) { o["node"] = s.t->status(); o["dupMsgsDropped"] = s.dupMsgs; }
    if (s.bridge) { o["tunnel"] = s.bridge->status(); o["topics"] = s.bridge->topics(); }
    o["meshPeers"] = s.meshPeers; o["sending"] = s.bridge ? s.bridge->tunnel().canSend() : false;
    json c = s.cfg; o["config"] = c;
    return o.dump();
}

std::string MorpheusBridgeCoreImpl::configure(std::string configJson) {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s) return json{{"ok", false}, {"error", "not ready"}}.dump();
    json c = json::parse(configJson, nullptr, false);
    const std::string why = checkConfig(c);
    if (!why.empty()) return json{{"ok", false}, {"error", why}}.dump();
    if (!writePrivate(m_s->dataDir + "/config.json", c.dump(2))) return json{{"ok", false}, {"error", "cannot save config"}}.dump();
    const json net = c.contains("network") ? c["network"] : json{{"preset", "logos.test"}};
    const bool sameNet = m_s->t && net.dump() == m_s->netKey;
    stopAll(sameNet);
    m_s->cfg = c; m_s->lastError.clear(); m_s->failures = 0;
    if (sameNet && m_s->ready) {
        startBridge();
        joinTopics();
    } else m_s->status = "Starting";
    return json{{"ok", true}, {"bridgeKey", mlb::toHex(mlb::x25519PublicOf(m_s->keyPriv))}}.dump();
}

std::string MorpheusBridgeCoreImpl::certMessage(std::string days) {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s) return json{{"ok", false}, {"error", "not ready"}}.dump();
    if (m_s->cfg.value("role", "") != "provider") return json{{"ok", false}, {"error", "configure the provider role first"}}.dump();
    int d = std::atoi(days.c_str()); if (d < 1 || d > 365) d = 90;
    const std::string provider = m_s->cfg["provider"]["address"].get<std::string>();
    const std::string key = mlb::toHex(mlb::x25519PublicOf(m_s->keyPriv));
    const int64_t expires = nowMs() / 1000 + (int64_t)d * 86400;
    return json{{"ok", true}, {"message", mlb::certMessage(provider, key, expires)}, {"provider", provider}, {"bridgeKey", key},
                {"expires", expires}, {"howto", "sign message with the provider's key (EIP-191 personal_sign, e.g. cast wallet sign), then setCert({provider, bridgeKey, expires, sig})"}}.dump();
}

std::string MorpheusBridgeCoreImpl::setCert(std::string certJson) {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s) return json{{"ok", false}, {"error", "not ready"}}.dump();
    json c = json::parse(certJson, nullptr, false);
    std::string why = mlb::verifyCert(c, nowMs() / 1000);
    if (why.empty() && m_s->cfg.value("role", "") == "provider" && c.value("provider", "") != m_s->cfg["provider"].value("address", "")) why = "the certificate is for another provider";
    if (why.empty() && c.value("bridgeKey", "") != mlb::toHex(mlb::x25519PublicOf(m_s->keyPriv))) why = "the certificate names another bridge key";
    if (!why.empty()) return json{{"ok", false}, {"error", why}}.dump();
    if (!writePrivate(m_s->dataDir + "/cert.json", c.dump(2))) return json{{"ok", false}, {"error", "cannot save"}}.dump();
    if (m_s->cfg.contains("provider")) m_s->cfg["provider"].erase("cert");   // the stored one wins from now on
    applyCert();
    return json{{"ok", true}}.dump();
}

std::string MorpheusBridgeCoreImpl::bridgeKey() {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    return m_s ? mlb::toHex(mlb::x25519PublicOf(m_s->keyPriv)) : std::string();
}

std::string MorpheusBridgeCoreImpl::nodeInfo() {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s) return "{}";
    json a = json::parse(m_s->addrs, nullptr, false);
    return json{{"peerId", m_s->peerId}, {"addrs", a.is_discarded() ? json(m_s->addrs) : a}}.dump();
}
