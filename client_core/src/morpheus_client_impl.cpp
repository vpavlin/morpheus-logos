#include "morpheus_client_impl.h"
#include "logos_sdk.h"
#include "mlb_crypto.hpp"
#include "mlb_eth.hpp"
#include <nlohmann/json.hpp>
#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QPointer>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <map>
#include <fstream>
#include <sys/stat.h>

using json = nlohmann::json;
static const char* kVersion = "0.1.3";
// The testbed on the office mesh (atlas): config, filtered chain RPC, faucet. MORPHEUS_GATEWAY or setGateway() override.
static const char* kDefaultGateway = "http://[fdb0:9afc:a5ef:1b53:ddb5:f076:5ba1:6aad]:8547";
static const int kDefaultApiPort = 8790;

static int64_t nowMs() { return QDateTime::currentMSecsSinceEpoch(); }
static void logf(const std::string& s) { std::fprintf(stderr, "[morpheus_client] %s\n", s.c_str()); }
static std::string readFile(const std::string& p) {
    std::ifstream f(p, std::ios::binary); if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static bool writePrivate(const std::string& path, const std::string& data) {
    const std::string tmp = path + ".tmp";
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); if (!f) return false; f << data; if (!f) return false; }
    ::chmod(tmp.c_str(), 0600);
    std::error_code ec; std::filesystem::rename(tmp, path, ec);
    return !ec;
}
// the directory this plugin was loaded from: the bundled consumer node lives next to it
static std::string pluginDir() {
    Dl_info info;
    if (dladdr((void*)&pluginDir, &info) && info.dli_fname) return std::filesystem::path(info.dli_fname).parent_path().string();
    return {};
}
static quint16 freePort() {
    QTcpServer s; s.listen(QHostAddress::LocalHost, 0); const quint16 p = s.serverPort(); s.close(); return p;
}

struct MorpheusClientImpl::State {
    std::string dataDir, gateway, walletKey, wallet, error, phase = "starting";
    json net;                         // the gateway's /config
    std::string ethWei = "0", morWei = "0";
    bool fundAsked = false, bridgeConfigured = false, wantRunning = true;
    QNetworkAccessManager* nam = nullptr;
    QProcess* node = nullptr;
    quint16 webPort = 0, proxyPort = 0;
    std::string cookie;
    int64_t nodeStartedAt = 0, lastBalance = 0, lastConfig = 0;
    std::string sessionId; int64_t sessionEnds = 0; bool opening = false;
    std::vector<std::function<void(const std::string& err)>> waitingForSession;
    QTcpServer* api = nullptr; quint16 apiPort = 0;
    uint64_t chats = 0, sessionsOpened = 0;
    struct ChatJob { std::string state = "running", answer, error; int64_t at = 0; };
    std::map<std::string, ChatJob> chatJobs;
    // the consumer bridge: ready = listening, the relay mesh up, the provider's key learned
    bool bridgeReady = false; std::string bridgeState; int64_t lastBridgePoll = 0;
    struct Waiter { int64_t deadline; std::function<void(const std::string&)> done; };
    std::vector<Waiter> waitingForBridge;
};

// ── small HTTP helpers (Qt network, async) ──────────────────────────────────────────────────────
static void httpJson(QNetworkAccessManager* nam, const QString& method, const QString& url, const json& body,
                     std::function<void(int code, const json& j, const std::string& raw)> cb, const QByteArray& auth = {}) {
    QNetworkRequest rq{QUrl(url)};
    rq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    rq.setTransferTimeout(180000);
    if (!auth.isEmpty()) rq.setRawHeader("Authorization", auth);
    QNetworkReply* r = method == "GET" ? nam->get(rq) : nam->post(rq, QByteArray::fromStdString(body.is_null() ? std::string() : body.dump()));
    QObject::connect(r, &QNetworkReply::finished, r, [r, cb] {
        const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const std::string raw = r->readAll().toStdString();
        json j = json::parse(raw, nullptr, false);
        r->deleteLater();
        cb(code ? code : -1, j.is_discarded() ? json() : j, raw.empty() ? r->errorString().toStdString() : raw);
    });
}

MorpheusClientImpl::~MorpheusClientImpl() {
    if (m_life) { std::lock_guard<std::mutex> g(m_life->mu); m_life->self = nullptr; }
    if (m_s && m_s->node) { m_s->node->terminate(); if (!m_s->node->waitForFinished(5000)) m_s->node->kill(); }
    if (m_timer) { m_timer->stop(); delete m_timer; m_timer = nullptr; }
}

