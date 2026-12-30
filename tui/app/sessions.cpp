#include "../../core/fs.hpp"
#include "../../core/state.hpp"
#include "../../core/strings.hpp"
#include "../text.hpp"
#include "app.hpp"
#include "detail/agent.hpp"
#include "detail/chain.hpp"
#include "detail/formatting.hpp"

#include <algorithm>

namespace dana::tui {

    namespace {

        constexpr std::size_t kTabTitleMax = 24;

    } // namespace

    void app::new_session() {
        if (busy_) {
            return;
        }
        if (pending_revert_) {
            cancel_pending_revert(true);
        }
        dismiss_completions();
        std::string error;
        std::string resolved_model;
        auto const  identifier = client_->new_session(options_.cwd, error, agent_, &resolved_model);
        if (!identifier) {
            add_entry(entry_kind::error, error);
            return;
        }
        save_active_tab();
        if (provider_.empty()) {
            model_.clear();
        } else if (!resolved_model.empty()) {
            model_ = resolved_model;
        }
        tab value;
        value.session_id = *identifier;
        value.agent      = agent_;
        value.model      = model_;
        value.live       = true;
        tabs_.push_back(std::move(value));
        active_tab_ = static_cast<int>(tabs_.size()) - 1;
        session_id_ = *identifier;
        session_title_.clear();
        needs_resume_   = false;
        input_tokens_   = 0;
        output_tokens_  = 0;
        total_tokens_   = 0;
        context_tokens_ = 0;
        context_limit_  = 0;
        clear_transcript();
        scroll_ = 0;
        add_entry(entry_kind::info, "New session.");
        persist_workspace();
    }

