// Tunnel engine tests over a simulated Delivery network in virtual time: loss, reordering, duplicates,
// tampering, replays. Build: test/run-tests.sh
#include "../src/mlb_tunnel.hpp"
#include "../src/mlb_announce.hpp"
#include <cstdio>
#include <random>

using namespace mlb;

static int g_fail = 0, g_pass = 0;
#define CHECK(cond, msg) do { if (cond) { g_pass++; } else { g_fail++; std::printf("  FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

struct Net {
    struct Msg { int64_t at; int to; std::string topic, bytes; };
    std::vector<Msg> q;
    std::mt19937 rng{42};
    double loss = 0, dup = 0; int64_t jitter = 0, latency = 40;
    std::vector<std::pair<std::string, std::string>> log;   // every message as published (for replay/tamper tests)
    std::function<std::string(std::string)> tamper;
    int dropFromConsumer = 0;   // drop the consumer's next N messages
    void publish(int from, const std::string& topic, const std::string& bytes, int64_t now) {
        log.push_back({topic, bytes});
        if (from == 0 && dropFromConsumer > 0) { dropFromConsumer--; return; }
        for (int to = 0; to < 2; to++) {
            if (to == from) continue;
            std::uniform_real_distribution<double> u(0, 1);
            if (u(rng) < loss) continue;
            int copies = u(rng) < dup ? 2 : 1;
            for (int i = 0; i < copies; i++) {
                int64_t j = jitter ? std::uniform_int_distribution<int64_t>(0, jitter)(rng) : 0;
                q.push_back({now + latency + j, to, topic, tamper ? tamper(bytes) : bytes});
            }
        }
    }
};

struct Rig {
    Net net;
    int64_t now = 0;
    std::unique_ptr<Tunnel> cons, prov;
    std::map<std::string, std::string> consRx, provRx;   // connId → bytes received on the "socket"
    std::set<std::string> consClosed, provClosed, provOpened;
    std::function<void(const std::string&, const std::string&)> onProvData;   // the fake P-node
    KeyPair bridge = x25519Generate();
    std::string provider = "0x00000000000000000000000000000000000000aa";
    int route = -1;

    explicit Rig(Params p = {}) {
        Tunnel::Hooks ch, ph;
        ch.send = [this](const std::string& t, const std::string& b) { net.publish(0, t, b, now); };
        ch.deliver = [this](const std::string& c, const std::string& b) { consRx[c] += b; };
        ch.remoteClose = [this](const std::string& c) { consClosed.insert(c); };
        ph.send = [this](const std::string& t, const std::string& b) { net.publish(1, t, b, now); };
        ph.deliver = [this](const std::string& c, const std::string& b) { provRx[c] += b; if (onProvData) onProvData(c, b); };
        ph.remoteOpen = [this](const std::string& c) { provOpened.insert(c); };
        ph.remoteClose = [this](const std::string& c) { provClosed.insert(c); };
        cons = std::make_unique<Tunnel>(Tunnel::Role::Consumer, p, ch);
        prov = std::make_unique<Tunnel>(Tunnel::Role::Provider, p, ph);
        prov->setProviderKey(bridge.priv, provider);
        route = cons->addRoute(provider, bridge.pub, p.shards);
    }
    // subscriptions: deliver only topics each side listens on
    bool listens(int who, const std::string& topic) {
        for (auto& t : (who == 0 ? cons : prov)->listenTopics()) if (t == topic) return true;
        return false;
    }
    void run(int64_t until, std::function<void(int64_t)> each = nullptr) {
        while (now < until) {
            now += 10;
            std::vector<Net::Msg> due;
            for (auto it = net.q.begin(); it != net.q.end();) { if (it->at <= now) { due.push_back(*it); it = net.q.erase(it); } else ++it; }
            for (auto& m : due) if (listens(m.to, m.topic)) (m.to == 0 ? cons : prov)->onMessage(m.topic, m.bytes, now);
            if (each) each(now);
            cons->tick(now); prov->tick(now);
        }
    }
};

