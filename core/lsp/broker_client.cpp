#include "broker_client.hpp"

#include "../fs.hpp"
#include "../hash.hpp"
#include "core/env.hpp"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace dana::lsp {

    namespace {

        [[nodiscard]] std::filesystem::path runtime_base() {
            if (auto dir = env::runtime_dir()) {
                return *dir / "dana" / "lsp";
            }
            auto const uid = std::to_string(static_cast<long>(::getuid()));
            return std::filesystem::temp_directory_path() / ("dana-lsp-" + uid);
        }

        [[nodiscard]] int connect_socket(std::filesystem::path const& path) {
            int const fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            if (fd < 0) {
                return -1;
            }
            sockaddr_un address{};
            address.sun_family = AF_UNIX;
            auto const text    = path.string();
            if (text.size() >= sizeof(address.sun_path)) {
                ::close(fd);
                return -1;
            }
            std::memcpy(address.sun_path, text.c_str(), text.size() + 1);
            if (::connect(fd, reinterpret_cast<sockaddr*>(&address), static_cast<socklen_t>(sizeof(address))) != 0) {
                ::close(fd);
                return -1;
            }
            return fd;
        }

        [[nodiscard]] bool read_line(int fd, std::string& out) {
            out.clear();
            char buffer[4096];
            for (;;) {
                auto const n = ::read(fd, buffer, sizeof(buffer));
                if (n > 0) {
                    out.append(buffer, static_cast<std::size_t>(n));
                    if (auto const newline = out.find('\n'); newline != std::string::npos) {
                        out.resize(newline);
                        return true;
                    }
                    if (out.size() > std::size_t{8} * 1024U * 1024U) {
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

        [[nodiscard]] bool spawn_broker(
          std::filesystem::path const& socket_path,
          std::filesystem::path const& root,
          server_config const&         server,
          std::size_t                  idle_seconds,
          bool                         verbose,
          std::string&                 error) {
            auto const self = fs::self_path();
            if (!self) {
                error = "lsp: cannot locate the prompt executable to start the broker";
                return false;
            }

            std::vector<std::string> args{
              self->string(),
              "--lsp-broker",
              "--socket",
              socket_path.string(),
              "--root",
              root.string(),
              "--idle",
              std::to_string(idle_seconds),
              "--server",
              server_to_json(server).dump(),
            };
            if (verbose) {
                args.emplace_back("--verbose");
            }

            std::vector<char*> argv;
            argv.reserve(args.size() + 1);
            for (auto& arg : args) {
                argv.push_back(arg.data());
            }
            argv.push_back(nullptr);

            pid_t const first = ::fork();
            if (first < 0) {
                error = std::string("lsp: fork failed: ") + std::strerror(errno);
                return false;
            }
            if (first == 0) {
                // Double-fork so the broker is reparented to init and never
                // becomes a zombie of the short-lived prompt process.
                pid_t const second = ::fork();
                if (second < 0) {
                    ::_exit(1);
                }
                if (second > 0) {
                    ::_exit(0);
                }
                (void) ::setsid();
                int const devnull = ::open("/dev/null", O_RDWR | O_CLOEXEC);
                if (devnull >= 0) {
                    (void) ::dup2(devnull, STDIN_FILENO);
                    (void) ::dup2(devnull, STDOUT_FILENO);
                    (void) ::dup2(devnull, STDERR_FILENO);
                    if (devnull > STDERR_FILENO) {
                        ::close(devnull);
                    }
                }
                ::execv(argv[0], argv.data());
                ::_exit(127);
            }

            int status = 0;
            (void) ::waitpid(first, &status, 0);
            return true;
        }

    } // namespace

    std::filesystem::path broker_socket_path(std::filesystem::path const& root, server_config const& server) {
        std::error_code ec;
        auto const      canonical = std::filesystem::weakly_canonical(root, ec);
        auto const      base      = ec ? root : canonical;
        auto const      material  = base.string() + "\n" + config_fingerprint(server);
        auto const      digest    = std::format("{:08x}", hash::fnv1a_32(material));
        return runtime_base() / (digest + ".sock");
    }

    std::unique_ptr<broker_connection> broker_connection::acquire(
      std::filesystem::path const& root,
      server_config const&         server,
      std::size_t                  idle_seconds,
      bool                         verbose,
      std::string&                 error) {
        auto const socket_path = broker_socket_path(root, server);

        std::error_code ec;
        std::filesystem::create_directories(socket_path.parent_path(), ec);
        std::filesystem::permissions(
          socket_path.parent_path(),
          std::filesystem::perms::owner_all,
          std::filesystem::perm_options::replace,
          ec);

        if (int const fd = connect_socket(socket_path); fd >= 0) {
            auto result  = std::unique_ptr<broker_connection>(new broker_connection());
            result->m_fd = fd;
            return result;
        }

        std::filesystem::remove(socket_path, ec);
        if (!spawn_broker(socket_path, root, server, idle_seconds, verbose, error)) {
            return nullptr;
        }

        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (std::chrono::steady_clock::now() < deadline) {
            if (int const fd = connect_socket(socket_path); fd >= 0) {
                auto result  = std::unique_ptr<broker_connection>(new broker_connection());
                result->m_fd = fd;
                return result;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        error = "lsp: the broker did not start listening on " + socket_path.string();
        return nullptr;
    }

    broker_connection::~broker_connection() {
        if (m_fd >= 0) {
            ::close(m_fd);
        }
    }

    json broker_connection::call(std::string_view method, json params, std::string& error) {
        if (m_fd < 0) {
            error = "lsp: broker connection is closed";
            return json{};
        }

        std::string line =
          json{
            {"method", method},
            {
             "params", std::move(params),
             },
        }
            .dump();
        line += '\n';
        write_all(m_fd, line);

        std::string response_line;
        if (!read_line(m_fd, response_line)) {
            error = "lsp: the broker closed the connection";
            return json{};
        }

        json response = json::parse(response_line, nullptr, false);
        if (response.is_discarded() || !response.is_object()) {
            error = "lsp: malformed broker response";
            return json{};
        }
        if (!response.value("ok", false)) {
            error = response.value("error", std::string{"lsp: broker request failed"});
            return json{};
        }
        return response.value("result", json{});
    }

    bool broker_running(std::filesystem::path const& root, server_config const& server) {
        auto const socket_path = broker_socket_path(root, server);
        int const  fd          = connect_socket(socket_path);
        if (fd < 0) {
            return false;
        }
        ::close(fd);
        return true;
    }

    bool stop_broker(std::filesystem::path const& root, server_config const& server, std::string& error) {
        auto const socket_path = broker_socket_path(root, server);
        int const  fd          = connect_socket(socket_path);
        if (fd < 0) {
            return false;
        }
        std::string line =
          json{
            {"method", "shutdown"},
            {
             "params", json::object(),
             },
        }
            .dump();
        line += '\n';
        write_all(fd, line);
        std::string response;
        (void) read_line(fd, response);
        ::close(fd);
        (void) error;
        return true;
    }

} // namespace dana::lsp