void MorpheusClientImpl::onContextReady() {
    m_life = std::make_shared<Life>(); m_life->self = this;
    m_s = std::make_shared<State>();
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    std::string dir;
    if (const char* d = std::getenv("MORPHEUS_CLIENT_DATA")) dir = d;
    if (dir.empty()) { try { dir = instancePersistencePath(); } catch (...) {} }
    if (dir.empty()) { const char* h = std::getenv("HOME"); dir = std::string(h ? h : "/tmp") + "/.morpheus_client"; }
    std::error_code ec; std::filesystem::create_directories(dir + "/node", ec);
    ::chmod(dir.c_str(), 0700);
    m_s->dataDir = dir;
    // the wallet: created here, never leaves this machine
    std::string key = mlb::fromHex(readFile(dir + "/wallet.key").substr(0, 64));
    if (key.size() != 32) { key = mlb::randomBytes(32); writePrivate(dir + "/wallet.key", mlb::toHex(key)); }
    m_s->walletKey = key;
    m_s->wallet = mlb::eth::addressOfKey(key);
    json saved = json::parse(readFile(dir + "/client.json"), nullptr, false);
    m_s->gateway = std::getenv("MORPHEUS_GATEWAY") ? std::getenv("MORPHEUS_GATEWAY") : (saved.is_object() ? saved.value("gateway", kDefaultGateway) : kDefaultGateway);
    m_s->wantRunning = saved.is_object() ? saved.value("running", true) : true;
    logf("data " + dir + ", wallet " + m_s->wallet + ", gateway " + m_s->gateway);
    // other modules can't be called inside onContextReady (Basecamp 0.3): everything starts on the timer
    m_timer = new QTimer();
    QObject::connect(m_timer, &QTimer::timeout, [this] { std::lock_guard<std::recursive_mutex> lk2(m_mtx); tick(); });
    m_timer->start(1000);
}

// ── the consumer node (Morpheus proxy-router) ───────────────────────────────────────────────────

static std::string nodeBinaryName() { return "morpheus-router"; }

// The bundled binary, copied into our data dir (the plugin dir may be read-only, and the copy gets +x)
static std::string installNode(const std::string& dataDir, std::string& err) {
    const std::string src = pluginDir() + "/" + nodeBinaryName();
    const std::string dst = dataDir + "/node/" + nodeBinaryName();
    std::error_code ec;
    if (!std::filesystem::exists(src, ec)) { err = "the consumer node isn't in this package (" + src + ")"; return {}; }
    const auto ss = std::filesystem::file_size(src, ec);
    if (!std::filesystem::exists(dst, ec) || std::filesystem::file_size(dst, ec) != ss) {
        std::filesystem::copy_file(src, dst, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) { err = "copying the consumer node: " + ec.message(); return {}; }
    }
    ::chmod(dst.c_str(), 0755);
    return dst;
}

