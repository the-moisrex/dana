#include "../runtime/executor.hpp"
#include "http.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <curl/curl.h>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <sys/epoll.h>
#include <utility>
#include <vector>

#ifdef PROMPT_HAVE_CURL_IMPERSONATE
extern "C" CURLcode curl_easy_impersonate(CURL* curl, char const* target, int default_headers);
#endif

namespace dana::ai {

    namespace {

        // todo: this should be static not like this, right?
        std::once_flag g_async_curl_init;

        void ensure_curl_init() {
            std::call_once(g_async_curl_init, [] {
                curl_global_init(CURL_GLOBAL_DEFAULT);
            });
        }

        long env_long(char const* name, long fallback) {
            char const* raw = std::getenv(name);
            if (raw == nullptr || *raw == '\0') {
                return fallback;
            }
            try {
                return std::stol(raw);
            } catch (std::exception const&) {
                return fallback;
            }
        }

        std::string lower(std::string_view value) {
            std::string out;
            out.reserve(value.size());
            for (char const c : value) {
                out.push_back(static_cast<char>(std::tolower(static_cast<std::uint8_t>(c))));
            }
            return out;
        }

        std::string_view impersonate_target(std::string_view requested) {
            if (requested == "firefox") {
                return "firefox147";
            }
            if (requested == "chrome") {
                return "chrome136";
            }
            if (requested == "safari") {
                return "safari180";
            }
            return requested;
        }

        struct async_transfer_state {
            int                                              status = 0;
            std::string                                      header_buffer;
            std::string                                      body;
            std::string                                      line_buffer;
            std::vector<std::pair<std::string, std::string>> headers;
            line_callback                                    on_line;
            chunk_callback                                   on_chunk;
            bool                                             streaming = false;
            std::size_t                                      delivered = 0;
            std::string                                      error_body;

            void reset() {
                status = 0;
                header_buffer.clear();
                body.clear();
                line_buffer.clear();
                headers.clear();
                error_body.clear();
                delivered = 0;
            }

            void header(char const* data, std::size_t size) {
                header_buffer.append(data, size);
                std::size_t start = 0;
                for (;;) {
                    auto const newline = header_buffer.find('\n', start);
                    if (newline == std::string::npos) {
                        break;
                    }
                    std::string line = header_buffer.substr(start, newline - start);
                    start            = newline + 1;
                    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                        line.pop_back();
                    }
                    if (line.empty()) {
                        continue;
                    }
                    if (line.starts_with("HTTP/")) {
                        auto const space = line.find(' ');
                        if (space != std::string::npos) {
                            int         parsed = 0;
                            std::size_t index  = space + 1;
                            while (index < line.size() && std::isdigit(static_cast<std::uint8_t>(line[index])) != 0) {
                                parsed = (parsed * 10) + (line[index] - '0');
                                ++index;
                            }
                            if (parsed > 0) {
                                status = parsed;
                            }
                        }
                        continue;
                    }
                    auto const colon = line.find(':');
                    if (colon == std::string::npos) {
                        continue;
                    }
                    std::string name  = line.substr(0, colon);
                    std::string value = line.substr(colon + 1);
                    auto const  first = value.find_first_not_of(" \t");
                    value             = first == std::string::npos ? std::string{} : value.substr(first);
                    headers.emplace_back(std::move(name), std::move(value));
                }
                if (start > 0) {
                    header_buffer.erase(0, start);
                }
            }

            void chunk(char const* data, std::size_t size) {
                if (status >= 400) {
                    if (error_body.size() < 64UL * 1024UL) {
                        error_body.append(data, size);
                    }
                    return;
                }
                if (!streaming) {
                    body.append(data, size);
                    return;
                }
                if (on_chunk) {
                    delivered += size;
                    on_chunk(std::string_view(data, size));
                    return;
                }
                line_buffer.append(data, size);
                std::size_t start = 0;
                for (;;) {
                    auto const newline = line_buffer.find('\n', start);
                    if (newline == std::string::npos) {
                        break;
                    }
                    std::string line = line_buffer.substr(start, newline - start);
                    start            = newline + 1;
                    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
                        line.pop_back();
                    }
                    if (on_line) {
                        ++delivered;
                        on_line(line);
                    }
                }
                if (start > 0) {
                    line_buffer.erase(0, start);
                }
            }

