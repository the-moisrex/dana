#include "server.hpp"

#include "../core/environment.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/policy.hpp"
#include "../runtime/schema.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_exec.hpp"
#include "../runtime/tool_registry.hpp"
#include "protocol.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace dana::mcp {

    namespace {

        constexpr std::string_view kServerName    = "dana";
        constexpr std::string_view kServerVersion = "1";

        std::string tool_description(tool_descriptor const& desc, catalog_context const& ctx) {
            if (desc.tool_summary_fn != nullptr) {
                return desc.tool_summary_fn(ctx);
            }
            return std::string(desc.tool_summary.empty() ? desc.summary : desc.tool_summary);
        }

        // The advertised input schema for one prompt: its declared schema, or the
        // remote schema for an MCP-backed descriptor.
        json input_schema(tool_descriptor const& desc, catalog_context const& ctx) {
            if (!desc.remote_input_schema_json.empty()) {
                return json::parse(desc.remote_input_schema_json);
            }
            if (!desc.input) {
                return json{
                  {                "type",       "object"},
                  {          "properties", json::object()},
                  {"additionalProperties",          false}
                };
            }
            return schema::input_to_json(desc.name, tool_description(desc, ctx), *desc.input).at("input");
        }

        json tools_list(catalog_context const& ctx) {
            json tools = json::array();
            auto add   = [&](tool_descriptor const& desc) {
                if (!desc.input && desc.remote_input_schema_json.empty()) {
                    return;
                }
                if (!covers(ctx.granted, desc.required)) {
                    return;
                }
                if (desc.tool_available_fn != nullptr && !desc.tool_available_fn(ctx)) {
                    return;
                }
                tools.push_back(json{
                  {"name", desc.name},
                  {"description", tool_description(desc, ctx)},
                  {"inputSchema", input_schema(desc, ctx)},
                });
            };
            for (auto const& desc : all_tools()) {
                add(desc);
            }
            for (auto const* desc : dynamic_tools()) {
                add(*desc);
            }
            return tools;
        }

        json call_tool(view const&            current,
                       catalog_context const& ctx,
                       json const&            params,
                       server_options const&  opts,
                       policy::engine*        engine) {
            if (!params.is_object()) {
                return json{
                  {"content", json::array({{{"type", "text"}, {"text", "tools/call: params must be an object"}}})},
                  {"isError",                                                                                true}
                };
            }
            auto const name_it = params.find("name");
            if (name_it == params.end() || !name_it->is_string()) {
                return json{
                  {"content", json::array({{{"type", "text"}, {"text", "tools/call: missing tool name"}}})},
                  {"isError",                                                                         true}
                };
            }

            tool_call::call call;
            call.name   = name_it->get<std::string>();
            call.input  = params.value("arguments", json::object());
            call.source = tool_call::call_source::native;

            tool_execute_options run_opts;
            run_opts.yes               = opts.yes;
            run_opts.max_content_bytes = opts.max_content_bytes;
            run_opts.engine            = engine;

            tool_result const result = execute_tool(current, call, ctx, run_opts);

            json content = json::array();
            content.push_back(json{
              {"type",         "text"},
              {"text", result.content},
            });
            json out{
              {"content", std::move(content)},
              {"isError",        !ok(result)},
            };
            if (result.value.has_value()) {
                out["structuredContent"] = *result.value;
            }
            return out;
        }

        json error_for(json const& request, int code, std::string_view message) {
            auto const request_id = request.contains("id") ? request["id"] : json(nullptr);
            if (request_id.is_number_integer()) {
                return make_error_response(request_id.get<std::int64_t>(), code, message);
            }
            return json{
              {"jsonrpc","2.0"                         },
              {     "id", nullptr},
              {  "error",
               {
               {"code", code},
               {"message", message},
               }                 },
            };
        }

        json handle(view const&            current,
                    catalog_context const& ctx,
                    json const&            request,
                    server_options const&  opts,
                    policy::engine*        engine) {
            if (!request.is_object()) {
                return error_for(request, kInvalidRequest, "request must be an object");
            }
            auto const method_it = request.find("method");
            if (method_it == request.end() || !method_it->is_string()) {
                return error_for(request, kInvalidRequest, "missing method");
            }
            std::string_view const method = method_it->get_ref<std::string const&>();
            json const             params = request.value("params", json::object());

            if (method == "initialize") {
                std::string version{kProtocolVersion};
                if (params.is_object()) {
                    auto const requested = params.value("protocolVersion", std::string{});
                    if (requested == kLegacyVersion || requested == kProtocolVersion) {
                        version = requested;
                    }
                }
                return make_response(
                  request.at("id"),
                  json{
                    {"protocolVersion",version                                       },
                    {   "capabilities", json{{"tools", json::object()}}},
                    {     "serverInfo",
                     {
                     {"name", kServerName},
                     {"version", kServerVersion},
                     }                                                 },
                });
            }
            if (method == "ping") {
                return make_response(request.at("id"), json::object());
            }
            if (method == "tools/list") {
                return make_response(request.at("id"),
                                     json{
                                       {"tools", tools_list(ctx)}
                });
            }
            if (method == "tools/call") {
                return make_response(request.at("id"), call_tool(current, ctx, params, opts, engine));
            }
            return error_for(request, kMethodNotFound, "method not found: " + std::string(method));
        }

        bool has_id(json const& request) {
            return request.is_object() && request.contains("id") && !request["id"].is_null();
        }

        std::size_t parse_size(std::string_view value, std::size_t fallback) {
            std::size_t parsed   = 0;
            auto const [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), parsed);
            if (ec != std::errc{} || ptr != value.data() + value.size()) {
                return fallback;
            }
            return parsed;
        }

    } // namespace

    int run_stdio_server(int argc, char** argv) {
        server_options opts;
        for (int i = 2; i < argc; ++i) {
            std::string_view const arg(argv[i]);
            if (arg == "--yes") {
                opts.yes = true;
            } else if (arg == "--max-content-bytes" && i + 1 < argc) {
                opts.max_content_bytes = parse_size(argv[++i], opts.max_content_bytes);
            } else if (arg.starts_with("--max-content-bytes=")) {
                opts.max_content_bytes =
                  parse_size(arg.substr(std::string_view{"--max-content-bytes="}.size()), opts.max_content_bytes);
            }
        }

        environment const     env = make_environment();
        facts const           prior;
        stdin_source          in;
        catalog_context const ctx{
          .session_id = {},
          .workspace  = env.working_dir.string(),
          .prior      = &prior,
        };
        view const current{
          .name   = {},
          .args   = {},
          .text   = {},
          .index  = 0,
          .prior_ = &prior,
          .env_   = &env,
          .in_    = &in,
        };
        // One engine for the whole session, so an `[a]lways` approval persists
        // across calls instead of asking again for every request.
        policy::engine engine(env);
        engine.set_yes(opts.yes);

        std::string line;
        while (std::getline(std::cin, line)) {
            if (line.empty()) {
                continue;
            }
            json request = json::parse(line, nullptr, false);
            if (request.is_discarded()) {
                std::cout << encode(error_for(json::object(), kParseError, "parse error"));
                std::cout.flush();
                continue;
            }
            // A notification (no id) is acknowledged by doing the work and not
            // replying; `notifications/initialized` has no work.
            if (!has_id(request)) {
                continue;
            }
            std::cout << encode(handle(current, ctx, request, opts, &engine));
            std::cout.flush();
        }
        return 0;
    }

} // namespace dana::mcp
