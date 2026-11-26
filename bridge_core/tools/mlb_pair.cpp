// mlb_pair: both bridges in one process, joined by an in-process "network" with latency and optional loss —
// the real proxy-router C-node and P-node talk through the actual tunnel engine and TCP glue, without Delivery.
// The Logos module swaps the in-process network for Logos Delivery; nothing else changes.
//
//   mlb_pair --listen 3989 --pnode 127.0.0.1:3334 --provider 0x… [--latency 80] [--loss 0.05] [--batch 1000] [--shards 1]
//            [--provider-key HEX]   sign a bridge certificate with this key (tests only!) and let the consumer
//                                   learn the bridge key from the signed announcement instead of configuration
// Prints a status line every 10 s and a summary of Delivery-equivalent messages on SIGINT/SIGTERM.
#include "../src/mlb_bridge.hpp"
#include <QCoreApplication>
#include <QSocketNotifier>
#include <csignal>
#include <cstdio>
#include <random>
#include <sys/socket.h>
#include <unistd.h>

using namespace mlb;

static int sigFd[2];
static void onSig(int) { char c = 1; (void)!::write(sigFd[1], &c, 1); }

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    quint16 listen = 3989; QString pHost = "127.0.0.1"; quint16 pPort = 3334;
    std::string provider = "0x70997970c51812dc3a010c7d01b50e0d17dc79c8";
    int latency = 80, shards = 1; double loss = 0; int64_t batch = 1000; std::string providerKey;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string k = argv[i], v = argv[i + 1];
        if (k == "--listen") listen = (quint16)std::stoi(v);
        else if (k == "--pnode") { auto c = v.rfind(':'); pHost = QString::fromStdString(v.substr(0, c)); pPort = (quint16)std::stoi(v.substr(c + 1)); }
        else if (k == "--provider") provider = v;
        else if (k == "--latency") latency = std::stoi(v);
        else if (k == "--loss") loss = std::stod(v);
        else if (k == "--batch") batch = std::stoll(v);
        else if (k == "--shards") shards = std::stoi(v);
        else if (k == "--provider-key") providerKey = fromHex(v.rfind("0x", 0) == 0 ? v.substr(2) : v);
    }
    for (auto& ch : provider) ch = (char)tolower(ch);

    Params p; p.batchMs = batch; p.shards = shards;
    KeyPair bridgeKey = x25519Generate();
    std::mt19937 rng(7);
    auto log = [](const char* who) { return [who](const std::string& s) { std::fprintf(stderr, "[%s] %s\n", who, s.c_str()); }; };

    std::unique_ptr<Bridge> cons, prov;
    struct Counter { uint64_t msgs = 0, bytes = 0, maxMsg = 0; } toProv, toCons;
    // the in-process network: deliver after `latency` ms, drop with probability `loss`, only to subscribers
    auto net = [&](Bridge* dst, Counter& ctr) {
        return [&, dst](const std::string& topic, const std::string& bytes) {
            ctr.msgs++; ctr.bytes += bytes.size(); ctr.maxMsg = std::max<uint64_t>(ctr.maxMsg, bytes.size());
            if (loss > 0 && std::uniform_real_distribution<double>(0, 1)(rng) < loss) return;
            QTimer::singleShot(latency, dst, [dst, topic, bytes] {
                for (auto& t : dst->topics()) if (t == topic) { dst->onMessage(topic, bytes); return; }
            });
        };
    };
    Bridge* consPtr = nullptr; Bridge* provPtr = nullptr;
    // construct with forward-declared targets
    cons = std::make_unique<Bridge>(Tunnel::Role::Consumer, p, [&](const std::string& t, const std::string& b) { net(provPtr, toProv)(t, b); }, log("c-bridge"));
    prov = std::make_unique<Bridge>(Tunnel::Role::Provider, p, [&](const std::string& t, const std::string& b) { net(consPtr, toCons)(t, b); }, log("p-bridge"));
    consPtr = cons.get(); provPtr = prov.get();
    prov->setProvider(bridgeKey.priv, provider, pHost, pPort);
    std::string err;
    if (!providerKey.empty()) {
        if (eth::addressOfKey(providerKey) != provider) { std::fprintf(stderr, "--provider-key is not %s's key\n", provider.c_str()); return 1; }
        const int64_t exp = QDateTime::currentSecsSinceEpoch() + 86400;
        const std::string bk = toHex(bridgeKey.pub);
        json cert = {{"provider", provider}, {"bridgeKey", bk}, {"expires", exp},
                     {"sig", toHex(eth::sign(eth::personalHash(certMessage(provider, bk, exp)), providerKey))}};
        const std::string why = prov->setCert(cert, shards);
        if (!why.empty()) { std::fprintf(stderr, "certificate refused: %s\n", why.c_str()); return 1; }
        std::fprintf(stderr, "announcing a signed bridge certificate; the consumer learns the key from it\n");
    }
    if (!cons->addRoute(provider, providerKey.empty() ? bridgeKey.pub : std::string(), shards, listen, &err)) { std::fprintf(stderr, "listen %u: %s\n", listen, err.c_str()); return 1; }
    std::fprintf(stderr, "mlb_pair: 127.0.0.1:%u ⇒ [c-bridge ⇄ %d ms, loss %.2f ⇄ p-bridge] ⇒ %s:%u  provider %s  bridge key %s\n",
                 listen, latency, loss, pHost.toStdString().c_str(), pPort, provider.c_str(), toHex(bridgeKey.pub).c_str());

    auto summary = [&] {
        std::fprintf(stderr, "SUMMARY consumer→provider msgs=%llu bytes=%llu | provider→consumer msgs=%llu bytes=%llu max=%llu\n  c-bridge %s\n  p-bridge %s\n",
                     (unsigned long long)toProv.msgs, (unsigned long long)toProv.bytes, (unsigned long long)toCons.msgs,
                     (unsigned long long)toCons.bytes, (unsigned long long)toCons.maxMsg,
                     cons->tunnel().stats().toJson().dump().c_str(), prov->tunnel().stats().toJson().dump().c_str());
    };
    QTimer tick; QObject::connect(&tick, &QTimer::timeout, [&] { summary(); }); tick.start(10000);
    ::socketpair(AF_UNIX, SOCK_STREAM, 0, sigFd);
    QSocketNotifier sn(sigFd[0], QSocketNotifier::Read);
    QObject::connect(&sn, &QSocketNotifier::activated, [&] { summary(); app.quit(); });
    std::signal(SIGINT, onSig); std::signal(SIGTERM, onSig);
    return app.exec();
}
