#include "../extract/render.hpp"
#include "../runtime/agent.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/chaining.hpp"
#include "../runtime/co_task.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/extract.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/invoke.hpp"
#include "../runtime/policy.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/step_boundary.hpp"
#include "../runtime/tool_registry.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <ostream>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include <cstdint>

namespace dana {

    static void render_help_each(std::ostream& os);

    namespace {

        struct each_options {
            std::size_t          jobs       = 0;
            std::size_t          limit      = 0;
            bool                 stdin_item = false;
            bool                 print_only = false;
            bool                 list       = false;
            bool                 json       = false;
            bool                 yes        = false;
            bool                 no_header  = false;
            bool                 keep_files = false;
            std::string          on_error   = "stop";
            std::chrono::seconds timeout{600};
            std::string          selector;
        };

        [[nodiscard]] std::size_t positive_number(std::string_view value, std::string_view option) {
            std::uint64_t number = 0;
            auto const*   begin  = value.data();
            auto const*   end    = value.data() + value.size();
            auto [ptr, ec]       = std::from_chars(begin, end, number);
            if (ec != std::errc{} || ptr != end || number == 0) {
                throw usage_error{std::format("prompt each: {} needs a positive number\n", option)};
            }
            return static_cast<std::size_t>(number);
        }

        [[nodiscard]] std::string_view value_after(std::string_view arg, std::string_view option) {
            return arg.substr(option.size());
        }

        [[nodiscard]] each_options parse_each_args(text::string_views args) {
            each_options out;
            for (std::size_t i = 0; i < args.size(); ++i) {
                std::string_view const arg = args[i];
                if (arg == "--jobs" || arg == "-j") {
                    if (++i >= args.size()) {
                        throw usage_error{"prompt each: --jobs needs a value\n"};
                    }
                    out.jobs = positive_number(args[i], "--jobs");
                } else if (arg.starts_with("--jobs=")) {
                    out.jobs = positive_number(value_after(arg, "--jobs="), "--jobs");
                } else if (arg == "--limit") {
                    if (++i >= args.size()) {
                        throw usage_error{"prompt each: --limit needs a value\n"};
                    }
                    out.limit = positive_number(args[i], "--limit");
                } else if (arg.starts_with("--limit=")) {
                    out.limit = positive_number(value_after(arg, "--limit="), "--limit");
                } else if (arg == "--stdin") {
                    out.stdin_item = true;
                } else if (arg == "--print") {
                    out.print_only = true;
                } else if (arg == "--list") {
                    out.list = true;
                } else if (arg == "--json") {
                    out.json = true;
                } else if (arg == "--yes") {
                    out.yes = true;
                } else if (arg == "--no-header") {
                    out.no_header = true;
                } else if (arg == "--keep-files") {
                    out.keep_files = true;
                } else if (arg == "--on-item-error") {
                    if (++i >= args.size()) {
                        throw usage_error{"prompt each: --on-item-error needs stop, skip or keep\n"};
                    }
                    out.on_error = std::string(args[i]);
                } else if (arg.starts_with("--on-item-error=")) {
                    out.on_error = std::string(value_after(arg, "--on-item-error="));
                } else if (arg == "--timeout") {
                    if (++i >= args.size()) {
                        throw usage_error{"prompt each: --timeout needs a value\n"};
                    }
                    out.timeout = std::chrono::seconds(positive_number(args[i], "--timeout"));
                } else if (arg.starts_with("--timeout=")) {
                    out.timeout = std::chrono::seconds(positive_number(value_after(arg, "--timeout="), "--timeout"));
                } else if (!arg.empty() && arg.front() == '-') {
                    throw usage_error{
                      std::format("prompt each: unknown option {}\n{}", arg, help_text(render_help_each))};
                } else if (!out.selector.empty()) {
                    throw usage_error{"prompt each: expected at most one selector\n" + help_text(render_help_each)};
                } else {
                    out.selector = std::string(arg);
                }
            }
            if (out.on_error != "stop" && out.on_error != "skip" && out.on_error != "keep") {
                throw usage_error{"prompt each: --on-item-error must be stop, skip or keep\n"};
            }
            return out;
        }

        [[nodiscard]] std::string json_text(nlohmann::ordered_json const& value) {
            if (value.is_string()) {
                return value.get<std::string>();
            }
            return value.dump();
        }