static std::string pattern(size_t n, int seed) { std::string s(n, 0); for (size_t i = 0; i < n; i++) s[i] = (char)((i * 31 + seed) & 0xff); return s; }

// A streaming "P-node": on the request, answers with `chunks` pieces spread over `ms`, then closes.
struct Streamer {
    struct Job { std::string conn; int sent = 0; int64_t start; };
    std::vector<Job> jobs; int chunks; int64_t ms;
    Streamer(int c, int64_t m) : chunks(c), ms(m) {}
    void step(Rig& r, int64_t now) {
        for (auto& j : jobs) {
            while (j.sent < chunks && now - j.start >= j.sent * ms / chunks) {
                r.prov->localData(j.conn, "tok" + std::to_string(j.sent) + ";", now);
                if (++j.sent == chunks) r.prov->localClose(j.conn, now);
            }
        }
    }
};
static std::string expectStream(int chunks) { std::string s; for (int i = 0; i < chunks; i++) s += "tok" + std::to_string(i) + ";"; return s; }

int main() {
    std::printf("[crypto]\n");
    {
        KeyPair a = x25519Generate(), b = x25519Generate();
        CHECK(x25519(a.priv, b.pub) == x25519(b.priv, a.pub) && x25519(a.priv, b.pub).size() == 32, "x25519 agreement");
        CHECK(x25519PublicOf(a.priv) == a.pub, "public from private");
        CHECK(x25519(a.priv, std::string(32, '\0')).empty(), "low-order (zero) peer key refused");
        std::string k = randomBytes(32), pt;
        std::string ct = seal(k, 7, "hello", "ad");
        CHECK(open(k, 7, ct, "ad", pt) && pt == "hello", "seal/open roundtrip");
        CHECK(!open(k, 8, ct, "ad", pt), "wrong seq refused");
        CHECK(!open(k, 7, ct, "AD", pt), "wrong associated data refused");
        ct[0] ^= 1; CHECK(!open(k, 7, ct, "ad", pt), "tampered ciphertext refused");
        std::string bin = pattern(1000, 3), back;
        CHECK(b64dec(b64enc(bin), back) && back == bin, "base64 roundtrip");
    }

    std::printf("[one streamed request, clean network]\n");
    {
        Rig r; Streamer st(20, 8000);
        r.onProvData = [&](const std::string& c, const std::string& b) { if (b == "REQ") st.jobs.push_back({c, 0, r.now}); };
        std::string id = r.cons->localOpen(r.route, r.now);
        r.cons->localData(id, "REQ", r.now);
        int64_t firstAt = -1;
        r.run(20000, [&](int64_t now) { st.step(r, now); if (firstAt < 0 && !r.consRx[id].empty()) firstAt = now; });
        CHECK(r.provOpened.count(id) == 1, "provider opened the connection");
        CHECK(r.consRx[id] == expectStream(20), "consumer got the whole stream in order");
        CHECK(r.consClosed.count(id) == 1 && r.provClosed.count(id) == 1, "both sides closed");
        CHECK(firstAt > 0 && firstAt < 400, "first token arrives fast (time to first token not batched)");
        const auto& ps = r.prov->stats();
        std::printf("  provider msgs=%llu (8 s answer at batchMs=1000), consumer msgs=%llu, first token at %lld ms\n",
                    (unsigned long long)ps.msgsOut, (unsigned long long)r.cons->stats().msgsOut, (long long)firstAt);
        CHECK(ps.msgsOut >= 8 && ps.msgsOut <= 13, "provider ≈ one message per second of streaming");
        CHECK(r.cons->stats().msgsOut <= 4, "consumer: open+request in one message, close (+hi)");
        r.run(60000);
        CHECK(r.cons->connCount() == 0 && r.prov->connCount() == 0, "finished connections reaped after linger");
    }

    std::printf("[30 concurrent streams: provider cost is flat]\n");
    {
        Rig r; Streamer st(40, 10000);
        r.onProvData = [&](const std::string& c, const std::string& b) { if (b.rfind("REQ", 0) == 0) st.jobs.push_back({c, 0, r.now}); };
        std::vector<std::string> ids;
        r.run(10);
        for (int i = 0; i < 30; i++) { ids.push_back(r.cons->localOpen(r.route, r.now)); r.cons->localData(ids.back(), "REQ" + std::to_string(i), r.now); r.run(r.now + 200, [&](int64_t n) { st.step(r, n); }); }
        r.run(40000, [&](int64_t n) { st.step(r, n); });
        int ok = 0; for (auto& id : ids) ok += r.consRx[id] == expectStream(40);
        CHECK(ok == 30, "all 30 streams complete and in order");
        std::printf("  provider msgs=%llu for 30 streams over ~16 s; one message per stream-batch would be ~%d\n",
                    (unsigned long long)r.prov->stats().msgsOut, 30 * 11);
        CHECK(r.prov->stats().msgsOut < 60, "multiplexed: provider messages ≈ seconds of activity, not streams × batches");
    }

    std::printf("[lossy network: 15%% loss, 10%% duplicates, 300 ms jitter]\n");
    {
        Rig r; r.net.loss = 0.15; r.net.dup = 0.10; r.net.jitter = 300;
        Streamer st(30, 6000);
        r.onProvData = [&](const std::string& c, const std::string& b) { if (b.rfind("REQ", 0) == 0) st.jobs.push_back({c, 0, r.now}); };
        std::vector<std::string> ids;
        for (int i = 0; i < 10; i++) { ids.push_back(r.cons->localOpen(r.route, r.now)); r.cons->localData(ids.back(), "REQ" + pattern(5000, i), r.now); }
        r.run(90000, [&](int64_t n) { st.step(r, n); });
        int ok = 0, reqOk = 0;
        for (int i = 0; i < 10; i++) { ok += r.consRx[ids[i]] == expectStream(30); reqOk += r.provRx[ids[i]] == "REQ" + pattern(5000, i); }
        std::printf("  streams ok %d/10, requests ok %d/10; retransmits c=%llu p=%llu, nacks c=%llu p=%llu, dups c=%llu p=%llu\n", ok, reqOk,
                    (unsigned long long)r.cons->stats().retransmits, (unsigned long long)r.prov->stats().retransmits,
                    (unsigned long long)r.cons->stats().nacksOut, (unsigned long long)r.prov->stats().nacksOut,
                    (unsigned long long)r.cons->stats().dupFrames, (unsigned long long)r.prov->stats().dupFrames);
        CHECK(reqOk == 10, "every request arrives intact despite loss");
        CHECK(ok == 10, "every answer arrives intact and in order despite loss");
    }

    std::printf("[the open itself is lost]\n");
    {
        Rig r; r.net.dropFromConsumer = 1;
        r.onProvData = [&](const std::string& c, const std::string&) { r.prov->localData(c, "ANSWER", r.now); r.prov->localClose(c, r.now); };
        std::string id = r.cons->localOpen(r.route, r.now);
        r.cons->localData(id, "REQ", r.now);
        r.run(10000);
        CHECK(r.provRx[id] == "REQ" && r.consRx[id] == "ANSWER", "a lost open is resent and the exchange completes");
    }

    std::printf("[big request: 300 KB split under the message cap]\n");
    {
        Rig r; std::string big = pattern(300 * 1024, 9);
        std::string id = r.cons->localOpen(r.route, r.now);
        r.cons->localData(id, big, r.now);
        r.run(5000);
        CHECK(r.provRx[id] == big, "300 KB request reassembled");
        size_t maxMsg = 0; for (auto& [t, b] : r.net.log) maxMsg = std::max(maxMsg, b.size());
        std::printf("  largest Delivery message %zu bytes, consumer msgs=%llu\n", maxMsg, (unsigned long long)r.cons->stats().msgsOut);
        CHECK(maxMsg < 150 * 1024, "every message under Delivery's 150 KiB");
    }

    std::printf("[security]\n");
    {
        Rig r;
        r.net.tamper = [](std::string b) {   // flip a character inside the first frame's sealed body
            auto p = b.find("\"b\":\""); if (p != std::string::npos) b[p + 6] = b[p + 6] == 'A' ? 'B' : 'A'; return b; };
        std::string id = r.cons->localOpen(r.route, r.now);
        r.cons->localData(id, "secret", r.now);
        r.run(1000);
        CHECK(r.provOpened.empty() && r.provRx.empty(), "tampered open is refused, nothing reaches the P-node");
        CHECK(r.prov->stats().badFrames > 0, "tampering counted as bad frames");
    }
    {
        Rig r;
        std::string id = r.cons->localOpen(r.route, r.now);
        r.cons->localData(id, "hello", r.now);
        r.run(1000);
        auto captured = r.net.log;
        size_t before = r.provRx[id].size();
        for (auto& [t, b] : captured) r.prov->onMessage(t, b, r.now);   // replay everything
        r.run(2000);
        CHECK(r.provOpened.size() == 1 && r.provRx[id].size() == before, "replayed messages open nothing new and deliver nothing twice");
        bool leak = false; for (auto& [t, b] : captured) leak |= b.find("hello") != std::string::npos;
        CHECK(!leak, "plaintext never on the wire");
    }
    {
        Rig r; KeyPair wrong = x25519Generate();
        int bad = r.cons->addRoute(r.provider, wrong.pub, 1);
        std::string id = r.cons->localOpen(bad, r.now);
        r.cons->localData(id, "x", r.now);
        r.run(1000);
        CHECK(r.provOpened.empty(), "a consumer using the wrong bridge key gets nothing opened");
    }
    {
        Rig r;
        std::string id = r.cons->localOpen(r.route, r.now);
        r.cons->localData(id, "hello", r.now);
        r.run(1000);
        // an attacker re-targets the open onto another provider's request topic: refused (topic bound)
        Tunnel::Hooks h; bool opened = false; h.remoteOpen = [&](const std::string&) { opened = true; };
        Tunnel other(Tunnel::Role::Provider, {}, h); other.setProviderKey(r.bridge.priv, "0xbb");
        for (auto& [t, b] : r.net.log) other.onMessage(reqTopic("0xbb"), b, r.now);
        CHECK(!opened, "open bound to the provider's own request topic");
    }

    {
        // a recorded connection replayed 3 minutes later (e.g. from a Store) to a provider that restarted, so its
        // seen-set is empty: the sealed open timestamp makes it stale
        Rig r;
        std::string id = r.cons->localOpen(r.route, r.now);
        r.cons->localData(id, "pay me again", r.now);
        r.run(1000);
        auto captured = r.net.log;
        Tunnel::Hooks h; bool opened = false; h.remoteOpen = [&](const std::string&) { opened = true; };
        Tunnel restarted(Tunnel::Role::Provider, {}, h); restarted.setProviderKey(r.bridge.priv, r.provider);
        for (auto& [t, b] : captured) restarted.onMessage(t, b, r.now + 180000);
        CHECK(!opened && restarted.stats().staleOpens >= 1, "a replayed open older than 2 min is refused after a restart");
        Tunnel fresh(Tunnel::Role::Provider, {}, h); fresh.setProviderKey(r.bridge.priv, r.provider);
        for (auto& [t, b] : captured) fresh.onMessage(t, b, r.now + 1000);
        CHECK(opened, "(control) the same open within the window is accepted");
    }

    std::printf("[topics]\n");
    {
        Params p; p.shards = 3; Rig r(p);
        auto pt = r.prov->sendTopics(), ct = r.cons->sendTopics();
        CHECK(pt.size() == 3 && pt[0].find("-res0/") != std::string::npos, "provider publishes on its reply shards (and joins them)");
        CHECK(ct.size() == 1 && ct[0] == reqTopic(r.provider), "consumer publishes on the request topic (and joins it)");
    }

    std::printf("[sharded replies]\n");
    {
        Params p; p.shards = 4; Rig r(p); Streamer st(10, 3000);
        r.onProvData = [&](const std::string& c, const std::string& b) { if (b.rfind("REQ", 0) == 0) st.jobs.push_back({c, 0, r.now}); };
        std::vector<std::string> ids;
        for (int i = 0; i < 12; i++) { ids.push_back(r.cons->localOpen(r.route, r.now)); r.cons->localData(ids.back(), "REQ", r.now); }
        r.run(20000, [&](int64_t n) { st.step(r, n); });
        int ok = 0; for (auto& id : ids) ok += r.consRx[id] == expectStream(10);
        std::set<std::string> topics; for (auto& [t, b] : r.net.log) if (t.find("-res") != std::string::npos) topics.insert(t);
        CHECK(ok == 12, "all streams complete over 4 reply shards");
        CHECK(topics.size() > 1, "replies spread over several shard topics");
    }

    std::printf("[send gate: nothing leaves while the node has no mesh]\n");
    {
        Rig r; Streamer st(10, 3000);
        r.onProvData = [&](const std::string& c, const std::string& b) { if (b == "REQ") st.jobs.push_back({c, 0, r.now}); };
        r.cons->setCanSend(false, r.now);
        std::string id = r.cons->localOpen(r.route, r.now);
        r.cons->localData(id, "REQ", r.now);
        r.run(8000);
        CHECK(r.net.log.empty() && r.cons->stats().msgsOut == 0, "gate closed: no messages, no retries piling up");
        r.cons->setCanSend(true, r.now);
        r.run(20000, [&](int64_t n) { st.step(r, n); });
        CHECK(r.consRx[id] == expectStream(10), "gate opened: the held request goes out and the answer streams back");
        CHECK(r.cons->stats().retransmits == 0, "no retransmits caused by the closed gate");
    }

    std::printf("[eth: keccak, addresses, personal_sign]\n");
    const std::string hhKey = fromHex("59c6995e998f97a5a0044966f0945389dc9e86dae88c7a8412f4603b6b78690d");
    const std::string hhAddr = "0x70997970c51812dc3a010c7d01b50e0d17dc79c8";
    {
        CHECK(toHex(eth::keccak256("")) == "c5d2460186f7233c927e7db2dcc703c0e500b653ca82273b7bfad8045d85a470", "keccak256 empty vector");
        CHECK(toHex(eth::keccak256(std::string(200, 'a'))).size() == 64, "keccak256 multi-block input");
        CHECK(eth::addressOfKey(hhKey) == hhAddr, "address of Hardhat account #1");
        // produced by ethers Wallet.signMessage (the same as any wallet's personal_sign)
        const std::string ethersSig = "aa8e074d9c0730101cc1e4e7df3959848f0b48b55d1be232fe18e69a61c13e0b38fcdd078dae058987bc671f25f3aed4a5c589c28e28b7b761671efba497734c1c";
        CHECK(eth::recoverAddress(eth::personalHash("morpheus-logos bridge v1\nhello"), fromHex(ethersSig)) == hhAddr, "recovers an ethers personal_sign signature");
        std::string sig = eth::sign(eth::personalHash("x"), hhKey);
        CHECK(eth::recoverAddress(eth::personalHash("x"), sig) == hhAddr, "own signatures recover");
        CHECK(eth::recoverAddress(eth::personalHash("y"), sig) != hhAddr, "a signature doesn't fit another message");
    }

    std::printf("[bridge certificates]\n");
    auto makeCert = [&](const std::string& provider, const std::string& key, int64_t exp, const std::string& signer) {
        return json{{"provider", provider}, {"bridgeKey", key}, {"expires", exp},
                    {"sig", "0x" + toHex(eth::sign(eth::personalHash(certMessage(provider, key, exp)), signer))}};
    };
    const int64_t nowS = 1800000000;
    const std::string bk = toHex(x25519Generate().pub);
    {
        json good = makeCert(hhAddr, bk, nowS + 86400, hhKey);
        CHECK(verifyCert(good, nowS).empty(), "a certificate signed by the provider verifies");
        CHECK(!verifyCert(good, nowS + 2 * 86400).empty(), "expired certificate refused");
        json other = makeCert(hhAddr, bk, nowS + 86400, fromHex("5de4111afa1a4b94908f83103eb1f1706367c2e68ca870fc3fb9a804cdab365a"));
        CHECK(verifyCert(other, nowS).find("not the provider") != std::string::npos, "certificate signed by someone else refused");
        json swapped = good; swapped["bridgeKey"] = toHex(x25519Generate().pub);
        CHECK(!verifyCert(swapped, nowS).empty(), "a swapped bridge key breaks the signature");
        json far = makeCert(hhAddr, bk, nowS + 500LL * 86400, hhKey);
        CHECK(!verifyCert(far, nowS).empty(), "certificates longer than 400 days refused");
        json upper = good; upper["provider"] = "0x70997970C51812dc3A010C7d01b50e0d17dc79C8";
        CHECK(verifyCert(upper, nowS).empty(), "checksummed (mixed-case) provider address accepted");
    }

    std::printf("[directory: query, answer, learn]\n");
    {
        std::vector<std::pair<std::string, std::string>> wire;
        std::map<std::string, Directory::Entry> learned;
        Directory::Hooks ph; ph.send = [&](const std::string& t, const std::string& b) { wire.push_back({t, b}); };
        Directory::Hooks ch = ph; ch.learned = [&](const std::string& p, const Directory::Entry& e) { learned[p] = e; };
        Directory prov(ph), cons(ch);
        const int64_t nowMs = nowS * 1000;
        prov.setOwnCert(makeCert(hhAddr, bk, nowS + 86400, hhKey), 2);
        prov.tick(nowMs);
        CHECK(wire.size() == 1 && wire[0].first == "/morpheus/1/providers/json", "provider announces at start");
        cons.want(hhAddr);
        cons.tick(nowMs);
        CHECK(wire.size() == 2 && wire[1].second.find("\"q\"") != std::string::npos, "consumer asks at once");
        prov.onMessage(wire[1].second, nowMs + 10);
        CHECK(wire.size() == 3, "provider answers the query");
        prov.onMessage(wire[1].second, nowMs + 20);
        CHECK(wire.size() == 3, "a second query within 10 s is not answered again");
        cons.onMessage(wire[2].second, nowMs + 30);
        CHECK(learned.count(hhAddr) && toHex(learned[hhAddr].bridgePub) == bk && learned[hhAddr].shards == 2, "consumer learned key and shards");
        cons.tick(nowMs + 60000);
        CHECK(wire.size() == 3, "no more queries once the key is known");
        // a forged announcement: someone else's signature for our provider
        json forged = {{"v", 1}, {"t", "ann"}, {"shards", 1}, {"at", nowMs},
                       {"cert", makeCert(hhAddr, toHex(x25519Generate().pub), nowS + 86400, fromHex("5de4111afa1a4b94908f83103eb1f1706367c2e68ca870fc3fb9a804cdab365a"))}};
        cons.onMessage(forged.dump(), nowMs + 40);
        CHECK(toHex(cons.lookup(hhAddr, nowMs + 40)->bridgePub) == bk && cons.toJson()["rejected"] == 1, "forged announcement rejected, key unchanged");
    }

    std::printf("[a route with no key, learned from the announcement]\n");
    {
        Rig r;
        int open = r.cons->addRoute(r.provider, "", 1);
        std::string id0 = r.cons->localOpen(open, r.now);
        CHECK(id0.empty(), "no key yet: the open is refused (the bridge holds the socket)");
        r.cons->setRouteKey(open, r.bridge.pub, 1);
        std::string id = r.cons->localOpen(open, r.now);
        r.cons->localData(id, "hello", r.now);
        r.run(2000);
        CHECK(r.provRx[id] == "hello", "after the key is learned the connection works");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
