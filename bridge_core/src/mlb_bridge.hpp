#pragma once
// Qt glue around the tunnel engine: real TCP on the local side, a pluggable message transport on the other.
//   consumer: listens on a local port per route (the C-node dials it as the provider's endpoint)
//   provider: for each tunnelled connection, dials the P-node (Morpheus proxy-router) on the local machine
// Plus the provider directory (mlb_announce.hpp): providers announce a signed bridge certificate, consumers learn
// bridge keys from it (a route may leave bridgeKey out).
// The transport is two functions: send(topic, bytes) out, and Bridge::onMessage(topic, bytes) in. The Logos module
// plugs Logos Delivery in; tools/mlb_pair plugs in an in-process network for tests.
#include "mlb_announce.hpp"
#include "mlb_tunnel.hpp"
#include <QDateTime>
#include <QHostAddress>
#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <memory>

namespace mlb {

class Bridge : public QObject {
public:
    using SendFn = std::function<void(const std::string& topic, const std::string& bytes)>;
    using LogFn = std::function<void(const std::string&)>;

    Bridge(Tunnel::Role role, Params p, SendFn send, LogFn log = nullptr, QObject* parent = nullptr)
        : QObject(parent), m_role(role), m_log(std::move(log)), m_send(std::move(send)) {
        Tunnel::Hooks h;
        h.send = m_send;
        h.log = m_log;
        h.deliver = [this](const std::string& c, const std::string& b) { writeLocal(c, b); };
        h.remoteOpen = [this](const std::string& c) { dialPNode(c); };
        h.remoteClose = [this](const std::string& c) { closeLocal(c); };
        m_t = std::make_unique<Tunnel>(role, p, h);
        Directory::Hooks dh;
        dh.send = m_send;
        dh.log = m_log;
        dh.learned = [this](const std::string& provider, const Directory::Entry& e) { onLearned(provider, e); };
        m_dir = std::make_unique<Directory>(dh);
        m_timer.setInterval(10);
        QObject::connect(&m_timer, &QTimer::timeout, this, [this] {
            const int64_t n = now();
            m_t->tick(n);
            if (m_t->canSend()) m_dir->tick(n);
            expireWaiting(n);
            if (m_paused && m_t->pendingBytes() < kMaxPending / 2) resumeReading();
        });
        m_timer.start();
    }
    ~Bridge() override {
        for (auto& [id, s] : m_socks) if (s) { s->disconnect(this); s->abort(); s->deleteLater(); }
        for (auto& w : m_waiting) if (w.sock) { w.sock->disconnect(this); w.sock->abort(); w.sock->deleteLater(); }
    }

    static int64_t now() { return QDateTime::currentMSecsSinceEpoch(); }
    Tunnel& tunnel() { return *m_t; }
    Directory& directory() { return *m_dir; }
    // called when the set of topics to listen on changes (a learned route brought new reply shards)
    std::function<void()> onTopicsChanged;

    // the host's node can / can't publish right now (relay mesh up / down)
    void setCanSend(bool can) { m_t->setCanSend(can, now()); }

    // provider side
    void setProvider(const std::string& priv, const std::string& addr, const QString& pnodeHost, quint16 pnodePort) {
        m_t->setProviderKey(priv, addr); m_pHost = pnodeHost; m_pPort = pnodePort;
    }
    // provider: announce this certificate (verified first); returns "" or why it was refused
    std::string setCert(const json& cert, int shards) {
        const std::string why = verifyCert(cert, now() / 1000);
        if (!why.empty()) return why;
        if (cert["bridgeKey"].get<std::string>() != toHex(m_t->providerPub())) return "the certificate names another bridge key";
        m_dir->setOwnCert(cert, shards);
        return "";
    }
    // consumer: listen on 127.0.0.1:port for connections to `provider`; bridgePub "" = learn it from announcements
    bool addRoute(const std::string& provider, const std::string& bridgePub, int shards, quint16 port, std::string* err = nullptr) {
        auto* srv = new QTcpServer(this);
        if (!srv->listen(QHostAddress::LocalHost, port)) { if (err) *err = srv->errorString().toStdString(); delete srv; return false; }
        const int route = m_t->addRoute(provider, bridgePub, shards);
        m_manual.push_back(!bridgePub.empty());
        if (bridgePub.empty()) m_dir->want(provider);
        QObject::connect(srv, &QTcpServer::newConnection, this, [this, srv, route] {
            while (QTcpSocket* s = srv->nextPendingConnection()) accept(route, s);
        });
        m_servers.push_back(srv);
        return true;
    }

