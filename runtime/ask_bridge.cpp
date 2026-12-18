#include "ask_bridge.hpp"

#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <exception>
#include <nlohmann/json.hpp>
#include <string_view>
#include <unistd.h>

namespace dana::ask_bridge {

    namespace {

        // The descriptor is inherited from the ACP chain runner. A malformed
        // value is treated as "no bridge" so the caller keeps the TTY fallback.
        int bridge_fd() {
            char const* const raw = std::getenv("DANA_ASK_FD");
            if (raw == nullptr || *raw == '\0') {
                return -1;
            }
            int channel          = -1;
            auto const [ptr, ec] = std::from_chars(raw, raw + std::char_traits<char>::length(raw), channel);
            if (ec != std::errc{} || ptr == raw || channel < 0) {
                return -1;
            }
            return channel;
        }

        bool write_all(int channel, std::string_view text) {
            std::size_t written = 0;
            while (written < text.size()) {
                ssize_t const count = ::write(channel, text.data() + written, text.size() - written);
                if (count < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    return false;
                }
                if (count == 0) {
                    return false;
                }
                written += static_cast<std::size_t>(count);
            }
            return true;
        }

        std::optional<std::string> read_line(int channel) {
            std::string line;
            for (;;) {
                char          value = 0;
                ssize_t const count = ::read(channel, &value, 1);
                if (count < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    return std::nullopt;
                }
                if (count == 0) {
                    return std::nullopt;
                }
                if (value == '\n') {
                    return line;
                }
                line.push_back(value);
            }
        }

        std::optional<nlohmann::json> round_trip(int channel, nlohmann::json const& request) {
            std::string payload = request.dump();
            payload.push_back('\n');
            if (!write_all(channel, payload)) {
                return std::nullopt;
            }
            auto const line = read_line(channel);
            if (!line) {
                return std::nullopt;
            }
            auto reply = nlohmann::json::parse(*line, nullptr, false);
            if (reply.is_discarded() || !reply.is_object()) {
                return std::nullopt;
            }
            return std::optional<nlohmann::json>{std::move(reply)};
        }

        // A progress event never waits for a reply; a broken channel just means
        // the editor stops seeing activity, not that the tool fails.
        void notify(nlohmann::json const& event) {
            int const channel = bridge_fd();
            if (channel < 0) {
                return;
            }
            std::string payload = event.dump();
            payload.push_back('\n');
            (void) write_all(channel, payload);
        }

        std::string describe_safe(tool_call::call const& call) {
            try {
                return tool_call::describe(call);
            } catch (std::exception const&) {
                return call.name;
            }
        }

    } // namespace

    bool available() {
        return bridge_fd() >= 0;
    }

    permission::reply ask_permission(permission::request const& req) {
        int const channel = bridge_fd();
        if (channel < 0) {
            return permission::reply{.kind = permission::reply_kind::reject, .feedback = "no approval channel"};
        }

        nlohmann::json const request{
          {     "kind",  "permission"},
          {   "action",    req.action},
          {"resources", req.resources},
          {     "save",      req.save},
          {  "message",   req.message},
        };
        auto const reply = round_trip(channel, request);
        if (!reply) {
            return permission::reply{.kind = permission::reply_kind::reject, .feedback = "the approval channel closed"};
        }

        std::string const kind     = reply->value("reply", "reject");
        std::string const feedback = reply->value("feedback", "");
        if (kind == "once") {
            return permission::reply{.kind = permission::reply_kind::once, .feedback = {}};
        }
        if (kind == "always") {
            return permission::reply{.kind = permission::reply_kind::always, .feedback = {}};
        }
        return permission::reply{.kind     = permission::reply_kind::reject,
                                 .feedback = feedback.empty() ? "rejected by the user" : feedback};
    }

    std::optional<question::answer> ask_question(std::vector<question::item> const& items) {
        int const channel = bridge_fd();
        if (channel < 0) {
            return std::nullopt;
        }

        nlohmann::json questions = nlohmann::json::array();
        for (auto const& item : items) {
            nlohmann::json options = nlohmann::json::array();
            for (auto const& option : item.options) {
                options.push_back({
                  {      "label",       option.label},
                  {"description", option.description},
                });
            }
            questions.push_back({
              {"question",      item.question},
              {  "header",        item.header},
              {"multiple",      item.multiple},
              { "options", std::move(options)},
            });
        }

        auto const reply = round_trip(
          channel,
          nlohmann::json{
            { "kind",           "question"},
            {"items", std::move(questions)},
        });
        if (!reply || reply->value("cancelled", false)) {
            return std::nullopt;
        }

        question::answer answer;
        auto const       entries = reply->value("answers", nlohmann::json::array());
        answer.selected.resize(entries.size());
        answer.custom.resize(entries.size());
        for (std::size_t index = 0; index < entries.size(); ++index) {
            auto const& entry = entries.at(index);
            for (auto const& label : entry.value("selected", nlohmann::json::array())) {
                if (label.is_string()) {
                    answer.selected.at(index).push_back(label.get<std::string>());
                }
            }
            answer.custom.at(index) = entry.value("custom", std::string{});
        }
        return answer;
    }

    void tool_started(tool_call::call const& call) {
        notify(nlohmann::json{
          { "kind",          "progress"},
          {"event",        "tool_start"},
          {   "id",             call.id},
          { "name",           call.name},
          {"title", describe_safe(call)},
          {"input",          call.input},
        });
    }

    void tool_finished(
      std::string_view call_id,
      std::string_view tool_name,
      std::string_view output,
      int              exit_code,
      bool             succeeded,
      bool             folded) {
        notify(nlohmann::json{
          {   "kind",                         "progress"},
          {  "event",                         "tool_end"},
          {     "id",                            call_id},
          {   "name",                          tool_name},
          { "status", succeeded ? "completed" : "failed"},
          {"content",                             output},
          {   "exit",                          exit_code},
          { "folded",                             folded},
        });
    }

    void output_folded(bool folded) {
        notify(nlohmann::json{
          {  "kind", "progress"},
          { "event",   "folded"},
          {"folded",     folded},
        });
    }

    void thinking(std::string_view text) {
        if (text.empty()) {
            return;
        }
        notify(nlohmann::json{
          { "kind",        "progress"},
          {"event",        "thinking"},
          { "text", std::string(text)},
        });
    }

    void agent_selected(std::string_view name) {
        if (name.empty()) {
            return;
        }
        notify(nlohmann::json{
          { "kind",        "progress"},
          {"event",           "agent"},
          {"agent", std::string(name)},
        });
    }

    void usage(nlohmann::json const& data) {
        if (!data.is_object() || data.empty()) {
            return;
        }
        notify(nlohmann::json{
          { "kind", "progress"},
          {"event",    "usage"},
          { "data",       data},
        });
    }

    void model(std::string_view provider, std::string_view model) {
        if (model.empty()) {
            return;
        }
        notify(nlohmann::json{
          {    "kind",            "progress"},
          {   "event",               "model"},
          {"provider", std::string(provider)},
          {   "model",    std::string(model)},
        });
    }

} // namespace dana::ask_bridge
