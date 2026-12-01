#pragma once
// MorpheusClientImpl - a Morpheus consumer inside Basecamp (universal core module).
// Runs Morpheus's own consumer node (the proxy-router, bundled in this package) with a wallet created on this
// machine, routes its traffic to providers through morpheus_bridge_core (Logos Delivery), and offers an
// OpenAI-compatible API on 127.0.0.1 that opens and renews Morpheus sessions by itself (docs/client-module.md).
//
// Rules honored (basecamp skill): public methods return std::string; <=4 args; JSON in one string;
// no trailing comments on declaration lines; ASCII only.
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include "logos_module_context.h"

#include <nlohmann/json.hpp>

class QTimer;
class QTcpSocket;

class MorpheusClientImpl : public LogosModuleContext {
public:
    ~MorpheusClientImpl() override;

    // Version and what the module does
    std::string about();
    // Wallet, balances, network, consumer node, session, the local OpenAI URL, last error
    std::string status();
    // Use another testbed/network gateway (URL of its /config); reconfigures and restarts the node
    std::string setGateway(std::string url);
    // Ask the gateway's faucet for test ETH and MOR (testbeds only)
    std::string fund();
    // Close the current Morpheus session (a new one opens on the next chat)
    std::string closeSession();
    // Stop or start the consumer node
    std::string setRunning(std::string on);
    // Start a chat completion through the local API (for views, which can't make HTTP requests); returns {jobId}
    std::string chatStart(std::string requestJson);
    // A chat job: {state: running|done|error, answer, error}
    std::string chatJob(std::string jobId);

protected:
    void onContextReady() override;

private:
    struct Life { std::mutex mu; MorpheusClientImpl* self = nullptr; };
    struct State;
    std::shared_ptr<State> m_s;
    std::shared_ptr<Life> m_life;
    QTimer* m_timer = nullptr;
    std::recursive_mutex m_mtx;
    void tick();
    void ensureSession(std::function<void(const std::string&)> done);
    void serveApi(QTcpSocket* c, const std::string& method, const std::string& path, const std::string& body);
    void forwardChat(QTcpSocket* c, const nlohmann::json& req, bool stream, bool mayRetry);
};
