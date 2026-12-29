#include "mcp_handler.hpp"

#include <rflab/core/json_serialization.hpp>
#include <rflab/engine/sweep_plan.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace rflab::server {

namespace {

std::string safe_mcp_dump(const nlohmann::json& j, int indent = -1) {
    return j.dump(indent, ' ', false, nlohmann::json::error_handler_t::replace);
}

bool read_bounded_line(std::istream& in, std::string& out, std::size_t max_bytes, bool& too_long) {
    out.clear();
    too_long = false;
    char ch = '\0';
    bool got_any = false;
    while (in.get(ch)) {
        got_any = true;
        if (ch == '\n') {
            break;
        }
        if (out.size() < max_bytes) {
            out.push_back(ch);
        } else {
            too_long = true;
        }
    }
    if (!out.empty() && out.back() == '\r') {
        out.pop_back();
    }
    return got_any;
}

bool is_arm_gated_tool(const std::string& name) noexcept {
    return name == "rflab_start_sandbox" ||
           name == "rflab_smart_connect" ||
           name == "rflab_run_vna_solt_cal" ||
           name == "rflab_run_sweep_plan";
}

nlohmann::json empty_object_schema() {
    return nlohmann::json{
        {"type", "object"},
        {"properties", nlohmann::json::object()},
        {"additionalProperties", false}
    };
}

} // namespace

nlohmann::json McpHandler::make_tool_ok(const nlohmann::json& payload) {
    return nlohmann::json{
        {"content", nlohmann::json::array({
            {{"type", "text"}, {"text", safe_mcp_dump(payload, 2)}}
        })},
        {"isError", false}
    };
}

nlohmann::json McpHandler::make_tool_error(const std::string& message) {
    return nlohmann::json{
        {"content", nlohmann::json::array({
            {{"type", "text"}, {"text", safe_mcp_dump(nlohmann::json{{"ok", false}, {"error", message}}, 2)}}
        })},
        {"isError", true}
    };
}

nlohmann::json McpHandler::make_rpc_error(const nlohmann::json& id,
                                          int code,
                                          const std::string& message) {
    return nlohmann::json{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"error", {
            {"code", code},
            {"message", message}
        }}
    };
}