            void finish_lines() {
                if (!streaming || on_chunk || line_buffer.empty()) {
                    return;
                }
                std::string line = std::move(line_buffer);
                line_buffer.clear();
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (on_line) {
                    ++delivered;
                    on_line(line);
                }
            }
        };

        std::size_t write_cb(char* data, std::size_t size, std::size_t count, void* user) {
            auto* state = static_cast<async_transfer_state*>(user);
            state->chunk(data, size * count);
            return size * count;
        }

        std::size_t header_cb(char* data, std::size_t size, std::size_t count, void* user) {
            auto* state = static_cast<async_transfer_state*>(user);
            state->header(data, size * count);
            return size * count;
        }

        struct header_list_deleter {
            void operator()(curl_slist* list) const {
                curl_slist_free_all(list);
            }
        };

        using header_list = std::unique_ptr<curl_slist, header_list_deleter>;

        header_list build_headers(std::vector<std::pair<std::string, std::string>> const& headers) {
            curl_slist* list = nullptr;
            for (auto const& [name, value] : headers) {
                std::string line  = name;
                line             += ": ";
                line             += value;
                list              = curl_slist_append(list, line.c_str());
            }
            return header_list(list);
        }

        void apply_resilience(CURL* easy, http_request const& request) {
            long const connect_timeout =
              request.connect_timeout_seconds > 0
                ? request.connect_timeout_seconds
                : env_long("PROMPT_AI_CONNECT_TIMEOUT", 15);
            curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, connect_timeout);
            curl_easy_setopt(easy, CURLOPT_TCP_KEEPALIVE, 1L);
            long const stall = request.stall_timeout_seconds > 0 ? request.stall_timeout_seconds
                                                                 : env_long("PROMPT_AI_STALL_TIMEOUT", 300);
            if (stall > 0) {
                curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 1L);
                curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, stall);
            }
        }

        struct multi_driver {
            executor*               exec  = nullptr;
            CURLM*                  multi = nullptr;
            cancel_token            cancel{};
            std::size_t             cancel_sub = 0;
            std::uint64_t           timer_id   = 0;
            std::vector<int>        watched;
            std::coroutine_handle<> waiter{};
            bool                    finished = false;
            bool                    resumed  = false;
            CURLcode                result   = CURLE_OK;
            async_transfer_state*   state    = nullptr;

            void unwatch_all() {
                for (int const fd : watched) {
                    exec->unwatch_fd(fd);
                }
                watched.clear();
            }

            void cancel_timer() {
                if (timer_id != 0) {
                    exec->cancel_timer(timer_id);
                    timer_id = 0;
                }
            }

            void complete(CURLcode const code) {
                if (finished) {
                    return;
                }
                finished = true;
                result   = code;
                cancel_timer();
                unwatch_all();
                if (cancel_sub != 0) {
                    cancel.remove_callback(cancel_sub);
                    cancel_sub = 0;
                }
                if (waiter && !resumed) {
                    resumed           = true;
                    auto const handle = waiter;
                    waiter            = {};
                    exec->schedule(handle);
                }
            }

            void check_done() {
                int      pending = 0;
                CURLMsg* msg     = nullptr;
                while ((msg = curl_multi_info_read(multi, &pending)) != nullptr) {
                    if (msg->msg == CURLMSG_DONE) {
                        complete(msg->data.result);
                        return;
                    }
                }
            }

            void on_socket(int const fd, std::uint32_t const revents) {
                int action = 0;
                if ((revents & EPOLLIN) != 0) {
                    action |= CURL_CSELECT_IN;
                }
                if ((revents & EPOLLOUT) != 0) {
                    action |= CURL_CSELECT_OUT;
                }
                if ((revents & (EPOLLERR | EPOLLHUP)) != 0) {
                    action |= CURL_CSELECT_ERR;
                }
                int running = 0;
                curl_multi_socket_action(multi, fd, action, &running);
                check_done();
            }

            void on_timeout() {
                int running = 0;
                curl_multi_socket_action(multi, CURL_SOCKET_TIMEOUT, 0, &running);
                check_done();
            }

            void abort() {
                if (finished) {
                    return;
                }
                complete(CURLE_ABORTED_BY_CALLBACK);
            }
        };

        int socket_callback(CURL*, curl_socket_t const s, int const what, void* userp, void*) {
            auto* driver = static_cast<multi_driver*>(userp);
            if (driver == nullptr || driver->exec == nullptr) {
                return 0;
            }
            if (what == CURL_POLL_REMOVE) {
                driver->exec->unwatch_fd(s);
                std::erase(driver->watched, static_cast<int>(s));
                return 0;
            }
            std::uint32_t events = 0;
            if ((what & CURL_POLL_IN) != 0) {
                events |= EPOLLIN;
            }
            if ((what & CURL_POLL_OUT) != 0) {
                events |= EPOLLOUT;
            }
            if (std::ranges::find(driver->watched, static_cast<int>(s)) == driver->watched.end()) {
                driver->watched.push_back(static_cast<int>(s));
            }
            driver->exec->watch_fd(s, events, [driver, fd = static_cast<int>(s)](std::uint32_t const revents) {
                driver->on_socket(fd, revents);
            });
            return 0;
        }

        int timer_callback(CURLM*, long const timeout_ms, void* userp) {
            auto* driver = static_cast<multi_driver*>(userp);
            if (driver == nullptr || driver->exec == nullptr) {
                return 0;
            }
            driver->cancel_timer();
            if (timeout_ms < 0) {
                return 0;
            }
            if (timeout_ms == 0) {
                // Defer to avoid re-entering libcurl from inside its callback.
                driver->timer_id = driver->exec->schedule_timer(std::chrono::steady_clock::now(), [driver] {
                    driver->timer_id = 0;
                    driver->on_timeout();
                });
                return 0;
            }
            driver->timer_id = driver->exec->schedule_timer(
              std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms),
              [driver] {
                  driver->timer_id = 0;
                  driver->on_timeout();
              });
            return 0;
        }

        struct multi_wait_awaiter {
            multi_driver* driver;

            [[nodiscard]] bool await_ready() const noexcept {
                return driver->finished || driver->exec->immediate();
            }

            void await_suspend(std::coroutine_handle<> handle) {
                driver->waiter = handle;
            }

            void await_resume() const {}
        };

        struct attempt_result {
            http_response response;
            CURLcode      code           = CURLE_OK;
            bool          retryable      = false;
            long          retry_after_ms = -1;
            std::string   message;
        };

        co_task<attempt_result>
        perform_attempt(executor& exec, http_request const& request, async_transfer_state& state, cancel_token cancel) {
            attempt_result out;
            state.reset();
            ensure_curl_init();

            CURL* easy = curl_easy_init();
            if (easy == nullptr) {
                out.code    = CURLE_FAILED_INIT;
                out.message = "could not initialise libcurl";
                co_return out;
            }
            CURLM* multi = curl_multi_init();
            if (multi == nullptr) {
                curl_easy_cleanup(easy);
                out.code    = CURLE_FAILED_INIT;
                out.message = "could not initialise libcurl multi";
                co_return out;
            }

            struct cleanup {
                CURL*  easy;
                CURLM* multi;

                ~cleanup() {
                    curl_multi_remove_handle(multi, easy);
                    curl_easy_cleanup(easy);
                    curl_multi_cleanup(multi);
                }
            } guard{easy, multi};

            multi_driver driver;
            driver.exec   = &exec;
            driver.multi  = multi;
            driver.cancel = cancel;
            driver.state  = &state;

            curl_multi_setopt(multi, CURLMOPT_SOCKETFUNCTION, &socket_callback);
            curl_multi_setopt(multi, CURLMOPT_SOCKETDATA, &driver);
            curl_multi_setopt(multi, CURLMOPT_TIMERFUNCTION, &timer_callback);
            curl_multi_setopt(multi, CURLMOPT_TIMERDATA, &driver);

#ifdef PROMPT_HAVE_CURL_IMPERSONATE
            if (!request.impersonate.empty()) {
                (void) curl_easy_impersonate(easy, impersonate_target(request.impersonate).data(), 1);
            }
#endif
            curl_easy_setopt(easy, CURLOPT_URL, request.url.c_str());
            curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 10L);
            curl_easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, "gzip, deflate, br, zstd");
            long const total_timeout =
              state.streaming ? 0L : (request.timeout_seconds > 0 ? request.timeout_seconds : 600L);
            curl_easy_setopt(easy, CURLOPT_TIMEOUT, total_timeout);
            apply_resilience(easy, request);
            curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, &write_cb);
            curl_easy_setopt(easy, CURLOPT_WRITEDATA, &state);
            curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, &header_cb);
            curl_easy_setopt(easy, CURLOPT_HEADERDATA, &state);

            std::string method = request.method;
            std::transform(method.begin(), method.end(), method.begin(), [](std::uint8_t c) {
                return static_cast<char>(std::toupper(c));
            });

            std::string                                      payload;
            std::vector<std::pair<std::string, std::string>> headers = request.headers;
            if (request.json_body) {
                payload = *request.json_body;
                if (std::ranges::none_of(headers,
                                         [](auto const& h) {
                                             return lower(h.first) == "content-type";
                                         }))
                {
                    headers.emplace_back("Content-Type", "application/json");
                }
            } else if (request.body) {
                payload = *request.body;
                if (!request.content_type.empty() &&
                    std::ranges::none_of(headers,
                                         [](auto const& h) {
                                             return lower(h.first) == "content-type";
                                         }))
                {
                    headers.emplace_back("Content-Type", request.content_type);
                }
            }
            auto list = build_headers(headers);
            if (list) {
                curl_easy_setopt(easy, CURLOPT_HTTPHEADER, list.get());
            }
            if (method == "GET" && payload.empty()) {
                curl_easy_setopt(easy, CURLOPT_HTTPGET, 1L);
            } else if (method == "POST" && payload.empty() && !request.body && !request.json_body) {
                curl_easy_setopt(easy, CURLOPT_POST, 1L);
                curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE, 0L);
            } else {
                if (method != "POST") {
                    curl_easy_setopt(easy, CURLOPT_CUSTOMREQUEST, method.c_str());
                }
                curl_easy_setopt(easy, CURLOPT_POST, 1L);
                curl_easy_setopt(easy, CURLOPT_POSTFIELDS, payload.data());
                curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(payload.size()));
            }

            if (cancel.valid()) {
                driver.cancel_sub = cancel.on_cancel([&driver] {
                    driver.abort();
                });
            }
            if (cancel.cancelled()) {
                driver.abort();
            }

            curl_multi_add_handle(multi, easy);
            if (exec.immediate()) {
                // Inline mode: drive the multi synchronously until done.
                int running = 0;
                curl_multi_socket_action(multi, CURL_SOCKET_TIMEOUT, 0, &running);
                while (!driver.finished) {
                    int numfds = 0;
                    curl_multi_wait(multi, nullptr, 0, 100, &numfds);
                    curl_multi_socket_action(multi, CURL_SOCKET_TIMEOUT, 0, &running);
                    driver.check_done();
                }
            } else {
                int running = 0;
                curl_multi_socket_action(multi, CURL_SOCKET_TIMEOUT, 0, &running);
                driver.check_done();
                if (!driver.finished) {
                    co_await multi_wait_awaiter{&driver};
                }
            }

            out.code = driver.result;
            if (out.code != CURLE_OK) {
                out.message = curl_easy_strerror(out.code);
                if (state.status > 0) {
                    out.message += " (HTTP " + std::to_string(state.status) + ")";
                }
                if (out.code != CURLE_ABORTED_BY_CALLBACK) {
                    out.retryable = true;
                }
                co_return out;
            }
            state.finish_lines();
            out.response.status = state.status;
            if (state.status >= 400) {
                std::string body = state.error_body.empty() ? state.body : state.error_body;
                out.retryable =
                  state.status == 408 || state.status == 425 || state.status == 429 || state.status == 500 ||
                  state.status == 502 || state.status == 503 || state.status == 504;
                out.message = "HTTP " + std::to_string(state.status) + ": " + body.substr(0, 300);
                co_return out;
            }
            out.response.body    = std::move(state.body);
            out.response.headers = std::move(state.headers);
            co_return out;
        }

        co_task<http_response>
        run_async(executor& exec, http_request const& request, async_transfer_state& state, cancel_token cancel) {
            int const attempts =
              request.retries >= 0 ? std::max(request.retries, 1) : static_cast<int>(env_long("PROMPT_AI_RETRIES", 3));
            long const base_ms =
              request.retry_base_ms >= 0 ? request.retry_base_ms : env_long("PROMPT_AI_RETRY_DELAY_MS", 500);
            long const max_ms =
              request.retry_max_ms >= 0 ? request.retry_max_ms : env_long("PROMPT_AI_RETRY_MAX_DELAY_MS", 8000);
            long delay = std::max<long>(base_ms, 1);
            for (int attempt = 0; attempt < std::max(attempts, 1); ++attempt) {
                cancel.throw_if_cancelled();
                auto result = co_await perform_attempt(exec, request, state, cancel);
                if (result.code == CURLE_OK && result.response.status < 400) {
                    co_return std::move(result.response);
                }
                if (result.code == CURLE_ABORTED_BY_CALLBACK || cancel.cancelled()) {
                    throw http_error(0, {}, "cancelled");
                }
                bool const retryable = result.retryable && state.delivered == 0;
                if (!retryable || attempt + 1 >= attempts) {
                    throw http_error(state.status,
                                     state.error_body.empty() ? state.body : state.error_body,
                                     result.message);
                }
                co_await sleep_for(exec, std::chrono::milliseconds(delay));
                delay = std::min(delay * 2, std::max<long>(max_ms, delay));
            }
            throw http_error(state.status, state.error_body.empty() ? state.body : state.error_body, "request failed");
        }

    } // namespace

    co_task<http_response> perform_async(executor& exec, http_request const& request, cancel_token cancel) {
        async_transfer_state state;
        co_return co_await run_async(exec, request, state, cancel);
    }

    co_task<http_response> stream_chunks_async(
      executor&             exec,
      http_request const&   request,
      chunk_callback const& on_chunk,
      cancel_token          cancel) {
        async_transfer_state state;
        state.streaming = true;
        state.on_chunk  = on_chunk;
        co_return co_await run_async(exec, request, state, cancel);
    }

    co_task<http_response>
    stream_lines_async(executor& exec, http_request const& request, line_callback const& on_line, cancel_token cancel) {
        async_transfer_state state;
        state.streaming = true;
        state.on_line   = on_line;
        co_return co_await run_async(exec, request, state, cancel);
    }

} // namespace dana::ai