        [[nodiscard]] bool identifier_name(std::string_view name) {
            if (name.empty()) {
                return false;
            }
            auto const valid = [](char character) {
                return std::isalnum(static_cast<std::uint8_t>(character)) != 0 || character == '_' || character == '-';
            };
            if (std::isdigit(static_cast<std::uint8_t>(name.front())) != 0) {
                return false;
            }
            return std::ranges::all_of(name, valid);
        }

        [[nodiscard]] std::string substitute(
          std::string_view              token,
          nlohmann::ordered_json const& item,
          std::size_t                   index,
          std::size_t                   total,
          std::string_view              file) {
            std::string out;
            out.reserve(token.size());
            for (std::size_t i = 0; i < token.size();) {
                if (token[i] != '{') {
                    out += token[i++];
                    continue;
                }
                auto const close = token.find('}', i + 1);
                if (close == std::string_view::npos) {
                    out += token[i++];
                    continue;
                }
                std::string_view const name     = token.substr(i + 1, close - i - 1);
                bool                   replaced = false;
                if (name == "index") {
                    out      += std::to_string(index);
                    replaced  = true;
                } else if (name == "n") {
                    out      += std::to_string(total);
                    replaced  = true;
                } else if (name == "file") {
                    out      += file;
                    replaced  = true;
                } else if (name == "item") {
                    out      += item.contains("item") ? json_text(item.at("item")) : item.dump();
                    replaced  = true;
                } else if (name == "body") {
                    out      += item.contains("body") ? json_text(item.at("body")) : item.dump();
                    replaced  = true;
                } else if (item.contains(std::string(name))) {
                    out      += json_text(item.at(std::string(name)));
                    replaced  = true;
                }
                if (!replaced) {
                    if (identifier_name(name)) {
                        throw usage_error{
                          std::format("prompt each: unknown item field {{{}}} in item {}\n", name, index)};
                    }
                    out += token.substr(i, close - i + 1);
                    i    = close + 1;
                    continue;
                }
                i = close + 1;
            }

            // Item data never introduces a chain segment: a whole-token placeholder
            // whose value names a prompt (or `.end`) is rejected before the child sees
            // it.
            bool const whole = token.size() >= 2 && token.front() == '{' && token.back() == '}' &&
                               token.find('{', 1) == std::string_view::npos;
            if (whole) {
                bool const prompt_like =
                  out.starts_with('.') || (out.starts_with('-') && out.size() > 1 && out[1] != '-');
                if (out == ".end" || (prompt_like && find_tool(std::string_view(out).substr(1)) != nullptr)) {
                    throw usage_error{std::format(
                      "prompt each: item {} produced the reserved token '{}'; item data cannot name a prompt or .end\n",
                      index,
                      out)};
                }
            }
            return out;
        }

        [[nodiscard]] std::string label_for(nlohmann::ordered_json const& item, std::size_t index) {
            if (item.contains("kind") && item.at("kind") == "command" && item.contains("command")) {
                auto command = json_text(item.at("command"));
                if (!command.empty()) {
                    return command;
                }
            }
            for (auto const* key : {"symbol", "name", "title", "label"}) {
                if (item.contains(key) && item.at(key).is_string()) {
                    auto value = item.at(key).get<std::string>();
                    if (!value.empty()) {
                        return value;
                    }
                }
            }
            if (item.contains("_row")) {
                return "row " + json_text(item.at("_row"));
            }
            std::string text    = item.contains("item") ? json_text(item.at("item")) : item.dump();
            auto const  newline = text.find('\n');
            if (newline != std::string::npos) {
                text.resize(newline);
            }
            if (text.size() > 60) {
                text.resize(60);
            }
            return text.empty() ? std::format("item {}", index) : text;
        }

        [[nodiscard]] std::string join_strings(text::string_views values, std::string_view separator) {
            std::string out;
            for (auto const& value : values) {
                if (!out.empty()) {
                    out += separator;
                }
                out += value;
            }
            return out;
        }

        class temp_workspace {
          public:
            temp_workspace()                                 = default;
            temp_workspace(temp_workspace const&)            = delete;
            temp_workspace& operator=(temp_workspace const&) = delete;
            temp_workspace(temp_workspace&&)                 = delete;
            temp_workspace& operator=(temp_workspace&&)      = delete;

            ~temp_workspace() {
                cleanup();
            }