    // history = a message replayed from a Store, not live: fine for announcements, never for the tunnel (a
    // connection is live; replays would only cost decrypt attempts, or worse, re-run old requests)
    void onMessage(const std::string& topic, const std::string& bytes, bool history = false) {
        if (topic == providersTopic()) { m_dir->onMessage(bytes, now()); return; }
        if (history) { m_historyDropped++; return; }
        for (auto& t : m_t->listenTopics()) if (t == topic) { m_t->onMessage(topic, bytes, now()); return; }
        m_otherDropped++;   // a topic we only publish on (our own traffic or another bridge's)
    }
    // everything to join: what we listen on, what we publish on (for the relay mesh), the providers topic
    std::vector<std::string> topics() const {
        auto t = m_t->listenTopics();
        for (auto& s : m_t->sendTopics()) t.push_back(s);
        t.push_back(providersTopic());
        return t;
    }
    json status() const {
        json s = m_t->stats().toJson();
        s["role"] = m_role == Tunnel::Role::Provider ? "provider" : "consumer";
        s["conns"] = m_t->connsJson();
        s["sockets"] = m_socks.size();
        s["waiting"] = m_waiting.size();
        s["canSend"] = m_t->canSend();
        s["pendingBytes"] = m_t->pendingBytes();
        s["readsPaused"] = m_paused;
        s["directory"] = m_dir->toJson();
        s["historyDropped"] = m_historyDropped;
        s["otherTopicDropped"] = m_otherDropped;
        return s;
    }

private:
    struct Waiting { int route; QTcpSocket* sock; std::string buf; int64_t since; };

    void log(const std::string& s) { if (m_log) m_log(s); }

    void accept(int route, QTcpSocket* s) {
        if (!m_t->routeReady(route)) {   // no bridge key yet: hold the connection until an announcement brings one
            m_waiting.push_back({route, s, {}, now()});
            QObject::connect(s, &QTcpSocket::readyRead, this, [this, s] {
                for (auto& w : m_waiting) if (w.sock == s) { const QByteArray b = s->readAll(); w.buf.append(b.constData(), (size_t)b.size()); }
            });
            log("connection for " + m_t->routeProvider(route) + " waits for its bridge key");
            return;
        }
        const std::string id = m_t->localOpen(route, now());
        if (id.empty()) { s->abort(); s->deleteLater(); return; }
        adopt(id, s);
        log("conn " + id.substr(0, 8) + " open (local client)");
    }
    void onLearned(const std::string& provider, const Directory::Entry& e) {
        bool topicsChanged = false;
        for (size_t r = 0; r < m_t->routeCount(); r++) {
            if (m_t->routeProvider((int)r) != provider || m_manual[r]) continue;
            m_t->setRouteKey((int)r, e.bridgePub, e.shards);
            topicsChanged = true;
            log("learned bridge key " + toHex(e.bridgePub).substr(0, 16) + "… for " + provider + " (" + std::to_string(e.shards) + " reply shards)");
        }
        if (topicsChanged && onTopicsChanged) onTopicsChanged();
        std::vector<Waiting> still;
        for (auto& w : m_waiting) {
            if (!m_t->routeReady(w.route)) { still.push_back(w); continue; }
            w.sock->disconnect(this);
            const std::string id = m_t->localOpen(w.route, now());
            if (id.empty()) { w.sock->abort(); w.sock->deleteLater(); continue; }
            adopt(id, w.sock);
            if (!w.buf.empty()) m_t->localData(id, w.buf, now());
            const QByteArray rest = w.sock->readAll();
            if (!rest.isEmpty()) m_t->localData(id, std::string(rest.constData(), rest.size()), now());
            if (w.sock->state() != QAbstractSocket::ConnectedState) m_t->localClose(id, now());
            log("conn " + id.substr(0, 8) + " open (was waiting for the key)");
        }
        m_waiting = std::move(still);
    }
    void expireWaiting(int64_t n) {
        for (auto it = m_waiting.begin(); it != m_waiting.end();) {
            if (n - it->since > 30000) {
                log("no bridge key for " + m_t->routeProvider(it->route) + " after 30 s: connection dropped");
                it->sock->disconnect(this); it->sock->abort(); it->sock->deleteLater();
                it = m_waiting.erase(it);
            } else ++it;
        }
    }

