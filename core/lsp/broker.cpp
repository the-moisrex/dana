#include "broker.hpp"

#include "client.hpp"
#include "config.hpp"
#include "operations.hpp"
#include "session.hpp"
#include "uri.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace dana::lsp {

    namespace {

        constexpr std::size_t kMaxRequest = std::size_t{8} * 1024U * 1024U;

        struct [[nodiscard]] broker_options {
            std::filesystem::path socket_path;
            std::filesystem::path root;
            std::size_t           idle_seconds = 900;
            server_config         server;
            bool                  verbose = false;
        };

        struct [[nodiscard]] broker_state {
            broker_options          options;
            std::unique_ptr<client> lsp_client;
            bool                    stop = false;
        };

        [[nodiscard]] bool read_line(int fd, std::string& out) {
            out.clear();
            auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
            for (;;) {
                auto const remaining =
                  std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
                pollfd    entry{.fd = fd, .events = POLLIN, .revents = 0};
                int const ready = ::poll(&entry, 1, remaining.count() > 0 ? static_cast<int>(remaining.count()) : 0);
                if (ready == 0) {
                    return false;
                }
                if (ready < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    return false;
                }
                char       buffer[4096];
                auto const n = ::read(fd, buffer, sizeof(buffer));
                if (n > 0) {
                    out.append(buffer, static_cast<std::size_t>(n));
                    if (auto const newline = out.find('\n'); newline != std::string::npos) {
                        out.resize(newline);
                        return true;
                    }
                    if (out.size() > kMaxRequest) {
                        return false;
                    }
                    continue;
                }
                if (n == 0) {
                    return false;
                }
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
        }

        void write_all(int fd, std::string_view data) {
            std::size_t offset = 0;
            while (offset < data.size()) {
                auto const n = ::write(fd, data.data() + offset, data.size() - offset);
                if (n < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    return;
                }
                if (n == 0) {
                    return;
                }
                offset += static_cast<std::size_t>(n);
            }
        }

        void reply(int fd, json const& response) {
            std::string line  = response.dump();
            line             += '\n';
            write_all(fd, line);
        }

        void reply_error(int fd, std::string_view message) {
            reply(fd,
                  json{
                    {   "ok",                false},
                    {"error", std::string(message)},
            });
        }

        void reply_ok(int fd, json result) {
            reply(fd,
                  json{
                    {    "ok",              true},
                    {"result", std::move(result)},
            });
        }

        [[nodiscard]] bool ensure_client(broker_state& state, std::string& error) {
            if (state.lsp_client && state.lsp_client->alive()) {
                return true;
            }
            session_options options;
            options.server   = state.options.server;
            options.root     = state.options.root;
            options.verbose  = state.options.verbose;
            options.timeout  = std::chrono::seconds(30);
            state.lsp_client = open_client(options, error);
            return state.lsp_client != nullptr;
        }

        [[nodiscard]] json handle_operation(broker_state& state, std::string_view method, json const& params) {
            if (method == "status") {
                return json{
                  {     "server",                            state.options.server.key},
                  {       "root",                         state.options.root.string()},
                  {        "pid",     state.lsp_client ? state.lsp_client->pid() : -1},
                  {"initialized", state.lsp_client && state.lsp_client->initialized()},
                };
            }

            std::string error;
            if (!ensure_client(state, error)) {
                throw std::runtime_error(error);
            }

            if (method == "encoding") {
                return json{
                  {"encoding", state.lsp_client->encoding()},
                };
            }

            auto result = execute_operation(*state.lsp_client, method, params, error);
            if (!error.empty()) {
                throw std::runtime_error(error);
            }
            return result;
        }

        void handle_connection(broker_state& state, int fd) {
            std::string line;
            if (!read_line(fd, line)) {
                return;
            }
            json request = json::parse(line, nullptr, false);
            if (request.is_discarded() || !request.is_object()) {
                reply_error(fd, "malformed broker request");
                return;
            }

            auto const method = request.value("method", std::string{});
            auto const params = request.value("params", json::object());

            if (method == "shutdown") {
                reply_ok(fd,
                         json{
                           {"stopped", true},
                });
                state.stop = true;
                return;
            }

            try {
                reply_ok(fd, handle_operation(state, method, params));
            } catch (std::exception const& err) {
                reply_error(fd, err.what());
            }
        }

        [[nodiscard]] std::optional<broker_options> parse_options(int argc, char** argv, std::string& error) {
            broker_options options;
            for (int i = 2; i < argc; ++i) {
                std::string_view const arg(argv[i]);
                auto const             value = [&] -> std::string_view {
                    if (i + 1 >= argc) {
                        return {};
                    }
                    return argv[++i];
                };
                if (arg == "--socket") {
                    options.socket_path = value();
                } else if (arg == "--root") {
                    options.root = value();
                } else if (arg == "--idle") {
                    auto const text = value();
                    try {
                        options.idle_seconds = std::stoul(std::string(text));
                    } catch (...) {
                        error = "lsp-broker: invalid --idle value";
                        return std::nullopt;
                    }
                } else if (arg == "--server") {
                    auto const text   = value();
                    json       parsed = json::parse(std::string(text), nullptr, false);
                    if (parsed.is_discarded()) {
                        error = "lsp-broker: invalid --server JSON";
                        return std::nullopt;
                    }
                    options.server = server_from_json(parsed, error);
                    if (!error.empty()) {
                        return std::nullopt;
                    }
                } else if (arg == "--verbose") {
                    options.verbose = true;
                } else {
                    error = std::format("lsp-broker: unknown argument {}", arg);
                    return std::nullopt;
                }
            }
            if (options.socket_path.empty()) {
                error = "lsp-broker: --socket is required";
                return std::nullopt;
            }
            return options;
        }

        [[nodiscard]] int make_listener(std::filesystem::path const& socket_path, std::string& error) {
            std::error_code ec;
            std::filesystem::create_directories(socket_path.parent_path(), ec);
            std::filesystem::permissions(
              socket_path.parent_path(),
              std::filesystem::perms::owner_all,
              std::filesystem::perm_options::replace,
              ec);
            std::filesystem::remove(socket_path, ec);

            int const fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            if (fd < 0) {
                error = std::string("lsp-broker: socket failed: ") + std::strerror(errno);
                return -1;
            }

            sockaddr_un address{};
            address.sun_family = AF_UNIX;
            auto const text    = socket_path.string();
            if (text.size() >= sizeof(address.sun_path)) {
                error = "lsp-broker: socket path is too long";
                ::close(fd);
                return -1;
            }
            std::memcpy(address.sun_path, text.c_str(), text.size() + 1);

            if (::bind(fd, reinterpret_cast<sockaddr*>(&address), static_cast<socklen_t>(sizeof(address))) != 0) {
                error = std::string("lsp-broker: bind failed: ") + std::strerror(errno);
                ::close(fd);
                return -1;
            }
            if (::listen(fd, 16) != 0) {
                error = std::string("lsp-broker: listen failed: ") + std::strerror(errno);
                ::close(fd);
                return -1;
            }
            (void) ::chmod(text.c_str(), 0600);
            return fd;
        }

    } // namespace

    int run_broker(int argc, char** argv) {
        (void) ::signal(SIGPIPE, SIG_IGN);

        std::string error;
        auto const  options = parse_options(argc, argv, error);
        if (!options) {
            std::println(std::cerr, "{}", error);
            return 2;
        }

        int const listener = make_listener(options->socket_path, error);
        if (listener < 0) {
            std::println(std::cerr, "{}", error);
            return 1;
        }

        broker_state state;
        state.options = *options;

        auto const idle = std::chrono::seconds(static_cast<long>(state.options.idle_seconds));
        while (!state.stop) {
            pollfd    entry{.fd = listener, .events = POLLIN, .revents = 0};
            int const ready = ::poll(&entry, 1, static_cast<int>(idle.count() * 1000));
            if (ready == 0) {
                break;
            }
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            int const fd = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            handle_connection(state, fd);
            ::close(fd);
        }

        ::close(listener);
        std::error_code ec;
        std::filesystem::remove(state.options.socket_path, ec);
        if (state.lsp_client) {
            state.lsp_client->shutdown();
        }
        return 0;
    }

} // namespace dana::lsp