nlohmann::json McpHandler::build_tools_schema() {
    return nlohmann::json::array({
        {
            {"name", "rflab_list_profiles"},
            {"description", "List loaded RF Lab instrument driver profiles with optional search query and role filter. (Read-only)"},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"query", {{"type", "string"}, {"description", "Substring filter on profile_id, manufacturer, model, or IDN."}}},
                    {"role", {{"type", "string"}, {"description", "Optional role filter (e.g. Source, VNA, SpectrumAnalyzer, Bias)."}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_discover_bench"},
            {"description", "Discover reachable VISA and TCP SCPI instruments plus active virtual sandbox endpoints. (Read-only)"},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"endpoints", {
                        {"type", "array"},
                        {"items", {{"type", "string"}}},
                        {"description", "Optional extra TCP endpoints to probe."}
                    }},
                    {"timeout_ms", {{"type", "integer"}, {"minimum", 50}, {"maximum", 5000}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_scan_capabilities"},
            {"description", "Run the RF Lab capability scanner across all 14 measurement workflows against current bench roles and calibration state. (Read-only)"},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"min_freq_hz", {{"type", "number"}, {"minimum", 1.0}}},
                    {"max_freq_hz", {{"type", "number"}, {"minimum", 1.0}}},
                    {"max_pin_dbm", {{"type", "number"}}},
                    {"require_pulsed", {{"type", "boolean"}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_validate_chronograph"},
            {"description", "Validate a pulsed RF chronograph timing envelope (drain/RF/gate margins, duty cycle, and instrument limits). (Read-only)"},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"period_s", {{"type", "number"}, {"exclusiveMinimum", 0.0}}},
                    {"drain_delay_s", {{"type", "number"}, {"minimum", 0.0}}},
                    {"drain_width_s", {{"type", "number"}, {"minimum", 0.0}}},
                    {"rf_delay_s", {{"type", "number"}, {"minimum", 0.0}}},
                    {"rf_width_s", {{"type", "number"}, {"exclusiveMinimum", 0.0}}},
                    {"sensor_gate_delay_s", {{"type", "number"}, {"minimum", 0.0}}},
                    {"sensor_gate_width_s", {{"type", "number"}, {"exclusiveMinimum", 0.0}}},
                    {"use_external_trigger", {{"type", "boolean"}}},
                    {"pulsed_drain", {{"type", "boolean"}}},
                    {"max_duty_cycle_pct", {{"type", "number"}, {"minimum", 0.1}, {"maximum", 100.0}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_get_bench_state"},
            {"description", "Get complete current RF Lab bench snapshot including connected roles, calibration status, safety ceilings, scan report, and run counts. (Read-only)"},
            {"inputSchema", empty_object_schema()}
        },
        {
            {"name", "rflab_read_live_bias"},
            {"description", "Read live DC bias voltage, current, output enable, and compliance flags from the assigned BiasSupply. (Read-only)"},
            {"inputSchema", empty_object_schema()}
        },
        {
            {"name", "rflab_get_wire_trace"},
            {"description", "Retrieve bounded recent SCPI wire trace entries (TX/RX) for diagnostics. (Read-only)"},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 2000}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_get_audit_log"},
            {"description", "Retrieve recent security audit trail entries covering HTTP, MCP, and system actions. (Read-only)"},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 1000}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_emergency_abort"},
            {"description", "Immediately trigger emergency abort across RF source, pulse timing, and bias supply. Always allowed even when MCP RF arm is off."},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"reason", {{"type", "string"}, {"description", "Optional abort reason for the safety audit log."}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_start_sandbox"},
            {"description", "Start the 14-instrument mixed-brand virtual RF bench, load ground-truth scalar cal, run SOLT VNA cal, and scan readiness. [Requires mcp_armed_for_rf=true]"},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"run_initial_sweep", {{"type", "boolean"}, {"description", "Optionally run the full preset suite after startup."}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_smart_connect"},
            {"description", "Smart-probe an instrument IP/host:port/VISA address (HiSLIP -> 5025 -> VISA), match *IDN? against loaded profiles, and assign a bench role. [Requires mcp_armed_for_rf=true]"},
            {"inputSchema", {
                {"type", "object"},
                {"required", nlohmann::json::array({"address"})},
                {"properties", {
                    {"address", {{"type", "string"}, {"description", "Bare IP, host:port, or full VISA resource string."}}},
                    {"role", {{"type", "string"}, {"description", "Role name or 'auto' (default)."}}},
                    {"profile_id", {{"type", "string"}, {"description", "Optional explicit driver profile ID."}}},
                    {"timeout_ms", {{"type", "integer"}, {"minimum", 200}, {"maximum", 15000}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_run_vna_solt_cal"},
            {"description", "Execute automated SwitchMatrix-driven 2-port 12-term VNA SOLT calibration and restore DUT routing. [Requires mcp_armed_for_rf=true]"},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"start_hz", {{"type", "number"}, {"exclusiveMinimum", 0.0}}},
                    {"stop_hz", {{"type", "number"}, {"exclusiveMinimum", 0.0}}},
                    {"num_points", {{"type", "integer"}, {"minimum", 2}, {"maximum", 1001}}},
                    {"if_bw_hz", {{"type", "number"}, {"exclusiveMinimum", 0.0}}},
                    {"power_dbm", {{"type", "number"}}}
                }},
                {"additionalProperties", false}
            }}
        },
        {
            {"name", "rflab_run_sweep_plan"},
            {"description", "Run a preset or custom typed SweepPlan (clamped to immutable hardware safety ceilings) synchronously and return the RunRecord summary and results. [Requires mcp_armed_for_rf=true]"},
            {"inputSchema", {
                {"type", "object"},
                {"properties", {
                    {"preset_id", {{"type", "string"}, {"description", "Optional preset plan ID: full_gan_pa_pro | fast_pa_core | wafer_screening."}}},
                    {"dut_serial", {{"type", "string"}, {"description", "Optional DUT serial number override."}}},
                    {"plan", {{"type", "object"}, {"description", "Optional custom SweepPlan JSON object (strictly clamped to hard safety ceilings)."}}}
                }},
                {"additionalProperties", false}
            }}
        }
    });
}

nlohmann::json McpHandler::dispatch_tool_call(const std::string& name,
                                              const nlohmann::json& args) {
    // Enforce hardware-actuation arming gate before running any RF/bench mutation tool.
    if (is_arm_gated_tool(name) &&
        !controller_.policy().mcp_armed_for_rf.load(std::memory_order_acquire)) {
        const std::string msg =
            "Security denial: tool '" + name +
            "' requires mcp_armed_for_rf=true. Arm MCP in RF Lab Studio Security controls "
            "or start rflab-server with --mcp-arm.";
        controller_.audit().record("mcp", name, false, "Denied: MCP not armed for RF actuation");
        return make_tool_error(msg);
    }

    if (name == "rflab_list_profiles") {
        const std::string q = args.value("query", std::string{});
        const std::string role = args.value("role", std::string{});
        controller_.audit().record("mcp", name, true, "q=" + q + " role=" + role);
        return make_tool_ok(controller_.list_profiles_json(q, role));
    }

    if (name == "rflab_discover_bench") {
        std::vector<std::string> endpoints;
        if (args.contains("endpoints") && args["endpoints"].is_array()) {
            for (const auto& item : args["endpoints"]) {
                if (item.is_string()) {
                    endpoints.push_back(item.get<std::string>());
                }
            }
        }
        const uint32_t timeout_ms = args.value("timeout_ms", 400U);
        return make_tool_ok(controller_.discover_bench(endpoints, timeout_ms, "mcp"));
    }

    if (name == "rflab_scan_capabilities") {
        engine::ScanRequirements reqs{};
        if (args.contains("min_freq_hz") && args["min_freq_hz"].is_number()) {
            reqs.min_freq_hz = args["min_freq_hz"].get<double>();
        }
        if (args.contains("max_freq_hz") && args["max_freq_hz"].is_number()) {
            reqs.max_freq_hz = args["max_freq_hz"].get<double>();
        }
        if (args.contains("max_pin_dbm") && args["max_pin_dbm"].is_number()) {
            reqs.max_pin_dbm = args["max_pin_dbm"].get<double>();
        }
        if (args.contains("require_pulsed") && args["require_pulsed"].is_boolean()) {
            reqs.require_pulsed = args["require_pulsed"].get<bool>();
        }
        return make_tool_ok(controller_.run_scan(reqs, "mcp"));
    }

    if (name == "rflab_validate_chronograph") {
        PulseTimingPlan plan{};
        plan.enabled = true;
        plan.period_s = args.value("period_s", 100.0e-6);
        plan.drain_delay_s = args.value("drain_delay_s", 0.0);
        plan.drain_width_s = args.value("drain_width_s", 25.0e-6);
        plan.rf_delay_s = args.value("rf_delay_s", 5.0e-6);
        plan.rf_width_s = args.value("rf_width_s", 15.0e-6);
        plan.sensor_gate_delay_s = args.value("sensor_gate_delay_s", 8.0e-6);
        plan.sensor_gate_width_s = args.value("sensor_gate_width_s", 8.0e-6);
        plan.use_external_trigger = args.value("use_external_trigger", true);
        plan.pulsed_drain = args.value("pulsed_drain", false);
        const double max_duty = args.value("max_duty_cycle_pct", 50.0);
        controller_.audit().record("mcp", name, true, "Validated pulse plan");
        return make_tool_ok(controller_.validate_chronograph(plan, max_duty, "mcp"));
    }

    if (name == "rflab_get_bench_state") {
        controller_.audit().record("mcp", name, true, "Snapshot requested");
        return make_tool_ok(controller_.build_state_json());
    }

    if (name == "rflab_read_live_bias") {
        auto res = controller_.read_live_bias_json("mcp");
        if (!res) {
            controller_.audit().record("mcp", name, false, res.error().message);
            return make_tool_error(res.error().message);
        }
        controller_.audit().record("mcp", name, true, "Live bias read");
        return make_tool_ok(res.value());
    }

    if (name == "rflab_get_wire_trace") {
        const std::size_t limit = args.value("limit", static_cast<std::size_t>(200));
        controller_.audit().record("mcp", name, true, "limit=" + std::to_string(limit));
        return make_tool_ok(controller_.get_wire_trace_json(limit));
    }

    if (name == "rflab_get_audit_log") {
        const std::size_t limit = args.value("limit", static_cast<std::size_t>(200));
        controller_.audit().record("mcp", name, true, "limit=" + std::to_string(limit));
        return make_tool_ok(controller_.get_audit_json(limit));
    }

    if (name == "rflab_emergency_abort") {
        const std::string reason = args.value("reason", std::string("MCP emergency abort"));
        return make_tool_ok(controller_.trigger_abort(reason, "mcp"));
    }

    if (name == "rflab_start_sandbox") {
        const bool run_initial = args.value("run_initial_sweep", false);
        auto res = controller_.start_full_sandbox(run_initial, "mcp");
        if (!res) {
            return make_tool_error(res.error().message);
        }
        return make_tool_ok(res.value());
    }

    if (name == "rflab_smart_connect") {
        if (!args.contains("address") || !args["address"].is_string()) {
            controller_.audit().record("mcp", name, false, "Missing required 'address'");
            return make_tool_error("Missing required string parameter 'address'.");
        }
        const std::string addr = args["address"].get<std::string>();
        const std::string role = args.value("role", std::string("auto"));
        const std::string profile = args.value("profile_id", std::string{});
        const uint32_t timeout_ms = args.value("timeout_ms", 3000U);
        auto res = controller_.smart_connect(addr, role, profile, timeout_ms, "mcp");
        if (!res) {
            return make_tool_error(res.error().message);
        }
        return make_tool_ok(res.value());
    }

    if (name == "rflab_run_vna_solt_cal") {
        const double start_hz = args.value("start_hz", 1.0e9);
        const double stop_hz = args.value("stop_hz", 6.0e9);
        const int32_t num_points = args.value("num_points", 21);
        const double if_bw_hz = args.value("if_bw_hz", 10.0e3);
        const double power_dbm = args.value("power_dbm", -10.0);
        auto res = controller_.run_vna_solt_auto(
            start_hz, stop_hz, num_points, if_bw_hz, power_dbm, "mcp");
        if (!res) {
            return make_tool_error(res.error().message);
        }
        return make_tool_ok(res.value());
    }

    if (name == "rflab_run_sweep_plan") {
        engine::SweepPlan plan{};
        if (args.contains("plan") && args["plan"].is_object()) {
            auto parsed = engine::sweep_plan_from_json(args["plan"]);
            if (!parsed) {
                controller_.audit().record("mcp", name, false, parsed.error().message);
                return make_tool_error("Invalid SweepPlan JSON: " + parsed.error().message);
            }
            plan = std::move(parsed.value());
        } else {
            const std::string preset_id = args.value("preset_id", std::string("fast_pa_core"));
            const auto presets = controller_.get_preset_plans();
            const auto it = std::find_if(presets.begin(), presets.end(),
                                         [&](const PresetPlanInfo& p) { return p.id == preset_id; });
            if (it == presets.end()) {
                controller_.audit().record("mcp", name, false, "Unknown preset_id: " + preset_id);
                return make_tool_error("Unknown preset_id: '" + preset_id + "'.");
            }
            plan = it->plan;
        }
        if (args.contains("dut_serial") && args["dut_serial"].is_string()) {
            const std::string serial = args["dut_serial"].get<std::string>();
            if (!serial.empty()) {
                plan.dut_serial = serial;
            }
        }
        auto res = controller_.run_sweep_plan(std::move(plan), true, "mcp");
        if (!res) {
            return make_tool_error(res.error().message);
        }
        return make_tool_ok(res.value());
    }

    controller_.audit().record("mcp", name, false, "Unknown tool name");
    return make_tool_error("Unknown tool: '" + name + "'.");
}

std::optional<nlohmann::json> McpHandler::handle_json_rpc(const nlohmann::json& request) {
    if (!request.is_object()) {
        return make_rpc_error(nullptr, -32600, "Invalid Request: expected JSON object.");
    }

    // Per JSON-RPC 2.0, notifications omit the "id" member entirely.
    // Explicit "id": null is a request and MUST receive a response with "id": null.
    const bool id_present = request.contains("id");
    if (id_present) {
        const auto& raw_id = request["id"];
        if (!raw_id.is_null() && !raw_id.is_string() && !raw_id.is_number()) {
            return make_rpc_error(nullptr, -32600,
                                  "Invalid Request: 'id' must be string, number, or null.");
        }
    }
    const nlohmann::json id = id_present ? request["id"] : nlohmann::json(nullptr);

    const bool valid_jsonrpc = request.contains("jsonrpc") &&
                               request["jsonrpc"].is_string() &&
                               request["jsonrpc"].get<std::string>() == "2.0";
    if (!valid_jsonrpc || !request.contains("method") || !request["method"].is_string()) {
        if (!id_present) {
            return std::nullopt;
        }
        return make_rpc_error(id, -32600, "Invalid Request: missing jsonrpc '2.0' or method.");
    }

    const std::string method = request["method"].get<std::string>();

    // JSON-RPC notifications (no id member) never emit a response payload.
    if (!id_present || method == "notifications/initialized" || method == "notifications/cancelled") {
        return std::nullopt;
    }

    if (request.contains("params") && !request["params"].is_object()) {
        return make_rpc_error(id, -32602, "Invalid params: expected JSON object.");
    }
    const nlohmann::json params = request.contains("params")
        ? request["params"]
        : nlohmann::json::object();

    if (method == "initialize") {
        controller_.audit().record("mcp", "initialize", true, "MCP client initialized");
        return nlohmann::json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", {
                {"protocolVersion", "2024-11-05"},
                {"capabilities", {
                    {"tools", {{"listChanged", false}}}
                }},
                {"serverInfo", {
                    {"name", "rflab-mcp"},
                    {"version", "2.0.0"}
                }}
            }}
        };
    }

    if (method == "ping") {
        return nlohmann::json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", nlohmann::json::object()}
        };
    }

    if (method == "tools/list") {
        return nlohmann::json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"result", {
                {"tools", build_tools_schema()}
            }}
        };
    }

    if (method == "tools/call") {
        if (!params.contains("name") || !params["name"].is_string()) {
            return make_rpc_error(id, -32602, "Invalid params: missing string 'name'.");
        }
        if (params.contains("arguments") && !params["arguments"].is_object()) {
            return make_rpc_error(id, -32602, "Invalid params: 'arguments' must be a JSON object.");
        }
        const std::string tool_name = params["name"].get<std::string>();
        const nlohmann::json tool_args = params.contains("arguments")
            ? params["arguments"]
            : nlohmann::json::object();

        if (tool_name == "rflab_run_sweep_plan" &&
            tool_args.contains("plan") && !tool_args["plan"].is_object()) {
            return make_rpc_error(id, -32602, "Invalid params: 'plan' must be a JSON object.");
        }

        // Check unknown tool to emit clean JSON-RPC -32602 error per MCP spec.
        const auto schema = build_tools_schema();
        const bool exists = std::any_of(schema.begin(), schema.end(),
                                        [&](const nlohmann::json& t) {
                                            return t.value("name", std::string{}) == tool_name;
                                        });
        if (!exists) {
            controller_.audit().record("mcp", tool_name, false, "Unknown MCP tool");
            return make_rpc_error(id, -32602, "Unknown tool: '" + tool_name + "'.");
        }

        try {
            return nlohmann::json{
                {"jsonrpc", "2.0"},
                {"id", id},
                {"result", dispatch_tool_call(tool_name, tool_args)}
            };
        } catch (const std::exception& ex) {
            controller_.audit().record("mcp", tool_name, false, ex.what());
            return nlohmann::json{
                {"jsonrpc", "2.0"},
                {"id", id},
                {"result", make_tool_error(std::string("Internal tool error: ") + ex.what())}
            };
        }
    }

    return make_rpc_error(id, -32601, "Method not found: '" + method + "'.");
}