    void adopt(const std::string& id, QTcpSocket* s) {
        m_socks[id] = s;
        QObject::connect(s, &QTcpSocket::readyRead, this, [this, id, s] { readFrom(id, s); });
        QObject::connect(s, &QTcpSocket::disconnected, this, [this, id, s] {
            const QByteArray rest = s->readAll();
            if (!rest.isEmpty()) m_t->localData(id, std::string(rest.constData(), rest.size()), now());
            m_t->localClose(id, now());
            forget(id);
        });
        QObject::connect(s, &QTcpSocket::errorOccurred, this, [this, id, s](QAbstractSocket::SocketError e) {
            if (e == QAbstractSocket::RemoteHostClosedError) return;   // handled by disconnected
            log("conn " + id.substr(0, 8) + " socket error: " + s->errorString().toStdString());
            m_t->localClose(id, now());
            forget(id);
        });
    }
    // back-pressure: while more than kMaxPending bytes wait to be sent (the send gate is closed, or the network is
    // slower than the local socket), stop reading; the data waits in the socket and TCP slows the writer down
    static constexpr size_t kMaxPending = 4 * 1024 * 1024;
    void readFrom(const std::string& id, QTcpSocket* s) {
        if (m_t->pendingBytes() >= kMaxPending) {
            if (!m_paused) log("send queue full (" + std::to_string(m_t->pendingBytes()) + " bytes): pausing local reads");
            m_paused = true;
            return;
        }
        const QByteArray b = s->read(256 * 1024);
        if (!b.isEmpty()) m_t->localData(id, std::string(b.constData(), b.size()), now());
        if (s->bytesAvailable() > 0) QMetaObject::invokeMethod(this, [this, id] { auto it = m_socks.find(id); if (it != m_socks.end()) readFrom(id, it->second); }, Qt::QueuedConnection);
    }
    void resumeReading() {
        m_paused = false;
        log("send queue drained: resuming local reads");
        for (auto& [id, s] : m_socks) if (s && s->bytesAvailable() > 0) readFrom(id, s);
    }
    void forget(const std::string& id) {
        auto it = m_socks.find(id);
        if (it == m_socks.end()) return;
        QTcpSocket* s = it->second; m_socks.erase(it); m_pendingWrites.erase(id);
        if (s) { s->disconnect(this); s->deleteLater(); }
    }

    void dialPNode(const std::string& id) {   // provider: a consumer opened a tunnelled connection
        auto* s = new QTcpSocket(this);
        adopt(id, s);
        QObject::connect(s, &QTcpSocket::connected, this, [this, id, s] {
            auto it = m_pendingWrites.find(id);
            if (it != m_pendingWrites.end()) { s->write(it->second.data(), (qint64)it->second.size()); m_pendingWrites.erase(it); }
            if (m_closeAfterFlush.count(id)) { m_closeAfterFlush.erase(id); s->disconnectFromHost(); }
        });
        s->connectToHost(m_pHost, m_pPort);
        log("conn " + id.substr(0, 8) + " open (dialing P-node " + m_pHost.toStdString() + ":" + std::to_string(m_pPort) + ")");
    }
    void writeLocal(const std::string& id, const std::string& b) {
        auto it = m_socks.find(id);
        if (it == m_socks.end()) return;
        QTcpSocket* s = it->second;
        if (s->state() == QAbstractSocket::ConnectedState) s->write(b.data(), (qint64)b.size());
        else m_pendingWrites[id] += b;
    }
    void closeLocal(const std::string& id) {
        auto it = m_socks.find(id);
        if (it == m_socks.end()) return;
        QTcpSocket* s = it->second;
        log("conn " + id.substr(0, 8) + " closed by the far side");
        if (s->state() == QAbstractSocket::ConnectedState) s->disconnectFromHost();   // flushes written data first
        else m_closeAfterFlush.insert(id);
    }

    Tunnel::Role m_role;
    LogFn m_log;
    SendFn m_send;
    std::unique_ptr<Tunnel> m_t;
    std::unique_ptr<Directory> m_dir;
    QTimer m_timer;
    QString m_pHost; quint16 m_pPort = 0;
    std::vector<QTcpServer*> m_servers;
    std::vector<bool> m_manual;   // per route: key configured by hand (announcements don't override it)
    std::vector<Waiting> m_waiting;
    std::map<std::string, QTcpSocket*> m_socks;
    std::map<std::string, std::string> m_pendingWrites;
    std::set<std::string> m_closeAfterFlush;
    uint64_t m_historyDropped = 0, m_otherDropped = 0;
    bool m_paused = false;
};

}  // namespace mlb