void MorpheusClientImpl::tick() {
    auto& s = *m_s;
    if (!s.nam) s.nam = new QNetworkAccessManager();
    auto life = m_life;
    auto self = [life](std::function<void(MorpheusClientImpl*)> fn) {
        return [life, fn]() {
            MorpheusClientImpl* p = nullptr;
            { std::lock_guard<std::mutex> g(life->mu); p = life->self; }
            if (p) { std::lock_guard<std::recursive_mutex> lk(p->m_mtx); fn(p); }
        };
    };

    // 1. the network's description
    if (s.net.is_null()) {
        if (nowMs() - s.lastConfig < 10000) return;
        s.lastConfig = nowMs();
        s.phase = "reading the network config";
        // a gateway (…/config) or a static network description (a URL ending in .json, e.g. the testnet's)
        const bool staticFile = s.gateway.size() > 5 && s.gateway.compare(s.gateway.size() - 5, 5, ".json") == 0;
        httpJson(s.nam, "GET", QString::fromStdString(staticFile ? s.gateway : s.gateway + "/config"), json(), [life, self](int code, const json& j, const std::string& raw) {
            self([code, j, raw](MorpheusClientImpl* p) {
                if (code != 200 || !j.is_object() || !j.contains("diamond")) { p->m_s->error = "gateway " + p->m_s->gateway + ": " + (code > 0 ? std::to_string(code) + " " : "") + raw.substr(0, 200); return; }
                p->m_s->net = j; p->m_s->error.clear();
                logf("network: " + j.value("network", "") + ", provider " + j["provider"].value("address", ""));
            })();
        });
        return;
    }

    // 2. the consumer bridge: a route to the provider on the endpoint the C-node dials (from the registry)
    if (!s.bridgeConfigured) {
        const std::string ep = s.net["provider"].value("endpoint", "127.0.0.1:3989");
        const int listen = std::atoi(ep.substr(ep.rfind(':') + 1).c_str());
        json bcfg = {{"role", "consumer"}, {"routes", json::array({{{"provider", s.net["provider"]["address"]}, {"listen", listen}}})}};
        s.bridgeConfigured = true;   // one attempt per (re)configuration; errors show in status
        s.phase = "configuring the Logos Delivery bridge";
        modules().morpheus_bridge_core.configureAsync(bcfg.dump(), [self](std::string r) {
            self([r](MorpheusClientImpl* p) {
                json j = json::parse(r, nullptr, false);
                if (!j.is_object() || !j.value("ok", false)) {
                    p->m_s->error = "bridge: " + (r.empty() ? std::string("no answer (is morpheus_bridge_core installed?)") : r.substr(0, 300));
                    p->m_s->bridgeConfigured = false;
                }
            })();
        });
        return;
    }

    // 2b. is the bridge ready? (it listens only once its Delivery node runs: 15 s to 2 min on the public network)
    if (nowMs() - s.lastBridgePoll > 3000) {
        s.lastBridgePoll = nowMs();
        const std::string provider = s.net["provider"].value("address", "");
        modules().morpheus_bridge_core.statusAsync([self, provider](std::string r) {
            self([r, provider](MorpheusClientImpl* p) {
                auto& st = *p->m_s;
                json v = json::parse(r, nullptr, false);
                bool ready = false; std::string why = "no answer from morpheus_bridge_core";
                if (v.is_object()) {
                    const bool running = v.value("status", "") == "Running";
                    const bool sending = v.value("sending", false);
                    const bool known = v.contains("tunnel") && v["tunnel"]["directory"]["known"].contains(provider);
                    ready = running && sending && known;
                    why = !running ? "Delivery node " + v.value("status", "?") : !sending ? "waiting for relay peers"
                        : !known ? "waiting for the provider's signed announcement" : "ready";
                }
                if (ready != st.bridgeReady) logf(std::string("bridge ") + (ready ? "ready" : "not ready: " + why));
                st.bridgeReady = ready; st.bridgeState = why;
                if (ready && !st.waitingForBridge.empty()) {
                    auto w = std::move(st.waitingForBridge); st.waitingForBridge.clear();
                    for (auto& x : w) p->ensureSession(x.done);
                }
            })();
        });
        for (auto it = s.waitingForBridge.begin(); it != s.waitingForBridge.end();) {
            if (nowMs() > it->deadline) { auto d = it->done; it = s.waitingForBridge.erase(it); d("Logos Delivery isn't ready (" + s.bridgeState + ")"); }
            else ++it;
        }
    }

    // 3. balances (every 15 s) and, on a testbed, a one-time faucet request for an empty wallet
    if (nowMs() - s.lastBalance > 15000) {
        s.lastBalance = nowMs();
        const QString rpc = QString::fromStdString(s.net.value("rpc", ""));
        const std::string addrWord = std::string(24, '0') + s.wallet.substr(2);
        json batch = json::array({{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "eth_getBalance"}, {"params", {s.wallet, "latest"}}},
                                  {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "eth_call"}, {"params", {{{"to", s.net["mor"]}, {"data", "0x70a08231" + addrWord}}, "latest"}}}});
        httpJson(s.nam, "POST", rpc, batch, [self](int code, const json& j, const std::string&) {
            self([code, j](MorpheusClientImpl* p) {
                if (code != 200 || !j.is_array()) return;
                for (auto& r : j) {
                    if (!r.contains("result") || !r["result"].is_string()) continue;
                    (r.value("id", 0) == 1 ? p->m_s->ethWei : p->m_s->morWei) = r["result"].get<std::string>();
                }
                auto zero = [](const std::string& h) { return h.find_first_not_of("0x") == std::string::npos; };
                if (zero(p->m_s->ethWei) && !p->m_s->fundAsked && p->m_s->net.contains("fund")) p->fund();
            })();
        });
    }

    // 4. the consumer node
    if (s.wantRunning && !s.node) {
        std::string err;
        const std::string bin = installNode(s.dataDir, err);
        if (bin.empty()) { s.error = err; s.phase = "no consumer node"; return; }
        s.webPort = freePort(); s.proxyPort = freePort();
        if (s.cookie.empty()) s.cookie = mlb::toHex(mlb::randomBytes(12));
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        const std::string nd = s.dataDir + "/node";
        auto set = [&](const char* k, const std::string& v) { env.insert(k, QString::fromStdString(v)); };
        set("WALLET_PRIVATE_KEY", mlb::toHex(s.walletKey));
        set("ETH_NODE_ADDRESS", s.net.value("rpc", ""));
        set("ETH_NODE_CHAIN_ID", std::to_string(s.net.value("chainId", 0)));
        set("ETH_NODE_USE_SUBSCRIPTIONS", "false"); set("ETH_NODE_POLLING_INTERVAL", "2s"); set("ETH_NODE_MAX_GAS_PRICE_GWEI", "-1");
        set("DIAMOND_CONTRACT_ADDRESS", s.net.value("diamond", "")); set("MOR_TOKEN_ADDRESS", s.net.value("mor", ""));
        set("BLOCKSCOUT_API_URL", s.net.value("explorerApi", std::string("http://127.0.0.1:9/unused")));   // wallet history only
        set("ENVIRONMENT", "development");
        set("PROXY_ADDRESS", "127.0.0.1:" + std::to_string(s.proxyPort));
        set("WEB_ADDRESS", "127.0.0.1:" + std::to_string(s.webPort));
        set("WEB_PUBLIC_URL", "http://127.0.0.1:" + std::to_string(s.webPort));
        set("PROXY_STORAGE_PATH", nd + "/data/");
        set("COOKIE_FILE_PATH", nd + "/.cookie"); set("COOKIE_CONTENT", "admin:" + s.cookie);
        set("AUTH_CONFIG_FILE_PATH", nd + "/proxy.conf");
        set("MODELS_CONFIG_CONTENT", "{\"models\":[]}");
        set("IPFS_DISABLED", "true"); set("LOG_COLOR", "false"); set("LOG_LEVEL_APP", "info"); set("LOG_LEVEL_TCP", "warn");
        set("LOG_LEVEL_ETH_RPC", "warn"); set("LOG_LEVEL_STORAGE", "warn");
        set("MODEL_API_DETECT_ENABLED", "false"); set("MODEL_HEALTH_CHECK_DISABLED", "true");
        { std::error_code ec2; std::filesystem::create_directories(nd + "/data", ec2); }
        s.node = new QProcess();
        s.node->setProcessEnvironment(env);
        s.node->setWorkingDirectory(QString::fromStdString(nd));
        s.node->setStandardOutputFile(QString::fromStdString(nd + "/node.log"), QIODevice::Append);
        s.node->setProcessChannelMode(QProcess::MergedChannels);
        QProcess* proc = s.node;
        QObject::connect(proc, &QProcess::finished, [self, proc](int code, QProcess::ExitStatus) {
            self([code, proc](MorpheusClientImpl* p) {
                if (p->m_s->node != proc) return;
                p->m_s->error = "consumer node exited (" + std::to_string(code) + "), see " + p->m_s->dataDir + "/node/node.log";
                p->m_s->node->deleteLater(); p->m_s->node = nullptr;
                p->m_s->sessionId.clear(); p->m_s->sessionEnds = 0;
            })();
        });
        proc->start(QString::fromStdString(bin), {});
        s.nodeStartedAt = nowMs();
        s.phase = "consumer node starting";
        logf("consumer node started: api 127.0.0.1:" + std::to_string(s.webPort));
    }
    if (s.node && (s.phase == "consumer node starting" || s.phase == "ready" || s.phase.rfind("waiting", 0) == 0) && nowMs() - s.nodeStartedAt > 3000)
        s.phase = s.bridgeReady ? "ready" : "waiting for Logos Delivery: " + s.bridgeState;

    // 5. the local OpenAI-compatible API
    if (!s.api) {
        s.api = new QTcpServer();
        s.apiPort = std::getenv("MORPHEUS_CLIENT_PORT") ? (quint16)std::atoi(std::getenv("MORPHEUS_CLIENT_PORT")) : kDefaultApiPort;
        if (!s.api->listen(QHostAddress::LocalHost, s.apiPort)) { s.error = "API port " + std::to_string(s.apiPort) + ": " + s.api->errorString().toStdString(); s.api->listen(QHostAddress::LocalHost, 0); s.apiPort = s.api->serverPort(); }
        QTcpServer* srv = s.api;
        QObject::connect(srv, &QTcpServer::newConnection, [this, srv] {
            while (QTcpSocket* c = srv->nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                QObject::connect(c, &QTcpSocket::disconnected, c, &QObject::deleteLater);
                QObject::connect(c, &QTcpSocket::readyRead, c, [this, c, buf] {
                    buf->append(c->readAll());
                    const int he = buf->indexOf("\r\n\r\n");
                    if (he < 0) { if (buf->size() > 65536) c->abort(); return; }
                    const QByteArray head = buf->left(he);
                    int len = 0;
                    for (const QByteArray& l : head.split('\n')) if (l.toLower().startsWith("content-length:")) len = l.mid(15).trimmed().toInt();
                    if (len > 8 * 1024 * 1024) { c->abort(); return; }
                    if (buf->size() < he + 4 + len) return;
                    const QByteArray first = head.left(head.indexOf('\r'));
                    const QList<QByteArray> parts = first.split(' ');
                    const std::string method = parts.value(0).toStdString(), path = parts.value(1).toStdString();
                    const std::string body = buf->mid(he + 4, len).toStdString();
                    c->disconnect(c, &QTcpSocket::readyRead, nullptr, nullptr);
                    std::lock_guard<std::recursive_mutex> lk(m_mtx);
                    serveApi(c, method, path, body);
                });
            }
        });
        logf("OpenAI-compatible API on http://127.0.0.1:" + std::to_string(s.apiPort) + "/v1");
    }
}