            void keep() {
                keep_ = true;
            }

            [[nodiscard]] std::filesystem::path const& directory() const {
                return dir_;
            }

            [[nodiscard]] std::string write(std::string_view content, std::size_t index) {
                ensure();
                auto const    path = dir_ / std::format("item-{:04}.txt", index);
                std::ofstream file(path, std::ios::binary);
                file.write(content.data(), static_cast<std::streamsize>(content.size()));
                file.close();
                if (!file) {
                    throw soft_error{std::format("prompt each: cannot write {}\n", path.string())};
                }
                return path.string();
            }

          private:
            void ensure() {
                if (!dir_.empty()) {
                    return;
                }
                std::filesystem::path base;
                if (char const* tmp = std::getenv("TMPDIR"); tmp != nullptr && *tmp != '\0') {
                    base = tmp;
                } else {
                    base = std::filesystem::temp_directory_path();
                }
                auto const        text = (base / "prompt-each-XXXXXX").string();
                std::vector<char> buffer(text.begin(), text.end());
                buffer.push_back('\0');
                char* const made = ::mkdtemp(buffer.data());
                if (made == nullptr) {
                    throw soft_error{std::format("prompt each: mkdtemp failed: {}\n", std::strerror(errno))};
                }
                dir_ = made;
            }

            void cleanup() {
                if (keep_ || dir_.empty()) {
                    return;
                }
                std::error_code ec;
                std::filesystem::remove_all(dir_, ec);
            }

            std::filesystem::path dir_;
            bool                  keep_ = false;
        };

        struct item_result {
            int         exit_code = 0;
            bool        timed_out = false;
            std::string out;
            std::string err;
        };

        struct resolved_invocation {
            std::string                      name;
            std::vector<std::string>         args;
            std::vector<std::string>         body;
            std::vector<resolved_invocation> body_invocations;
        };

        thread_local int g_each_depth = 0;

        [[nodiscard]] resolved_invocation resolve_invocation(
          prompt_invocation const&      source,
          nlohmann::ordered_json const& item,
          std::size_t                   index,
          std::size_t                   total,
          std::string_view              file) {
            resolved_invocation out;
            out.name = std::string(source.name);
            out.args.reserve(source.args.size());
            for (auto const token : source.args) {
                out.args.push_back(substitute(token, item, index, total, file));
            }
            out.body.reserve(source.body.size());
            for (auto const token : source.body) {
                out.body.push_back(substitute(token, item, index, total, file));
            }
            out.body_invocations.reserve(source.body_invocations.size());
            for (auto const& child : source.body_invocations) {
                out.body_invocations.push_back(resolve_invocation(child, item, index, total, file));
            }
            return out;
        }

        [[nodiscard]] prompt_invocation to_prompt_invocation(resolved_invocation const& source) {
            prompt_invocation out;
            out.name = source.name;
            out.args.reserve(source.args.size());
            for (auto const& arg : source.args) {
                out.args.push_back(arg);
            }
            out.body.reserve(source.body.size());
            for (auto const& token : source.body) {
                out.body.push_back(token);
            }
            out.body_invocations.reserve(source.body_invocations.size());
            for (auto const& child : source.body_invocations) {
                out.body_invocations.push_back(to_prompt_invocation(child));
            }
            return out;
        }

