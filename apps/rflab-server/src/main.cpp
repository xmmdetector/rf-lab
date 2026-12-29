#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "http_server.hpp"
#include "mcp_handler.hpp"
#include "security.hpp"
#include "studio_controller.hpp"

#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

std::optional<std::filesystem::path> exe_directory() {
#ifdef _WIN32
    std::wstring buf(32768U, L'\0');
    const DWORD len = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (len == 0U || len >= buf.size()) {
        return std::nullopt;
    }
    buf.resize(len);
    return std::filesystem::path(buf).parent_path();
#else
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (ec) return std::nullopt;
    return p.parent_path();
#endif
}

std::string resolve_default_dir(const std::vector<std::filesystem::path>& relative_candidates,
                                const char* fallback) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (const auto exe_dir = exe_directory()) {
        for (const auto& rel : relative_candidates) {
            const fs::path cand = (*exe_dir / rel).lexically_normal();
            if (fs::exists(cand, ec) && fs::is_directory(cand, ec)) {
                const fs::path canon = fs::weakly_canonical(cand, ec);
                return (!ec && !canon.empty()) ? canon.string() : cand.string();
            }
        }
    }
    for (const auto& rel : relative_candidates) {
        if (fs::exists(rel, ec) && fs::is_directory(rel, ec)) {
            const fs::path canon = fs::weakly_canonical(rel, ec);
            return (!ec && !canon.empty()) ? canon.string() : rel.string();
        }
    }
    return std::string(fallback);
}

std::string resolve_default_profiles_dir() {
    return resolve_default_dir(
        {"profiles", "../profiles", "../../profiles", "../../../profiles"},
        "profiles");
}

std::string resolve_default_static_dir() {
    return resolve_default_dir(
        {"studio", "../studio", "../../apps/rflab-studio/dist", "apps/rflab-studio/dist"},
        "studio");
}

std::atomic<bool> g_shutdown_requested{false};

#ifdef _WIN32
BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) noexcept {
    switch (ctrl_type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            g_shutdown_requested.store(true, std::memory_order_release);
            return TRUE;
        default:
            return FALSE;
    }
}
#endif

void signal_handler(int /*sig*/) noexcept {
    g_shutdown_requested.store(true, std::memory_order_release);
}

struct ServerCliOptions {
    uint16_t port{8765};
    std::string static_dir{resolve_default_static_dir()};
    std::string profiles_dir{resolve_default_profiles_dir()};
    std::string token;
    std::string allow_origin;
    std::string audit_file;
    bool no_auth{false};
    bool mcp_stdio{false};
    bool mcp_arm{false};
    bool allow_remote_plugins{false};
    bool auto_sandbox{false};
    bool show_help{false};
};

std::string read_env_var(const char* name) {
#ifdef _WIN32
    char* raw = nullptr;
    std::size_t len = 0U;
    if (_dupenv_s(&raw, &len, name) == 0 && raw != nullptr) {
        std::string val(raw);
        std::free(raw);
        return val;
    }
    return {};
#else
    if (const char* v = std::getenv(name)) {
        return std::string(v);
    }
    return {};
#endif
}

bool parse_port(std::string_view sv, uint16_t& out) noexcept {
    uint32_t value = 0;
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec != std::errc{} || ptr != end || value > 65535U) {
        return false;
    }
    out = static_cast<uint16_t>(value);
    return true;
}

void print_usage() {
    std::cout
        << "RF Lab Server v2.0.0\n"
        << "Usage: rflab-server [options]\n\n"
        << "Options:\n"
        << "  --port <0-65535>         HTTP loopback port (default: 8765, 0 = ephemeral)\n"
        << "  --static <dir>           Static Studio frontend dist directory\n"
        << "  --profiles <dir>         Instrument driver profiles directory\n"
        << "  --token <hex>            Explicit session token (>= 32 chars; prefer RFLAB_SESSION_TOKEN env)\n"
        << "  --allow-origin <origin>  Allow one explicit CORS/CSRF Origin (e.g. http://127.0.0.1:5173)\n"
        << "  --no-auth                Disable bearer token auth (local testing only)\n"
        << "  --mcp                    Run MCP JSON-RPC 2.0 server over stdin/stdout\n"
        << "  --mcp-arm                Arm MCP for RF/hardware actuation tools\n"
        << "  --allow-remote-plugins   Allow remote plugin loading policy flag\n"
        << "  --audit-file <path>      Append structured audit events to JSONL file\n"
        << "  --sandbox                Auto-start full 14-instrument virtual sandbox on boot\n"
        << "  --help, -h               Show this help message\n";
}

