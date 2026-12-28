#include "../compress/compress.hpp"

#include "../core/fs.hpp"
#include "../extract/langs.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/facts.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/project.hpp"
#include "../runtime/signals.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <array>
#include <filesystem>
#include <format>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace dana {

    namespace {

        std::vector<std::string> split_list(std::string_view value) {
            std::vector<std::string> items;
            std::size_t              start = 0;
            while (start <= value.size()) {
                std::size_t const      end   = value.find(',', start);
                std::string_view const piece = value.substr(start, end == std::string_view::npos ? end : end - start);
                if (!piece.empty()) {
                    items.emplace_back(piece);
                }
                if (end == std::string_view::npos) {
                    break;
                }
                start = end + 1;
            }
            return items;
        }

        std::size_t parse_size(std::string_view const text, std::string_view const flag) {
            if (text.empty()) {
                throw usage_error{"compress: " + std::string(flag) + " needs a number"};
            }
            std::size_t value = 0;
            for (char const c : text) {
                if (c < '0' || c > '9') {
                    throw usage_error{
                      "compress: " + std::string(flag) + " needs a number, got '" + std::string(text) + "'"};
                }
                value = (value * 10) + static_cast<std::size_t>(c - '0');
            }
            return value;
        }

        void publish_project(project::info const& p) {
            if (!p.languages.empty()) {
                context.published().set(fact_keys::project_language, project::to_string(p.languages.front()));
            }
            context.published().set(fact_keys::project_build, project::to_string(p.build));
            if (p.build_dir) {
                context.published().set(fact_keys::project_build_dir, p.build_dir->string());
            }
            context.published().set(fact_keys::project_package, project::to_string(p.package));
            context.published().set(fact_keys::project_tests, project::to_string(p.tests));
        }

        // The intent and focus the engine reads, from the `keys::mode`/`keys::focus`
        // facts a preceding `.fix`/`.debug`/`.run` published. `--for` wins over the fact.
        compress::signals base_signals(std::string_view mode_override) {
            compress::signals base;
            if (auto const prior = context.prior().get(fact_keys::mode)) {
                base.mode = signals::intent_from(*prior);
            }
            if (!mode_override.empty()) {
                base.mode = signals::intent_from(mode_override);
            }
            if (auto const prior = context.prior().get(fact_keys::focus)) {
                base.focus = signals::parse_focus(*prior);
            }
            return base;
        }

        // The exact document `compress_files` builds, so `--explain` can describe the
        // same regions without compressing them.
        std::string
        files_markdown(std::span<std::filesystem::path const> files, project::info const& p, bool const api_mode) {
            std::string document;
            for (auto const& file : files) {
                std::string const content = read_file(file);
                if (content.empty()) {
                    continue;
                }
                auto const rel =
                  fs::relative_path(file, p.root.empty() ? std::nullopt : std::optional<std::filesystem::path>(p.root));
                std::string const header  = std::format("### {}\n\n", rel.string());
                std::string const body    = fenced_file_body(infer_lang(file), content);
                document                 += render_file_block(rel.string(), header, body, {}, api_mode);
            }
            return document;
        }

    } // namespace

    static node_task execute_compress() {
        compress::options                  opt;
        std::string                        mode_override;
        bool                               want_project = false;
        bool                               explain      = false;
        bool                               dedup        = true;
        std::vector<std::filesystem::path> files;

        for (std::size_t i = 0; i < context.args().size(); ++i) {
            std::string_view const arg = context.args()[i];
            if (arg == "--force" || arg == "-f") {
                opt.force = true;
            } else if (arg == "--project") {
                want_project = true;
            } else if (arg == "--explain") {
                explain = true;
            } else if (arg == kNoDedupFlag) {
                dedup = false;
            } else if (arg == "--for") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress: --for needs a value"};
                }
                mode_override = std::string(context.args()[i]);
            } else if (arg == "--level") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress: --level needs a value"};
                }
                opt.level = static_cast<int>(parse_size(context.args()[i], "--level"));
            } else if (arg == "--min-lines") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress: --min-lines needs a value"};
                }
                opt.min_lines = parse_size(context.args()[i], "--min-lines");
            } else if (arg == "--budget") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress: --budget needs a value"};
                }
                opt.budget_lines = parse_size(context.args()[i], "--budget");
            } else if (arg == "--only") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress: --only needs a value"};
                }
                opt.only = split_list(context.args()[i]);
            } else if (arg == "--skip") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress: --skip needs a value"};
                }
                opt.skip = split_list(context.args()[i]);
            } else if (arg.size() > 1 && arg.front() == '-') {
                throw usage_error{"compress: unknown option " + std::string(arg)};
            } else {
                std::error_code ec;
                if (std::filesystem::is_directory(std::filesystem::path(arg), ec)) {
                    throw usage_error{
                      "compress: " + std::string(arg) + " is a directory, not a file; pass the files, e.g. " +
                      std::string(arg) + "/*.cpp"};
                }
                // Resolve a loose path the same way `.files` does: the exact path,
                // then under the git root, then a fuzzy `git ls-files | fzf` match,
                // so `prompt .compress history` finds `runtime/history.hpp`.
                std::optional<std::filesystem::path> resolved;
                if (context.env().resolve_input_file != nullptr) {
                    resolved = context.env().resolve_input_file(arg);
                }
                if (!resolved) {
                    std::filesystem::path const literal(arg);
                    if (std::filesystem::is_regular_file(literal, ec)) {
                        resolved = literal;
                    }
                }
                if (!resolved) {
                    throw usage_error{"compress: no such file: " + std::string(arg)};
                }
                if (!file_filter::from(context.prior(), context.env()).selected(*resolved)) {
                    continue;
                }
                files.push_back(*resolved);
            }
        }

        compress::signals base = base_signals(mode_override);
        if (want_project || base.mode != signals::intent::general || !base.focus.empty()) {
            base.project = project::detect(context.env().git_root, context.env());
            publish_project(base.project);
        }

        // Drop the files an earlier chain segment already emitted and record the
        // ones this prompt keeps, so `.files X .compress X` does not repeat X.
        bool const had_files = !files.empty();
        file_scope scope(context.prior());
        if (dedup && !explain && had_files) {
            std::erase_if(files, [&](std::filesystem::path const& file) {
                return scope.seen(file);
            });
            for (auto const& file : files) {
                scope.mark(file);
            }
            context.published().set(fact_keys::files, scope.fact());
        }

        bool const have_stdin = context.input().available();
        if (files.empty() && !have_stdin) {
            if (had_files) {
                co_return; // every requested file was already emitted
            }
            throw soft_error{"compress: no FILE arguments and no piped input"};
        }

        std::string document;
        if (files.empty()) {
            document = std::string(context.input().text());
            context.input().spend();
            if (!document.contains("```") && !document.contains("~~~")) {
                std::string wrapped  = "```";
                wrapped             += guess_lang(document);
                wrapped             += '\n';
                wrapped             += document;
                if (wrapped.back() != '\n') {
                    wrapped.push_back('\n');
                }
                wrapped  += "```\n";
                document  = std::move(wrapped);
            }
        } else if (explain) {
            document = files_markdown(files, base.project, context.api_mode());
        }

        if (explain) {
            for (auto const& line : compress::explain(document, base, opt)) {
                co_yield line;
                co_yield std::string_view("\n");
            }
            co_return;
        }

        compress::report const rep = files.empty() ? compress::compress_document(document, base, opt)
                                                   : compress::compress_files(files, base, opt, context.api_mode());
        co_yield rep.text;
    }

    // `.compress.delegate`: teach an AI *how* to compress the context. It runs the
    // same scanner/planner as `.compress` and hands the AI the project shape, the
    // per-region plan and the compressor catalog, then asks for one
    // `prompt .compress …` command. Because the command only tunes the
    // deterministic engine, the AI never sees or rewrites the content itself.
    static node_task execute_compress_delegate() {
        compress::options                  opt;
        std::string                        mode_override;
        std::vector<std::filesystem::path> files;

        for (std::size_t i = 0; i < context.args().size(); ++i) {
            std::string_view const arg = context.args()[i];
            if (arg == "--for") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress.delegate: --for needs a value"};
                }
                mode_override = std::string(context.args()[i]);
            } else if (arg == "--level") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress.delegate: --level needs a value"};
                }
                opt.level = static_cast<int>(parse_size(context.args()[i], "--level"));
            } else if (arg == "--min-lines") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress.delegate: --min-lines needs a value"};
                }
                opt.min_lines = parse_size(context.args()[i], "--min-lines");
            } else if (arg == "--only") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress.delegate: --only needs a value"};
                }
                opt.only = split_list(context.args()[i]);
            } else if (arg == "--skip") {
                if (++i >= context.args().size()) {
                    throw usage_error{"compress.delegate: --skip needs a value"};
                }
                opt.skip = split_list(context.args()[i]);
            } else if (arg.size() > 1 && arg.front() == '-') {
                throw usage_error{"compress.delegate: unknown option " + std::string(arg)};
            } else {
                std::error_code ec;
                if (std::filesystem::is_directory(std::filesystem::path(arg), ec)) {
                    throw usage_error{"compress.delegate: " + std::string(arg) + " is a directory, not a file"};
                }
                std::optional<std::filesystem::path> resolved;
                if (context.env().resolve_input_file != nullptr) {
                    resolved = context.env().resolve_input_file(arg);
                }
                if (!resolved) {
                    std::filesystem::path const literal(arg);
                    if (std::filesystem::is_regular_file(literal, ec)) {
                        resolved = literal;
                    }
                }
                if (!resolved) {
                    throw usage_error{"compress.delegate: no such file: " + std::string(arg)};
                }
                if (!file_filter::from(context.prior(), context.env()).selected(*resolved)) {
                    continue;
                }
                files.push_back(*resolved);
            }
        }

        compress::signals base = base_signals(mode_override);
        base.project           = project::detect(context.env().git_root, context.env());
        publish_project(base.project);

        bool const have_stdin = context.input().available();
        if (files.empty() && !have_stdin) {
            throw soft_error{"compress.delegate: no FILE arguments and no piped input"};
        }

        std::string document;
        if (files.empty()) {
            document = std::string(context.input().text());
            context.input().spend();
            if (!document.contains("```") && !document.contains("~~~")) {
                std::string wrapped  = "```";
                wrapped             += guess_lang(document);
                wrapped             += '\n';
                wrapped             += document;
                if (wrapped.back() != '\n') {
                    wrapped.push_back('\n');
                }
                wrapped  += "```\n";
                document  = std::move(wrapped);
            }
        } else {
            document = files_markdown(files, base.project, context.api_mode());
        }

        std::string out;
        out              += "# Project\n\n";
        out              += project::summary_line(base.project);
        out              += "\n\n# Regions\n\n";
        auto const lines  = compress::explain(document, base, opt);
        if (lines.empty()) {
            out += "(no fenced regions found)\n";
        } else {
            for (auto const& line : lines) {
                out += "- ";
                out += line;
                out += '\n';
            }
        }

        out += "\n# Available compressors\n\n";
        for (auto const& unit : compress::get_all_compressors()) {
            out += std::format("- `{}` — {}\n", unit.name, unit.summary);
        }

        if (!files.empty()) {
            out += "\n# Files in the command\n\n";
            for (auto const& file : files) {
                auto const rel = fs::relative_path(
                  file,
                  base.project.root.empty() ? std::nullopt : std::optional<std::filesystem::path>(base.project.root));
                out += "- ";
                out += rel.string();
                out += '\n';
            }
        }

        out +=
          "\n---\n\n"
          "# Your task\n\n"
          "You are a dumb agentic AI. Your ONLY job is to decide how the context above should be compressed and "
          "emit ONE `prompt .compress` command line. Do not compress anything yourself and do not explain.\n\n"
          "Rules:\n"
          "- Output exactly one command in a ```sh code block, and nothing else.\n"
          "- Add `--for general|fix|debug|review` when the intent is clear from the regions (failed tests, error "
          "sites); otherwise omit it.\n"
          "- Use `--skip NAME` to leave a region to a different compressor or to pass it through, and `--only "
          "NAME` to restrict the set.\n"
          "- Use `--level 1|2|3` to keep more or less (higher drops doc comments and macros).\n"
          "- A region marked `keep (focal)` is the file under repair; never try to compress it.\n"
          "- List the files exactly as they appear above, and always include the extension.\n";

        context.published().set(fact_keys::expect, "command:prompt");
        co_yield out;
    }

    constexpr std::string_view help_compress = R"HELP(Usage: prompt compress [options] [FILE...]