        void run_invocation_list(
          view const&                             parent,
          std::vector<resolved_invocation> const& invocations,
          std::string_view                        stdin_text,
          bool                                    feed_stdin,
          std::chrono::steady_clock::time_point   deadline,
          item_result&                            result) {
            if (invocations.empty()) {
                return;
            }
            chain_state state;
            stdin_source in;
            bool stdin_pending = feed_stdin;
            if (feed_stdin) {
                in.load(std::string(stdin_text));
            }
            step_boundary boundary(state, stdin_pending);

            std::vector<tool_descriptor const*> descs;
            descs.reserve(invocations.size());
            for (auto const& inv : invocations) {
                descs.push_back(find_tool(inv.name));
            }

            std::vector<bool> done(invocations.size(), false);
            chain_cursor cursor;
            cursor.plan = descs;
            cursor.end  = invocations.size();
            std::function<void(std::size_t)> run_one;
            std::function<void()>            flush_current;
            cursor.run_step = [&](std::size_t const j) {
                if (flush_current) {
                    flush_current();
                }
                run_one(j);
            };
            bool stop_item = false;
            run_one = [&](std::size_t const j) {
                if (j >= invocations.size() || done.at(j) || stop_item) {
                    return;
                }
                done.at(j) = true;
                if (std::chrono::steady_clock::now() >= deadline) {
                    result.timed_out = true;
                    stop_item        = true;
                    return;
                }
                auto const& inv  = invocations.at(j);
                auto const* desc = descs.at(j);
                if (desc == nullptr) {
                    result.err += "prompt: prompt '" + inv.name + "' not found\n";
                    if (result.exit_code == 0) {
                        result.exit_code = 3;
                    }
                    return;
                }
                cursor.index = std::max(cursor.index, j + 1);

                std::vector<std::string_view> args;
                args.reserve(inv.args.size());
                for (auto const& arg : inv.args) {
                    args.push_back(arg);
                }
                std::vector<std::string_view> body;
                body.reserve(inv.body.size());
                for (auto const& token : inv.body) {
                    body.push_back(token);
                }

                facts prior = prior_of(parent);
                prior.merge(state.known, true);

                bool const  is_sink = desc->role == chain_role::sink;
                std::string input_text;
                if (is_sink) {
                    step_input request;
                    request.stdin_text    = in.text();
                    request.stdin_pending = stdin_pending;
                    request.keeps_stdin   = desc->keeps_stdin;
                    request.stream_output = desc->stream_output;
                    request.inner_process = true;
                    request.options       = {};
                    input_text            = boundary.materialize_input(request);
                } else {
                    input_text = state.text;
                }

                view const child{
                  .name     = desc->name,
                  .args     = text::string_views(args),
                  .text     = input_text,
                  .index    = j,
                  .body     = text::string_views(body),
                  .prior_   = &prior,
                  .env_     = &env_of(parent),
                  .in_      = &in,
                  .chain    = &state,
                  .granted  = parent.granted,
                  .api_mode = parent.api_mode,
                };

                std::vector<prompt_invocation> nested_plan;
                nested_plan.reserve(inv.body_invocations.size());
                for (auto const& nested : inv.body_invocations) {
                    nested_plan.push_back(to_prompt_invocation(nested));
                }
                std::vector<tool_descriptor const*> nested_descs;
                nested_descs.reserve(nested_plan.size());
                for (auto const& nested : nested_plan) {
                    nested_descs.push_back(find_tool(nested.name));
                }
                cursor.body_plan  = nested_plan;
                cursor.body_descs = nested_descs;
                cursor.body_index = 0;
                cursor.body_end   = nested_plan.size();

                dana::basic_context ctx(child, invocation_options{.chain = &state, .cursor = &cursor});
                bool         failed       = false;
                int          failure_code = 0;
                std::size_t  applied      = 0;
                auto         previous_flush = std::move(flush_current);
                flush_current = [&] {
                    if (!failed && !is_sink && ctx.out().size() > applied) {
                        append(state, ctx.out().substr(applied), false);
                        applied = ctx.out().size();
                    }
                };
                try {
                    invoke_tool(*desc, ctx);
                } catch (tool_error const& err) {
                    failed        = true;
                    failure_code  = err.exit_code();
                    result.out   += err.partial_output();
                    result.err   += err.what();
                }
                flush_current = std::move(previous_flush);
                dana::result child_out = ctx.release_result();
                cursor.body_plan  = {};
                cursor.body_descs = {};

                if (!failed) {
                    result.out += child_out.out;
                    result.err += child_out.stderr_buffer;
                    if (!child_out.err.empty()) {
                        result.err += child_out.err;
                    }
                }
                if (failed && result.exit_code == 0) {
                    result.exit_code = failure_code != 0 ? failure_code : 1;
                }

                segment_outcome outcome;
                outcome.out             = std::move(child_out.out);
                outcome.redacted        = false;
                outcome.no_clipboard    = child_out.no_clipboard;
                outcome.clear           = child_out.clear;
                outcome.err             = std::move(child_out.err);
                outcome.stderr_buffer   = std::move(child_out.stderr_buffer);
                outcome.published       = std::move(child_out.published);
                outcome.restore         = std::move(child_out.restore);
                outcome.restore_append  = child_out.restore_append;
                outcome.silent          = child_out.silent;
                outcome.folded          = child_out.folded;
                outcome.stdout_streamed = child_out.stdout_streamed;
                outcome.stderr_streamed = child_out.stderr_streamed;
                outcome.failed          = failed;
                outcome.exit_code       = failure_code;

                if (is_sink) {
                    sink_options options;
                    if (auto parsed = parse_sink_args(text::string_views(args)); parsed.error.empty()) {
                        options = parsed.options;
                    }
                    bool const append_context = desc->append_context;
                    auto const update         = boundary.apply(outcome, options, append_context);
                    if (update.abort) {
                        stop_item = true;
                    }
                } else {
                    if (!failed) {
                        state.known.merge(outcome.published, true);
                        if (applied < outcome.out.size()) {
                            append(state,
                                   std::string_view(outcome.out).substr(applied),
                                   outcome.redacted);
                        }
                    } else {
                        state.incomplete = true;
                    }
                }
            };
            for (std::size_t j = 0; j < invocations.size() && !stop_item; ++j) {
                run_one(j);
            }
        }

