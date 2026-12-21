// Async libcurl multi transport: non-streaming requests, streaming lines and
// chunks, retry/backoff through executor timers, timeout, and cancellation.
#include "../../ai/http.hpp"
#include "../../runtime/executor.hpp"

#include <arpa/inet.h>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace {

    int failures = 0;

    void check(bool condition, std::string_view what) {
        if (!condition) {
            std::cerr << "FAIL: " << what << '\n';
            ++failures;
        }
    }

    template <typename T>
    T drive(dana::event_loop_executor& exec, dana::co_task<T> task) {
        task.resume();
        while (!task.done()) {
            exec.run_until_idle();
            if (!task.done()) {
                exec.run_once(5);
            }
        }
        return task.await_resume();
    }

    void write_all(int fd, std::string_view data) {
        std::size_t offset = 0;
        while (offset < data.size()) {
            auto const n = ::write(fd, data.data() + offset, data.size() - offset);
            if (n <= 0) {
                return;
            }
            offset += static_cast<std::size_t>(n);
        }
    }

    [[noreturn]] void serve(int listen_fd) {
        ::signal(SIGPIPE, SIG_IGN);
        int retries = 0;
        for (;;) {
            int const client = ::accept(listen_fd, nullptr, nullptr);
            if (client < 0) {
                continue;
            }
            std::string request;
            char        buffer[4096];
            while (request.find("\r\n\r\n") == std::string::npos) {
                auto const n = ::read(client, buffer, sizeof(buffer));
                if (n <= 0) {
                    break;
                }
                request.append(buffer, static_cast<std::size_t>(n));
            }
            std::string path  = "/";
            auto const  space = request.find(' ');
            if (space != std::string::npos) {
                auto const end = request.find(' ', space + 1);
                path           = request.substr(space + 1, end - space - 1);
            }
            if (path == "/ok") {
                write_all(client, "HTTP/1.1 200 OK\r\nContent-Length: 11\r\nConnection: close\r\n\r\nhello async");
            } else if (path == "/lines") {
                write_all(client, "HTTP/1.1 200 OK\r\nContent-Length: 12\r\nConnection: close\r\n\r\nline1\nline2\n");
            } else if (path == "/retry") {
                ++retries;
                if (retries == 1) {
                    write_all(
                      client,
                      "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 4\r\nConnection: close\r\n\r\nfail");
                } else {
                    write_all(client, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
                }
            } else if (path == "/hang") {
                ::sleep(5);
                write_all(client, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            } else {
                write_all(client, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            }
            ::close(client);
        }
    }

} // namespace

int main() {
    int const listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        std::cerr << "FAIL: socket\n";
        return 1;
    }
    int reuse = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in address{};
    address.sin_family      = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port        = 0;
    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(listen_fd, 8) != 0) {
        std::cerr << "FAIL: bind/listen\n";
        return 1;
    }
    socklen_t length = sizeof(address);
    ::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&address), &length);
    int const port = ntohs(address.sin_port);

    pid_t const server = ::fork();
    if (server == 0) {
        serve(listen_fd);
    }
    ::close(listen_fd);

    auto const url = [port](std::string_view path) {
        return "http://127.0.0.1:" + std::to_string(port) + std::string(path);
    };

    {
        dana::event_loop_executor exec;
        dana::ai::http_request    request;
        request.url         = url("/ok");
        auto const response = drive(exec, dana::ai::perform_async(exec, request));
        check(response.status == 200, "perform_async status");
        check(response.body == "hello async", "perform_async body");
    }

    {
        dana::event_loop_executor exec;
        dana::ai::http_request    request;
        request.url = url("/lines");
        std::vector<std::string> lines;
        auto const response = drive(exec, dana::ai::stream_lines_async(exec, request, [&lines](std::string_view line) {
                                        lines.emplace_back(line);
                                    }));
        check(response.status == 200, "stream_lines_async status");
        check(lines.size() == 2 && lines[0] == "line1" && lines[1] == "line2", "stream_lines_async lines");
    }

    {
        dana::event_loop_executor exec;
        dana::ai::http_request    request;
        request.url = url("/lines");
        std::string chunks;
        auto const  response =
          drive(exec, dana::ai::stream_chunks_async(exec, request, [&chunks](std::string_view chunk) {
                    chunks.append(chunk);
                }));
        check(response.status == 200, "stream_chunks_async status");
        check(chunks == "line1\nline2\n", "stream_chunks_async chunks");
    }

    {
        dana::event_loop_executor exec;
        dana::ai::http_request    request;
        request.url           = url("/retry");
        request.retry_base_ms = 1;
        request.retry_max_ms  = 2;
        auto const response   = drive(exec, dana::ai::perform_async(exec, request));
        check(response.status == 200, "retry succeeds after a 500");
        check(response.body == "ok", "retry body");
    }

    {
        dana::event_loop_executor exec;
        dana::ai::http_request    request;
        request.url = url("/hang");
        dana::cancel_source source;
        auto                task = dana::ai::perform_async(exec, request, source.token());
        task.resume();
        exec.run_until_idle();
        source.cancel();
        bool threw = false;
        try {
            while (!task.done()) {
                exec.run_until_idle();
                if (!task.done()) {
                    exec.run_once(5);
                }
            }
            (void) task.await_resume();
        } catch (dana::ai::http_error const&) {
            threw = true;
        }
        check(threw, "cancellation aborts the async transfer");
    }

    ::kill(server, SIGKILL);
    ::waitpid(server, nullptr, 0);
    if (failures == 0) {
        std::cout << "test_http_async: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
