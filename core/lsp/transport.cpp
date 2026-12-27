#include "transport.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <netdb.h>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace dana::lsp {

    namespace {

        constexpr std::size_t kStderrCap = std::size_t{64} * 1024U;

        void set_nonblocking(int fd) {
            int const flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) {
                (void) ::fcntl(fd,
                               F_SETFL,
                               static_cast<int>(static_cast<unsigned>(flags) | static_cast<unsigned>(O_NONBLOCK)));
            }
        }

        void close_fd(int& fd) {
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        }

        [[nodiscard]] std::chrono::milliseconds remaining_until(std::chrono::steady_clock::time_point deadline) {
            auto const remaining =
              std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            return remaining.count() > 0 ? remaining : std::chrono::milliseconds{0};
        }

        [[nodiscard]] int poll_timeout(std::chrono::milliseconds timeout) {
            if (timeout.count() <= 0) {
                return 0;
            }
            if (timeout.count() > 2'147'483'647LL) {
                return 2'147'483'647;
            }
            return static_cast<int>(timeout.count());
        }

        void append_stderr(std::string& buffer, std::string_view chunk) {
            buffer.append(chunk);
            if (buffer.size() > kStderrCap) {
                buffer.erase(0, buffer.size() - kStderrCap);
            }
        }

        [[nodiscard]] std::unique_ptr<transport> open_stdio(transport_options const& opts, std::string& error) {
            std::array<int, 2> in_pipe{};
            std::array<int, 2> out_pipe{};
            std::array<int, 2> err_pipe{};
            if (::pipe2(in_pipe.data(), O_CLOEXEC) != 0 || ::pipe2(out_pipe.data(), O_CLOEXEC) != 0 ||
                ::pipe2(err_pipe.data(), O_CLOEXEC) != 0)
            {
                error = std::string("lsp: pipe failed: ") + std::strerror(errno);
                return nullptr;
            }

            std::vector<char*> argv_c;
            argv_c.reserve(opts.argv.size() + 1);
            for (auto const& arg : opts.argv) {
                argv_c.push_back(const_cast<char*>(arg.c_str()));
            }
            argv_c.push_back(nullptr);

            std::vector<char*> envp;
            for (char* const* entry = ::environ; entry != nullptr && *entry != nullptr; ++entry) {
                envp.push_back(*entry);
            }
            for (auto const& entry : opts.env) {
                envp.push_back(const_cast<char*>(entry.c_str()));
            }
            envp.push_back(nullptr);

            pid_t const pid = ::fork();
            if (pid < 0) {
                error = std::string("lsp: fork failed: ") + std::strerror(errno);
                for (int& fd : in_pipe) {
                    close_fd(fd);
                }
                for (int& fd : out_pipe) {
                    close_fd(fd);
                }
                for (int& fd : err_pipe) {
                    close_fd(fd);
                }
                return nullptr;
            }

            if (pid == 0) {
                (void) ::setsid();
                (void) ::dup2(in_pipe[0], STDIN_FILENO);
                (void) ::dup2(out_pipe[1], STDOUT_FILENO);
                (void) ::dup2(err_pipe[1], STDERR_FILENO);
                ::close(in_pipe[0]);
                ::close(in_pipe[1]);
                ::close(out_pipe[0]);
                ::close(out_pipe[1]);
                ::close(err_pipe[0]);
                ::close(err_pipe[1]);
                if (!opts.cwd.empty() && ::chdir(opts.cwd.c_str()) != 0) {
                    ::_exit(127);
                }
                ::execvpe(argv_c[0], argv_c.data(), envp.data());
                ::_exit(127);
            }

            ::close(in_pipe[0]);
            ::close(out_pipe[1]);
            ::close(err_pipe[1]);

            set_nonblocking(in_pipe[1]);
            set_nonblocking(out_pipe[0]);
            set_nonblocking(err_pipe[0]);
            auto result = std::make_unique<transport>();
            result->adopt(in_pipe[1], out_pipe[0], err_pipe[0], static_cast<int>(pid), true);
            return result;
        }

        [[nodiscard]] bool
        connect_with_timeout(int fd, sockaddr const* address, socklen_t length, std::chrono::milliseconds timeout) {
            int const flags = ::fcntl(fd, F_GETFL, 0);
            if (flags >= 0) {
                (void) ::fcntl(fd,
                               F_SETFL,
                               static_cast<int>(static_cast<unsigned>(flags) | static_cast<unsigned>(O_NONBLOCK)));
            }

            int const rc = ::connect(fd, address, length);
            if (rc == 0) {
                return true;
            }
            if (errno != EINPROGRESS) {
                return false;
            }

            pollfd    entry{.fd = fd, .events = POLLOUT, .revents = 0};
            int const ready = ::poll(&entry, 1, poll_timeout(timeout));
            if (ready <= 0) {
                return false;
            }
            int       socket_error = 0;
            socklen_t size         = sizeof(socket_error);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &size) != 0) {
                return false;
            }
            return socket_error == 0;
        }

        [[nodiscard]] std::unique_ptr<transport> open_unix(transport_options const& opts, std::string& error) {
            int const fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
            if (fd < 0) {
                error = std::string("lsp: socket failed: ") + std::strerror(errno);
                return nullptr;
            }

            sockaddr_un address{};
            address.sun_family = AF_UNIX;
            if (opts.socket_path.size() >= sizeof(address.sun_path)) {
                ::close(fd);
                error = "lsp: Unix socket path is too long";
                return nullptr;
            }
            std::memcpy(address.sun_path, opts.socket_path.c_str(), opts.socket_path.size() + 1);

            if (!connect_with_timeout(fd,
                                      reinterpret_cast<sockaddr*>(&address),
                                      static_cast<socklen_t>(sizeof(address)),
                                      opts.connect_timeout))
            {
                error = "lsp: cannot connect to " + opts.socket_path + ": " + std::strerror(errno);
                ::close(fd);
                return nullptr;
            }

            auto result = std::make_unique<transport>();
            result->adopt(fd, fd, -1, -1, false);
            return result;
        }

        [[nodiscard]] std::unique_ptr<transport> open_tcp(transport_options const& opts, std::string& error) {
            addrinfo hints{};
            hints.ai_family   = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            hints.ai_flags    = AI_NUMERICSERV;

            addrinfo*         addresses = nullptr;
            std::string const port_text = std::to_string(opts.port);
            int const         rc        = ::getaddrinfo(opts.host.c_str(), port_text.c_str(), &hints, &addresses);
            if (rc != 0 || addresses == nullptr) {
                error = std::string("lsp: cannot resolve ") + opts.host + ": " + ::gai_strerror(rc);
                return nullptr;
            }

            int fd = -1;
            for (addrinfo const* it = addresses; it != nullptr; it = it->ai_next) {
                fd = ::socket(
                  it->ai_family,
                  static_cast<int>(static_cast<unsigned>(it->ai_socktype) | static_cast<unsigned>(SOCK_CLOEXEC)),
                  it->ai_protocol);
                if (fd < 0) {
                    continue;
                }
                if (connect_with_timeout(fd, it->ai_addr, it->ai_addrlen, opts.connect_timeout)) {
                    break;
                }
                ::close(fd);
                fd = -1;
            }
            ::freeaddrinfo(addresses);

            if (fd < 0) {
                error = "lsp: cannot connect to " + opts.host + ":" + port_text;
                return nullptr;
            }

            auto result = std::make_unique<transport>();
            result->adopt(fd, fd, -1, -1, false);
            return result;
        }

    } // namespace

    std::unique_ptr<transport> transport::open(transport_options const& opts, std::string& error) {
        switch (opts.type) {
            case transport_options::kind::stdio:
                if (opts.argv.empty()) {
                    error = "lsp: empty server command";
                    return nullptr;
                }
                return open_stdio(opts, error);
            case transport_options::kind::unix_socket: return open_unix(opts, error);
            case transport_options::kind::tcp: return open_tcp(opts, error);
        }
        error = "lsp: unknown transport";
        return nullptr;
    }

    void transport::adopt(int in, int out, int err, int pid, bool owns_process) {
        m_in           = in;
        m_out          = out;
        m_err          = err;
        m_pid          = pid;
        m_owns_process = owns_process;
    }

    transport::~transport() {
        close();
    }

    io_status transport::write(std::string_view data, std::chrono::milliseconds timeout, std::string& error) {
        if (m_closed || m_in < 0) {
            error = "lsp: transport is closed";
            return io_status::error;
        }

        auto const  deadline = std::chrono::steady_clock::now() + timeout;
        std::size_t offset   = 0;
        while (offset < data.size()) {
            auto const remaining = remaining_until(deadline);
            pollfd     entry{.fd = m_in, .events = POLLOUT, .revents = 0};
            int const  ready = ::poll(&entry, 1, poll_timeout(remaining));
            if (ready == 0) {
                return io_status::timeout;
            }
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                error = std::string("lsp: poll failed: ") + std::strerror(errno);
                return io_status::error;
            }
            if ((static_cast<unsigned>(entry.revents) &
                 (static_cast<unsigned>(POLLERR) | static_cast<unsigned>(POLLHUP) | static_cast<unsigned>(POLLNVAL))) !=
                0U)
            {
                error = "lsp: server closed the write pipe";
                return io_status::eof;
            }

            auto const written = ::write(m_in, data.data() + offset, data.size() - offset);
            if (written > 0) {
                offset += static_cast<std::size_t>(written);
                continue;
            }
            if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                continue;
            }
            error = std::string("lsp: write failed: ") + std::strerror(errno);
            return io_status::error;
        }
        return io_status::ok;
    }

    io_status transport::read(std::string& out, std::chrono::milliseconds timeout, std::string& error) {
        if (m_closed || m_out < 0) {
            error = "lsp: transport is closed";
            return io_status::error;
        }

        auto const deadline = std::chrono::steady_clock::now() + timeout;
        for (;;) {
            auto const remaining = remaining_until(deadline);

            std::array<pollfd, 2> entries{};
            nfds_t                count     = 0;
            int                   out_index = -1;
            int                   err_index = -1;
            entries.at(count)               = pollfd{.fd = m_out, .events = POLLIN, .revents = 0};
            out_index                       = static_cast<int>(count);
            ++count;
            if (m_err >= 0) {
                entries.at(count) = pollfd{.fd = m_err, .events = POLLIN, .revents = 0};
                err_index         = static_cast<int>(count);
                ++count;
            }

            int const ready = ::poll(entries.data(), count, poll_timeout(remaining));
            if (ready == 0) {
                return io_status::timeout;
            }
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                error = std::string("lsp: poll failed: ") + std::strerror(errno);
                return io_status::error;
            }

            if (err_index >= 0 && (static_cast<unsigned>(entries.at(static_cast<std::size_t>(err_index)).revents) &
                                   static_cast<unsigned>(POLLIN)) != 0U)
            {
                std::array<char, 8192> buffer{};
                auto const             n = ::read(m_err, buffer.data(), buffer.size());
                if (n > 0) {
                    append_stderr(m_stderr, std::string_view(buffer.data(), static_cast<std::size_t>(n)));
                } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    close_fd(m_err);
                }
            }

            auto const& out_entry = entries.at(static_cast<std::size_t>(out_index));
            if ((static_cast<unsigned>(out_entry.revents) & static_cast<unsigned>(POLLIN)) != 0U) {
                std::array<char, 8192> buffer{};
                auto const             n = ::read(m_out, buffer.data(), buffer.size());
                if (n > 0) {
                    out.append(buffer.data(), static_cast<std::size_t>(n));
                    return io_status::ok;
                }
                if (n == 0) {
                    return io_status::eof;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                    continue;
                }
                error = std::string("lsp: read failed: ") + std::strerror(errno);
                return io_status::error;
            }
            if ((static_cast<unsigned>(out_entry.revents) &
                 (static_cast<unsigned>(POLLERR) | static_cast<unsigned>(POLLHUP) | static_cast<unsigned>(POLLNVAL))) !=
                0U)
            {
                return io_status::eof;
            }
        }
    }

    void transport::close() {
        if (m_closed) {
            return;
        }
        m_closed = true;

        if (m_owns_process && m_pid > 0) {
            close_fd(m_in);
            // Give the server a moment to exit after `exit`; kill it if it does
            // not. The client sends shutdown/exit before calling close.
            bool reaped = false;
            for (int attempt = 0; attempt < 200; ++attempt) {
                int         status = 0;
                pid_t const rc     = ::waitpid(static_cast<pid_t>(m_pid), &status, WNOHANG);
                if (rc == static_cast<pid_t>(m_pid) || (rc < 0 && errno == ECHILD)) {
                    reaped = true;
                    break;
                }
                ::usleep(10'000);
            }
            if (!reaped) {
                (void) ::kill(static_cast<pid_t>(m_pid), SIGKILL);
                int status = 0;
                (void) ::waitpid(static_cast<pid_t>(m_pid), &status, 0);
            }
            m_pid = -1;
        }

        if (m_in == m_out) {
            close_fd(m_in);
            m_out = -1;
        } else {
            close_fd(m_in);
            close_fd(m_out);
        }
        close_fd(m_err);
    }

    bool transport::alive() const {
        return !m_closed && m_out >= 0;
    }

    int transport::pid() const {
        return m_pid;
    }

    std::string transport::take_stderr() {
        return std::move(m_stderr);
    }

    std::string const& transport::stderr_text() const {
        return m_stderr;
    }

} // namespace dana::lsp
