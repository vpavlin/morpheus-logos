#pragma once
// MorpheusBridgeCoreImpl - Morpheus over Logos Delivery, as a Logos CORE module (universal authoring).
// Tunnels Morpheus proxy-router TCP connections (C-node <-> P-node) through Logos Delivery: sealed frames,
// provider replies multiplexed into one message per batch (docs/design-v1.md). Headless under logosctl on a
// provider box, or next to the C-node inside Basecamp.
//
// Rules honored (basecamp skill): public methods return std::string; <=4 args; JSON in one string;
// no trailing comments on declaration lines; ASCII only.
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include "logos_module_context.h"

class QTimer;

class MorpheusBridgeCoreImpl : public LogosModuleContext {
public:
    ~MorpheusBridgeCoreImpl() override;

    // Version, role and what the module does
    std::string about();
    // Node, tunnel counters, connections, the provider bridge key
    std::string status();
    // Set the role and its parameters (JSON, see docs/bridge-module.md); persisted, applied at once
    std::string configure(std::string configJson);
    // The provider bridge's public X25519 key (hex), for consumers' routes
    std::string bridgeKey();
    // The Delivery node's addresses (for a private network's static peers)
    std::string nodeInfo();
    // Provider: the exact text to sign with the provider's key for a certificate valid that many days
    std::string certMessage(std::string days);
    // Provider: store and announce a signed certificate {provider, bridgeKey, expires, sig}
    std::string setCert(std::string certJson);

protected:
    void onContextReady() override;

private:
    struct Life { std::mutex mu; MorpheusBridgeCoreImpl* self = nullptr; };
    static void withSelf(const std::shared_ptr<Life>& life, std::function<void(MorpheusBridgeCoreImpl*)> fn);
    struct State;
    std::shared_ptr<State> m_s;
    std::shared_ptr<Life> m_life;
    QTimer* m_timer = nullptr;
    std::recursive_mutex m_mtx;
    void tick();
    void startTransport();
    void startBridge();
    void stopAll(bool keepTransport);
    void loadConfig();
    void loadKey();
    void joinTopics();
    void applyCert();
    void onMetrics(const std::string& v);
    bool meshOk() const;
};
