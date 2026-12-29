#include "chain_runner.hpp"

#include "../agents/naming.hpp"
#include "../core/clipboard.hpp"
#include "../core/env.hpp"
#include "../core/environment.hpp"
#include "../core/fs.hpp"
#include "../core/git.hpp"
#include "../core/sanitize.hpp"
#include "../core/strings.hpp"
#include "basic_context.hpp"
#include "batch_executor.hpp"
#include "chain_session.hpp"
#include "chain_state.hpp"
#include "chaining.hpp"
#include "embed.hpp"
#include "finalize.hpp"
#include "function.hpp"
#include "history.hpp"
#include "hook_registry.hpp"
#include "invoke.hpp"
#include "prompt_file.hpp"
#include "sink.hpp"
#include "stage.hpp"
#include "step_boundary.hpp"
#include "terminal.hpp"
#include "tool_registry.hpp"
#include "wire.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <print>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        // Join two blocks with one blank line, trimming their trailing newlines first.
        std::string prepend_block(std::string_view prefix, std::string_view body) {
            while (!prefix.empty() && prefix.back() == '\n') {
                prefix.remove_suffix(1);
            }
            while (!body.empty() && body.back() == '\n') {
                body.remove_suffix(1);
            }
            if (prefix.empty()) {
                return std::string(body);
            }
            if (body.empty()) {
                return std::string(prefix);
            }
            std::string out(prefix);
            out += "\n\n";
            out.append(body);
            return out;
        }

        // Every emitted segment goes through `text::append_block`, the same rule the
        // chain context uses: trim the block on both sides, skip an empty segment, and
        // separate consecutive blocks with exactly one blank line. So stdout, the
        // clipboard and the context a sink receives all have the same shape.
        struct output_accumulator {
            std::string text;
            std::string clipboard;

            void add(std::string_view output, bool const no_clipboard) {
                dana::text::append_block(text, output);
                if (no_clipboard) {
                    return;
                }
                dana::text::append_block(clipboard, output);
            }
        };

        // Incremental stdout/clipboard emitter for sink chains. Streamed sink output
        // has already reached the terminal; it only needs to enter the clipboard and
        // affect the separator state.
        class live_block_writer;

        class output_emitter {
          public:
            output_emitter(dana::chain_output const& output, bool inner) : output_(&output), inner_(inner) {}

            void begin_block(live_block_writer* writer);
            void end_block(live_block_writer* writer);

            void write_stdout(std::string_view text) const {
                if (output_->write_stdout) {
                    output_->write_stdout(text);
                }
            }

            void write_stderr(std::string_view text) const {
                if (output_->write_stderr) {
                    output_->write_stderr(text);
                }
            }

            void emit(std::string_view output, bool no_clipboard, bool redacted) {
                output = dana::text::strip_newlines(output);
                if (output.empty()) {
                    return;
                }
                if (!first_stdout_) {
                    write_stdout("\n");
                }
                first_stdout_ = false;
                if (redacted && !stdout_legend_ && !inner_) {
                    write_stdout(dana::sanitize::kRedactionLegend);
                    write_stdout("\n");
                    stdout_legend_ = true;
                }
                write_stdout(output);
                write_stdout("\n");
                add_clipboard(output, no_clipboard, redacted);
            }

            void streamed(std::string_view output, bool no_clipboard, bool redacted) {
                if (!output.empty() && output.back() != '\n') {
                    write_stdout("\n");
                }
                output = dana::text::strip_newlines(output);
                if (output.empty()) {
                    return;
                }
                first_stdout_ = false;
                add_clipboard(output, no_clipboard, redacted);
            }

            // A normal segment's live writer already emitted its trailing newline;
            // only the clipboard and separator state remain to be updated.
            void streamed_block(std::string_view output, bool no_clipboard, bool redacted) {
                output = dana::text::strip_newlines(output);
                if (output.empty()) {
                    return;
                }
                first_stdout_ = false;
                add_clipboard(output, no_clipboard, redacted);
            }

            // Called before a streamed sink starts writing, so its live output is
            // separated from the previous segment like a captured result would be.
            void begin_stream() const {
                if (!first_stdout_) {
                    write_stdout("\n");
                }
            }

            // A normal segment's live writer hands over already-sanitised, already
            // trimmed content. The emitter owns the block separator and the redaction
            // legend so streamed output matches emit() byte for byte.
            void stream_write(std::string_view content, bool redacted) {
                if (content.empty()) {
                    return;
                }
                if (!stream_started_) {
                    if (!first_stdout_) {
                        write_stdout("\n");
                    }
                    first_stdout_   = false;
                    stream_started_ = true;
                }
                if (redacted && !stdout_legend_ && !inner_) {
                    if (stream_has_bytes_ && !stream_ends_newline_) {
                        write_stdout("\n");
                    }
                    write_stdout(dana::sanitize::kRedactionLegend);
                    write_stdout("\n");
                    stdout_legend_       = true;
                    stream_has_bytes_    = true;
                    stream_ends_newline_ = true;
                }
                write_stdout(content);
                stream_has_bytes_    = true;
                stream_ends_newline_ = content.back() == '\n';
            }

            void end_stream_block() {
                stream_started_      = false;
                stream_has_bytes_    = false;
                stream_ends_newline_ = false;
            }

            [[nodiscard]] std::string clipboard() const {
                return clipboard_;
            }

          private:
            void add_clipboard(std::string_view output, bool no_clipboard, bool redacted) {
                if (no_clipboard) {
                    return;
                }
                if (!dana::text::append_block(clipboard_, output)) {
                    return;
                }
                if (redacted && !clipboard_legend_ && !inner_) {
                    // A one-line header, so it sits directly above the first redacted
                    // block with no blank line between them.
                    clipboard_        = std::string(dana::sanitize::kRedactionLegend) + "\n" + clipboard_;
                    clipboard_legend_ = true;
                }
            }

            dana::chain_output const* output_              = nullptr;
            bool                      inner_               = false;
            live_block_writer*        active_writer_       = nullptr;
            bool                      first_stdout_        = true;
            bool                      stream_started_      = false;
            bool                      stream_has_bytes_    = false;
            bool                      stream_ends_newline_ = false;
            bool                      stdout_legend_       = false;
            bool                      clipboard_legend_    = false;
            std::string               clipboard_;
        };

        // The live writer for an ordinary (non-sink) segment: sanitises complete
        // records as they arrive, drops leading newlines, holds trailing newlines
        // until the block ends, and delegates framing/legend/clipboard to the
        // dispatcher's emitter. The final captured result still goes through the
        // normal sanitize + append_block path, so streamed and captured output agree.
        class live_block_writer {
          public:
            explicit live_block_writer(output_emitter& emitter) : m_emitter(&emitter) {
                m_emitter->begin_block(this);
            }

            void write(std::string_view chunk) {
                m_pending.append(chunk);
                process(false);
            }

            void finish() {
                process(true);
                flush_trailing_newline();
                m_emitter->end_stream_block();
                m_emitter->end_block(this);
            }

            // A continuation node (`ctx.next()`) runs the next segment before this
            // writer finishes. Flush our buffered trailing newline first so the
            // nested segment's live output starts on its own line.
            void flush_before_nested() {
                process(true);
                flush_trailing_newline();
            }

          private:
            void flush_trailing_newline() {
                if (!m_has_content) {
                    return;
                }
                // append_block strips trailing '\n' only, so a trailing '\r' is
                // content and survives before the final newline.
                while (!m_pending_newlines.empty() && m_pending_newlines.back() == '\n') {
                    m_pending_newlines.pop_back();
                }
                if (!m_pending_newlines.empty()) {
                    m_emitter->stream_write(m_pending_newlines, false);
                    m_pending_newlines.clear();
                }
                m_emitter->stream_write("\n", false);
                m_has_content = false;
            }

            void process(bool flush_all) {
                std::size_t start = 0;
                for (std::size_t i = 0; i < m_pending.size(); ++i) {
                    if (m_pending.at(i) == '\n' || m_pending.at(i) == '\r') {
                        emit_record(std::string_view(m_pending).substr(start, i - start + 1));
                        start = i + 1;
                    }
                }
                if (flush_all && start < m_pending.size()) {
                    emit_record(std::string_view(m_pending).substr(start));
                    start = m_pending.size();
                }
                m_pending.erase(0, start);
            }

            void emit_record(std::string_view record) {
                auto const clean = dana::sanitize::sanitize(record);
                m_redacted       = m_redacted || clean.redacted;
                emit_text(clean.text, clean.redacted);
            }

            void emit_text(std::string_view text, bool redacted) {
                std::size_t pos = 0;
                while (pos < text.size()) {
                    char const character = text.at(pos);
                    if (character == '\n' || character == '\r') {
                        if (m_has_content || character == '\r') {
                            m_has_content       = true;
                            m_pending_newlines += character;
                        }
                        ++pos;
                        continue;
                    }
                    std::size_t end = pos;
                    while (end < text.size() && text.at(end) != '\n' && text.at(end) != '\r') {
                        ++end;
                    }
                    m_has_content = true;
                    if (!m_pending_newlines.empty()) {
                        m_emitter->stream_write(m_pending_newlines, false);
                        m_pending_newlines.clear();
                    }
                    m_emitter->stream_write(text.substr(pos, end - pos), redacted || m_redacted);
                    pos = end;
                }
            }

            output_emitter* m_emitter;
            std::string     m_pending;
            std::string     m_pending_newlines;
            bool            m_has_content = false;
            bool            m_redacted    = false;
        };

        inline void output_emitter::begin_block(live_block_writer* writer) {
            if (active_writer_ != nullptr && active_writer_ != writer) {
                active_writer_->flush_before_nested();
            }
            active_writer_ = writer;
        }

        inline void output_emitter::end_block(live_block_writer* writer) {
            if (active_writer_ == writer) {
                active_writer_ = nullptr;
            }
        }

        dana::segment_outcome run_prompt(dana::basic_context ctx, dana::tool_descriptor const& desc) {
            dana::segment_outcome outcome;
            try {
                dana::invoke_tool(desc, ctx);
                ctx.finish_streams();
                auto clean              = dana::sanitize::sanitize(ctx.out());
                outcome.out             = std::move(clean.text);
                outcome.redacted        = clean.redacted;
                outcome.no_clipboard    = ctx.no_clipboard();
                outcome.clear           = ctx.clear_requested();
                outcome.err             = std::move(ctx.diagnostic_buffer());
                outcome.stderr_buffer   = std::move(ctx.err());
                outcome.published       = std::move(ctx.published());
                outcome.restore         = ctx.restore_snapshot();
                outcome.restore_append  = ctx.restore_append();
                outcome.silent          = ctx.silent();
                outcome.folded          = ctx.folded();
                outcome.stdout_streamed = ctx.out_streamed();
                outcome.stderr_streamed = ctx.err_streamed();
            } catch (dana::tool_error const& err) {
                ctx.finish_streams();
                auto clean              = dana::sanitize::sanitize(err.partial_output());
                outcome.out             = std::move(clean.text);
                outcome.redacted        = clean.redacted;
                outcome.no_clipboard    = err.no_clipboard();
                outcome.clear           = ctx.clear_requested();
                outcome.published       = std::move(ctx.published());
                outcome.err             = err.what();
                outcome.stderr_buffer   = std::move(ctx.err());
                outcome.folded          = ctx.folded();
                outcome.stdout_streamed = ctx.out_streamed();
                outcome.stderr_streamed = ctx.err_streamed();
                outcome.failed          = true;
                outcome.exit_code       = err.exit_code();
            }
            // Piped stdin is spent by the first executed segment, exactly as before:
            // the pipe is shared, and a segment that has already inherited it is the
            // only one that can read it.
            outcome.stdin_consumed = ctx.input().piped();
            return outcome;
        }

        bool wants_help(dana::text::string_views args) {
            return std::ranges::any_of(args, [](std::string_view arg) {
                return arg == "--help" || arg == "-h";
            });
        }

        bool invocation_wants_help(dana::prompt_invocation const& inv) {
            // `--` ends option parsing for every prompt, so a command's own `-h`
            // (e.g. `.exec -- shutdown -h now`) is an argument, not a help request.
            // This is the same universal rule the chain parser uses, so no prompt
            // name needs special-casing here.
            auto args = dana::text::string_views(inv.args);
            if (auto const it = std::ranges::find(args, std::string_view{"--"}); it != args.end()) {
                args = args.first(static_cast<std::size_t>(it - args.begin()));
            }
            return wants_help(args);
        }

        dana::segment_outcome render_help_result(dana::tool_descriptor const& desc) {
            dana::segment_outcome outcome;
            auto                  clean = dana::sanitize::sanitize(desc.render_help_fn().view());
            outcome.out                 = std::move(clean.text);
            outcome.redacted            = clean.redacted;
            return outcome;
        }

        // The history recorder wants owned strings: argv is a span of C strings, and
        // the store outlives this call.
        std::vector<std::string> argv_strings(std::span<char const* const> argv) {
            std::vector<std::string> out;
            out.reserve(argv.size());
            for (char const* arg : argv) {
                out.emplace_back(arg == nullptr ? "" : arg);
            }
            return out;
        }

        std::filesystem::path current_directory() {
            std::error_code ec;
            auto const      path = std::filesystem::current_path(ec);
            return ec ? std::filesystem::path{} : path;
        }

        // What the dispatcher knows about one chain position: its descriptor and the
        // arguments the prompt actually sees (a sink's shared flags are stripped).
        struct segment {
            dana::tool_descriptor const*  desc = nullptr;
            std::string_view              name;
            std::vector<std::string_view> args;
            dana::text::string_views      body;
        };

        // A batch containing a file source, a file-filter step or a prompt that reads
        // a fact an earlier segment publishes must run in argv order: each file prompt
        // publishes the files it emitted (`keys::files`) and a later one skips them,
        // `.files.only`/`.files.exclude`/`.files.scope` publish the filter a later
        // file prompt reads, and a modifier-only `.symbol` continues the previous `.symbol`
        // symbol list (`keys::symbol_names`). Other batches keep the parallel path.
        bool any_sequential(std::span<segment const> segs) {
            return std::ranges::any_of(segs, [](segment const& seg) {
                return seg.desc->files != dana::file_effect::none || seg.desc->sequential;
            });
        }

        // `.files.only`/`.files.exclude`/`.files.scope` set chain-wide state, so they
        // run before the other segments of their batch regardless of argv position: a
        // filter written after a file prompt still applies to it. Filter steps emit
        // nothing, so the reorder does not change the output; results stay indexed by
        // argv position.
        std::vector<std::size_t> batch_execution_order(std::span<segment const>                 segs,
                                                       std::span<dana::prompt_invocation const> invs) {
            auto const is_filter = [&](std::size_t k) {
                return segs.at(k).desc->files == dana::file_effect::filters && !invocation_wants_help(invs.at(k));
            };
            std::vector<std::size_t> order;
            order.reserve(segs.size());
            for (std::size_t k = 0; k < segs.size(); ++k) {
                if (is_filter(k)) {
                    order.push_back(k);
                }
            }
            for (std::size_t k = 0; k < segs.size(); ++k) {
                if (!is_filter(k)) {
                    order.push_back(k);
                }
            }
            return order;
        }

        // Run every segment of one batch concurrently through the batch executor
        // seam. Production uses the fork executor; tests can substitute the inline
        // executor without changing dispatcher ordering or merge rules.
        std::vector<dana::segment_outcome> run_parallel(
          std::span<segment const>                                  segs,
          std::function<dana::basic_context(segment const&)> const& make_context) {
            std::vector<dana::batch_job> jobs;
            jobs.reserve(segs.size());
            for (auto const& seg : segs) {
                dana::batch_job job;
                job.name = seg.name;
                if (wants_help(seg.args)) {
                    job.has_precomputed = true;
                    job.precomputed     = render_help_result(*seg.desc);
                } else {
                    job.run = [&] {
                        return run_prompt(make_context(seg), *seg.desc);
                    };
                }
                jobs.push_back(std::move(job));
            }
            return dana::default_batch_executor().run(jobs);
        }

        dana::chain_run_result run_chain_impl(dana::chain_request request) {
            dana::chain_scope        local_scope;
            dana::chain_scope* const scope         = request.scope != nullptr ? request.scope : &local_scope;
            bool const               inner         = scope->inner;
            bool const               cli_top_level = request.scope == nullptr;
            auto const               terminal_id   = dana::terminal::current();
            auto const               run_cwd       = current_directory();

            // A standalone `prompt ...` invocation has no long-lived session to
            // carry the last actor/answer, so continue the one this terminal left
            // behind. The accumulated context stays in the store for a TUI session
            // to pick up; a CLI chain starts from its own stdin/notes so a new
            // actor in the same command does not inherit stale context.
            if (cli_top_level) {
                if (auto const stored = dana::chain_session::load(terminal_id, run_cwd)) {
                    if (scope->reply_actor.empty()) {
                        scope->reply_actor = stored->actor;
                    }
                    if (scope->reply_answer.empty()) {
                        scope->reply_answer = stored->answer;
                    }
                }
            }

            if (!request.output.write_stdout) {
                request.output.write_stdout = [](std::string_view text) {
                    std::cout.write(text.data(), static_cast<std::streamsize>(text.size()));
                    std::cout.flush();
                };
            }
            if (!request.output.write_stderr) {
                request.output.write_stderr = [](std::string_view text) {
                    std::cerr.write(text.data(), static_cast<std::streamsize>(text.size()));
                    std::cerr.flush();
                };
            }
            if (!request.output.copy_clipboard) {
                request.output.copy_clipboard = [](std::string_view text) {
                    dana::clipboard::copy(text);
                };
            }
            auto const write_stderr = [&](std::string_view text) {
                request.output.write_stderr(text);
            };

            // Initialize clipboard
            if (!inner) {
                dana::clipboard::init();
            }

            // The process-wide environment: built once, never written again.
            dana::environment env = dana::make_environment();

            // Read stdin if available: anything that is not a terminal counts as a
            // pipe, so an empty pipe still yields (empty) piped stdin.
            dana::stdin_source stdin;
            if (request.has_stdin) {
                stdin.load(std::move(request.stdin_text));
            }

            // Prompt files: a `*.prompt` token is replaced, in place, by the tokens the
            // file holds, so chain parsing, sinks, `.each` bodies and the history store
            // below only ever see an ordinary argv (see sdk/prompt_file.hpp).
            std::vector<std::string> raw_argv;
            raw_argv.reserve(request.tokens.size() + 1);
            raw_argv.push_back(request.program);
            raw_argv.insert(raw_argv.end(), request.tokens.begin(), request.tokens.end());
            std::vector<std::string_view> raw_views;
            raw_views.reserve(raw_argv.size());
            for (auto const& token : raw_argv) {
                raw_views.push_back(token);
            }
            dana::expanded_argv expanded =
              dana::expand_prompt_files(raw_views, env.git_root, request.expand_prompt_files);
            if (!expanded.error.empty()) {
                write_stderr(expanded.error);
                write_stderr("\n");
                return dana::chain_run_result{
                  .exit_code       = 2,
                  .effective_facts = {},
                  .incomplete      = false,
                  .cancelled       = false,
                };
            }

            // Functions: a `.func NAME(params) … .end` block defines a named,
            // parameterized chain template and `.name` calls it (see sdk/function.hpp).
            // They expand to ordinary tokens after prompt files and before chain
            // parsing, so sinks, `.each` bodies and the history store below only ever
            // see a normal argv.
            dana::function_table functions;
            if (std::string function_error; !dana::load_function_files(functions, env.git_root, function_error)) {
                write_stderr(function_error);
                write_stderr("\n");
                return dana::chain_run_result{
                  .exit_code       = 2,
                  .effective_facts = {},
                  .incomplete      = false,
                  .cancelled       = false,
                };
            }
            expanded = dana::expand_functions(expanded.storage, functions, true);
            if (!expanded.error.empty()) {
                write_stderr(expanded.error);
                write_stderr("\n");
                return dana::chain_run_result{
                  .exit_code       = 2,
                  .effective_facts = {},
                  .incomplete      = false,
                  .cancelled       = false,
                };
            }
            std::vector<char const*> const     argv_pointers = expanded.argv();
            std::span<char const* const> const argv_span(argv_pointers.data(), argv_pointers.size());
            dana::facts const                  inherited_facts = request.inherited_facts;

            // Parse chained prompts
            auto chain = dana::parse_chain(argv_span, dana::all_tools());
            if (!chain.error.empty()) {
                write_stderr(chain.error);
                write_stderr("\n");
                return dana::chain_run_result{
                  .exit_code       = 2,
                  .effective_facts = {},
                  .incomplete      = false,
                  .cancelled       = false,
                };
            }

            // If no prompts found, default to "auto"
            if (chain.invocations.empty()) {
                chain.invocations.push_back(dana::prompt_invocation{.name = "auto", .args = {}, .body = {}});
            }

            std::size_t const    count = chain.invocations.size();
            std::vector<segment> segments(count);

            // The dispatcher owns the common sink flags: parse them once, before any
            // batch runs, and hand the sink only the remaining arguments. This also
            // makes --show-context known before the first segment is emitted.
            std::vector<std::optional<dana::sink_args>> sink_args(count);
            bool                                        has_sink     = false;
            bool                                        show_context = false;
            for (std::size_t i = 0; i < count; ++i) {
                auto const& inv  = chain.invocations.at(i);
                auto const* desc = dana::find_tool(inv.name);
                if (desc == nullptr) {
                    write_stderr(std::format("prompt: prompt '{}' not found\n", inv.name));
                    return dana::chain_run_result{
                      .exit_code       = 3,
                      .effective_facts = {},
                      .incomplete      = false,
                      .cancelled       = false,
                    };
                }
                segments.at(i).desc = desc;
                segments.at(i).name = inv.name;
                segments.at(i).args = inv.args;
                segments.at(i).body = inv.body;

                if (desc->role != dana::chain_role::sink) {
                    continue;
                }
                has_sink    = true;
                auto parsed = dana::parse_sink_args(inv.args);
                if (!parsed.error.empty()) {
                    write_stderr(std::format("prompt {}: {}", inv.name, parsed.error));
                    return dana::chain_run_result{
                      .exit_code       = 2,
                      .effective_facts = {},
                      .incomplete      = false,
                      .cancelled       = false,
                    };
                }
                show_context        = show_context || parsed.options.show_context;
                segments.at(i).args = parsed.rest;
                sink_args.at(i)     = std::move(parsed);
            }

            auto const plan = dana::plan_chain(chain, dana::all_tools());
            if (!plan.error.empty()) {
                write_stderr(std::format("prompt: {}\n", plan.error));
                return dana::chain_run_result{
                  .exit_code       = 2,
                  .effective_facts = {},
                  .incomplete      = false,
                  .cancelled       = false,
                };
            }

            // A sink asking for help is a terminal help request, not an AI call with
            // the help text as context.
            for (std::size_t i = 0; i < count; ++i) {
                if (
                  segments.at(i).desc->role == dana::chain_role::sink && invocation_wants_help(chain.invocations.at(i)))
                {
                    auto const outcome = render_help_result(*segments.at(i).desc);
                    request.output.write_stdout(outcome.out);
                    if (!inner && !outcome.out.empty()) {
                        request.output.copy_clipboard(outcome.out);
                    }
                    return dana::chain_run_result{
                      .exit_code       = 0,
                      .effective_facts = {},
                      .incomplete      = false,
                      .cancelled       = false,
                    };
                }
            }

            // The history store: one append-only record of this invocation. It stays
            // dormant until the first recordable segment, so help requests and the
            // `.history*` family never create a run of their own. Every write is best
            // effort: an unwritable store can never fail a prompt run.
            dana::recorder history{
              dana::recorder::info{
                                   .argv       = argv_strings(argv_span),
                                   .cwd        = run_cwd,
                                   .git_root   = env.git_root,
                                   .terminal   = terminal_id,
                                   .tty        = ::isatty(STDOUT_FILENO) != 0,
                                   .inner      = inner,
                                   .parent     = scope->history_parent,
                                   .session_id = scope->session_id,
                                   }
            };

            // `.history.purge` protects the run that is being written right now.
            if (history.enabled() && !history.id().empty()) {
                scope->history_current = history.id();
            }

            auto record_segment =
              [&](std::size_t                  i,
                  dana::segment_outcome const& outcome,
                  std::string_view             merge,
                  std::string_view             status,
                  bool                         emitted,
                  std::string_view             input = {}) {
                  if (!segments.at(i).desc->record) {
                      return;
                  }
                  auto const& inv = chain.invocations.at(i);
                  history.segment(
                    dana::stored_segment{
                      .index          = i + 1,
                      .name           = std::string(inv.name),
                      .role           = segments.at(i).desc->role == dana::chain_role::sink ? "sink" : "prompt",
                      .args           = std::vector<std::string>(inv.args.begin(), inv.args.end()),
                      .body           = std::vector<std::string>(inv.body.begin(), inv.body.end()),
                      .merge          = std::string(merge),
                      .status         = std::string(status),
                      .text           = outcome.out,
                      .input          = {},
                      .emitted        = emitted,
                      .redacted       = outcome.redacted,
                      .original_bytes = 0,
                    },
                    input);
              };

            // Track the last `.ai.*`/`.chat.*` actor and its answer as the chain
            // runs, so an in-chain `.reply` (and the state persisted below) sees
            // the segment that just finished instead of only the session seed.
            auto update_reply_scope = [&](std::string_view name, dana::segment_outcome const& outcome) {
                if (outcome.failed) {
                    return;
                }
                bool const is_reply = name == "reply" || name == "ai.reply" || name == "chat.reply";
                bool const is_agent = dana::agents::is_agent_prompt_name(name);
                if (!is_agent && !is_reply) {
                    return;
                }
                if (is_reply) {
                    if (scope->reply_actor.empty()) {
                        scope->reply_actor = std::string(name);
                    }
                } else {
                    scope->reply_actor = std::string(name);
                }
                scope->reply_answer = outcome.out;
            };

            // Cheap declarations run in this (parent) process before any batch forks,
            // so parallel siblings can agree on argv-derived identity. A failing
            // declaration is a hint, not an error: the segment falls back to its own
            // arguments at execute time.
            dana::facts declared;
            for (std::size_t i = 0; i < count; ++i) {
                if (segments.at(i).desc->declare == nullptr || invocation_wants_help(chain.invocations.at(i))) {
                    continue;
                }
                dana::facts local;
                try {
                    dana::declaration declaration{
                      .args      = segments.at(i).args,
                      .env_      = &env,
                      .prior_    = &declared,
                      .declared_ = &local,
                    };
                    segments.at(i).desc->declare(declaration);
                } catch (dana::tool_error const&) { // NOLINT(bugprone-empty-catch) — best effort
                }
                declared.merge(local, false);
            }

            auto merge_prior = [&](dana::facts const& artifacts) {
                dana::facts prior = artifacts;
                prior.merge(declared, false);
                // Inherited facts are the weakest: this chain's declarations and
                // artifacts both win, so an explicit argument always overrides state
                // carried over from an earlier TUI submission.
                prior.merge(inherited_facts, false);
                return prior;
            };
            auto const prior_for_batch = [&] {
                return merge_prior({});
            };
            dana::facts final_facts;
            auto const  write_chain_facts = [&](dana::facts const& artifacts) {
                final_facts = merge_prior(artifacts);
            };

            // The turn's facts delta: what this invocation changed relative to the facts
            // it inherited, so the session can replay the timeline without storing a
            // full snapshot per turn.
            auto const facts_delta_json = [&](dana::facts const& artifacts) {
                dana::facts const     effective = merge_prior(artifacts);
                nlohmann::json        set       = nlohmann::json::object();
                std::set<std::string> present;
                for (auto const& item : effective.entries()) {
                    std::string const key(dana::to_string(item.key));
                    if (key.empty()) {
                        continue;
                    }
                    present.insert(key);
                    auto const before = inherited_facts.get(item.key);
                    if (!before || *before != item.value) {
                        set[key] = item.value;
                    }
                }
                nlohmann::json unset = nlohmann::json::array();
                for (auto const& item : inherited_facts.entries()) {
                    std::string const key(dana::to_string(item.key));
                    if (!key.empty() && !present.contains(key)) {
                        unset.push_back(key);
                    }
                }
                nlohmann::json delta;
                delta["set"]   = std::move(set);
                delta["unset"] = std::move(unset);
                return delta.dump();
            };

            // One helper builds the per-invocation context, so preflights, parallel
            // children and sequential segments all see exactly the same shape.
            auto make_context =
              [&](std::string_view           name,
                  dana::text::string_views   args,
                  dana::text::string_views   body,
                  dana::facts const&         prior,
                  std::size_t                index,
                  std::string_view           text        = {},
                  dana::chain_state*         chain_state = nullptr,
                  std::optional<std::size_t> head        = std::nullopt,
                  dana::stream_config        stream      = {},
                  dana::invocation_options   options     = {}) {
                  options.scope  = scope;
                  options.cancel = scope->cancel;
                  dana::basic_context ctx(
                    name,
                    args,
                    prior,
                    env,
                    stdin,
                    text,
                    index,
                    body,
                    chain_state,
                    head,
                    dana::access::all,
                    false,
                    options);
                  ctx.set_stream(std::move(stream));
                  return ctx;
              };

            // The post-chain hooks (`.commit +apply` commits here). Build the target
            // list once; `runtime/finalize` runs each hook once, in argv order, on both
            // the no-sink and sink paths.
            std::vector<dana::finalize_target> finalize_targets;
            for (std::size_t i = 0; i < count; ++i) {
                if (segments.at(i).desc->finalize != nullptr && !invocation_wants_help(chain.invocations.at(i))) {
                    finalize_targets.push_back(dana::finalize_target{
                      .desc = segments.at(i).desc,
                      .args = segments.at(i).args,
                    });
                }
            }

            // Descriptor preflights run after chain/sink parsing but before any prompt
            // executes. A sink such as `.save` uses this to create and check its
            // destination directory without doing the expensive work first.
            for (std::size_t i = 0; i < count; ++i) {
                if (segments.at(i).desc->preflight == nullptr || invocation_wants_help(chain.invocations.at(i))) {
                    continue;
                }

                auto const prior = prior_for_batch();
                try {
                    auto ctx =
                      make_context(chain.invocations.at(i).name, segments.at(i).args, segments.at(i).body, prior, i);
                    dana::dynamic_scope const active_scope{ctx};
                    segments.at(i).desc->preflight();
                } catch (dana::tool_error const& err) {
                    if (!err.partial_output().empty()) {
                        request.output.write_stdout(err.partial_output());
                    }
                    write_stderr(err.what());
                    return dana::chain_run_result{
                      .exit_code       = err.exit_code(),
                      .effective_facts = {},
                      .incomplete      = false,
                      .cancelled       = false,
                    };
                }
            }

            output_emitter emitter{request.output, inner};
            int            exit_code = 0;
            bool           cancelled = false;

            auto const persist_terminal_state = [&](std::string_view context, bool incomplete) {
                if (inner || exit_code != 0 || cancelled || incomplete) {
                    return;
                }
                dana::chain_session::state stored;
                if (auto const existing = dana::chain_session::load(terminal_id, run_cwd)) {
                    stored.session_id = existing->session_id;
                }
                if (!scope->session_id.empty()) {
                    stored.session_id = scope->session_id;
                } else if (history.active()) {
                    // A standalone run's session id is the recorder's id; only
                    // replace the terminal's current session when this run
                    // actually opened one (a `.session.*` command does not).
                    stored.session_id = std::string(history.id());
                }
                stored.actor   = scope->reply_actor;
                stored.answer  = std::string(dana::text::strip_newlines(scope->reply_answer));
                stored.context = std::string(dana::text::strip_newlines(context));
                dana::chain_session::save(terminal_id, run_cwd, stored);
            };


            auto report_result = [&](dana::segment_outcome const& outcome) {
                if (!outcome.err.empty()) {
                    write_stderr(outcome.err);
                }
                if (!outcome.stderr_streamed && !outcome.stderr_buffer.empty()) {
                    write_stderr(outcome.stderr_buffer);
                }
            };
            auto report_folded = [&](dana::segment_outcome const& outcome) {
                if (!inner && outcome.folded) {
                    scope->emit_progress(dana::output_folded_event{true});
                }
            };

            if (!has_sink) {
                std::vector<dana::segment_outcome> outcomes(count);

                // Piped stdin is shared with a spend-once rule, so keep that case
                // sequential. Without piped stdin the segments are independent and run
                // in parallel — unless one of them emits files, which needs argv order.
                bool const parallel = count > 1 && !stdin.available() && !any_sequential(segments);
                if (parallel) {
                    auto declarations = prior_for_batch();
                    outcomes          = run_parallel(segments, [&](segment const& seg) {
                        return make_context(seg.name, seg.args, seg.body, declarations, 0);
                    });
                } else {
                    // Sequential: each segment sees the facts the finished ones
                    // published (last writer wins), exactly like the sink path. Filter
                    // steps run first so they apply to the whole batch. Each segment is
                    // emitted as it finishes, so a streaming tool's live bytes stay in
                    // chain order.
                    dana::facts                               artifacts;
                    std::vector<dana::tool_descriptor const*> plan_descs(count, nullptr);
                    for (std::size_t i = 0; i < count; ++i) {
                        plan_descs[i] = segments.at(i).desc;
                    }
                    std::vector<bool>  executed(count, false);
                    dana::chain_cursor cursor;
                    cursor.plan = plan_descs;
                    cursor.end  = count;
                    std::function<void(std::size_t)> run_one;
                    cursor.run_step = [&](std::size_t const i) {
                        run_one(i);
                    };
                    run_one = [&](std::size_t const i) {
                        if (i >= count || executed[i] || cancelled) {
                            return;
                        }
                        if (scope->is_cancelled()) {
                            cancelled = true;
                            return;
                        }
                        executed[i]     = true;
                        cursor.index    = std::max(cursor.index, i + 1);
                        auto const& inv = chain.invocations.at(i);
                        if (invocation_wants_help(inv)) {
                            outcomes.at(i) = render_help_result(*segments.at(i).desc);
                        } else {
                            auto const          prior = merge_prior(artifacts);
                            live_block_writer   writer(emitter);
                            dana::stream_config stream;
                            stream.stream_stdout = true;
                            stream.stdout_writer = [&writer](std::string_view chunk) {
                                writer.write(chunk);
                            };
                            stream.finish_stdout = [&writer] {
                                writer.finish();
                            };
                            cursor.body_plan = chain.invocations.at(i).body_invocations;
                            std::vector<dana::tool_descriptor const*> body_descs;
                            body_descs.reserve(cursor.body_plan.size());
                            for (auto const& body_inv : cursor.body_plan) {
                                body_descs.push_back(dana::find_tool(body_inv.name));
                            }
                            cursor.body_descs = body_descs;
                            cursor.body_index = 0;
                            cursor.body_end   = cursor.body_plan.size();
                            outcomes.at(i)    = run_prompt(
                              make_context(
                                inv.name,
                                segments.at(i).args,
                                segments.at(i).body,
                                prior,
                                i,
                                {},
                                nullptr,
                                std::nullopt,
                                std::move(stream),
                                dana::invocation_options{.cursor = &cursor}),
                              *segments.at(i).desc);
                            cursor.body_plan = {};
                        }
                        auto const& outcome = outcomes.at(i);
                        update_reply_scope(inv.name, outcome);
                        report_result(outcome);
                        report_folded(outcome);
                        if (outcome.stdout_streamed) {
                            emitter.streamed_block(outcome.out, outcome.no_clipboard, outcome.redacted);
                        } else {
                            emitter.emit(outcome.out, outcome.no_clipboard, outcome.redacted);
                        }
                        if (!outcome.failed) {
                            artifacts.merge(outcome.published, true);
                        }
                        if (outcome.stdin_consumed) {
                            stdin.spend();
                        }
                        if (outcome.failed && exit_code == 0) {
                            exit_code = outcome.exit_code;
                        }
                    };
                    for (std::size_t const i : batch_execution_order(segments, chain.invocations)) {
                        run_one(i);
                    }
                }

                // Parallel outcomes are accumulated in command-line order regardless of
                // which segment finished first.
                output_accumulator accumulator;
                bool               redacted = false;
                if (parallel) {
                    for (std::size_t i = 0; i < outcomes.size(); ++i) {
                        auto const& outcome = outcomes.at(i);
                        update_reply_scope(segments.at(i).name, outcome);
                        redacted = redacted || outcome.redacted;
                        accumulator.add(outcome.out, outcome.no_clipboard);
                        report_result(outcome);
                        report_folded(outcome);
                        if (outcome.failed && exit_code == 0) {
                            exit_code = outcome.exit_code;
                        }
                    }
                }
                // NOLINTNEXTLINE(modernize-loop-convert) — record_segment needs the index.
                for (std::size_t i = 0; i < outcomes.size(); ++i) {
                    auto const& outcome = outcomes.at(i);
                    record_segment(i, outcome, "append", outcome.failed ? "failed" : "ok", true);
                }

                // A no-sink chain still runs the post-chain hooks, with the artifacts the
                // successful segments published (there is no sink answer or chain text).
                dana::facts final_known;
                for (auto const& outcome : outcomes) {
                    if (!outcome.failed) {
                        final_known.merge(outcome.published, true);
                    }
                }
                write_chain_facts(final_known);
                if (int const hook_code = dana::run_finalizers(finalize_targets, env, final_known, {}, false);
                    hook_code != 0 && exit_code == 0)
                {
                    exit_code = hook_code;
                }

                if (parallel) {
                    std::string final_output = std::move(accumulator.text);
                    if (redacted && !final_output.empty() && !inner) {
                        final_output = std::string(dana::sanitize::kRedactionLegend) + "\n" + final_output;
                    }
                    request.output.write_stdout(final_output);

                    std::string clip = std::move(accumulator.clipboard);
                    if (redacted && !clip.empty() && !inner) {
                        clip = std::string(dana::sanitize::kRedactionLegend) + "\n" + clip;
                    }
                    if (!inner && !clip.empty()) {
                        request.output.copy_clipboard(clip);
                    }
                } else {
                    auto const clip = emitter.clipboard();
                    if (!inner && !clip.empty()) {
                        request.output.copy_clipboard(clip);
                    }
                }

                history.set_facts(facts_delta_json(final_known));
                history.finish(exit_code, false);
                std::string final_context;
                for (auto const& outcome : outcomes) {
                    if (!outcome.failed) {
                        dana::text::append_block(final_context, outcome.out);
                    }
                }
                persist_terminal_state(final_context, false);
                dana::run_exit_hooks(dana::exit_info{
                  .env        = &env,
                  .known      = &final_known,
                  .text       = {},
                  .incomplete = false,
                  .exit_code  = exit_code,
                });
                return dana::chain_run_result{
                  .exit_code       = exit_code,
                  .effective_facts = std::move(final_facts),
                  .incomplete      = false,
                  .cancelled       = cancelled,
                };
            }

            // Sink chain: ordinary prompts run in batches; a sink is a barrier whose
            // answer becomes the context later prompts and sinks see.
            dana::chain_state   state;
            bool                stdin_pending = stdin.piped();
            dana::step_boundary boundary(state, stdin_pending);

            // An append-context sink (`.cpp.core`) adds to the context instead of
            // replacing it, so the normal prompts feeding it are part of the visible
            // result. Emit them too; a replacing sink (`.ai`) still owns the output.
            auto const run_appends_context = [&](std::size_t run_index) {
                auto const& run = plan.runs.at(run_index);
                for (std::size_t i = run.begin; i < run.end; ++i) {
                    if (segments.at(i).desc->append_context) {
                        return true;
                    }
                }
                return false;
            };

            std::vector<dana::tool_descriptor const*> sink_plan_descs(count, nullptr);
            for (std::size_t i = 0; i < count; ++i) {
                sink_plan_descs[i] = segments.at(i).desc;
            }
            dana::chain_cursor sink_cursor;
            sink_cursor.plan = sink_plan_descs;
            sink_cursor.end  = count;

            auto const run_normal_batch = [&](std::size_t run_index, dana::chain_run const& run) {
                std::string batch_context = state.text;
                if (state.redacted && !batch_context.empty() && !inner) {
                    batch_context = prepend_block(dana::sanitize::kRedactionLegend, batch_context);
                }
                auto declarations = merge_prior(state.known);

                std::size_t const                  size = run.end - run.begin;
                std::vector<dana::segment_outcome> batch(size);
                auto const run_segments = std::span<segment const>(segments).subspan(run.begin, size);
                bool const parallel     = size > 1 && !stdin.available() && !any_sequential(run_segments);
                bool const emit_sources =
                  show_context || run_index + 1 == plan.runs.size() ||
                  (run_index + 1 < plan.runs.size() && plan.runs.at(run_index + 1).sink &&
                   run_appends_context(run_index + 1));
                bool const emitted_during_run = !parallel && emit_sources;
                if (parallel) {
                    batch = run_parallel(run_segments, [&](segment const& seg) {
                        return make_context(seg.name, seg.args, seg.body, declarations, 0, batch_context);
                    });
                } else {
                    // Sequential segments see the facts the finished ones published (last
                    // writer wins), so a file prompt can skip what an earlier one emitted.
                    // Seed with the facts earlier batches left in `state.known`, so the
                    // first segment of this batch still sees them (the parallel path
                    // passes `declarations`, which is the same base). Filter steps run
                    // first so they apply to the whole batch.
                    dana::facts        artifacts = state.known;
                    std::vector<bool>  run_done(size, false);
                    dana::chain_cursor normal_cursor;
                    normal_cursor.plan = sink_plan_descs;
                    normal_cursor.end  = count;
                    std::function<void(std::size_t)> run_k;
                    normal_cursor.run_step = [&](std::size_t const global_i) {
                        if (global_i >= run.begin && global_i < run.end) {
                            run_k(global_i - run.begin);
                        }
                    };
                    run_k = [&](std::size_t const k) {
                        if (k >= size || run_done[k] || cancelled) {
                            return;
                        }
                        if (scope->is_cancelled()) {
                            cancelled = true;
                            return;
                        }
                        run_done[k]         = true;
                        std::size_t const i = run.begin + k;
                        normal_cursor.index = std::max(normal_cursor.index, i + 1);
                        auto const& inv     = chain.invocations.at(i);
                        if (invocation_wants_help(inv)) {
                            batch.at(k) = render_help_result(*segments.at(i).desc);
                        } else {
                            dana::facts const effective = merge_prior(artifacts);
                            normal_cursor.body_plan     = chain.invocations.at(i).body_invocations;
                            std::vector<dana::tool_descriptor const*> body_descs;
                            body_descs.reserve(normal_cursor.body_plan.size());
                            for (auto const& body_inv : normal_cursor.body_plan) {
                                body_descs.push_back(dana::find_tool(body_inv.name));
                            }
                            normal_cursor.body_descs = body_descs;
                            normal_cursor.body_index = 0;
                            normal_cursor.body_end   = normal_cursor.body_plan.size();
                            if (emit_sources) {
                                live_block_writer   writer(emitter);
                                dana::stream_config stream;
                                stream.stream_stdout = true;
                                stream.stdout_writer = [&writer](std::string_view chunk) {
                                    writer.write(chunk);
                                };
                                stream.finish_stdout = [&writer] {
                                    writer.finish();
                                };
                                batch.at(k) = run_prompt(
                                  make_context(
                                    segments.at(i).name,
                                    segments.at(i).args,
                                    segments.at(i).body,
                                    effective,
                                    i,
                                    batch_context,
                                    nullptr,
                                    std::nullopt,
                                    std::move(stream),
                                    dana::invocation_options{.cursor = &normal_cursor}),
                                  *segments.at(i).desc);
                            } else {
                                batch.at(k) = run_prompt(
                                  make_context(
                                    segments.at(i).name,
                                    segments.at(i).args,
                                    segments.at(i).body,
                                    effective,
                                    i,
                                    batch_context,
                                    nullptr,
                                    std::nullopt,
                                    {},
                                    dana::invocation_options{.cursor = &normal_cursor}),
                                  *segments.at(i).desc);
                            }
                            normal_cursor.body_plan = {};
                        }
                        update_reply_scope(segments.at(i).name, batch.at(k));
                        if (emitted_during_run) {
                            auto const& outcome = batch.at(k);
                            report_result(outcome);
                            report_folded(outcome);
                            if (outcome.stdout_streamed) {
                                emitter.streamed_block(outcome.out, outcome.no_clipboard, outcome.redacted);
                            } else {
                                emitter.emit(outcome.out, outcome.no_clipboard, outcome.redacted);
                            }
                        }
                        if (!batch.at(k).failed) {
                            artifacts.merge(batch.at(k).published, true);
                        }
                        if (batch.at(k).stdin_consumed) {
                            stdin_pending = false;
                            stdin.spend();
                        }
                    };
                    for (std::size_t const k : batch_execution_order(
                           run_segments,
                           std::span<dana::prompt_invocation const>(chain.invocations).subspan(run.begin, size)))
                    {
                        run_k(k);
                    }
                }

                for (std::size_t k = 0; k < batch.size(); ++k) {
                    std::size_t const i       = run.begin + k;
                    auto const&       outcome = batch.at(k);
                    if (parallel) {
                        update_reply_scope(segments.at(i).name, outcome);
                    }
                    if (!emitted_during_run) {
                        report_result(outcome);
                    }
                    if (!outcome.failed) {
                        state.known.merge(outcome.published, true);
                    }
                    if (outcome.failed) {
                        state.incomplete = true;
                        if (exit_code == 0) {
                            exit_code = outcome.exit_code;
                        }
                    }
                    if (outcome.stdin_consumed) {
                        stdin_pending = false;
                        stdin.spend();
                    }
                    append(state, outcome.out, outcome.redacted);
                    if (emit_sources && !emitted_during_run) {
                        emitter.emit(outcome.out, outcome.no_clipboard, outcome.redacted);
                        report_folded(outcome);
                    }
                    record_segment(i, outcome, "append", outcome.failed ? "failed" : "ok", emit_sources);
                }
            };

            auto const current_input = [&](std::size_t i) {
                dana::step_input step_request{
                  .stdin_text    = stdin.text(),
                  .stdin_pending = stdin_pending,
                  .keeps_stdin   = segments.at(i).desc->keeps_stdin,
                  .stream_output = segments.at(i).desc->stream_output,
                  .inner_process = inner,
                  .options       = sink_args.at(i)->options,
                };
                bool const had_pending = stdin_pending;
                auto       input       = boundary.materialize_input(step_request);
                if (had_pending && !stdin_pending) {
                    stdin.spend();
                }
                return input;
            };

            auto const run_sink = [&](std::size_t i, std::string_view input, bool stream) {
                auto const          declarations = merge_prior(state.known);
                dana::stream_config stream_config;
                stream_config.stdout_writer = [&request](std::string_view chunk) {
                    request.output.write_stdout(chunk);
                };
                stream_config.stderr_writer = [&request](std::string_view chunk) {
                    request.output.write_stderr(chunk);
                };
                stream_config.stream_stdout = stream;
                stream_config.stream_stderr = stream;
                sink_cursor.body_plan       = chain.invocations.at(i).body_invocations;
                std::vector<dana::tool_descriptor const*> body_descs;
                body_descs.reserve(sink_cursor.body_plan.size());
                for (auto const& body_inv : sink_cursor.body_plan) {
                    body_descs.push_back(dana::find_tool(body_inv.name));
                }
                sink_cursor.body_descs = body_descs;
                sink_cursor.body_index = 0;
                sink_cursor.body_end   = sink_cursor.body_plan.size();
                auto outcome           = run_prompt(
                  make_context(
                    segments.at(i).name,
                    segments.at(i).args,
                    segments.at(i).body,
                    declarations,
                    i,
                    input,
                    &state,
                    sink_args.at(i)->options.head_lines,
                    std::move(stream_config),
                    dana::invocation_options{
                      .chain      = &state,
                      .cursor     = &sink_cursor,
                      .head_lines = sink_args.at(i)->options.head_lines,
                    }),
                  *segments.at(i).desc);
                sink_cursor.body_plan = {};
                return outcome;
            };

            auto const emit_sink = [&](dana::segment_outcome const& outcome) {
                if (outcome.silent) {
                    return;
                }
                if (outcome.stdout_streamed) {
                    emitter.streamed(outcome.out, outcome.no_clipboard, outcome.redacted);
                } else {
                    emitter.emit(outcome.out, outcome.no_clipboard, outcome.redacted);
                }
            };

            auto const update_from_sink =
              [&](std::size_t i, dana::segment_outcome const& outcome, std::string_view& merge) {
                  auto const& opts           = sink_args.at(i)->options;
                  bool const  append_context = opts.with_context || segments.at(i).desc->append_context;
                  auto const  update         = boundary.apply(outcome, opts, append_context);
                  merge                      = update.merge;
                  return update.abort;
              };

            // A sink that is never invoked cannot explain itself: when the source batch
            // failed and the chain policy stops it, say which sink did not run — so
            // `.save` (and every other sink) never "does nothing" silently.
            auto const note_skipped_sink = [&](std::size_t i, dana::sink_failure policy) {
                std::string_view name = segments.at(i).desc->name;
                if (policy == dana::sink_failure::abort) {
                    write_stderr(std::format(
                      "prompt: .{} not run: an earlier prompt failed; pass --on-error continue to run it anyway\n",
                      name));
                } else {
                    write_stderr(
                      std::format("prompt: .{} skipped: an earlier prompt failed (--on-error skip)\n", name));
                }
            };

            bool chain_aborted = false;
            // A sink the policy never ran still needs a record entry; this is the
            // outcome it would have had (empty, complete, no output).
            dana::segment_outcome const      skipped_outcome{};
            std::vector<bool>                sink_done(count, false);
            std::function<bool(std::size_t)> run_sink_once;
            sink_cursor.run_step = [&](std::size_t const i) {
                run_sink_once(i);
            };
            run_sink_once = [&](std::size_t const i) -> bool {
                if (i >= count || sink_done.at(i) || segments.at(i).desc->role != dana::chain_role::sink) {
                    return false;
                }
                if (scope->is_cancelled()) {
                    cancelled = true;
                    return true;
                }
                sink_done.at(i)   = true;
                sink_cursor.index = std::max(sink_cursor.index, i + 1);
                auto const& opts  = sink_args.at(i)->options;
                if (state.incomplete) {
                    if (opts.failure == dana::sink_failure::abort) {
                        note_skipped_sink(i, opts.failure);
                        record_segment(i, skipped_outcome, "skip", "skipped", false);
                        return true;
                    }
                    if (opts.failure == dana::sink_failure::skip) {
                        note_skipped_sink(i, opts.failure);
                        record_segment(i, skipped_outcome, "skip", "skipped", false);
                        return false;
                    }
                }
                std::string const input  = current_input(i);
                bool const        stream = segments.at(i).desc->stream_output;
                if (stream) {
                    emitter.begin_stream();
                }
                auto const outcome = run_sink(i, input, stream);
                update_reply_scope(segments.at(i).name, outcome);
                report_result(outcome);
                emit_sink(outcome);
                if (outcome.failed && exit_code == 0) {
                    exit_code = outcome.exit_code;
                }
                std::string_view merge = "replace";
                bool const       abort = update_from_sink(i, outcome, merge);
                record_segment(
                  i,
                  outcome,
                  merge,
                  outcome.failed ? "failed" : "ok",
                  !outcome.silent && !dana::text::strip_newlines(outcome.out).empty(),
                  input);
                return abort;
            };
            for (std::size_t run_index = 0; run_index < plan.runs.size() && !chain_aborted; ++run_index) {
                auto const& run = plan.runs.at(run_index);
                if (!run.sink) {
                    run_normal_batch(run_index, run);
                    continue;
                }

                for (std::size_t i = run.begin; i < run.end; ++i) {
                    if (run_sink_once(i)) {
                        chain_aborted = true;
                        break;
                    }
                }
            }

            write_chain_facts(state.known);

            // The post-chain hooks: `.commit +apply` stages and commits the AI answer
            // that a later sink produced. Commit-specific work lives in `commit.cpp`.
            if (int const hook_code =
                  dana::run_finalizers(finalize_targets, env, state.known, state.text, state.incomplete);
                hook_code != 0 && exit_code == 0)
            {
                exit_code = hook_code;
            }

            auto const clip = emitter.clipboard();
            if (!inner && !clip.empty()) {
                request.output.copy_clipboard(clip);
            }
            history.set_facts(facts_delta_json(state.known));
            history.finish(exit_code, state.incomplete);
            persist_terminal_state(state.text, state.incomplete);
            dana::run_exit_hooks(dana::exit_info{
              .env        = &env,
              .state      = &state,
              .known      = &state.known,
              .text       = state.text,
              .incomplete = state.incomplete,
              .exit_code  = exit_code,
            });
            return dana::chain_run_result{
              .exit_code       = exit_code,
              .effective_facts = std::move(final_facts),
              .incomplete      = state.incomplete,
              .cancelled       = cancelled,
            };
        }
    } // namespace

    chain_run_result run_chain(chain_request request) {
        try {
            return run_chain_impl(std::move(request));
        } catch (cancelled_error const&) {
            chain_run_result result;
            result.exit_code = 130;
            result.cancelled = true;
            return result;
        }
    }

} // namespace dana