// ── sessions ────────────────────────────────────────────────────────────────────────────────────

static QByteArray basicAuth(const std::string& cookie) { return "Basic " + QByteArray::fromStdString("admin:" + cookie).toBase64(); }
static const int64_t kSessionSeconds = 3600;

// Calls done(err) once a session is open ("" = ok). One open at a time; others queue behind it.
void MorpheusClientImpl::ensureSession(std::function<void(const std::string&)> done) {
    auto& s = *m_s;
    if (!s.sessionId.empty() && s.sessionEnds - nowMs() > 60000) { done(""); return; }
    if (!s.node) { done("the consumer node isn't running" + (s.error.empty() ? std::string() : ": " + s.error)); return; }
    if (!s.bridgeReady) { s.waitingForBridge.push_back({nowMs() + 120000, std::move(done)}); return; }
    s.waitingForSession.push_back(std::move(done));
    if (s.opening) return;
    s.opening = true;
    s.phase = "opening a Morpheus session (on chain)";
    auto life = m_life;
    const std::string model = s.net["model"].value("id", "");
    httpJson(s.nam, "POST", QString::fromStdString("http://127.0.0.1:" + std::to_string(s.webPort) + "/blockchain/models/" + model + "/session"),
             json{{"sessionDuration", kSessionSeconds}, {"failover", false}, {"directPayment", true}},
             [life](int code, const json& j, const std::string& raw) {
        MorpheusClientImpl* p = nullptr;
        { std::lock_guard<std::mutex> g(life->mu); p = life->self; }
        if (!p) return;
        std::lock_guard<std::recursive_mutex> lk(p->m_mtx);
        auto& st = *p->m_s;
        st.opening = false;
        std::string err;
        if (code == 200 && j.is_object() && j.contains("sessionID")) {
            st.sessionId = j["sessionID"].get<std::string>();
            st.sessionEnds = nowMs() + kSessionSeconds * 1000;
            st.sessionsOpened++;
            st.phase = "ready";
            st.error.clear();
            logf("session " + st.sessionId);
        } else {
            err = "opening a session failed (" + std::to_string(code) + "): " + (j.is_object() ? j.value("error", raw) : raw).substr(0, 400);
            st.error = err; st.phase = "ready";
        }
        auto waiting = std::move(st.waitingForSession);
        st.waitingForSession.clear();
        for (auto& w : waiting) w(err);
    }, basicAuth(s.cookie));
}