bool parse_args(int argc, char* argv[], ServerCliOptions& opts, std::string& err) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto require_value = [&](std::string_view flag) -> std::string_view {
            if (i + 1 >= argc) {
                err = std::string("Missing value for ") + std::string(flag);
                return {};
            }
            return argv[++i];
        };

        if (arg == "--help" || arg == "-h") {
            opts.show_help = true;
            return true;
        }
        if (arg == "--port") {
            const auto v = require_value(arg);
            if (!err.empty() || !parse_port(v, opts.port)) {
                if (err.empty()) err = "Invalid --port value: " + std::string(v);
                return false;
            }
        } else if (arg == "--static") {
            const auto v = require_value(arg);
            if (!err.empty()) return false;
            opts.static_dir = std::string(v);
        } else if (arg == "--profiles") {
            const auto v = require_value(arg);
            if (!err.empty()) return false;
            opts.profiles_dir = std::string(v);
        } else if (arg == "--token") {
            const auto v = require_value(arg);
            if (!err.empty()) return false;
            opts.token = std::string(v);
        } else if (arg == "--allow-origin") {
            const auto v = require_value(arg);
            if (!err.empty()) return false;
            opts.allow_origin = std::string(v);
        } else if (arg == "--audit-file") {
            const auto v = require_value(arg);
            if (!err.empty()) return false;
            opts.audit_file = std::string(v);
        } else if (arg == "--no-auth") {
            opts.no_auth = true;
        } else if (arg == "--mcp") {
            opts.mcp_stdio = true;
        } else if (arg == "--mcp-arm") {
            opts.mcp_arm = true;
        } else if (arg == "--allow-remote-plugins") {
            opts.allow_remote_plugins = true;
        } else if (arg == "--sandbox") {
            opts.auto_sandbox = true;
        } else {
            err = "Unknown argument: " + std::string(arg);
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    ServerCliOptions opts{};
    std::string parse_err;
    if (!parse_args(argc, argv, opts, parse_err)) {
        std::cerr << "[rflab-server] Error: " << parse_err << "\n";
        return 2;
    }
    if (opts.show_help) {
        print_usage();
        return 0;
    }

#ifdef _WIN32
    ::SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
#endif
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    try {
        rflab::server::StudioController controller;
        auto& policy = controller.policy();
        policy.auth_enabled = !opts.no_auth;
        policy.allow_origin = opts.allow_origin;
        policy.allow_remote_plugins = opts.allow_remote_plugins;
        policy.mcp_armed_for_rf.store(opts.mcp_arm, std::memory_order_release);

        if (!opts.audit_file.empty()) {
            if (!controller.audit().set_log_file(opts.audit_file)) {
                std::cerr << "[rflab-server] Warning: failed to open audit file '"
                          << opts.audit_file << "'\n";
            }
        }

        if (policy.auth_enabled) {
            if (!opts.token.empty()) {
                if (opts.token.size() < 32U) {
                    std::cerr << "[rflab-server] Error: --token must be at least 32 characters.\n";
                    return 2;
                }
                std::cerr << "[rflab-server] Note: prefer RFLAB_SESSION_TOKEN env var over --token CLI flag.\n";
                policy.session_token = opts.token;
            } else {
                const std::string env_tok = read_env_var("RFLAB_SESSION_TOKEN");
                if (!env_tok.empty()) {
                    if (env_tok.size() < 32U) {
                        std::cerr << "[rflab-server] Error: RFLAB_SESSION_TOKEN must be at least 32 characters.\n";
                        return 2;
                    }
                    policy.session_token = env_tok;
                } else {
                    policy.session_token = rflab::server::generate_csprng_token_hex(32);
                }
            }
        }

        const auto prof_res = controller.load_profiles_dir(opts.profiles_dir);
        if (prof_res) {
            std::cerr << "[rflab-server] Loaded " << prof_res.value()
                      << " driver profile(s) from " << opts.profiles_dir << "\n";
        } else {
            std::cerr << "[rflab-server] Warning: failed to load profiles from '"
                      << opts.profiles_dir << "': " << prof_res.error().message << "\n";
        }

        if (opts.auto_sandbox) {
            std::cerr << "[rflab-server] Auto-starting 14-instrument virtual sandbox...\n";
            const auto sb_res = controller.start_full_sandbox(false, "system");
            if (!sb_res) {
                std::cerr << "[rflab-server] Warning: sandbox auto-start failed: "
                          << sb_res.error().message << "\n";
            } else {
                std::cerr << "[rflab-server] Sandbox ready: assigned "
                          << sb_res.value().value("assigned_count", 0) << "/14 roles.\n";
            }
        }

        rflab::server::McpHandler mcp(controller);

        if (opts.mcp_stdio) {
            mcp.run_stdio_loop(std::cin, std::cout);
            return 0;
        }

        rflab::server::HttpServerConfig http_cfg{};
        http_cfg.port = opts.port;
        http_cfg.static_dir = std::filesystem::path(opts.static_dir);

        rflab::server::HttpServer server(controller, mcp, std::move(http_cfg));
        const auto start_res = server.start();
        if (!start_res) {
            std::cerr << "[rflab-server] Fatal: " << start_res.error().message << "\n";
            return 1;
        }

        const uint16_t bound_port = start_res.value();
        std::cout << "RFLAB_SERVER_READY port=" << bound_port
                  << " token=" << (policy.auth_enabled ? policy.session_token : "")
                  << std::endl;

        std::cerr << "[rflab-server] Listening on http://127.0.0.1:" << bound_port
                  << " (auth=" << (policy.auth_enabled ? "enabled" : "DISABLED")
                  << ", mcp_arm=" << (opts.mcp_arm ? "armed" : "disarmed")
                  << ", static=" << opts.static_dir << ")\n";

        while (!g_shutdown_requested.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        std::cerr << "[rflab-server] Shutting down cleanly...\n";
        server.stop();
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "[rflab-server] Fatal exception: " << ex.what() << "\n";
        return 1;
    }
}