    void app::load_session(std::string const& identifier) {
        if (busy_) {
            return;
        }
        dismiss_completions();
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_.at(i).session_id == identifier) {
                activate_tab(static_cast<int>(i));
                return;
            }
        }
        open_tab(identifier);
    }

    void app::restart_agent(std::string const& model) {
        if (busy_) {
            return;
        }
        dismiss_completions();
        client_->stop();
        std::string error;
        auto const  argv =
          detail::agent_argv(acp::find_prompt_binary(), provider_, model, options_.provider_args, options_.yes);
        if (!client_->spawn(argv, options_.cwd, error) || !client_->initialize(error)) {
            add_entry(entry_kind::error, error);
            return;
        }
        refresh_agents();
        std::string resolved_model;
        auto const  identifier = client_->new_session(options_.cwd, error, agent_, &resolved_model);
        if (!identifier) {
            add_entry(entry_kind::error, error);
            return;
        }
        session_id_ = *identifier;
        model_      = resolved_model.empty() ? model : resolved_model;
        tabs_.clear();
        tab value;
        value.session_id = *identifier;
        value.agent      = agent_;
        value.model      = model_;
        value.live       = true;
        tabs_.push_back(std::move(value));
        active_tab_     = 0;
        needs_resume_   = false;
        input_tokens_   = 0;
        output_tokens_  = 0;
        total_tokens_   = 0;
        context_tokens_ = 0;
        context_limit_  = 0;
        clear_transcript();
        scroll_ = 0;
        add_entry(entry_kind::info, "Model set to " + model + ".");
        persist_workspace();
    }

    void app::refresh_sessions() {
        sessions_.clear();
        state::session_filter filter;
        filter.kind = "tui";
        if (!options_.cwd.empty()) {
            filter.directory = options_.cwd;
        }
        std::string error;
        for (auto const& summary : state::list_sessions(filter, error)) {
            session_entry record;
            record.id       = summary.id;
            record.cwd      = summary.directory;
            record.model    = summary.model;
            record.provider = summary.provider;
            record.title    = summary.title;
            record.updated  = static_cast<double>(summary.time_updated);
            sessions_.push_back(std::move(record));
        }
    }

    void app::preview_session(std::string const& identifier) {
        if (identifier == preview_id_ && preview_active_) {
            return;
        }
        preview_transcript_.clear();
        preview_id_     = identifier;
        preview_active_ = true;
        preview_title_.clear();
        preview_provider_.clear();

        std::string error;
        auto        session = state::load_session(identifier, error);
        if (!session) {
            entry item;
            item.kind = entry_kind::error;
            item.text = "Could not load session " + identifier;
            preview_transcript_.push_back(std::move(item));
            return;
        }
        preview_title_    = session->title;
        preview_provider_ = session->provider;
        load_session_entries(preview_transcript_, identifier, session->provider.empty());
        if (preview_transcript_.empty()) {
            entry item;
            item.kind = entry_kind::info;
            item.text = "Empty session.";
            preview_transcript_.push_back(std::move(item));
        }
    }

    void app::clear_preview() {
        preview_active_ = false;
        preview_id_.clear();
        preview_title_.clear();
        preview_provider_.clear();
        preview_transcript_.clear();
    }

    void app::open_rename() {
        if (session_id_.empty()) [[unlikely]] {
            status_ = "no session to rename";
            return;
        }
        dismiss_completions();
        rename_.set_text(session_title_);
        overlay_ = overlay::rename;
    }

    void app::commit_rename() {
        std::string const title = std::string(dana::text::trim_view(rename_.text()));
        overlay_                = overlay::none;
        if (title.empty() || session_id_.empty() || title == session_title_) {
            return;
        }
        session_title_ = title;
        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tabs_.at(static_cast<std::size_t>(active_tab_)).title = title;
        }
        for (auto& item : sessions_) {
            if (item.id == session_id_) {
                item.title = title;
            }
        }

        std::string error;
        bool        stored = false;
        if (client_->alive() && !needs_resume_) {
            stored = client_->rename_session(session_id_, title, error);
        }
        if (!stored && !state::set_session_title(session_id_, title, error)) {
            add_entry(entry_kind::error, error);
            return;
        }
        status_ = "renamed";
    }

    std::string app::tab_title(tab const& value) {
        if (!value.title.empty()) {
            return value.title;
        }
        for (auto const& item : value.transcript) {
            if (item.kind != entry_kind::user) {
                continue;
            }
            std::string text = std::string(dana::text::trim_view(item.text));
            if (text.empty()) {
                continue;
            }
            auto const newline = text.find('\n');
            if (newline != std::string::npos) {
                text.resize(newline);
            }
            if (text.size() > kTabTitleMax) {
                text.resize(kTabTitleMax);
                text += "…";
            }
            return text;
        }
        return "New session";
    }

    void app::load_session_entries(std::vector<entry>& out, std::string_view identifier, bool chain_mode) {
        std::string error;
        // Prefer the agent's durable display timeline: it keeps tool calls,
        // edits, thoughts and output in the exact order they happened. Older
        // sessions have no timeline, so fall back to the projected messages.
        std::vector<std::size_t> timeline_turns;
        std::vector<std::size_t> history_turns;
        auto const turn_for = [](std::vector<std::size_t> const& offsets, std::size_t const index, int const fallback) {
            if (offsets.empty()) {
                return fallback;
            }
            auto const it = std::upper_bound(offsets.begin(), offsets.end(), index);
            if (it == offsets.begin()) {
                return -1;
            }
            return static_cast<int>((it - offsets.begin()) - 1);
        };
        if (auto stored = state::load_session(identifier, error)) {
            auto const metadata = nlohmann::json::parse(stored->metadata, nullptr, false);
            if (metadata.is_object()) {
                if (auto const turns = metadata.find("turns"); turns != metadata.end() && turns->is_array()) {
                    for (auto const& mark : *turns) {
                        if (!mark.is_object()) {
                            continue;
                        }
                        timeline_turns.push_back(mark.value("timeline", std::size_t{0}));
                        // The `message` table is always projected from `history`
                        // on save, so history offsets index the fallback rows.
                        history_turns.push_back(mark.value("history", std::size_t{0}));
                    }
                }
                auto const timeline = metadata.find("timeline");
                if (timeline != metadata.end() && timeline->is_array() && !timeline->empty()) {
                    bool        last_user_cli  = false;
                    int         fallback_turn  = -1;
                    std::size_t timeline_index = 0;
                    for (auto const& item : *timeline) {
                        std::size_t const item_index = timeline_index++;
                        if (!item.is_object()) {
                            continue;
                        }
                        std::string const kind = item.value("kind", std::string{});
                        std::string       text = item.value("text", std::string{});
                        entry             value;
                        value.agent = item.value("agent", std::string{});
                        value.model = item.value("model", std::string{});
                        if (auto const duration = item.find("durationMs");
                            duration != item.end() && duration->is_number_integer())
                        {
                            value.duration_ms = duration->get<std::int64_t>();
                        }
                        if (auto const code = item.find("exitCode"); code != item.end() && code->is_number_integer()) {
                            value.exit_code = code->get<int>();
                        }
                        if (auto const usage = item.find("usage"); usage != item.end() && usage->is_object()) {
                            value.usage = detail::usage_from_json(*usage);
                        }
                        if (kind == "user") {
                            ++fallback_turn;
                            if (auto const note = detail::note_content(text); note.has_value()) {
                                text = *note;
                            }
                            if (text.empty()) {
                                continue;
                            }
                            std::string_view const command = dana::text::trim_view(text);
                            last_user_cli                  = command == ".cli" || command.starts_with(".cli ") ||
                                                             command.starts_with(".cli\t") || command.starts_with('!');
                            value.kind                     = entry_kind::user;
                            value.text                     = std::move(text);
                        } else if (kind == "assistant") {
                            last_user_cli = false;
                            if (text.empty()) {
                                continue;
                            }
                            value.kind = entry_kind::assistant;
                            value.text = std::move(text);
                        } else if (kind == "thought") {
                            last_user_cli = false;
                            if (text.empty()) {
                                continue;
                            }
                            value.kind = entry_kind::thought;
                            value.text = std::move(text);
                        } else if (kind == "tool") {
                            last_user_cli = false;
                            value.kind    = entry_kind::tool;
                            value.title   = item.value("title", std::string{});
                            value.status  = item.value("status", std::string{});
                            value.detail  = item.value("detail", std::string{});
                            value.id      = item.value("id", std::string{});
                            value.folded  = item.value("folded", false);
                        } else if (kind == "output") {
                            if (text.empty()) {
                                continue;
                            }
                            value.kind    = entry_kind::output;
                            value.text    = std::move(text);
                            value.plain   = item.value("plain", false) || last_user_cli;
                            value.folded  = item.value("folded", false);
                            last_user_cli = false;
                        } else if (kind == "error") {
                            last_user_cli = false;
                            if (text.empty()) {
                                continue;
                            }
                            value.kind = entry_kind::error;
                            value.text = std::move(text);
                        } else if (kind == "component") {
                            last_user_cli             = false;
                            auto const component_kind = item.value("component", std::string{});
                            auto const data           = item.value("data", nlohmann::json::object());
                            if (component_kind.empty()) {
                                continue;
                            }
                            value.kind      = entry_kind::component;
                            value.component = nlohmann::json{
                              {     "kind", component_kind},
                              {"component",           data},
                            };
                            value.component_id = item.value("id", std::string{});
                        } else {
                            last_user_cli = false;
                            if (text.empty()) {
                                continue;
                            }
                            value.kind = entry_kind::info;
                            value.text = std::move(text);
                        }
                        value.turn = turn_for(timeline_turns, item_index, fallback_turn);
                        out.push_back(std::move(value));
                    }
                    return;
                }
            }
        }

        auto const messages = state::session_messages(identifier, error);

        std::string last_user;
        std::string chain_context;
        bool        last_user_cli = false;
        int         fallback_turn = -1;
        std::size_t message_index = 0;
        for (auto const& message : messages) {
            std::size_t const item_index = message_index++;
            auto const        data       = nlohmann::json::parse(message.data, nullptr, false);
            std::string       text       = data.is_object() ? data.value("text", std::string{}) : std::string{};
            if (message.role == "user") {
                ++fallback_turn;
                if (auto const note = detail::note_content(text); note.has_value()) {
                    text = *note;
                }
                last_user                  = text;
                std::string_view const cmd = dana::text::trim_view(last_user);
                last_user_cli =
                  cmd == ".cli" || cmd.starts_with(".cli ") || cmd.starts_with(".cli\t") || cmd.starts_with('!');
                if (!text.empty()) {
                    entry item;
                    item.kind = entry_kind::user;
                    item.text = std::move(text);
                    item.turn = turn_for(history_turns, item_index, fallback_turn);
                    out.push_back(std::move(item));
                }
                continue;
            }
            if (message.role != "assistant") {
                if (!text.empty()) {
                    entry item;
                    item.kind = entry_kind::info;
                    item.text = std::move(text);
                    item.turn = turn_for(history_turns, item_index, fallback_turn);
                    out.push_back(std::move(item));
                }
                continue;
            }

            std::string kind    = data.is_object() ? data.value("kind", std::string{}) : std::string{};
            auto const  context = data.is_object() ? data.value("context", text) : text;
            if (kind.empty() && chain_mode) {
                // Older records only stored the cumulative chain context. Infer
                // what the turn was from the command and show just its delta.
                std::string const invocation = std::string(dana::text::trim_view(last_user));
                std::string       token;
                if (!invocation.empty() && (invocation.front() == '.' || invocation.front() == '-')) {
                    auto const end = invocation.find_first_of(" \t");
                    token          = invocation.substr(0, end);
                    token.erase(0, 1);
                }
                if (token.empty() || token == "note") {
                    kind = "context";
                } else if (token == "reply" || token.starts_with("ai.") || token.starts_with("chat.")) {
                    kind = "assistant";
                } else {
                    kind = "output";
                }
                if (context.starts_with(chain_context)) {
                    text = context.substr(chain_context.size());
                    while (!text.empty() && (text.front() == '\n' || text.front() == '\r')) {
                        text.erase(0, 1);
                    }
                }
            } else if (kind.empty()) {
                kind = "assistant";
            }
            chain_context = context;

            if (kind == "context" || text.empty()) {
                continue;
            }
            entry item;
            item.kind     = kind == "output" ? entry_kind::output : entry_kind::assistant;
            item.text     = std::move(text);
            item.plain    = kind == "output" && last_user_cli;
            item.turn     = turn_for(history_turns, item_index, fallback_turn);
            last_user_cli = false;
            out.push_back(std::move(item));
        }
    }

    void app::restore_tab_usage(
      tab&             value,
      std::string_view metadata,
      std::int64_t     tokens_input,
      std::int64_t     tokens_output) {
        value.input_tokens  = tokens_input;
        value.output_tokens = tokens_output;
        value.total_tokens  = tokens_input + tokens_output;
        auto const data     = nlohmann::json::parse(metadata, nullptr, false);
        if (data.is_object()) {
            if (auto const total = data.find("tokens_total"); total != data.end() && total->is_number()) {
                value.total_tokens = total->get<std::int64_t>();
            }
            if (auto const context = data.find("context_tokens"); context != data.end() && context->is_number()) {
                value.context_tokens = context->get<std::int64_t>();
            }
            if (auto const limit = data.find("context_limit"); limit != data.end() && limit->is_number()) {
                value.context_limit = limit->get<std::int64_t>();
            }
        }
    }

    bool app::conversation_empty() const {
        if (preview_active_) {
            return false;
        }
        return std::ranges::all_of(transcript_, [](entry const& item) {
            return item.kind == entry_kind::info;
        });
    }

    void app::clear_active_session() {
        if (pending_revert_) {
            cancel_pending_revert(true);
        }
        if (!busy_ && !session_id_.empty()) {
            std::string error;
            if (client_->reset_session(session_id_, error)) {
                // The agent kept the session live and reset it in place, so the
                // next prompt must not try to resume it from the store: reset
                // dropped the stored row (empty record), which would make
                // `session/resume` fail with "session not found".
                needs_resume_ = false;
                if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                    tabs_.at(static_cast<std::size_t>(active_tab_)).live = true;
                }
            } else {
                // The agent may not hold this session yet (a restored tab that
                // was never resumed). Drop the stored row directly and start a
                // fresh session so the next prompt does not replay old history.
                (void) state::remove_session(session_id_, error);
                if (client_->alive()) {
                    std::string resolved_model;
                    if (auto const fresh = client_->new_session(options_.cwd, error, agent_, &resolved_model)) {
                        session_id_   = *fresh;
                        needs_resume_ = false;
                        if (!provider_.empty() && !resolved_model.empty()) {
                            model_ = resolved_model;
                        }
                        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
                            tabs_.at(static_cast<std::size_t>(active_tab_)).session_id = session_id_;
                            tabs_.at(static_cast<std::size_t>(active_tab_)).model      = model_;
                            tabs_.at(static_cast<std::size_t>(active_tab_)).live       = true;
                        }
                    }
                }
            }
        }
        clear_transcript();
        session_title_.clear();
        if (provider_.empty()) {
            model_.clear();
        }
        input_tokens_   = 0;
        output_tokens_  = 0;
        total_tokens_   = 0;
        context_tokens_ = 0;
        context_limit_  = 0;
        if (active_tab_ >= 0 && std::cmp_less(active_tab_, tabs_.size())) {
            tab& value = tabs_.at(static_cast<std::size_t>(active_tab_));
            value.title.clear();
            value.transcript.clear();
            value.scroll         = 0;
            value.model          = model_;
            value.input_tokens   = 0;
            value.output_tokens  = 0;
            value.total_tokens   = 0;
            value.context_tokens = 0;
            value.context_limit  = 0;
        }
        persist_workspace();
        status_ = "cleared";
    }

} // namespace dana::tui