static void reply(QTcpSocket* c, int code, const json& j) {
    const std::string b = j.dump();
    const char* text = code == 200 ? "OK" : code == 404 ? "Not Found" : code == 400 ? "Bad Request" : code == 503 ? "Service Unavailable" : "Error";
    c->write(("HTTP/1.1 " + std::to_string(code) + " " + text + "\r\nContent-Type: application/json\r\nContent-Length: " +
              std::to_string(b.size()) + "\r\nConnection: close\r\n\r\n" + b).c_str());
    c->disconnectFromHost();
}
static json oaiError(const std::string& msg, const char* type = "server_error") {
    return {{"error", {{"message", msg}, {"type", type}}}};
}

void MorpheusClientImpl::serveApi(QTcpSocket* c, const std::string& method, const std::string& path, const std::string& body) {
    auto& s = *m_s;
    const std::string p = path.substr(0, path.find('?'));
    if (method == "GET" && (p == "/v1/models" || p == "/models")) {
        json data = json::array();
        if (s.net.is_object()) data.push_back({{"id", s.net["model"].value("name", "morpheus")}, {"object", "model"}, {"owned_by", "morpheus (via Logos Delivery)"}});
        reply(c, 200, {{"object", "list"}, {"data", data}});
        return;
    }
    if (method != "POST" || (p != "/v1/chat/completions" && p != "/chat/completions")) { reply(c, 404, oaiError("only GET /v1/models and POST /v1/chat/completions", "invalid_request_error")); return; }
    json req = json::parse(body, nullptr, false);
    if (!req.is_object() || !req.contains("messages")) { reply(c, 400, oaiError("a chat completion request needs messages", "invalid_request_error")); return; }
    const bool stream = req.value("stream", false);
    QPointer<QTcpSocket> sock(c);
    auto life = m_life;
    ensureSession([life, sock, req, stream](const std::string& err) {
        MorpheusClientImpl* p = nullptr;
        { std::lock_guard<std::mutex> g(life->mu); p = life->self; }
        if (!p || !sock) return;
        if (!err.empty()) { reply(sock, 503, oaiError(err)); return; }
        std::lock_guard<std::recursive_mutex> lk(p->m_mtx);
        p->forwardChat(sock, req, stream, true);
    });
}