        [[nodiscard]] std::string item_text(nlohmann::ordered_json const& item) {
            if (item.contains("kind") && item.at("kind") == "command" && item.contains("command")) {
                return json_text(item.at("command"));
            }
            if (item.contains("body")) {
                return json_text(item.at("body"));
            }
            if (item.contains("item")) {
                return json_text(item.at("item"));
            }
            return item.dump();
        }

    } // namespace

    static node_task execute_each(basic_context& ctx) {
        auto const opts = parse_each_args(ctx.args());
        if (g_each_depth >= 2) {
            throw usage_error{"prompt each: loops nested more than 2 deep (max 2)\n"};
        }

        auto const body_plan = ctx.body_plan();
        if (ctx.body().empty() && !opts.list) {
            throw usage_error{"prompt each: a body is required (end it with .end)\n" + help_text(render_help_each)};
        }
        if (ctx.body().empty() && opts.print_only) {
            throw usage_error{"prompt each: --print needs a body\n" + help_text(render_help_each)};
        }

        std::optional<extract::selection> sel;
        if (!opts.selector.empty()) {
            sel = extract::parse_selection(opts.selector);
        } else if (auto expected = ctx.prior().get(fact_keys::expect)) {
            sel = extract::primary(*expected);
        }
        if (!sel.has_value()) {
            sel = extract::parse_selection(opts.list ? "any" : "auto");
        }
        if (ctx.text().empty()) {
            throw soft_error{"prompt each: no accumulated context to take items from\n"};
        }

        auto const             matches = extract::run(ctx.text(), *sel);
        nlohmann::ordered_json items   = extract::items_to_json(matches, false);
        if (opts.limit != 0 && items.size() > opts.limit) {
            items.erase(items.begin() + static_cast<nlohmann::ordered_json::difference_type>(opts.limit), items.end());
        }
        std::size_t const total = items.size();
        if (total == 0) {
            throw soft_error{std::format("prompt each: selector {} produced no items\n",
                                         extract::format_plan(std::span<extract::selection const>(&*sel, 1)))};
        }

        if (opts.list) {
            std::string listing = std::format("{}\n", total == 1 ? "1 item:" : std::format("{} items:", total));
            for (std::size_t i = 0; i < total; ++i) {
                listing += std::format("{:>3}  {}\n", i + 1, label_for(items[i], i + 1));
            }
            ctx.set_no_clipboard(true);
            co_yield err(listing);
            co_return;
        }

        std::vector<std::string> body_tokens;
        body_tokens.reserve(ctx.body().size());
        for (auto token : ctx.body()) {
            body_tokens.emplace_back(token);
        }

        agent::validate_exec_template(body_tokens);

        bool const needs_file = std::ranges::any_of(body_tokens, [](std::string_view token) {
            return token.contains("{file}");
        });

        temp_workspace workspace;
        if (opts.keep_files) {
            workspace.keep();
        }

        std::vector<std::string> files(total);
        if (needs_file) {
            for (std::size_t i = 0; i < total; ++i) {
                files[i] = workspace.write(item_text(items[i]), i + 1);
            }
            if (opts.keep_files) {
                ctx.emit(err(std::format("prompt each: kept item files in {}\n", workspace.directory().string())));
            }
        }

        std::vector<std::string> grants;
        if (!opts.print_only) {
            policy::engine policy_engine(ctx.env());
            policy_engine.set_yes(opts.yes);
            for (auto const& command : agent::static_exec_commands(body_tokens)) {
                if (command.empty() || command.front().contains('{')) {
                    continue;
                }
                policy_engine.require(command);
                grants.push_back(agent::program_name(command.front()));
            }
        }
        std::ranges::sort(grants);
        grants.erase(std::unique(grants.begin(), grants.end()), grants.end());

        std::vector<std::vector<std::string>> argvs;
        argvs.reserve(total);
        for (std::size_t i = 0; i < total; ++i) {
            std::vector<std::string> argv;
            argv.reserve(body_tokens.size() + 1);
            argv.push_back(ctx.env().exe_path.string());
            for (auto const& token : body_tokens) {
                argv.push_back(substitute(token, items[i], i + 1, total, files[i]));
            }
            argvs.push_back(std::move(argv));
        }

        if (opts.print_only) {
            std::string printed;
            for (auto const& argv : argvs) {
                std::vector<std::string> display(argv.begin() + 1, argv.end());
                printed += "prompt ";
                printed += agent::join_argv(display);
                printed += '\n';
            }
            co_yield printed;
            co_await ctx.next();
            co_return;
        }

        // Temporarily expose the parent's pre-approvals to in-process body tools
        // through the ordinary policy environment (no child process env).
        std::optional<std::string> old_policy_allow;
        if (char const* previous = std::getenv("PROMPT_INNER_ALLOW"); previous != nullptr) {
            old_policy_allow = previous;
        }
        std::optional<std::string> old_yes;
        if (char const* previous = std::getenv("PROMPT_INNER_YES"); previous != nullptr) {
            old_yes = previous;
        }
        if (!grants.empty()) {
            ::setenv("PROMPT_INNER_ALLOW", join_strings(grants, ",").c_str(), 1);
        }
        if (opts.yes) {
            ::setenv("PROMPT_INNER_YES", "1", 1);
        }
        struct env_restore {
            std::optional<std::string> allow;
            std::optional<std::string> yes;
            ~env_restore() {
                if (allow) {
                    ::setenv("PROMPT_INNER_ALLOW", allow->c_str(), 1);
                } else {
                    ::unsetenv("PROMPT_INNER_ALLOW");
                }
                if (yes) {
                    ::setenv("PROMPT_INNER_YES", yes->c_str(), 1);
                } else {
                    ::unsetenv("PROMPT_INNER_YES");
                }
            }
        } restore{std::move(old_policy_allow), std::move(old_yes)};

        view const parent_view{
          .name     = ctx.name(),
          .args     = ctx.args(),
          .text     = ctx.text(),
          .index    = ctx.index(),
          .body     = ctx.body(),
          .prior_   = &ctx.prior(),
          .env_     = &ctx.env(),
          .in_      = &ctx.input(),
          .chain    = ctx.chain(),
          .granted  = ctx.granted(),
          .api_mode = ctx.api_mode(),
        };

        std::vector<item_result> results(total);
        auto const               deadline = std::chrono::steady_clock::now() + opts.timeout;
        ++g_each_depth;
        try {
            for (std::size_t i = 0; i < total; ++i) {
                std::vector<resolved_invocation> body;
                body.reserve(body_plan.size());
                for (auto const& inv : body_plan) {
                    body.push_back(resolve_invocation(inv, items[i], i + 1, total, files[i]));
                }
                run_invocation_list(parent_view, body, item_text(items[i]), opts.stdin_item, deadline, results[i]);
                if (results[i].timed_out) {
                    results[i].exit_code = 124;
                }
            }
        } catch (...) {
            --g_each_depth;
            throw;
        }
        --g_each_depth;

        bool        failed = false;
        std::string failure;
        int         failure_code = 1;
        for (std::size_t i = 0; i < total; ++i) {
            bool const bad = results[i].timed_out || results[i].exit_code != 0;
            if (!bad || opts.on_error != "stop") {
                continue;
            }
            failed       = true;
            failure_code = results[i].exit_code != 0 ? results[i].exit_code : 1;
            failure      = results[i].timed_out
                             ? std::format("prompt each: item {} timed out after {}s\n", i + 1, opts.timeout.count())
                             : std::format("prompt each: item {} failed with exit {}\n", i + 1, results[i].exit_code);
            break;
        }

        if (opts.json) {
            nlohmann::json array = nlohmann::json::array();
            for (std::size_t i = 0; i < total; ++i) {
                array.push_back({
                  {    "index",                i + 1},
                  {     "exit", results[i].exit_code},
                  {"timed_out", results[i].timed_out},
                  {   "stdout",       results[i].out},
                  {   "stderr",       results[i].err},
                });
            }
            std::string json_out = array.dump(2) + "\n";
            if (failed) {
                throw tool_error{failure_code, failure, json_out};
            }
            co_yield json_out;
            co_await ctx.next();
            co_return;
        }

        std::string out;
        std::string err_text;
        for (std::size_t i = 0; i < total; ++i) {
            bool const        bad = results[i].timed_out || results[i].exit_code != 0;
            std::string const note =
              results[i].timed_out
                ? std::format("prompt each: item {} timed out after {}s\n", i + 1, opts.timeout.count())
                : std::format("prompt each: item {} failed with exit {}\n", i + 1, results[i].exit_code);
            if (bad && opts.on_error == "skip") {
                err_text += note;
                continue;
            }

            if (total > 1 && !opts.no_header) {
                if (!out.empty()) {
                    out += "\n\n";
                }
                out += std::format("## {}\n\n", label_for(items[i], i + 1));
            } else if (!out.empty()) {
                out += "\n\n";
            }
            out += results[i].out;
            err_text += results[i].err;
            if (bad) {
                err_text += note;
            }
            if (bad && opts.on_error == "stop") {
                failed       = true;
                failure      = note;
                failure_code = results[i].exit_code != 0 ? results[i].exit_code : 1;
                break;
            }
        }

        if (!err_text.empty()) {
            ctx.emit(err(err_text));
        }
        if (failed) {
            throw tool_error{failure_code, failure, out};
        }
        co_yield out;
        co_await ctx.next();
    }

