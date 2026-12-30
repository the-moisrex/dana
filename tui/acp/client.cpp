#include "client.hpp"

#include "core/env.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace dana::tui::acp {

    namespace {

        std::string extract_text(nlohmann::json const& content) {
            if (content.is_string()) {
                return content.get<std::string>();
            }
            if (content.is_object()) {
                if (auto const text = content.find("text"); text != content.end() && text->is_string()) {
                    return text->get<std::string>();
                }
                if (auto const nested = content.find("content"); nested != content.end()) {
                    return extract_text(*nested);
                }
                return {};
            }
            if (content.is_array()) {
                std::string out;
                for (auto const& entry : content) {
                    std::string const piece = extract_text(entry);
                    if (!piece.empty()) {
                        out += piece;
                    }
                }
                return out;
            }
            return {};
        }

        std::string error_text(nlohmann::json const& error) {
            if (error.is_object()) {
                return error.value("message", error.dump());
            }
            return error.dump();
        }

        bool set_nonblocking(int fd) {
            int const flags = ::fcntl(fd, F_GETFL, 0);
            if (flags < 0) {
                return false;
            }
            return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
        }

    } // namespace

    client::~client() {
        stop();
    }

    std::string find_prompt_binary() {
        char          buffer[4096];
        ssize_t const length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
        if (length > 0) {
            buffer[length] = '\0';
            std::filesystem::path const self(buffer);
            auto const                  candidate = self.parent_path() / "prompt";
            if (::access(candidate.c_str(), X_OK) == 0) {
                return candidate.string();
            }
        }
        if (auto const path = env::get("PATH")) {
            std::string_view const value(*path);
            std::size_t            start = 0;
            while (start <= value.size()) {
                auto const             end = value.find(':', start);
                std::string_view const dir =
                  value.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
                if (!dir.empty()) {
                    std::filesystem::path const candidate = std::filesystem::path(dir) / "prompt";
                    if (::access(candidate.c_str(), X_OK) == 0) {
                        return candidate.string();
                    }
                }
                if (end == std::string_view::npos) {
                    break;
                }
                start = end + 1;
            }
        }
        return "prompt";
    }

    bool client::spawn(std::vector<std::string> const& argv, std::string const& cwd, std::string& error) {
        if (argv.empty()) {
            error = "dana-tui: empty agent command";
            return false;
        }

        int in_pipe[2]  = {-1, -1};
        int out_pipe[2] = {-1, -1};
        int err_pipe[2] = {-1, -1};
        if (::pipe2(in_pipe, O_CLOEXEC) != 0 || ::pipe2(out_pipe, O_CLOEXEC) != 0 || ::pipe2(err_pipe, O_CLOEXEC) != 0)
        {
            error = std::string("dana-tui: pipe2: ") + std::strerror(errno);
            return false;
        }

        pid_ = ::fork();
        if (pid_ < 0) {
            error = std::string("dana-tui: fork: ") + std::strerror(errno);
            return false;
        }

        if (pid_ == 0) {
            ::dup2(in_pipe[0], STDIN_FILENO);
            ::dup2(out_pipe[1], STDOUT_FILENO);
            ::dup2(err_pipe[1], STDERR_FILENO);
            ::close(in_pipe[0]);
            ::close(in_pipe[1]);
            ::close(out_pipe[0]);
            ::close(out_pipe[1]);
            ::close(err_pipe[0]);
            ::close(err_pipe[1]);

            if (!cwd.empty()) {
                (void) ::chdir(cwd.c_str());
            }

            std::vector<char*> pointers;
            pointers.reserve(argv.size() + 1);
            for (auto const& argument : argv) {
                pointers.push_back(const_cast<char*>(argument.c_str()));
            }
            pointers.push_back(nullptr);
            ::execvp(pointers.front(), pointers.data());
            ::_exit(127);
        }

        ::close(in_pipe[0]);
        ::close(out_pipe[1]);
        ::close(err_pipe[1]);
        in_fd_  = in_pipe[1];
        out_fd_ = out_pipe[0];
        err_fd_ = err_pipe[0];
        (void) set_nonblocking(out_fd_);
        (void) set_nonblocking(err_fd_);
        return true;
    }

    bool client::write(nlohmann::json const& message) {
        if (in_fd_ < 0) {
            return false;
        }
        std::string const bytes  = dana::acp::encode(message);
        std::size_t       offset = 0;
        while (offset < bytes.size()) {
            ssize_t const count = ::write(in_fd_, bytes.data() + offset, bytes.size() - offset);
            if (count < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            if (count == 0) {
                return false;
            }
            offset += static_cast<std::size_t>(count);
        }
        return true;
    }

    bool client::read_once(int timeout_ms, std::string& error) {
        if (out_fd_ < 0) {
            error = "dana-tui: agent is not running";
            return false;
        }

        pollfd descriptors[2] = {
          {.fd = out_fd_, .events = POLLIN, .revents = 0},
          {.fd = err_fd_, .events = POLLIN, .revents = 0},
        };
        int const ready = ::poll(descriptors, 2, timeout_ms);
        if (ready == 0) {
            error = "timeout";
            return false;
        }
        if (ready < 0) {
            if (errno == EINTR) {
                return true;
            }
            error = std::string("dana-tui: poll: ") + std::strerror(errno);
            return false;
        }

        if ((descriptors[1].revents & POLLIN) != 0 && err_fd_ >= 0) {
            char          buffer[4096];
            ssize_t const count = ::read(err_fd_, buffer, sizeof(buffer));
            if (count > 0 && on_log_) {
                on_log_(std::string_view(buffer, static_cast<std::size_t>(count)));
            }
        }

        if ((descriptors[0].revents & POLLIN) == 0) {
            if ((descriptors[0].revents & (POLLHUP | POLLERR)) != 0) {
                eof_ = true;
            }
            return true;
        }

        for (;;) {
            char          buffer[8192];
            ssize_t const count = ::read(out_fd_, buffer, sizeof(buffer));
            if (count > 0) {
                decoder_.feed(std::string_view(buffer, static_cast<std::size_t>(count)));
                while (auto message = decoder_.next()) {
                    handle(*message);
                }
                continue;
            }
            if (count == 0) {
                eof_ = true;
                return true;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            eof_ = true;
            break;
        }
        return true;
    }

    void client::poll(int timeout_ms) {
        if (out_fd_ < 0) {
            return;
        }
        pollfd descriptors[2] = {
          {.fd = out_fd_, .events = POLLIN, .revents = 0},
          {.fd = err_fd_, .events = POLLIN, .revents = 0},
        };
        int const ready = ::poll(descriptors, 2, timeout_ms);
        if (ready <= 0) {
            return;
        }

        if ((descriptors[1].revents & POLLIN) != 0 && err_fd_ >= 0) {
            for (;;) {
                char          buffer[4096];
                ssize_t const count = ::read(err_fd_, buffer, sizeof(buffer));
                if (count > 0) {
                    if (on_log_) {
                        on_log_(std::string_view(buffer, static_cast<std::size_t>(count)));
                    }
                    continue;
                }
                break;
            }
        }

        if ((descriptors[0].revents & POLLIN) == 0) {
            if ((descriptors[0].revents & (POLLHUP | POLLERR)) != 0) {
                eof_ = true;
            }
            return;
        }

        for (;;) {
            char          buffer[8192];
            ssize_t const count = ::read(out_fd_, buffer, sizeof(buffer));
            if (count > 0) {
                decoder_.feed(std::string_view(buffer, static_cast<std::size_t>(count)));
                while (auto message = decoder_.next()) {
                    handle(*message);
                }
                continue;
            }
            if (count == 0) {
                eof_ = true;
                break;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            eof_ = true;
            break;
        }
    }

    void client::handle(nlohmann::json const& message) {
        if (!message.is_object()) {
            return;
        }

        bool const has_method = message.contains("method");
        bool const has_id     = message.contains("id") && message["id"].is_number_integer();

        if (!has_method && has_id) {
            std::int64_t const id = message["id"].get<std::int64_t>();
            auto const         it = pending_.find(id);
            if (it != pending_.end()) {
                auto const callback = std::move(it->second);
                pending_.erase(it);
                callback(message);
            }
            return;
        }

        if (has_method && has_id) {
            std::string const  method = message.value("method", std::string{});
            std::int64_t const id     = message["id"].get<std::int64_t>();
            if (method == "session/request_permission") {
                auto const         params = message.value("params", nlohmann::json::object());
                permission_request request;
                request.id           = id;
                request.session_id   = params.value("sessionId", std::string{});
                auto const tool      = params.value("toolCall", nlohmann::json::object());
                request.tool_call_id = tool.value("toolCallId", std::string{});
                request.title        = tool.value("title", std::string{});
                request.name         = tool.value("name", std::string{});
                request.kind         = tool.value("kind", std::string{});
                request.raw_input    = tool.value("rawInput", nlohmann::json::object());
                if (auto const options = params.find("options"); options != params.end() && options->is_array()) {
                    for (auto const& option : *options) {
                        request.options.push_back(permission_option{
                          .id   = option.value("optionId", std::string{}),
                          .name = option.value("name", std::string{}),
                          .kind = option.value("kind", std::string{}),
                        });
                    }
                }
                if (on_permission_) {
                    on_permission_(request);
                } else {
                    respond_permission(id, "reject-once");
                }
                return;
            }
            if (method == "session/request_question") {
                auto const       params = message.value("params", nlohmann::json::object());
                question_request request;
                request.id         = id;
                request.session_id = params.value("sessionId", std::string{});
                if (auto const questions = params.find("questions"); questions != params.end() && questions->is_array())
                {
                    for (auto const& raw : *questions) {
                        question_item item;
                        item.question = raw.value("question", std::string{});
                        item.header   = raw.value("header", std::string{});
                        item.multiple = raw.value("multiple", false);
                        if (auto const options = raw.find("options"); options != raw.end() && options->is_array()) {
                            for (auto const& option : *options) {
                                item.options.push_back(question_option{
                                  .label       = option.value("label", std::string{}),
                                  .description = option.value("description", std::string{}),
                                });
                            }
                        }
                        request.items.push_back(std::move(item));
                    }
                }
                if (on_question_) {
                    on_question_(request);
                } else {
                    cancel_question(id);
                }
                return;
            }
            (void) write(dana::acp::make_error_response(id, dana::acp::kMethodNotFound, "not supported"));
            return;
        }

        if (!has_method) {
            return;
        }

        std::string const method = message.value("method", std::string{});
        if (method != "session/update") {
            return;
        }

        auto const params = message.value("params", nlohmann::json::object());
        auto const raw    = params.value("update", nlohmann::json::object());
        update     event;
        event.kind              = raw.value("sessionUpdate", std::string{});
        event.message_id        = raw.value("messageId", std::string{});
        event.tool_call_id      = raw.value("toolCallId", std::string{});
        event.title             = raw.value("title", std::string{});
        event.name              = raw.value("name", std::string{});
        event.status            = raw.value("status", std::string{});
        event.agent             = raw.value("agent", std::string{});
        event.model             = raw.value("model", std::string{});
        event.plain             = raw.value("plain", false);
        event.folded            = raw.value("folded", false);
        event.component_kind    = raw.value("kind", std::string{});
        event.component_id      = raw.value("id", std::string{});
        event.component_data    = raw.value("component", nlohmann::json::object());
        event.component_actions = raw.value("actions", nlohmann::json::object());
        event.component_append  = raw.value("append", false);
        event.raw               = raw;
        if (auto const duration = raw.find("durationMs"); duration != raw.end() && duration->is_number_integer()) {
            event.duration_ms = duration->get<std::int64_t>();
        }
        if (auto const code = raw.find("exitCode"); code != raw.end() && code->is_number_integer()) {
            event.exit_code = code->get<int>();
        }
        if (auto const usage = raw.find("usage"); usage != raw.end() && usage->is_object()) {
            auto const number = [&usage](char const* key) -> std::int64_t {
                auto const entry = usage->find(key);
                if (entry == usage->end() || !entry->is_number()) {
                    return 0;
                }
                return entry->get<std::int64_t>();
            };
            event.usage.prompt_tokens = number("promptTokens");
            if (event.usage.prompt_tokens == 0) {
                event.usage.prompt_tokens = number("prompt_tokens");
            }
            if (event.usage.prompt_tokens == 0) {
                event.usage.prompt_tokens = number("inputTokens");
            }
            event.usage.completion_tokens = number("completionTokens");
            if (event.usage.completion_tokens == 0) {
                event.usage.completion_tokens = number("completion_tokens");
            }
            if (event.usage.completion_tokens == 0) {
                event.usage.completion_tokens = number("outputTokens");
            }
            event.usage.total_tokens = number("totalTokens");
            if (event.usage.total_tokens == 0) {
                event.usage.total_tokens = number("total_tokens");
            }
            if (event.usage.total_tokens == 0) {
                event.usage.total_tokens = event.usage.prompt_tokens + event.usage.completion_tokens;
            }
        }
        auto const number_field = [&raw](char const* key) -> std::int64_t {
            auto const entry = raw.find(key);
            if (entry == raw.end() || !entry->is_number()) {
                return 0;
            }
            return entry->get<std::int64_t>();
        };
        event.input_tokens   = number_field("inputTokens");
        event.output_tokens  = number_field("outputTokens");
        event.total_tokens   = number_field("totalTokens");
        event.context_tokens = number_field("contextTokens");
        event.context_limit  = number_field("contextLimit");
        if (auto const content = raw.find("content"); content != raw.end()) {
            event.text = extract_text(*content);
        }
        if (on_update_) {
            on_update_(event);
        }
    }

    std::optional<nlohmann::json>
    client::request_sync(std::string_view method, nlohmann::json const& params, std::string& error, int timeout_ms) {
        std::int64_t const id = next_id_++;
        if (!write(dana::acp::make_request(id, method, params))) {
            error = "dana-tui: could not write to the agent";
            return std::nullopt;
        }

        std::optional<nlohmann::json> response;
        pending_[id] = [&response](nlohmann::json const& message) {
            response = message;
        };

        auto const deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!response) {
            auto const remaining =
              std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now())
                .count();
            if (remaining <= 0) {
                pending_.erase(id);
                error = "dana-tui: timed out waiting for the agent";
                return std::nullopt;
            }
            std::string read_error;
            if (!read_once(static_cast<int>(remaining), read_error)) {
                if (read_error == "timeout") {
                    continue;
                }
                pending_.erase(id);
                error = read_error;
                return std::nullopt;
            }
            if (eof_ && !response) {
                pending_.erase(id);
                error = "dana-tui: the agent closed the connection";
                return std::nullopt;
            }
        }

        if (auto const failure = response->find("error"); failure != response->end()) {
            error = error_text(*failure);
            return std::nullopt;
        }
        return std::optional<nlohmann::json>{response->value("result", nlohmann::json::object())};
    }

    bool client::initialize(std::string& error) {
        auto const result = request_sync(
          "initialize",
          nlohmann::json{
            {"protocolVersion", dana::acp::kProtocolVersion},
        },
          error);
        if (!result) {
            return false;
        }
        agents_.clear();
        if (auto const found = result->find("agents"); found != result->end() && found->is_array()) {
            for (auto const& item : *found) {
                if (!item.is_object()) {
                    continue;
                }
                agent_entry entry;
                entry.name        = item.value("name", std::string{});
                entry.title       = item.value("title", entry.name);
                entry.description = item.value("description", std::string{});
                if (!entry.name.empty()) {
                    agents_.push_back(std::move(entry));
                }
            }
        }
        return true;
    }

    std::optional<std::string> client::new_session(
      std::string const& cwd,
      std::string&       error,
      std::string const& agent,
      std::string*       model,
      bool               continue_terminal) {
        nlohmann::json params{
          {"cwd", cwd},
        };
        if (!agent.empty()) {
            params["agent"] = agent;
        }
        if (continue_terminal) {
            params["continue_terminal"] = true;
        }
        auto const result = request_sync("session/new", params, error);
        if (!result) {
            return std::nullopt;
        }
        std::string id = result->value("sessionId", std::string{});
        if (id.empty()) {
            error = "dana-tui: the agent returned no session id";
            return std::nullopt;
        }
        if (model != nullptr) {
            *model = result->value("model", std::string{});
        }
        return id;
    }

    bool
    client::load_session(std::string const& id, std::string const& cwd, std::string& error, std::string const& agent) {
        nlohmann::json params{
          {"sessionId",  id},
          {      "cwd", cwd},
        };
        if (!agent.empty()) {
            params["agent"] = agent;
        }
        return request_sync("session/load", params, error).has_value();
    }

    bool client::resume_session(
      std::string const& id,
      std::string const& cwd,
      std::string&       error,
      std::string const& agent) {
        nlohmann::json params{
          {"sessionId",  id},
          {      "cwd", cwd},
        };
        if (!agent.empty()) {
            params["agent"] = agent;
        }
        return request_sync("session/resume", params, error).has_value();
    }

    bool client::close_session(std::string const& id, std::string& error) {
        return request_sync("session/close",
                            nlohmann::json{
                              {"sessionId", id},
        },
                            error)
          .has_value();
    }

    bool client::reset_session(std::string const& id, std::string& error) {
        return request_sync("session/reset",
                            nlohmann::json{
                              {"sessionId", id},
        },
                            error)
          .has_value();
    }

    bool client::revert_session(std::string const& id, std::int64_t const boundary, std::string& error) {
        return request_sync("session/revert",
                            nlohmann::json{
                              {"sessionId",       id},
                              { "boundary", boundary},
        },
                            error)
          .has_value();
    }

    std::optional<std::string> client::fork_session(
      std::string const& id,
      std::int64_t const boundary,
      std::string&       error,
      std::string const& title) {
        nlohmann::json params{
          {"sessionId",       id},
          { "boundary", boundary},
        };
        if (!title.empty()) {
            params["title"] = title;
        }
        auto const result = request_sync("session/fork", params, error);
        if (!result) {
            return std::nullopt;
        }
        std::string new_id = result->value("sessionId", std::string{});
        if (new_id.empty()) {
            error = "dana-tui: the agent returned no forked session id";
            return std::nullopt;
        }
        return new_id;
    }

    bool client::rename_session(std::string const& id, std::string const& title, std::string& error) {
        return request_sync("session/rename",
                            nlohmann::json{
                              {"sessionId",    id},
                              {    "title", title},
        },
                            error)
          .has_value();
    }

    bool client::set_agent(std::string const& id, std::string const& agent, std::string& error) {
        return request_sync("session/set_agent",
                            nlohmann::json{
                              {"sessionId",    id},
                              {    "agent", agent},
        },
                            error)
          .has_value();
    }

    bool client::send_prompt(std::string const& session, std::string const& text, std::string& error) {
        std::int64_t const   id = next_id_++;
        nlohmann::json const params{
          {"sessionId",                                                                   session},
          {   "prompt", nlohmann::json::array({nlohmann::json{{"type", "text"}, {"text", text}}})},
        };
        if (!write(dana::acp::make_request(id, "session/prompt", params))) {
            error = "dana-tui: could not send the prompt";
            return false;
        }
        pending_[id] = [this](nlohmann::json const& message) {
            bool        ok = true;
            std::string reason;
            std::string failure;
            if (auto const error_entry = message.find("error"); error_entry != message.end()) {
                ok      = false;
                failure = error_text(*error_entry);
            } else {
                auto const result = message.value("result", nlohmann::json::object());
                reason            = result.value("stopReason", std::string{"end_turn"});
            }
            if (on_prompt_done_) {
                on_prompt_done_(ok, reason, failure);
            }
        };
        return true;
    }

    bool client::cancel(std::string const& session, std::string& error) {
        nlohmann::json const notification = dana::acp::make_notification(
          "session/cancel",
          nlohmann::json{
            {"sessionId", session},
        });
        if (!write(notification)) {
            error = "dana-tui: could not cancel";
            return false;
        }
        return true;
    }

    void client::respond_permission(std::int64_t request_id, std::string const& option_id) {
        nlohmann::json const result{
          {"outcome", nlohmann::json{{"outcome", "selected"}, {"optionId", option_id}}},
        };
        (void) write(dana::acp::make_response(request_id, result));
    }

    void client::respond_question(std::int64_t request_id, nlohmann::json const& answers) {
        nlohmann::json const result{
          {"cancelled",   false},
          {  "answers", answers},
        };
        (void) write(dana::acp::make_response(request_id, result));
    }

    void client::cancel_question(std::int64_t request_id) {
        (void) write(dana::acp::make_response(
          request_id,
          nlohmann::json{
            {"cancelled", true},
        }));
    }

    void client::send_action(std::string const& session, std::string const& token, nlohmann::json const& payload) {
        (void) write(
          dana::acp::action_notification(session, token, payload.is_null() ? nlohmann::json::object() : payload));
    }

    void client::stop() {
        if (in_fd_ >= 0) {
            ::close(in_fd_);
            in_fd_ = -1;
        }
        if (pid_ > 0) {
            for (int attempt = 0; attempt < 20; ++attempt) {
                int         status = 0;
                pid_t const result = ::waitpid(static_cast<pid_t>(pid_), &status, WNOHANG);
                if (result == static_cast<pid_t>(pid_) || result < 0) {
                    pid_ = -1;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (pid_ > 0) {
                ::kill(static_cast<pid_t>(pid_), SIGTERM);
                // Give the agent a short grace period to exit, then make sure a
                // stuck child (for example one blocked in a provider request)
                // cannot hang the UI on exit.
                bool reaped = false;
                for (int attempt = 0; attempt < 50; ++attempt) {
                    int         status = 0;
                    pid_t const result = ::waitpid(static_cast<pid_t>(pid_), &status, WNOHANG);
                    if (result == static_cast<pid_t>(pid_) || result < 0) {
                        reaped = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                if (!reaped) {
                    ::kill(static_cast<pid_t>(pid_), SIGKILL);
                    int status = 0;
                    (void) ::waitpid(static_cast<pid_t>(pid_), &status, 0);
                }
                pid_ = -1;
            }
        }
        if (out_fd_ >= 0) {
            ::close(out_fd_);
            out_fd_ = -1;
        }
        if (err_fd_ >= 0) {
            ::close(err_fd_);
            err_fd_ = -1;
        }
    }

    void client::set_on_update(std::function<void(update const&)> callback) {
        on_update_ = std::move(callback);
    }

    void client::set_on_permission(std::function<void(permission_request const&)> callback) {
        on_permission_ = std::move(callback);
    }

    void client::set_on_question(std::function<void(question_request const&)> callback) {
        on_question_ = std::move(callback);
    }

    void client::set_on_prompt_done(std::function<void(bool, std::string const&, std::string const&)> callback) {
        on_prompt_done_ = std::move(callback);
    }

    void client::set_on_log(std::function<void(std::string_view)> callback) {
        on_log_ = std::move(callback);
    }

} // namespace dana::tui::acp