Compress the given FILEs (or the piped input) for AI consumption: C/C++ function
bodies are elided while declarations, doc comments and an include map of the
project-local headers are kept, a Google Test file keeps its failed bodies and a
sample of the rest, and a large CSV block collapses to its header and a few rows.

With no FILE, the piped input is compressed: a document already carrying fenced
blocks (for example the output of `prompt .files`) is scanned for regions, and a
fence-less source file is wrapped in one with a guessed language.

The chain's intent (`keys::mode`) and focus (`keys::focus`) facts, published by
`.fix`, `.debug` and `.run`, select what to keep and which regions are focal (a
focal region is never compressed). `--for` overrides the intent; the project is
re-detected whenever the intent is not `general` or `--project` is given.

Examples:
  prompt compress src/big.cpp .chat.dseek
  prompt .files src/a.cpp src/b.cpp | prompt compress .chat.dseek
  prompt compress --for fix --level 2 src/big.cpp

Options:
  --for MODE        Intent override: general, fix, debug or review
  --level N         Compression level (1-3; higher drops doc comments/macros)
  --min-lines N     Leave regions shorter than N lines alone (default 120)
  --budget N        Raise the level until the result fits N lines
  --only NAMES      Restrict to these comma-separated compressor names
  --skip NAMES      Disable these comma-separated compressor names
  --project         Detect the project shape and publish the `project.*` facts
  --force, -f       Compress even regions shorter than `--min-lines`
  --explain         Print what each region would do, without compressing
  --no-dedup        Compress a file even when an earlier prompt already emitted it
  -h, --help        Show this help message
)HELP";

    static void complete_compress(completion_request const& req, std::ostream& os) {
        static constexpr std::array<std::string_view, 4> kModes = {"general", "fix", "debug", "review"};
        if (completion::write_values_after_flag(os, req, "--for", kModes)) {
            return;
        }

        if (!req.prior_args.empty()) {
            std::string_view const prev = req.prior_args.back();
            if (prev == "--only" || prev == "--skip") {
                for (auto const& unit : compress::get_all_compressors()) {
                    completion::write_item(os, unit.name, unit.summary);
                }
            }
        }
    }

    static node_task execute_compress_list() {
        for (auto const& arg : context.args()) {
            if (!arg.empty()) {
                throw usage_error{"compress.list: takes no arguments"};
            }
        }

        if (auto const lang = context.prior().get(fact_keys::project_language)) {
            co_yield "language: " + std::string(*lang);
            if (auto const b = context.prior().get(fact_keys::project_build)) {
                co_yield " · build: " + std::string(*b);
            }
            if (auto const d = context.prior().get(fact_keys::project_build_dir)) {
                co_yield " (" + std::string(*d) + ")";
            }
            if (auto const p = context.prior().get(fact_keys::project_package)) {
                co_yield " · pkg: " + std::string(*p);
            }
            if (auto const t = context.prior().get(fact_keys::project_tests)) {
                co_yield " · tests: " + std::string(*t);
            }
        } else {
            co_yield project::summary_line(project::detect(context.env().git_root, context.env()));
        }
        co_yield std::string_view("\n\n");

        auto const units = compress::get_all_compressors();
        if (units.empty()) {
            co_yield std::string_view("no compressors registered\n");
            co_return;
        }
        co_yield std::format("{} compressors:\n", units.size());
        for (auto const& unit : units) {
            co_yield std::format("  {:<14} {}\n", unit.name, unit.summary);
        }
    }

    constexpr std::string_view help_compress_list = R"HELP(Usage: prompt compress.list

