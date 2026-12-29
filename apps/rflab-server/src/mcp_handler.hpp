#pragma once

#include "studio_controller.hpp"

#include <nlohmann/json.hpp>

#include <istream>
#include <optional>
#include <ostream>
#include <string>

namespace rflab::server {

/// Native Model Context Protocol (MCP) JSON-RPC 2.0 dispatcher supporting both
/// newline-delimited stdio (`rflab-server --mcp`) and HTTP (`POST /mcp`).
///
/// Security invariants:
/// - Exposes strictly typed domain tools (ZERO raw SCPI pass-through tools).
/// - Hardware actuation tools require `policy().mcp_armed_for_rf == true`.
/// - All sweep plans are clamped against immutable hardware ceilings.
/// - Every `tools/call` invocation is recorded in `AuditLogger` with actor `"mcp"`.
class McpHandler {
public:
    explicit McpHandler(StudioController& controller) noexcept
        : controller_(controller) {}

    McpHandler(const McpHandler&) = delete;
    McpHandler& operator=(const McpHandler&) = delete;

    /// Process a single parsed JSON-RPC 2.0 message.
    /// Returns `std::nullopt` for JSON-RPC notifications (messages without an `"id"` field).
    [[nodiscard]] std::optional<nlohmann::json> handle_json_rpc(const nlohmann::json& request);

    /// Return the static JSON array of typed MCP tool definitions with JSON Schemas.
    [[nodiscard]] static nlohmann::json build_tools_schema();

    /// Run blocking newline-delimited JSON-RPC 2.0 loop on stdin/stdout.
    /// Diagnostic messages are written exclusively to `stderr` so `stdout` stays clean JSON-RPC.
    void run_stdio_loop(std::istream& in, std::ostream& out);

private:
    [[nodiscard]] nlohmann::json dispatch_tool_call(const std::string& name,
                                                    const nlohmann::json& arguments);
    [[nodiscard]] static nlohmann::json make_tool_ok(const nlohmann::json& payload);
    [[nodiscard]] static nlohmann::json make_tool_error(const std::string& message);
    [[nodiscard]] static nlohmann::json make_rpc_error(const nlohmann::json& id,
                                                       int code,
                                                       const std::string& message);

    StudioController& controller_;
};

} // namespace rflab::server
