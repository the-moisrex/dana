#include "../core/strings.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/completion.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/stash.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        static std::string render_help_stashed();

    } // namespace

    namespace {

        bool parse_scope(std::string_view arg, std::optional<bool>& here) {
            if (arg == "--here") {
                here = true;
                return true;
            }
            if (arg == "--global") {
                here = false;
                return true;
            }
            return false;
        }

        std::string join_names(text::string_views names) {
            std::string out;
            for (std::size_t i = 0; i < names.size(); ++i) {
                if (i != 0) {
                    out += ", ";
                }
                out += names[i];
            }
            return out;
        }

        struct restore_config {
            std::vector<std::string> names;
            bool                     merge     = false;
            bool                     text_only = false;
            bool                     clean     = false;
            bool                     quiet     = false;
            std::optional<bool>      here;
        };

        restore_config parse_restore_config() {
            restore_config cfg;
            bool           options = true;
            for (std::string_view const arg : context.args()) {
                if (options && arg == "--") {
                    options = false;
                    continue;
                }
                if (options && arg == "--merge") {
                    cfg.merge = true;
                    continue;
                }
                if (options && arg == "--text-only") {
                    cfg.text_only = true;
                    continue;
                }
                if (options && arg == "--clean") {
                    cfg.clean = true;
                    continue;
                }
                if (options && arg == "--quiet") {
                    cfg.quiet = true;
                    continue;
                }
                if (options && parse_scope(arg, cfg.here)) {
                    continue;
                }
                if (options && arg.starts_with('-')) {
                    throw usage_error{
                      std::format("prompt stashed: unknown option: {}\n{}", arg, render_help_stashed())};
                }
                cfg.names.emplace_back(arg);
            }
            if (cfg.names.empty()) {
                cfg.names.emplace_back("default");
            }
            for (auto const& name : cfg.names) {
                if (!stash::valid_name(name)) {
                    throw usage_error{std::format("prompt stashed: invalid stash name: {}\n", name)};
                }
            }
            return cfg;
        }

        void complete_stash_names(completion_request const& req, std::ostream& os) {
            std::vector<std::string> errors;
            auto const               records = stash::list(std::nullopt, errors);
            std::vector<std::string> seen;
            for (auto const& rec : records) {
                if (!completion::matches(req.prefix, rec.name)) {
                    continue;
                }
                bool const duplicate = std::find(seen.begin(), seen.end(), rec.name) != seen.end();
                if (duplicate) {
                    continue;
                }
                seen.push_back(rec.name);
                completion::write_item(os, rec.name, rec.here ? "here" : "global");
            }
        }

        node_task execute_stashed() {
            auto const cfg = parse_restore_config();

            stash::record combined;
            combined.name = cfg.names.back();
            for (auto const& name : cfg.names) {
                std::string error;
                auto        rec = stash::load(name, cfg.here, error);
                if (!rec) {
                    throw soft_error{std::format("prompt stashed: {}\n", error)};
                }
                text::append_block(combined.text, rec->text);
                combined.known.merge(rec->known, true);
                combined.redacted       = combined.redacted || rec->redacted;
                combined.incomplete     = combined.incomplete || rec->incomplete;
                combined.facts_redacted = combined.facts_redacted || rec->facts_redacted;
            }
            if (cfg.clean) {
                combined.incomplete = false;
            }
            if (context.head()) {
                combined.text = std::string(trim_context_lines(combined.text, *context.head()));
            }

            chain_state restored;
            restored.text       = combined.text;
            restored.redacted   = combined.redacted;
            restored.incomplete = combined.incomplete;
            if (cfg.text_only) {
                if (context.chain() != nullptr) {
                    restored.known = context.chain()->known;
                }
            } else {
                restored.known = combined.known;
            }

            if (cfg.merge && context.chain() != nullptr) {
                chain_state merged = *context.chain();
                text::append_block(merged.text, combined.text);
                if (!cfg.text_only) {
                    merged.known.merge(combined.known, true);
                }
                merged.redacted   = merged.redacted || combined.redacted;
                merged.incomplete = cfg.clean ? false : (merged.incomplete || combined.incomplete);
                context.set_restore(std::move(merged));
                context.set_restore_append(true);
            } else {
                context.set_restore(std::move(restored));
                context.set_restore_append(false);
            }

            context.set_silent(cfg.quiet);
            context.set_no_clipboard(cfg.quiet);
            if (!cfg.quiet) {
                context.diagnostic_buffer() = std::format(
                  "prompt stashed: loaded {} ({} bytes, {} facts)\n",
                  join_names(cfg.names),
                  combined.text.size(),
                  combined.known.size());
            }
            co_yield combined.text;
        }

        static std::string render_help_stashed() {
            std::string out;
            out +=
              R"EOF(Usage: prompt <other prompts...> .stashed [NAME...] [--merge] [--text-only] [--clean] [--here|--global] [--quiet]

Restore a saved chain snapshot: its context becomes the chain context, its facts
become the effective facts, and its redaction/failure flags are restored too, so
later segments behave as if they had run in the original invocation.

With no NAME, `default` is restored. Several names are merged in the given order
(text appended, facts last-writer-wins). A lookup checks this terminal's scope
first and falls back to the global one; `--here`/`--global` force one scope.

By default the restored context replaces the current one and is printed. The
sink is therefore also a source: `.stashed` alone prints the saved context.

)EOF";
            out += render_sink_help();
            out += R"EOF(
Restore options:
  --merge       Append the restored context to the current one instead of
                replacing it (the current context is kept first)
  --text-only   Restore the text but keep the current effective facts
  --clean       Clear the saved failure taint, so later sinks do not refuse to
                run because of a failure recorded in the original invocation
  --here        Read this terminal's scope only
  --global      Read the global scope only
  --quiet       Restore silently (do not print the context or the status line)
  -h, --help    Show this help message

Notes:
  - --head N trims the restored context. --with-context and --show-context have
    no effect because the snapshot already carries the context.

Examples:
  prompt .stashed
  prompt .stashed review
  prompt .stashed review tests
  prompt .stashed --quiet .note "now compare" .chat.dseek
  prompt .note "new section" .stashed --merge .chat.grok

See also: `.stash` saves, `.stash.list`/`.stash.show`/`.stash.drop` manage the
store.

)EOF";
            return out;
        }
    } // namespace

    std::string stashed_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--head"});
        if (!operand.empty()) {
            return "Restore " + std::string(operand);
        }
        return "Restore context";
    }

    DANA_TOOL({
      .name           = "stashed",
      .summary        = "Restore a saved chain snapshot(facts and flags) so this invocation continues it.",
      .render_help_fn = &render_help_stashed,
      .step_fn        = &execute_stashed,
      .role           = chain_role::sink,
      .complete_fn    = &complete_stash_names,
      .title_fn       = &stashed_title,
      .stream_output  = false,
      .keeps_stdin    = true,
      .category       = dana::tool_category::core,
    });

} // namespace dana
