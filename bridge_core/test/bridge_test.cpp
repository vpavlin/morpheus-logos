// Integration tests of the Qt bridge: real TCP sockets through both bridges, a fake streaming P-node, an
// in-process network with latency and loss. Covers what the engine tests can't: socket glue, connections that wait
// for a learned key, back-pressure, the send gate end to end. Build + run: test/run-tests.sh
#include "../src/mlb_bridge.hpp"
#include <QCoreApplication>
#include <QEventLoop>
#include <cstdio>
#include <random>

using namespace mlb;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, msg) do { if (cond) { g_pass++; } else { g_fail++; std::printf("  FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

static void spin(int ms, std::function<bool()> done = nullptr) {
    QEventLoop loop; QTimer t; t.setSingleShot(true);
    QObject::connect(&t, &QTimer::timeout, &loop, &QEventLoop::quit);
    QTimer poll; QObject::connect(&poll, &QTimer::timeout, [&] { if (done && done()) loop.quit(); });
    t.start(ms); poll.start(20);
    loop.exec();
}

// A fake P-node: for each connection, after the first bytes, streams `chunks` lines over `ms` and closes.
// If the request starts with "ECHO", echoes everything until the client closes.
struct FakePNode : QObject {
    QTcpServer srv; int chunks = 20; int ms = 1000; std::map<QTcpSocket*, std::string> got;
    quint16 port() const { return srv.serverPort(); }
    FakePNode() {
        srv.listen(QHostAddress::LocalHost, 0);
        connect(&srv, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* s = srv.nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, this, [this, s] {
                    const bool first = got[s].empty();
                    const QByteArray b = s->readAll();
                    got[s] += std::string(b.constData(), b.size());
                    if (got[s].rfind("ECHO", 0) == 0) return;
                    if (!first) return;
                    for (int i = 0; i < chunks; i++)
                        QTimer::singleShot(i * ms / chunks, Qt::PreciseTimer, s, [s, i, n = chunks] {   // coarse timers (>2 s: ±5%) can swap tokens
                            s->write(("tok" + std::to_string(i) + ";").c_str());
                            if (i == n - 1) s->disconnectFromHost();
                        });
                });
            }
        });
    }
};
static std::string expectStream(int chunks) { std::string s; for (int i = 0; i < chunks; i++) s += "tok" + std::to_string(i) + ";"; return s; }

struct Pair {
    std::mt19937 rng{11};
    int latency = 40; double loss = 0;
    std::unique_ptr<Bridge> cons, prov;
    KeyPair bk = x25519Generate();
    std::string provider = "0x70997970c51812dc3a010c7d01b50e0d17dc79c8";
    const std::string hhKey = fromHex("59c6995e998f97a5a0044966f0945389dc9e86dae88c7a8412f4603b6b78690d");
    quint16 listen = 0;
    uint64_t toProv = 0, toCons = 0;
    void deliver(Bridge* dst, const std::string& t, const std::string& b) {
        if (loss > 0 && std::uniform_real_distribution<double>(0, 1)(rng) < loss) return;
        QTimer::singleShot(latency, dst, [dst, t, b] { for (auto& x : dst->topics()) if (x == t) { dst->onMessage(t, b); return; } });
    }
    Pair(quint16 pnodePort, bool announce, Params p = {}) {
        cons = std::make_unique<Bridge>(Tunnel::Role::Consumer, p, [this](const std::string& t, const std::string& b) { toProv++; deliver(prov.get(), t, b); });
        prov = std::make_unique<Bridge>(Tunnel::Role::Provider, p, [this](const std::string& t, const std::string& b) { toCons++; deliver(cons.get(), t, b); });
        prov->setProvider(bk.priv, provider, "127.0.0.1", pnodePort);
        if (announce) {
            const int64_t exp = QDateTime::currentSecsSinceEpoch() + 3600;
            json cert = {{"provider", provider}, {"bridgeKey", toHex(bk.pub)}, {"expires", exp},
                         {"sig", toHex(eth::sign(eth::personalHash(certMessage(provider, toHex(bk.pub), exp)), hhKey))}};
            prov->setCert(cert, p.shards);
        }
        QTcpServer probe; probe.listen(QHostAddress::LocalHost, 0); listen = probe.serverPort(); probe.close();
        cons->addRoute(provider, announce ? std::string() : bk.pub, p.shards, listen);
    }
};