List the project shape and every registered compressor with its one-line summary.
The project line comes from the `project.*` facts when `.project` (or `.compress`)
published them, and is re-detected otherwise, so the list reflects the project
`.compress` would see.

Options:
  -h, --help  Show this help
)HELP";

    constexpr std::string_view help_compress_delegate = R"HELP(Usage: prompt .compress.delegate [options] [FILE...]

Ask an AI *how* to compress the given FILEs (or the piped context) and emit a
ready-to-run `prompt .compress …` command. The prompt runs the same scanner and
planner as `.compress`, then hands the AI the project shape, the per-region plan
(which compressor would claim each region) and the compressor catalog, and asks
for a single command that tunes `--for`, `--only`, `--skip` and `--level`.

The output is the delegate prompt, so chain it into an AI sink and then extract
and run the command:

  prompt .compress.delegate src/a.cpp src/b.cpp .chat.dseek .extract .exec
  prompt .files src/a.cpp src/b.cpp | prompt .compress.delegate .chat.dseek .extract .exec

Options are the same subset as `.compress`:
  --for MODE     Intent override: general, fix, debug or review
  --level N      Compression level (1-3)
  --min-lines N  Leave regions shorter than N lines alone (default 120)
  --only NAMES   Restrict to these comma-separated compressor names
  --skip NAMES   Disable these comma-separated compressor names
  -h, --help     Show this help message