// One chat completion through the consumer node; on a session error, one retry with a new session.
void MorpheusClientImpl::forwardChat(QTcpSocket* c, const json& req, bool stream, bool mayRetry) {
    auto& s = *m_s;
    QPointer<QTcpSocket> sock(c);
    QNetworkRequest rq{QUrl(QString::fromStdString("http://127.0.0.1:" + std::to_string(s.webPort) + "/v1/chat/completions"))};
    rq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    rq.setRawHeader("Authorization", basicAuth(s.cookie));
    rq.setRawHeader("session_id", QByteArray::fromStdString(s.sessionId));
    rq.setTransferTimeout(300000);
    QNetworkReply* r = s.nam->post(rq, QByteArray::fromStdString(req.dump()));
    s.chats++;
    auto started = std::make_shared<bool>(false);
    auto life = m_life;
    const std::string usedSession = s.sessionId;
    QObject::connect(r, &QNetworkReply::readyRead, r, [r, sock, stream, started] {
        if (!sock) { r->abort(); return; }
        const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (!stream || code != 200) return;   // errors and non-streamed answers go out whole at the end
        if (!*started) {
            *started = true;
            sock->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
        }
        sock->write(r->readAll());
    });
    QObject::connect(r, &QNetworkReply::finished, r, [r, sock, stream, started, life, req, mayRetry, usedSession] {
        r->deleteLater();
        if (!sock) return;
        const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray rest = r->readAll();
        if (*started) { sock->write(rest); sock->disconnectFromHost(); return; }
        MorpheusClientImpl* p = nullptr;
        { std::lock_guard<std::mutex> g(life->mu); p = life->self; }
        const std::string txt = rest.toStdString();
        const bool sessionProblem = code >= 400 && (txt.find("session") != std::string::npos);
        if (p && mayRetry && sessionProblem) {
            std::lock_guard<std::recursive_mutex> lk(p->m_mtx);
            if (p->m_s->sessionId == usedSession) { p->m_s->sessionId.clear(); p->m_s->sessionEnds = 0; }
            logf("chat failed with a session error, opening a new session: " + txt.substr(0, 200));
            QPointer<QTcpSocket> s2 = sock;
            p->ensureSession([life, s2, req, stream](const std::string& err) {
                MorpheusClientImpl* p2 = nullptr;
                { std::lock_guard<std::mutex> g(life->mu); p2 = life->self; }
                if (!p2 || !s2) return;
                if (!err.empty()) { reply(s2, 503, oaiError(err)); return; }
                std::lock_guard<std::recursive_mutex> lk2(p2->m_mtx);
                p2->forwardChat(s2, req, stream, false);
            });
            return;
        }
        if (code == 200) {
            sock->write(("HTTP/1.1 200 OK\r\nContent-Type: " + std::string(stream ? "text/event-stream" : "application/json") +
                         "\r\nContent-Length: " + std::to_string(rest.size()) + "\r\nConnection: close\r\n\r\n").c_str());
            sock->write(rest);
            sock->disconnectFromHost();
        } else {
            json j = json::parse(txt, nullptr, false);
            reply(sock, code > 0 ? code : 502, oaiError("Morpheus: " + (j.is_object() ? j.value("error", txt) : txt).substr(0, 500)));
        }
    });
}

// ── public API ──────────────────────────────────────────────────────────────────────────────────