void McpHandler::run_stdio_loop(std::istream& in, std::ostream& out) {
    const std::size_t max_line = std::min<std::size_t>(
        controller_.policy().max_body_bytes, 4U * 1024U * 1024U);
    std::string line;
    bool too_long = false;
    std::cerr << "[rflab-mcp] Ready on stdio (armed="
              << (controller_.policy().mcp_armed_for_rf.load(std::memory_order_acquire) ? "true" : "false")
              << ", raw_scpi_tool=disabled)\n" << std::flush;

    while (read_bounded_line(in, line, max_line, too_long)) {
        if (too_long) {
            const auto err = make_rpc_error(nullptr, -32600, "Message exceeds max payload limit (4 MiB).");
            out << safe_mcp_dump(err) << '\n';
            out.flush();
            continue;
        }
        if (line.empty()) {
            continue;
        }

        nlohmann::json parsed;
        try {
            parsed = nlohmann::json::parse(line);
        } catch (const std::exception& ex) {
            const auto err = make_rpc_error(nullptr, -32700,
                                            std::string("Parse error: ") + ex.what());
            out << safe_mcp_dump(err) << '\n';
            out.flush();
            continue;
        }

        try {
            const auto response = handle_json_rpc(parsed);
            if (response.has_value()) {
                out << safe_mcp_dump(*response) << '\n';
                out.flush();
            }
        } catch (const std::exception& ex) {
            const nlohmann::json err_id = (parsed.is_object() && parsed.contains("id") &&
                                           (parsed["id"].is_null() || parsed["id"].is_string() ||
                                            parsed["id"].is_number()))
                ? parsed["id"]
                : nlohmann::json(nullptr);
            const auto err = make_rpc_error(err_id, -32603,
                                            std::string("Internal error: ") + ex.what());
            out << safe_mcp_dump(err) << '\n';
            out.flush();
        }
    }
}

} // namespace rflab::server
