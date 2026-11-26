#pragma once
// Qt glue around the tunnel engine: real TCP on the local side, a pluggable message transport on the other.
//   consumer: listens on a local port per route (the C-node dials it as the provider's endpoint)
//   provider: for each tunnelled connection, dials the P-node (Morpheus proxy-router) on the local machine
// The transport is two functions: send(topic, bytes) out, and Bridge::onMessage(topic, bytes) in. The Logos module
// plugs Logos Delivery in; tools/mlb_pair plugs in an in-process network for tests.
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
        : QObject(parent), m_role(role), m_log(std::move(log)) {
        Tunnel::Hooks h;
        h.send = std::move(send);
        h.log = m_log;
        h.deliver = [this](const std::string& c, const std::string& b) { writeLocal(c, b); };
        h.remoteOpen = [this](const std::string& c) { dialPNode(c); };
        h.remoteClose = [this](const std::string& c) { closeLocal(c); };
        m_t = std::make_unique<Tunnel>(role, p, h);
        m_timer.setInterval(10);
        QObject::connect(&m_timer, &QTimer::timeout, this, [this] { m_t->tick(now()); });
        m_timer.start();
    }
    ~Bridge() override { for (auto& [id, s] : m_socks) if (s) { s->disconnect(this); s->abort(); s->deleteLater(); } }

    static int64_t now() { return QDateTime::currentMSecsSinceEpoch(); }
    Tunnel& tunnel() { return *m_t; }

    // provider side
    void setProvider(const std::string& priv, const std::string& addr, const QString& pnodeHost, quint16 pnodePort) {
        m_t->setProviderKey(priv, addr); m_pHost = pnodeHost; m_pPort = pnodePort;
    }
    // consumer side: listen on 127.0.0.1:port for connections to `provider` (sealed to bridgePub)
    bool addRoute(const std::string& provider, const std::string& bridgePub, int shards, quint16 port, std::string* err = nullptr) {
        auto* srv = new QTcpServer(this);
        if (!srv->listen(QHostAddress::LocalHost, port)) { if (err) *err = srv->errorString().toStdString(); delete srv; return false; }
        const int route = m_t->addRoute(provider, bridgePub, shards);
        QObject::connect(srv, &QTcpServer::newConnection, this, [this, srv, route] {
            while (QTcpSocket* s = srv->nextPendingConnection()) {
                const std::string id = m_t->localOpen(route, now());
                if (id.empty()) { s->abort(); s->deleteLater(); continue; }
                adopt(id, s);
                log("conn " + id.substr(0, 8) + " open (local client)");
            }
        });
        m_servers.push_back(srv);
        return true;
    }

    void onMessage(const std::string& topic, const std::string& bytes) { m_t->onMessage(topic, bytes, now()); }
    std::vector<std::string> topics() const { return m_t->listenTopics(); }
    json status() const {
        json s = m_t->stats().toJson();
        s["role"] = m_role == Tunnel::Role::Provider ? "provider" : "consumer";
        s["conns"] = m_t->connsJson();
        s["sockets"] = m_socks.size();
        return s;
    }

private:
    void log(const std::string& s) { if (m_log) m_log(s); }

    void adopt(const std::string& id, QTcpSocket* s) {
        m_socks[id] = s;
        QObject::connect(s, &QTcpSocket::readyRead, this, [this, id, s] {
            const QByteArray b = s->readAll();
            if (!b.isEmpty()) m_t->localData(id, std::string(b.constData(), b.size()), now());
        });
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
    std::unique_ptr<Tunnel> m_t;
    QTimer m_timer;
    QString m_pHost; quint16 m_pPort = 0;
    std::vector<QTcpServer*> m_servers;
    std::map<std::string, QTcpSocket*> m_socks;
    std::map<std::string, std::string> m_pendingWrites;
    std::set<std::string> m_closeAfterFlush;
};

}  // namespace mlb