static std::string weiToText(const std::string& hex) {
    // hex wei → decimal with 4 decimals (fits: test balances are small)
    unsigned __int128 v = 0;
    for (size_t i = (hex.rfind("0x", 0) == 0 ? 2 : 0); i < hex.size(); i++) {
        const char ch = hex[i]; const int d = ch >= 'a' ? ch - 'a' + 10 : ch >= 'A' ? ch - 'A' + 10 : ch - '0';
        v = v * 16 + (unsigned)d;
    }
    const unsigned __int128 unit = (unsigned __int128)1000000000000000000ULL;
    const unsigned long long whole = (unsigned long long)(v / unit), frac = (unsigned long long)((v % unit) / 100000000000000ULL);
    char b[64]; std::snprintf(b, sizeof b, "%llu.%04llu", whole, frac);
    return b;
}

std::string MorpheusClientImpl::about() {
    return json{{"name", "morpheus_client"}, {"version", kVersion},
                {"what", "A Morpheus consumer in Basecamp: Morpheus's consumer node with a local wallet, traffic over Logos Delivery (morpheus_bridge_core), and an OpenAI-compatible API on 127.0.0.1"}}.dump();
}

std::string MorpheusClientImpl::status() {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s) return json{{"phase", "starting"}}.dump();
    auto& s = *m_s;
    json o = {{"version", kVersion}, {"phase", s.phase}, {"wallet", s.wallet}, {"gateway", s.gateway},
              {"balances", {{"eth", weiToText(s.ethWei)}, {"mor", weiToText(s.morWei)}}},
              {"openai", "http://127.0.0.1:" + std::to_string(s.apiPort) + "/v1"},
              {"node", {{"running", s.node != nullptr}, {"api", s.node ? "http://127.0.0.1:" + std::to_string(s.webPort) : ""},
                        {"log", s.dataDir + "/node/node.log"}}},
              {"session", {{"id", s.sessionId}, {"endsInS", s.sessionEnds ? std::max<int64_t>(0, (s.sessionEnds - nowMs()) / 1000) : 0}, {"opened", s.sessionsOpened}}},
              {"chats", s.chats}, {"dataDir", s.dataDir}, {"delivery", {{"ready", s.bridgeReady}, {"state", s.bridgeState}}}};
    if (s.net.is_object()) o["network"] = {{"name", s.net.value("network", "")}, {"chainId", s.net.value("chainId", 0)},
                                          {"provider", s.net["provider"].value("address", "")}, {"model", s.net["model"].value("name", "")}};
    if (!s.error.empty()) o["error"] = s.error;
    return o.dump();
}

std::string MorpheusClientImpl::setGateway(std::string url) {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s) return json{{"ok", false}, {"error", "not ready"}}.dump();
    while (!url.empty() && url.back() == '/') url.pop_back();
    if (url.size() > 7 && url.compare(url.size() - 7, 7, "/config") == 0) url.resize(url.size() - 7);
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return json{{"ok", false}, {"error", "an http(s) URL"}}.dump();
    auto& s = *m_s;
    s.gateway = url; s.net = json(); s.bridgeConfigured = false; s.fundAsked = false; s.lastConfig = 0;
    s.sessionId.clear(); s.sessionEnds = 0;
    if (s.node) { QProcess* n = s.node; s.node = nullptr; n->terminate(); QObject::connect(n, &QProcess::finished, n, &QObject::deleteLater); }
    writePrivate(s.dataDir + "/client.json", json{{"gateway", s.gateway}, {"running", s.wantRunning}}.dump());
    return json{{"ok", true}, {"gateway", url}}.dump();
}

std::string MorpheusClientImpl::fund() {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s || !m_s->net.is_object() || !m_s->net.contains("fund")) return json{{"ok", false}, {"error", "this network has no faucet"}}.dump();
    auto& s = *m_s;
    s.fundAsked = true;
    auto life = m_life;
    httpJson(s.nam, "POST", QString::fromStdString(s.net["fund"].get<std::string>()), json{{"address", s.wallet}}, [life](int code, const json& j, const std::string& raw) {
        MorpheusClientImpl* p = nullptr;
        { std::lock_guard<std::mutex> g(life->mu); p = life->self; }
        if (!p) return;
        std::lock_guard<std::recursive_mutex> lk2(p->m_mtx);
        if (code == 200) { logf("funded: " + j.dump()); p->m_s->lastBalance = 0; if (p->m_s->error.rfind("faucet", 0) == 0) p->m_s->error.clear(); }
        else p->m_s->error = "faucet: " + raw.substr(0, 200);
    });
    return json{{"ok", true}, {"asked", s.net["fund"]}, {"wallet", s.wallet}}.dump();
}