See also: `.compress` (the command the AI composes), `.compress.list`, and
`.delegate` (the same generate-a-command pattern).
)HELP";

    std::string compress_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(
          ctx.args,
          {"--for", "--level", "--min-lines", "--budget", "--only", "--skip", "--head", "--input-head"});
        if (!operand.empty()) {
            return "Compress " + title_basename(operand);
        }
        return "Compress files";
    }

    std::string compress_delegate_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--for", "--level", "--head", "--input-head"});
        if (!operand.empty()) {
            return "Compress delegate " + title_basename(operand);
        }
        return "Compress delegate";
    }

    // `.compress` and its catalog lens `.compress.list` share one file: the lens is
    // the catalog face of the same subsystem.
    DANA_TOOL({
      .name           = "compress",
      .summary        = "Compress the given files (or the piped input) for AI consumption.",
      .render_help_fn = help_compress | dana::as_help,
      .step_fn        = &execute_compress,
      .complete_fn    = &complete_compress,
      .title_fn       = &compress_title,
      .files          = file_effect::embeds,
      .category       = dana::tool_category::core,
    });

    DANA_TOOL({
      .name           = "compress.list",
      .summary        = "List the project shape and every registered compressor with its one-line summary.",
      .render_help_fn = help_compress_list | dana::as_help,
      .step_fn        = &execute_compress_list,
      .category       = dana::tool_category::core,
    });

    DANA_TOOL({
      .name           = "compress.delegate",
      .summary        = "Ask an AI how to compress the given files and emit a ready-to-run `prompt .compress` command.",
      .render_help_fn = help_compress_delegate | dana::as_help,
      .step_fn        = &execute_compress_delegate,
      .complete_fn    = &complete_compress,
      .title_fn       = &compress_delegate_title,
      .category       = dana::tool_category::core,
    });

} // namespace dana