    static void render_help_each(std::ostream& os) {
        os << R"EOF(Usage: prompt <prompts...> .each [SELECTOR] [flags] .prompt ... .end

Loop the body over every item of a table, code block or section and run each
iteration as its own `prompt` child. The body is a normal chain (nested `.each`
allowed) written between `.each` and its matching `.end`; the prefix before the
first dot token is only this prompt's flags and selector.

The items come from `bin/md.extract --items SELECTOR`:
  table[:col1,col2]   one item per row (fields are the column names)
  command[:program]   one item per command block
  code[:lang]         one item per fenced block
  section[:heading]   one item per section
  auto                the only table, code block or section in the context
Without SELECTOR the shape `.expect`/`.delegate` published is used, then auto.

Field placeholders, substituted in every body argument:
  {symbol} {reason} …   a table column (any item key)
  {item} {body}         the item's rendered text
  {index} {n}           the 1-based item number and the item count
  {file}                a temporary file holding the item (for `.files`)
Item data only ever reaches argv; it can never become a prompt name or `.end`.
)EOF";
        render_sink_help(os);
        os << R"EOF(
Loop options:
  -j, --jobs N            Concurrent children (default min(items, 8))
  --limit N               Only the first N items
  --stdin                 Feed each item's text to the child on stdin
  --on-item-error MODE    stop (default), skip or keep a failed item
  --timeout SEC           Per-item timeout (default 600)
  --print                 Print each substituted `prompt` command, run nothing
  --list                  List the items on stderr and keep the context
  --json                  Emit one JSON object per item (index/exit/stdout/…)
  --no-header             Do not add `## <label>` separators
  --keep-files            Keep the {file} temporary files
  --yes                   Turn policy asks into allows (never overrides a deny)

Commands inside the body (`.exec`) are pre-approved once by the parent for the
static part of the body; a dynamic command still asks when it first exists.

Examples:
  prompt .note "screen these" .expect table:symbol .chat.dseek .each table:symbol .tse {symbol} .tse.analyze .end
  prompt .files a.cpp .expect command:prompt .chat.dseek .each command:prompt .exec -- {command} .end

)EOF";
    }

    DANA_TOOL({
      .name = "each",
      .summary =
        "Loop a chain body over the rows of a table, code block or section, running each item as a child prompt in "
        "parallel.",
      .render_help_fn = &render_help_each,
      .step_fn        = &execute_each,
      .role           = chain_role::sink,
      .complete_fn    = &extract::complete_selector,
      .takes_body     = true,
      .category       = dana::tool_category::core,
    });

} // namespace dana