std::string MorpheusClientImpl::closeSession() {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s || m_s->sessionId.empty()) return json{{"ok", true}, {"closed", false}}.dump();
    auto& s = *m_s;
    const std::string id = s.sessionId;
    s.sessionId.clear(); s.sessionEnds = 0;
    httpJson(s.nam, "POST", QString::fromStdString("http://127.0.0.1:" + std::to_string(s.webPort) + "/blockchain/sessions/" + id + "/close"), json::object(),
             [id](int code, const json&, const std::string& raw) { logf("close " + id + ": " + std::to_string(code) + " " + raw.substr(0, 120)); }, basicAuth(s.cookie));
    return json{{"ok", true}, {"closed", id}}.dump();
}

std::string MorpheusClientImpl::setRunning(std::string on) {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s) return json{{"ok", false}}.dump();
    auto& s = *m_s;
    s.wantRunning = !(on == "false" || on == "0" || on == "off");
    if (!s.wantRunning && s.node) { QProcess* n = s.node; s.node = nullptr; n->terminate(); QObject::connect(n, &QProcess::finished, n, &QObject::deleteLater); s.sessionId.clear(); s.sessionEnds = 0; }
    writePrivate(s.dataDir + "/client.json", json{{"gateway", s.gateway}, {"running", s.wantRunning}}.dump());
    return json{{"ok", true}, {"running", s.wantRunning}}.dump();
}

// ── chat for views ──────────────────────────────────────────────────────────────────────────────
// Basecamp views can't make network requests, so the view hands the request to us and polls chatJob().
// We send it to our own OpenAI-compatible API, so it takes exactly the path AI Gateway's requests take.
std::string MorpheusClientImpl::chatStart(std::string requestJson) {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s || !m_s->nam || !m_s->apiPort) return json{{"ok", false}, {"error", "not ready yet"}}.dump();
    json req = json::parse(requestJson, nullptr, false);
    if (!req.is_object() || !req.contains("messages")) return json{{"ok", false}, {"error", "a request needs messages"}}.dump();
    req["stream"] = false;
    auto& s = *m_s;
    for (auto it = s.chatJobs.begin(); it != s.chatJobs.end();) { if (nowMs() - it->second.at > 3600000) it = s.chatJobs.erase(it); else ++it; }
    const std::string id = mlb::toHex(mlb::randomBytes(8));
    s.chatJobs[id].at = nowMs();
    auto life = m_life;
    QNetworkRequest rq{QUrl(QString::fromStdString("http://127.0.0.1:" + std::to_string(s.apiPort) + "/v1/chat/completions"))};
    rq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    rq.setTransferTimeout(900000);
    QNetworkReply* r = s.nam->post(rq, QByteArray::fromStdString(req.dump()));
    QObject::connect(r, &QNetworkReply::finished, r, [r, life, id] {
        const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const std::string raw = r->readAll().toStdString();
        const std::string netErr = r->error() != QNetworkReply::NoError ? r->errorString().toStdString() : std::string();
        r->deleteLater();
        MorpheusClientImpl* p = nullptr;
        { std::lock_guard<std::mutex> g(life->mu); p = life->self; }
        if (!p) return;
        std::lock_guard<std::recursive_mutex> lk2(p->m_mtx);
        auto it = p->m_s->chatJobs.find(id);
        if (it == p->m_s->chatJobs.end()) return;
        json j = json::parse(raw, nullptr, false);
        if (code == 200 && j.is_object() && j.contains("choices") && !j["choices"].empty()) {
            it->second.state = "done";
            it->second.answer = j["choices"][0]["message"].value("content", "");
        } else {
            it->second.state = "error";
            it->second.error = j.is_object() && j.contains("error") ? (j["error"].is_object() ? j["error"].value("message", raw) : j["error"].dump())
                                                                    : (netErr.empty() ? raw.substr(0, 300) : netErr);
        }
    });
    return json{{"ok", true}, {"jobId", id}}.dump();
}

std::string MorpheusClientImpl::chatJob(std::string jobId) {
    std::lock_guard<std::recursive_mutex> lk(m_mtx);
    if (!m_s) return json{{"state", "error"}, {"error", "not ready"}}.dump();
    auto it = m_s->chatJobs.find(jobId);
    if (it == m_s->chatJobs.end()) return json{{"state", "error"}, {"error", "unknown job"}}.dump();
    return json{{"state", it->second.state}, {"answer", it->second.answer}, {"error", it->second.error}}.dump();
}
