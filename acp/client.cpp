#include "client.hpp"

#include "../core/lsp/transport.hpp"
#include "../runtime/tool_call.hpp"
#include "protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>

namespace dana::acp {

    namespace {

        constexpr std::chrono::milliseconds kRequestTimeout{60'000};

        std::string error_text(json const& failure) {
            if (!failure.is_object()) {
                return failure.dump();
            }
            std::string text = failure.value("message", std::string{"unknown error"});
            if (failure.contains("data")) {
                text += ": ";
                text += failure["data"].dump();
            }
            return text;
        }

        void
        read_agents_file(std::filesystem::path const& file, std::vector<agent_config>& agents, std::string& error) {
            std::ifstream stream(file, std::ios::binary);
            if (!stream) {
                return;
            }
            nlohmann::json data = nlohmann::json::parse(stream, nullptr, false);
            if (data.is_discarded() || !data.is_object()) {
                error = "acp: malformed config " + file.string();
                return;
            }
            auto const entries = data.find("agents");
            if (entries == data.end()) {
                return;
            }
            if (!entries->is_object()) {
                error = "acp: 'agents' must be an object in " + file.string();
                return;
            }
            for (auto const& [name, value] : entries->items()) {
                if (!value.is_object()) {
                    continue;
                }
                agent_config config;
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
                        if (item.is_string()) {
                            config.env.push_back(key + "=" + item.get<std::string>());
                        }
                    }
                }
                if (auto const cwd = value.find("cwd"); cwd != value.end() && cwd->is_string()) {
                    config.cwd = cwd->get<std::string>();
                }
                // A later file (the project) replaces an earlier entry of the
                // same name, matching the MCP config precedence.
                agents.erase(std::remove_if(agents.begin(),
                                            agents.end(),
                                            [&](agent_config const& existing) {
                                                return existing.name == config.name;
                                            }),
                             agents.end());
                agents.push_back(std::move(config));
            }
        }

    } // namespace

    std::filesystem::path agents_path(std::filesystem::path const& git_root) {
        if (!git_root.empty()) {
            return git_root / ".prompt" / "acp.json";
        }
        if (char const* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
            return std::filesystem::path(xdg) / "prompt" / "acp.json";
        }
        if (char const* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            return std::filesystem::path(home) / ".config" / "prompt" / "acp.json";
        }
        return std::filesystem::path(".prompt") / "acp.json";
    }

    std::vector<agent_config> load_agents(std::filesystem::path const& git_root, std::string& error) {
        std::vector<agent_config> agents;
        if (char const* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0') {
            read_agents_file(std::filesystem::path(xdg) / "prompt" / "acp.json", agents, error);
        } else if (char const* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            read_agents_file(std::filesystem::path(home) / ".config" / "prompt" / "acp.json", agents, error);
        }
        if (!git_root.empty()) {
            read_agents_file(git_root / ".prompt" / "acp.json", agents, error);
        }
        return agents;
    }

    std::unique_ptr<client> client::connect(agent_config const& config, std::string& error) {
        if (config.command.empty()) {
            error = "acp: agent '" + config.name + "' has no command";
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
        auto connection         = std::unique_ptr<client>(new client());
        connection->m_name      = config.name;
        connection->m_transport = std::move(transport);
        return connection;
    }

    client::~client() = default;

    bool client::send(json const& message, std::string& error) {
        std::string write_error;
        if (m_transport->write(encode(message), kRequestTimeout, write_error) != lsp::io_status::ok) {
            error = write_error.empty() ? "acp: could not write to " + m_name : write_error;
            return false;
        }
        return true;
    }

    std::optional<json> client::request(std::string_view method, json const& params, std::string& error) {
        std::int64_t const request_id = m_next_id++;
        if (!send(make_request(request_id, method, params), error)) {
            return std::nullopt;
        }

        message_decoder decoder;
        for (;;) {
            while (auto message = decoder.next()) {
                if (message->contains("id") && (*message)["id"].is_number_integer() &&
                    (*message)["id"].get<std::int64_t>() == request_id)
                {
                    if (auto const failure = message->find("error"); failure != message->end()) {
                        error = "acp: " + m_name + ": " + error_text(*failure);
                        return std::nullopt;
                    }
                    return std::optional<json>{message->value("result", json::object())};
                }
                if (message->contains("method") && message->contains("id") && (*message)["id"].is_number_integer()) {
                    if (message->value("method", std::string{}) == "session/request_permission") {
                        answer_permission(*message);
                    } else {
                        std::string ignored;
                        (void) send(
                          make_error_response((*message)["id"].get<std::int64_t>(), kMethodNotFound, "not supported"),
                          ignored);
                    }
                }
            }
            if (decoder.failed()) {
                error = decoder.error();
                return std::nullopt;
            }

            std::string chunk;
            auto const  status = m_transport->read(chunk, kRequestTimeout, error);
            if (status == lsp::io_status::timeout) {
                error = "acp: " + m_name + ": timed out waiting for " + std::string(method);
                return std::nullopt;
            }
            if (status != lsp::io_status::ok) {
                error = error.empty() ? "acp: " + m_name + ": connection closed" : error;
                return std::nullopt;
            }
            decoder.feed(chunk);
        }
    }

    bool client::initialize(std::string& error) {
        json const params{
          {   "protocolVersion",kProtocolVersion},
          {"clientCapabilities",
           {
           {"fs",
           {
           {"readTextFile", false},
           {"writeTextFile", false},
           }},
           {"terminal", false},
           }     },
          {        "clientInfo",
           {
           {"name", "dana"},
           {"version", "1"},
           }     },
        };
        auto const result = request("initialize", params, error);
        if (!result) {
            return false;
        }
        auto const capabilities = result->find("agentCapabilities");
        if (capabilities != result->end() && capabilities->is_object()) {
            m_capabilities.load_session = capabilities->value("loadSession", false);
            if (auto const prompts = capabilities->find("promptCapabilities");
                prompts != capabilities->end() && prompts->is_object())
            {
                m_capabilities.image            = prompts->value("image", false);
                m_capabilities.audio            = prompts->value("audio", false);
                m_capabilities.embedded_context = prompts->value("embeddedContext", false);
            }
            if (auto const sessions = capabilities->find("sessionCapabilities");
                sessions != capabilities->end() && sessions->is_object())
            {
                m_capabilities.resume = sessions->contains("resume");
                m_capabilities.close  = sessions->contains("close");
            }
        }
        if (auto const info = result->find("agentInfo"); info != result->end() && info->is_object()) {
            m_capabilities.name    = info->value("name", std::string{});
            m_capabilities.version = info->value("version", std::string{});
        }
        return true;
    }

    agent_capabilities const& client::capabilities() const {
        return m_capabilities;
    }

    std::optional<std::string> client::new_session(std::filesystem::path const& cwd, std::string& error) {
        json const params{
          {       "cwd",  cwd.string()},
          {"mcpServers", json::array()},
        };
        auto const result = request("session/new", params, error);
        if (!result) {
            return std::nullopt;
        }
        std::string const id = result->value("sessionId", std::string{});
        if (id.empty()) {
            error = "acp: " + m_name + ": session/new returned no sessionId";
            return std::nullopt;
        }
        return id;
    }

    bool client::load_session(std::string_view id, std::filesystem::path const& cwd, std::string& error) {
        json const params{
          { "sessionId", std::string(id)},
          {       "cwd",    cwd.string()},
          {"mcpServers",   json::array()},
        };
        return request("session/load", params, error).has_value();
    }

    bool client::resume_session(std::string_view id, std::filesystem::path const& cwd, std::string& error) {
        json const params{
          { "sessionId", std::string(id)},
          {       "cwd",    cwd.string()},
          {"mcpServers",   json::array()},
        };
        return request("session/resume", params, error).has_value();
    }

    bool client::cancel(std::string_view session_id, std::string& error) {
        return send(make_notification("session/cancel",
                                      json{
                                        {"sessionId", std::string(session_id)}
        }),
                    error);
    }

    void client::set_policy(policy::engine* engine, std::filesystem::path cwd) {
        m_policy = engine;
        m_cwd    = std::move(cwd);
    }

    void client::answer_permission(json const& request) {
        std::string       option = "reject-once";
        auto const        params = request.value("params", json::object());
        auto const        tool   = params.value("toolCall", json::object());
        std::string const name   = tool.value("name", std::string{});
        auto const        raw    = tool.value("rawInput", json::object());

        if (m_policy != nullptr && !name.empty()) {
            try {
                tool_call::call call;
                call.name       = name;
                call.input      = raw;
                auto const argv = tool_call::to_argv(call);
                switch (m_policy->evaluate_tool(name, argv).verdict) {
                    case policy::engine::action::allow: option = "allow-once"; break;
                    case policy::engine::action::deny: option = "reject-once"; break;
                    case policy::engine::action::ask:
                        // A remote agent's ask is not an interactive prompt here;
                        // the local policy has the final word.
                        option = "reject-once";
                        break;
                }
            } catch (std::exception const&) {
                option = "reject-once";
            }
        }

        std::string ignored;
        (void) send(
          make_response(
            request.at("id"),
            json{
              {"outcome",
               {
                 {"outcome", "selected"},
                 {"optionId", option},
               }},
        }),
          ignored);
    }

    std::optional<std::string> client::prompt(
      std::string_view                                       session_id,
      std::string_view                                       text,
      std::function<void(session_update_info const&)> const& on_update,
      std::string&                                           error) {
        std::int64_t const request_id = m_next_id++;
        json const         params{
          {"sessionId",                                            std::string(session_id)},
          {   "prompt", json::array({json{{"type", "text"}, {"text", std::string(text)}}})},
        };
        if (!send(make_request(request_id, "session/prompt", params), error)) {
            return std::nullopt;
        }

        message_decoder decoder;
        for (;;) {
            while (auto message = decoder.next()) {
                if (message->contains("id") && (*message)["id"].is_number_integer() &&
                    (*message)["id"].get<std::int64_t>() == request_id)
                {
                    if (auto const failure = message->find("error"); failure != message->end()) {
                        error = "acp: " + m_name + ": " + error_text(*failure);
                        return std::nullopt;
                    }
                    auto const result = message->value("result", json::object());
                    return std::optional<std::string>{result.value("stopReason", std::string{"end_turn"})};
                }
                if (message->contains("method") && message->contains("id") && (*message)["id"].is_number_integer()) {
                    if (message->value("method", std::string{}) == "session/request_permission") {
                        answer_permission(*message);
                    } else {
                        std::string ignored;
                        (void) send(
                          make_error_response((*message)["id"].get<std::int64_t>(), kMethodNotFound, "not supported"),
                          ignored);
                    }
                    continue;
                }
                if (message->value("method", std::string{}) == "session/update") {
                    auto const params_in = message->value("params", json::object());
                    auto const update    = params_in.value("update", json::object());
                    if (on_update) {
                        session_update_info info;
                        info.kind = update.value("sessionUpdate", std::string{});
                        info.raw  = update;
                        if (
                          auto const content = update.find("content"); content != update.end() && content->is_object())
                        {
                            info.text = content->value("text", std::string{});
                        }
                        info.message_id   = update.value("messageId", std::string{});
                        info.tool_call_id = update.value("toolCallId", std::string{});
                        info.title        = update.value("title", std::string{});
                        info.status       = update.value("status", std::string{});
                        on_update(info);
                    }
                }
            }
            if (decoder.failed()) {
                error = decoder.error();
                return std::nullopt;
            }

            std::string chunk;
            auto const  status = m_transport->read(chunk, kRequestTimeout, error);
            if (status == lsp::io_status::timeout) {
                error = "acp: " + m_name + ": timed out waiting for session/prompt";
                return std::nullopt;
            }
            if (status != lsp::io_status::ok) {
                error = error.empty() ? "acp: " + m_name + ": connection closed" : error;
                return std::nullopt;
            }
            decoder.feed(chunk);
        }
    }

} // namespace dana::acp
