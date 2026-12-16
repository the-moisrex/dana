#include "mcp_client.hpp"

#include "../core/lsp/transport.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_registry.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dana::mcp {

    namespace {

        constexpr std::chrono::milliseconds kRequestTimeout{30'000};

        struct registered_tool {
            mcp_client* owner = nullptr;
            std::string remote_name;
        };

        std::vector<std::unique_ptr<mcp_client>>         g_clients;
        std::unordered_map<std::string, registered_tool> g_registered;

        std::string config_dir(std::filesystem::path const& git_root) {
            if (!git_root.empty()) {
                return (git_root / ".prompt" / "mcp.json").string();
            }
            if (char const* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
                return (std::filesystem::path(xdg) / "prompt" / "mcp.json").string();
            }
            if (char const* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
                return (std::filesystem::path(home) / ".config" / "prompt" / "mcp.json").string();
            }
            return {};
        }

        void read_servers_file(std::filesystem::path const& path, std::vector<server_config>& out, std::string& error) {
            std::ifstream file(path);
            if (!file) {
                return;
            }
            json document = json::parse(file, nullptr, false);
            if (document.is_discarded()) {
                error = "mcp: " + path.string() + ": malformed JSON";
                return;
            }
            auto const servers = document.find("servers");
            if (servers == document.end() || !servers->is_object()) {
                return;
            }
            for (auto const& [name, value] : servers->items()) {
                if (!value.is_object()) {
                    continue;
                }
                server_config config;
                config.name = name;
                if (auto const command = value.find("command"); command != value.end() && command->is_array()) {
                    for (auto const& part : *command) {
                        if (part.is_string()) {
                            config.command.push_back(part.get<std::string>());
                        }
                    }
                }
                if (auto const env = value.find("env"); env != value.end() && env->is_object()) {
                    for (auto const& [key, item] : env->items()) {
                        config.env.push_back(key + "=" + (item.is_string() ? item.get<std::string>() : item.dump()));
                    }
                }
                if (auto const cwd = value.find("cwd"); cwd != value.end() && cwd->is_string()) {
                    config.cwd = cwd->get<std::string>();
                }
                // A project entry replaces a user entry of the same name.
                auto const existing = std::ranges::find_if(out, [&](server_config const& entry) {
                    return entry.name == name;
                });
                if (existing != out.end()) {
                    *existing = std::move(config);
                } else {
                    out.push_back(std::move(config));
                }
            }
        }

        std::string error_text(json const& error) {
            if (error.is_object() && error.contains("message") && error["message"].is_string()) {
                return error["message"].get<std::string>();
            }
            return error.dump();
        }

    } // namespace

    std::filesystem::path config_path(std::filesystem::path const& git_root) {
        return config_dir(git_root);
    }

    std::vector<server_config> load_servers(std::filesystem::path const& git_root, std::string& error) {
        std::vector<server_config> servers;
        // User first, project second: the project wins a name clash.
        if (char const* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
            read_servers_file(std::filesystem::path(xdg) / "prompt" / "mcp.json", servers, error);
        } else if (char const* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            read_servers_file(std::filesystem::path(home) / ".config" / "prompt" / "mcp.json", servers, error);
        }
        if (!git_root.empty()) {
            read_servers_file(git_root / ".prompt" / "mcp.json", servers, error);
        }
        return servers;
    }

    std::unique_ptr<mcp_client> mcp_client::connect(server_config const& config, std::string& error) {
        if (config.command.empty()) {
            error = "mcp: server '" + config.name + "' has no command";
            return nullptr;
        }
        lsp::transport_options options;
        options.type = lsp::transport_options::kind::stdio;
        options.argv = config.command;
        options.env  = config.env;
        options.cwd  = config.cwd;

        auto transport = lsp::transport::open(options, error);
        if (!transport) {
            return nullptr;
        }
        auto connection         = std::unique_ptr<mcp_client>(new mcp_client());
        connection->m_name      = config.name;
        connection->m_transport = std::move(transport);
        return connection;
    }

    mcp_client::~mcp_client() = default;

    std::optional<json> mcp_client::request(std::string_view method, json const& params, std::string& error) {
        std::int64_t const request_id = m_next_id++;
        std::string        write_error;
        if (m_transport->write(encode(make_request(request_id, method, params)), kRequestTimeout, write_error) !=
            lsp::io_status::ok)
        {
            error = write_error.empty() ? "mcp: could not write to " + m_name : write_error;
            return std::nullopt;
        }

        message_decoder decoder;
        for (;;) {
            while (auto message = decoder.next()) {
                if (message->contains("id") && (*message)["id"].is_number_integer() &&
                    (*message)["id"].get<std::int64_t>() == request_id)
                {
                    if (auto const failure = message->find("error"); failure != message->end()) {
                        error = "mcp: " + m_name + ": " + error_text(*failure);
                        return std::nullopt;
                    }
                    return std::optional<json>{message->value("result", json::object())};
                }
                // A server-initiated request (sampling, roots, …) is not supported
                // here; answer it so the peer does not wait forever.
                if (message->contains("method") && message->contains("id") && (*message)["id"].is_number_integer()) {
                    std::string ignored;
                    (void) m_transport->write(
                      encode(
                        make_error_response((*message)["id"].get<std::int64_t>(), kMethodNotFound, "not supported")),
                      kRequestTimeout,
                      ignored);
                }
            }
            if (decoder.failed()) {
                error = decoder.error();
                return std::nullopt;
            }

            std::string chunk;
            auto const  status = m_transport->read(chunk, kRequestTimeout, write_error);
            if (status == lsp::io_status::timeout) {
                error = "mcp: " + m_name + ": timed out waiting for " + std::string(method);
                return std::nullopt;
            }
            if (status != lsp::io_status::ok) {
                error = write_error.empty() ? "mcp: " + m_name + ": connection closed" : write_error;
                return std::nullopt;
            }
            decoder.feed(chunk);
        }
    }

    bool mcp_client::initialize(std::string& error) {
        json const params{
          {"protocolVersion",kProtocolVersion                             },
          {   "capabilities",   json::object()},
          {     "clientInfo",
           {
           {"name", "dana"},
           {"version", "1"},
           }                                  },
        };
        if (!request("initialize", params, error)) {
            return false;
        }
        std::string ignored;
        (void) m_transport->write(encode(make_notification("notifications/initialized")), kRequestTimeout, ignored);
        return true;
    }

    std::vector<remote_tool> mcp_client::list_tools(std::string& error) {
        std::vector<remote_tool> tools;
        auto const               result = request("tools/list", json::object(), error);
        if (!result) {
            return tools;
        }
        auto const entries = result->find("tools");
        if (entries == result->end() || !entries->is_array()) {
            return tools;
        }
        for (auto const& entry : *entries) {
            if (!entry.is_object()) {
                continue;
            }
            remote_tool tool;
            tool.name        = entry.value("name", "");
            tool.description = entry.value("description", "");
            if (auto const schema = entry.find("inputSchema"); schema != entry.end()) {
                tool.input_schema = *schema;
            }
            if (!tool.name.empty()) {
                tools.push_back(std::move(tool));
            }
        }
        return tools;
    }

    tool_result mcp_client::call_tool(std::string_view name, json const& arguments, std::string& error) {
        tool_result out;
        out.name = std::string(name);

        json const params{
          {     "name", std::string(name)},
          {"arguments",         arguments},
        };
        auto const result = request("tools/call", params, error);
        if (!result) {
            out.status        = tool_status::transient_failure;
            out.error_message = error;
            out.content       = error;
            return out;
        }

        std::string text;
        if (auto const content = result->find("content"); content != result->end() && content->is_array()) {
            for (auto const& part : *content) {
                if (part.is_object() && part.value("type", "") == "text" && part.contains("text") &&
                    part["text"].is_string())
                {
                    text += part["text"].get<std::string>();
                }
            }
        }
        out.content = std::move(text);
        if (result->value("isError", false)) {
            out.status        = tool_status::internal_error;
            out.error_message = out.content;
        }
        if (auto const structured = result->find("structuredContent"); structured != result->end()) {
            out.value = *structured;
        }
        return out;
    }

    bool connect_servers(std::filesystem::path const&    git_root,
                         std::vector<std::string> const& only,
                         connect_report&                 report,
                         std::string&                    error) {
        std::string config_error;
        auto const  configs = load_servers(git_root, config_error);
        if (!config_error.empty()) {
            error = config_error;
            return false;
        }
        if (configs.empty()) {
            error = "mcp: no servers configured (see " + config_path(git_root).string() + ")";
            return false;
        }

        // A fresh connection set: drop any earlier dynamic prompts so a second
        // connect in the same process does not advertise duplicate tools.
        disconnect_all();

        for (auto const& config : configs) {
            if (!only.empty() && std::ranges::find(only, config.name) == only.end()) {
                continue;
            }
            std::string connection_error;
            auto        connection = mcp_client::connect(config, connection_error);
            if (!connection) {
                error = connection_error;
                return false;
            }
            if (!connection->initialize(connection_error)) {
                error = connection_error;
                return false;
            }
            auto const tools = connection->list_tools(connection_error);
            if (!connection_error.empty()) {
                error = connection_error;
                return false;
            }

            report.servers.push_back(config.name);
            for (auto const& tool : tools) {
                std::string const namespaced = config.name + "__" + tool.name;
                g_registered[namespaced]     = registered_tool{.owner = connection.get(), .remote_name = tool.name};

                tool_descriptor descriptor;
                descriptor.name                     = namespaced;
                descriptor.summary                  = tool.description;
                descriptor.tool_summary             = tool.description;
                descriptor.remote_input_schema_json = tool.input_schema.dump();
                descriptor.remote_exec_fn           = &execute_remote;
                descriptor.permission_action        = "mcp";
                descriptor.required                 = access::mcp;
                descriptor.category                 = tool_category::mcp;
                (void) register_dynamic_tool(descriptor);
                ++report.tools;
            }
            g_clients.push_back(std::move(connection));
        }
        return true;
    }

    void disconnect_all() {
        g_registered.clear();
        g_clients.clear();
        clear_dynamic_tools();
    }

    tool_result execute_remote(tool_call::call const& call, catalog_context const& /*ctx*/) {
        tool_result out;
        out.call_id = call.id;
        out.name    = call.name;

        auto const entry = g_registered.find(call.name);
        if (entry == g_registered.end()) {
            out.status        = tool_status::unavailable;
            out.error_message = "'" + call.name + "' has no live MCP connection\n";
            out.content       = out.error_message;
            return out;
        }

        std::string error;
        tool_result result = entry->second.owner->call_tool(entry->second.remote_name, call.input, error);
        if (!error.empty()) {
            out.status        = tool_status::transient_failure;
            out.error_message = error;
            out.content       = error;
            return out;
        }
        result.call_id = call.id;
        result.name    = call.name;
        return result;
    }

} // namespace dana::mcp
