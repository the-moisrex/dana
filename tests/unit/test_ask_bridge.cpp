// The child-process ask bridge: a chain child sends newline-delimited JSON over
// an inherited socketpair and the parent answers it. These tests drive both
// ends in-process so the wire format stays stable.

#include "../../runtime/ask_bridge.hpp"

#include <cstdlib>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <thread>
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

    std::string read_line(int fd) {
        std::string line;
        for (;;) {
            char          value = 0;
            ssize_t const count = ::read(fd, &value, 1);
            if (count <= 0) {
                return line;
            }
            if (value == '\n') {
                return line;
            }
            line.push_back(value);
        }
    }

    void write_line(int fd, nlohmann::json const& message) {
        std::string payload = message.dump();
        payload.push_back('\n');
        std::size_t written = 0;
        while (written < payload.size()) {
            ssize_t const count = ::write(fd, payload.data() + written, payload.size() - written);
            if (count <= 0) {
                return;
            }
            written += static_cast<std::size_t>(count);
        }
    }

    // One request/reply exchange against `server_fd`; returns the parsed request.
    nlohmann::json serve_once(int server_fd, nlohmann::json const& reply) {
        auto const request = nlohmann::json::parse(read_line(server_fd), nullptr, false);
        write_line(server_fd, reply);
        return request;
    }

    void test_permission_once() {
        int fds[2] = {-1, -1};
        check(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "permission: socketpair");
        std::string const fd_text = std::to_string(fds[0]);
        ::setenv("DANA_ASK_FD", fd_text.c_str(), 1);

        nlohmann::json request;
        std::thread    server([&] {
            request = serve_once(fds[1],
                                 nlohmann::json{
                                   {"reply", "once"}
            });
        });

        dana::permission::request req;
        req.action       = "shell";
        req.resources    = {"git status"};
        req.save         = {"git"};
        req.message      = "run this command?";
        auto const reply = dana::ask_bridge::ask_permission(req);
        server.join();

        check(reply.kind == dana::permission::reply_kind::once, "permission: once reply");
        check(request.value("kind", "") == "permission", "permission: kind tag");
        check(request.value("action", "") == "shell", "permission: action");
        check(request.value("message", "") == "run this command?", "permission: message");
        check(request.value("resources", nlohmann::json::array()) == nlohmann::json::array({"git status"}),
              "permission: resources");

        ::unsetenv("DANA_ASK_FD");
        ::close(fds[0]);
        ::close(fds[1]);
    }

    void test_permission_reject() {
        int fds[2] = {-1, -1};
        check(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "reject: socketpair");
        std::string const fd_text = std::to_string(fds[0]);
        ::setenv("DANA_ASK_FD", fd_text.c_str(), 1);

        std::thread server([&] {
            (void) serve_once(fds[1],
                              nlohmann::json{
                                {   "reply", "reject"},
                                {"feedback",   "nope"}
            });
        });

        dana::permission::request req;
        req.action       = "edit";
        req.resources    = {"src/a.cpp"};
        auto const reply = dana::ask_bridge::ask_permission(req);
        server.join();

        check(reply.kind == dana::permission::reply_kind::reject, "reject: reject reply");
        check(reply.feedback == "nope", "reject: feedback forwarded");

        ::unsetenv("DANA_ASK_FD");
        ::close(fds[0]);
        ::close(fds[1]);
    }

    void test_question() {
        int fds[2] = {-1, -1};
        check(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "question: socketpair");
        std::string const fd_text = std::to_string(fds[0]);
        ::setenv("DANA_ASK_FD", fd_text.c_str(), 1);

        nlohmann::json request;
        std::thread    server([&] {
            request = serve_once(
              fds[1],
              nlohmann::json{
                {"cancelled",false             },
                {  "answers",
                 nlohmann::json::array({
                 nlohmann::json{{"selected", nlohmann::json::array({"A"})}, {"custom", ""}},
                 nlohmann::json{{"selected", nlohmann::json::array()}, {"custom", "typed"}},
                 })},
            });
        });

        std::vector<dana::question::item> items(2);
        items[0].question = "pick one";
        items[0].options.push_back({"A", "first"});
        items[0].options.push_back({"B", "second"});
        items[1].question = "free form";
        auto const answer = dana::ask_bridge::ask_question(items);
        server.join();

        check(answer.has_value(), "question: answered");
        if (answer) {
            check(answer->selected.size() == 2, "question: one entry per question");
            check(answer->selected[0] == std::vector<std::string>{"A"}, "question: selected label");
            check(answer->custom[1] == "typed", "question: custom text");
        }
        check(request.value("kind", "") == "question", "question: kind tag");
        auto const sent = request.value("items", nlohmann::json::array());
        check(sent.size() == 2, "question: items forwarded");
        check(sent.at(0).value("question", "") == "pick one", "question: question text");
        check(sent.at(0).value("options", nlohmann::json::array()).size() == 2, "question: options forwarded");

        ::unsetenv("DANA_ASK_FD");
        ::close(fds[0]);
        ::close(fds[1]);
    }

    void test_progress() {
        int fds[2] = {-1, -1};
        check(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "progress: socketpair");
        std::string const fd_text = std::to_string(fds[0]);
        ::setenv("DANA_ASK_FD", fd_text.c_str(), 1);

        dana::tool_call::call call;
        call.id    = "call_0";
        call.name  = "edit";
        call.input = nlohmann::json{
          {"path", "src/a.cpp"}
        };
        dana::ask_bridge::tool_started(call);
        dana::ask_bridge::tool_finished("call_0", "edit", "patched\n", 0, true);
        dana::ask_bridge::thinking("pondering");

        auto const started = nlohmann::json::parse(read_line(fds[1]), nullptr, false);
        auto const ended   = nlohmann::json::parse(read_line(fds[1]), nullptr, false);
        auto const thought = nlohmann::json::parse(read_line(fds[1]), nullptr, false);
        check(started.value("kind", "") == "progress", "progress: kind tag");
        check(started.value("event", "") == "tool_start", "progress: start event");
        check(started.value("id", "") == "call_0", "progress: start id");
        check(started.value("name", "") == "edit", "progress: start name");
        check(started.value("title", "").starts_with("edit "), "progress: start title");
        check(started.value("input", nlohmann::json::object()).value("path", "") == "src/a.cpp",
              "progress: start input");
        check(ended.value("event", "") == "tool_end", "progress: end event");
        check(ended.value("status", "") == "completed", "progress: end status");
        check(ended.value("content", "") == "patched\n", "progress: end content");
        check(thought.value("kind", "") == "progress", "progress: thought kind tag");
        check(thought.value("event", "") == "thinking", "progress: thought event");
        check(thought.value("text", "") == "pondering", "progress: thought text");

        ::unsetenv("DANA_ASK_FD");
        ::close(fds[0]);
        ::close(fds[1]);
    }

    void test_progress_folded() {
        int fds[2] = {-1, -1};
        check(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0, "folded: socketpair");
        std::string const fd_text = std::to_string(fds[0]);
        ::setenv("DANA_ASK_FD", fd_text.c_str(), 1);

        dana::ask_bridge::tool_finished("call_1", "read", "many lines\n", 0, true, true);
        dana::ask_bridge::output_folded(true);

        auto const ended = nlohmann::json::parse(read_line(fds[1]), nullptr, false);
        auto const fold  = nlohmann::json::parse(read_line(fds[1]), nullptr, false);
        check(ended.value("event", "") == "tool_end", "folded: tool end event");
        check(ended.value("folded", false), "folded: tool end carries the fold flag");
        check(fold.value("event", "") == "folded", "folded: output fold event");
        check(fold.value("folded", false), "folded: output fold event carries the flag");

        ::unsetenv("DANA_ASK_FD");
        ::close(fds[0]);
        ::close(fds[1]);
    }

    void test_unavailable() {
        ::unsetenv("DANA_ASK_FD");
        check(!dana::ask_bridge::available(), "unavailable: no env");
        auto const reply = dana::ask_bridge::ask_permission({});
        check(reply.kind == dana::permission::reply_kind::reject, "unavailable: rejects");
        check(!dana::ask_bridge::ask_question({}).has_value(), "unavailable: question cancels");
        // Progress is a no-op without a channel and must not throw.
        dana::ask_bridge::tool_started({});
        dana::ask_bridge::tool_finished("", "", "", 0, false);
        dana::ask_bridge::thinking("nothing");
    }

} // namespace

int main() {
    test_permission_once();
    test_permission_reject();
    test_question();
    test_progress();
    test_progress_folded();
    test_unavailable();

    if (failures != 0) {
        std::cerr << failures << " ask_bridge test(s) failed\n";
        return 1;
    }
    std::cout << "ask_bridge tests passed\n";
    return 0;
}
