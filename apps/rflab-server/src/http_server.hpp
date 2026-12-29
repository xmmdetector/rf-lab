#pragma once

#include "mcp_handler.hpp"
#include "studio_controller.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace rflab::server {

struct HttpServerConfig {
    uint16_t port{8765};                ///< 0 requests OS-assigned ephemeral loopback port.
    std::filesystem::path static_dir;   ///< Root directory for RF Lab Studio frontend assets.
    std::size_t max_clients{64};
};

/// Security-hardened multi-threaded HTTP/1.1 + SSE + MCP server strictly bound to 127.0.0.1.
class HttpServer {
public:
    HttpServer(StudioController& controller, McpHandler& mcp, HttpServerConfig config = {});
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    /// Bind to 127.0.0.1:<port> and begin serving requests in background threads.
    [[nodiscard]] Result<uint16_t> start();

    /// Close listener, interrupt active SSE streams, and wait for all workers to exit cleanly.
    void stop() noexcept;

    [[nodiscard]] bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] uint16_t bound_port() const noexcept { return bound_port_.load(std::memory_order_acquire); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    StudioController& controller_;
    McpHandler& mcp_;
    HttpServerConfig config_;
    std::atomic<bool> running_{false};
    std::atomic<uint16_t> bound_port_{0};
};

} // namespace rflab::server