struct Client {
    QTcpSocket s; std::string got; bool closed = false;
    Client(quint16 port, const std::string& req) {
        QObject::connect(&s, &QTcpSocket::readyRead, [this] { const QByteArray b = s.readAll(); got += std::string(b.constData(), b.size()); });
        QObject::connect(&s, &QTcpSocket::disconnected, [this] { closed = true; });
        QObject::connect(&s, &QTcpSocket::connected, [this, req] { s.write(req.data(), (qint64)req.size()); });
        s.connectToHost(QHostAddress::LocalHost, port);
    }
};

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    std::printf("[manual key: one streamed answer]\n");
    {
        FakePNode pn; Pair pr(pn.port(), false);
        Client c(pr.listen, "REQ");
        spin(8000, [&] { return c.closed; });
        CHECK(c.got == expectStream(20), "the whole stream arrives through both bridges");
        CHECK(c.closed, "the P-node's close reaches the client");
        CHECK(pr.toCons <= 6, "provider batches the 1 s stream into a few messages");
    }

    std::printf("[learned key: the client connects before the announcement]\n");
    {
        FakePNode pn; Pair pr(pn.port(), true);
        pr.latency = 400;
        Client c(pr.listen, "REQ");
        spin(10000, [&] { return c.closed; });
        CHECK(c.got == expectStream(20), "the waiting connection goes through once the key is learned");
        CHECK(pr.cons->status()["directory"]["known"].contains(pr.provider), "consumer knows the provider's key");
    }

    std::printf("[10%% loss, 5 concurrent clients]\n");
    {
        FakePNode pn; pn.chunks = 30; pn.ms = 3000;
        Pair pr(pn.port(), true); pr.loss = 0.10; pr.latency = 80;
        std::vector<std::unique_ptr<Client>> cs;
        for (int i = 0; i < 5; i++) cs.push_back(std::make_unique<Client>(pr.listen, "REQ" + std::to_string(i)));
        spin(40000, [&] { for (auto& c : cs) if (!c->closed) return false; return true; });
        int ok = 0; for (auto& c : cs) ok += c->got == expectStream(30);
        if (ok != 5) {
            for (size_t i = 0; i < cs.size(); i++) std::printf("  client %zu: %zu/%zu bytes, closed=%d\n", i, cs[i]->got.size(), expectStream(30).size(), (int)cs[i]->closed);
            std::printf("  consumer %s\n  provider %s\n", pr.cons->tunnel().stats().toJson().dump().c_str(), pr.prov->tunnel().stats().toJson().dump().c_str());
            std::printf("  consumer conns %s\n", pr.cons->tunnel().connsJson().dump().c_str());
        }
        CHECK(ok == 5, "all 5 streams complete and in order despite loss");
    }

    std::printf("[send gate + back-pressure: 10 MiB while the network is down]\n");
    {
        FakePNode pn; Pair pr(pn.port(), false);
        pr.cons->setCanSend(false); pr.prov->setCanSend(false);
        std::string big = "ECHO"; big.reserve(10 << 20);
        for (int i = 0; big.size() < (10u << 20); i++) big += (char)('a' + i % 26);
        Client c(pr.listen, big);
        spin(3000);
        auto st = pr.cons->status();
        CHECK(pr.toProv == 0, "nothing sent while the gate is closed");
        CHECK(st["readsPaused"].get<bool>() && st["pendingBytes"].get<size_t>() <= 5u * 1024 * 1024, "reads paused at the queue cap (memory bounded)");
        pr.cons->setCanSend(true); pr.prov->setCanSend(true);
        size_t got = 0;
        spin(60000, [&] { got = 0; for (auto& [s, g] : pn.got) got = std::max(got, g.size()); return got >= big.size(); });
        CHECK(got == big.size(), "after the gate opens all 10 MiB arrive at the P-node");
        CHECK(pr.cons->tunnel().stats().retransmits == 0, "no retransmits from the closed gate");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
