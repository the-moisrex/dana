#include "../toolkit/symbol.hpp"

#include "../compress/compress.hpp"
#include "../compress/cpp_scan.hpp"
#include "../compress/cpp_symbols.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/completion.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/project.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../syntax/language.hpp"
#include "../syntax/symbols.hpp"
#include "../toolkit/symbol_index.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        struct [[nodiscard]] symbol_request {
            std::vector<std::string> symbols;
            toolkit::symbol_engine   engine              = toolkit::symbol_engine::auto_;
            bool                     file                = false;
            bool                     deps                = false;
            bool                     deps_all            = false;
            bool                     deps_outline        = false;
            bool                     deps_all_outline    = false;
            bool                     callers             = false;
            bool                     callers_all         = false;
            bool                     callers_outline     = false;
            bool                     callers_all_outline = false;
        };

        [[nodiscard]] toolkit::symbol_engine parse_engine(std::string_view value) {
            if (value == "auto") {
                return toolkit::symbol_engine::auto_;
            }
            if (value == "ts" || value == "tree-sitter" || value == "tree_sitter") {
                return toolkit::symbol_engine::tree_sitter;
            }
            if (value == "clang") {
                return toolkit::symbol_engine::clang;
            }
            throw usage_error{std::format("symbol: unknown engine: {}\nValid engines: auto, ts, clang\n", value)};
        }

        [[nodiscard]] symbol_request parse_symbol_args(text::string_views args) {
            symbol_request request;
            request.symbols.reserve(args.size());

            for (std::size_t index = 0; index < args.size(); ++index) {
                auto const arg = args[index];
                if (arg == "--head") {
                    if (++index >= args.size()) [[unlikely]] {
                        throw usage_error{"symbol: --head requires an argument\n"};
                    }
                    continue;
                }
                if (arg == "--engine") {
                    if (++index >= args.size()) [[unlikely]] {
                        throw usage_error{"symbol: --engine requires an argument\n"};
                    }
                    request.engine = parse_engine(args[index]);
                    continue;
                }
                if (arg.starts_with("--engine=")) {
                    request.engine = parse_engine(arg.substr(std::string_view("--engine=").size()));
                    continue;
                }
                if (is_number_flag(arg) || arg == kNoDedupFlag) {
                    continue;
                }

                if (arg.starts_with('+')) {
                    if (arg == "+file") {
                        request.file = true;
                    } else if (arg == "+deps") {
                        request.deps = true;
                    } else if (arg == "+deps.all") {
                        request.deps_all = true;
                    } else if (arg == "+deps.outline") {
                        request.deps_outline = true;
                    } else if (arg == "+deps.all.outline") {
                        request.deps_all_outline = true;
                    } else if (arg == "+callers") {
                        request.callers = true;
                    } else if (arg == "+callers.all") {
                        request.callers_all = true;
                    } else if (arg == "+callers.outline") {
                        request.callers_outline = true;
                    } else if (arg == "+callers.all.outline") {
                        request.callers_all_outline = true;
                    } else [[unlikely]] {
                        throw usage_error{std::format(
                          "symbol: unknown modifier: {}\n"
                          "Valid modifiers: +file, +deps, +deps.all, +deps.outline, +deps.all.outline, "
                          "+callers, +callers.all, +callers.outline, +callers.all.outline\n",
                          arg)};
                    }
                    continue;
                }

                if (arg.size() > 1 && arg.front() == '-' && arg != "-") [[unlikely]] {
                    throw usage_error{std::format("symbol: unknown option: {}\n", arg)};
                }

                request.symbols.emplace_back(arg);
            }

            return request;
        }

        [[nodiscard]] std::string path_label(std::string_view path) {
            return path.empty() ? std::string{"<unknown>"} : std::string(path);
        }

        void append_numbered_text(std::string& output, std::string_view text, std::size_t start_line) {
            if (text.empty()) {
                return;
            }

            // Heuristic reserve: text length + ~8 bytes per line overhead (line numbers, colons, spaces)
            // Avoids repeated buffer reallocations in output.
            auto const            newline_count           = static_cast<std::size_t>(std::ranges::count(text, '\n'));
            constexpr std::size_t estimated_line_overhead = 8;
            output.reserve(output.size() + text.size() + (newline_count + 1) * estimated_line_overhead);

            std::size_t line_no = (start_line == 0) ? 1 : start_line;
            std::size_t pos     = 0;

            while (pos < text.size()) {
                auto const nl   = text.find('\n', pos);
                auto const line = text.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);

                append_numbered_line(output, line_no, line);

                ++line_no;
                if (nl == std::string_view::npos) {
                    break;
                }
                pos = nl + 1;
            }
        }

        [[nodiscard]] std::string fence_language(std::string_view path) {
            auto const language = syntax::language_for_path(path);
            return language.empty() ? std::string{"cpp"} : language;
        }

        void append_expansion(
          std::string&               output,
          std::string_view           symbol,
          toolkit::expansion const&  expansion,
          std::optional<std::size_t> head_lines,
          bool                       api_mode) {
            output += std::format("Symbol: {}\n", symbol);
            if (expansion.parts.empty()) {
                output += "(no expansion found)\n\n";
                return;
            }
            for (auto const& part : expansion.parts) {
                auto const        path = path_label(part.location.path);
                std::string       numbered;
                std::string const text = trim_context_nl(part.text, head_lines);
                append_numbered_text(numbered, text, part.location.line);
                std::string const     body = fenced_file_body(fence_language(path), numbered);
                file_attributes const attrs{
                  {"symbol", std::string(symbol)},
                };
                output += render_file_block(path, std::string_view{}, body, attrs, api_mode);
            }
        }

        [[nodiscard]] std::string
        render_outline(std::filesystem::path const& root, std::string const& path, environment const& env) {
            std::string const content = read_file(root / path);
            if (content.empty()) {
                return {};
            }

            auto const language = syntax::language_for_path(path);
            if (language == "cpp" || language == "c") {
                compress::region region;
                region.path = path;
                region.lang = "cpp";
                region.text = content;

                compress::signals signals;
                signals.project = project::detect(root, env);
                signals.level   = 1;

                auto const outcome = compress::cpp_symbols::compress(region, signals);
                if (!outcome.markdown.empty()) {
                    return outcome.markdown;
                }
                return compress::cpp::render(compress::cpp::scan(content), 1);
            }

            std::string outline;
            for (auto const& entry : toolkit::symbol_index(root)) {
                if (entry.path != path) {
                    continue;
                }
                outline += std::format("{} {}", syntax::symbol_kind_name(entry.kind), entry.name);
                if (!entry.signature.empty()) {
                    outline += ": ";
                    outline += entry.signature;
                }
                outline.push_back('\n');
            }
            return outline;
        }

        void append_outline(
          std::string&                 output,
          std::string const&           path,
          std::filesystem::path const& root,
          environment const&           env,
          bool                         api_mode) {
            std::string const outline = render_outline(root, path, env);
            if (outline.empty()) {
                return;
            }
            std::string const header  = std::format("### {}\n\n", path);
            std::string const body    = fenced_file_body(fence_language(path), outline);
            output                   += render_file_block(path, header, body, {}, api_mode);
        }

        [[nodiscard]] std::vector<toolkit::symbol_entry> unique_entries(
          std::vector<toolkit::symbol_entry> const& entries) {
            std::vector<toolkit::symbol_entry> result;
            std::unordered_set<std::string>    seen;
            for (auto const& entry : entries) {
                auto const key = entry.name + '\t' + entry.path + '\t' + std::to_string(entry.line);
                if (seen.insert(key).second) {
                    result.push_back(entry);
                }
            }
            return result;
        }

        // The source lines `start`..`end` of `content` (1-based, inclusive), with
        // `head_lines` capping the kept lines. Used for indexed entries, where the
        // exact range is already known and clang would resolve a same-named
        // standard-library symbol instead.
        [[nodiscard]] std::string_view slice_lines(
          std::string_view                 content,
          std::size_t                      start,
          std::size_t                      end,
          std::optional<std::size_t> const head_lines = std::nullopt) noexcept {
            if (content.empty() || (head_lines && *head_lines == 0)) {
                return {};
            }

            start = (start == 0) ? 1 : start;
            end   = std::max(start, (end == 0) ? start : end);

            if (head_lines) {
                std::size_t const line_count = end - start + 1;
                if (*head_lines < line_count) {
                    end = start + *head_lines - 1;
                }
            }

            std::size_t current_line = 1;
            std::size_t pos          = 0;

            while (current_line < start && pos < content.size()) {
                auto const nl = content.find('\n', pos);
                if (nl == std::string_view::npos) {
                    return {};
                }
                pos = nl + 1;
                ++current_line;
            }

            if (pos >= content.size() && current_line < start) {
                return {};
            }

            std::size_t const slice_start = pos;

            while (current_line <= end && pos < content.size()) {
                auto const nl = content.find('\n', pos);
                if (nl == std::string_view::npos) {
                    pos = content.size();
                    break;
                }
                if (current_line == end) {
                    pos = nl;
                    break;
                }
                pos = nl + 1;
                ++current_line;
            }

            return content.substr(slice_start, pos - slice_start);
        }

        void append_indexed_entry(
          std::string&                 output,
          toolkit::symbol_entry const& entry,
          std::filesystem::path const& root,
          std::optional<std::size_t>   head_lines,
          bool                         api_mode) {
            std::string const content = read_file(root / entry.path);
            if (content.empty()) {
                return;
            }
            auto const text = slice_lines(content, entry.line, entry.end_line, head_lines);
            if (text.empty()) {
                return;
            }

            std::string const header = std::format("Symbol: {}\n\n", entry.name);
            std::string       numbered;
            append_numbered_text(numbered, text, entry.line);
            std::string const     body = fenced_file_body(fence_language(entry.path), numbered);
            file_attributes const attrs{
              {"symbol", entry.name},
            };
            output += render_file_block(entry.path, header, body, attrs, api_mode);
        }

        void append_uncompressed_entries(
          std::string&                              output,
          std::string_view                          title,
          std::vector<toolkit::symbol_entry> const& entries,
          std::filesystem::path const&              root,
          std::optional<std::size_t>                head_lines,
          bool                                      api_mode) {
            if (entries.empty()) {
                return;
            }
            output += std::format("## {}\n\n", title);
            for (auto const& entry : entries) {
                append_indexed_entry(output, entry, root, head_lines, api_mode);
            }
        }

        void append_outline_entries(
          std::string&                              output,
          std::string_view                          title,
          std::vector<toolkit::symbol_entry> const& entries,
          std::filesystem::path const&              root,
          environment const&                        env,
          std::unordered_set<std::string>&          emitted,
          bool                                      api_mode) {
            if (entries.empty()) {
                return;
            }

            std::vector<std::string> paths;
            for (auto const& entry : entries) {
                if (emitted.insert(entry.path).second) {
                    paths.push_back(entry.path);
                }
            }
            if (paths.empty()) {
                return;
            }

            output += std::format("## {}\n\n", title);
            for (auto const& path : paths) {
                append_outline(output, path, root, env, api_mode);
            }
        }

        [[nodiscard]] std::optional<toolkit::symbol_entry>
        entry_for(std::string_view symbol, toolkit::expansion const& expansion, std::filesystem::path const& root) {
            if (auto entry = toolkit::find_symbol(symbol, root)) {
                return entry;
            }
            if (!expansion.parts.empty()) {
                auto const& location = expansion.parts.front().location;
                return toolkit::symbol_entry{
                  .name           = std::string(symbol),
                  .path           = location.path,
                  .line           = location.line,
                  .end_line       = location.line,
                  .kind           = syntax::symbol_kind::unknown,
                  .language       = syntax::language_id_for_path(location.path),
                  .signature      = {},
                  .qualified_name = {},
                };
            }
            return std::nullopt;
        }

        // The `+` modifiers, shared by completion and the help text.
        constexpr std::array<std::string_view, 1> kSymbolAliases = {"spp"};

        constexpr std::array<completion::item, 9> kSymbolModifiers = {
          {
           {.value = "+file", .description = "Compressed outline of the defining file(s)"},
           {.value = "+deps", .description = "Direct dependencies, uncompressed"},
           {.value = "+deps.all", .description = "Transitive dependencies, uncompressed"},
           {.value = "+deps.outline", .description = "Direct dependencies, compressed outline"},
           {.value = "+deps.all.outline", .description = "Transitive dependencies, compressed outline"},
           {.value = "+callers", .description = "Direct callers, uncompressed"},
           {.value = "+callers.all", .description = "Transitive callers, uncompressed"},
           {.value = "+callers.outline", .description = "Direct callers, compressed outline"},
           {.value = "+callers.all.outline", .description = "Transitive callers, compressed outline"},
           },
        };

        void complete_symbol(completion_request const& request, std::ostream& out) {
            // The token after `--head` is a number; leave it to the shell.
            if (!request.prior_args.empty() && request.prior_args.back() == "--head") {
                return;
            }
            if (request.prefix.starts_with('+')) {
                completion::write_items(out, request.prefix, kSymbolModifiers);
                return;
            }
            if (request.prefix.empty()) {
                completion::write_items(out, request.prefix, kSymbolModifiers);
                return;
            }
            if (request.prefix.front() == '-') {
                return;
            }
            toolkit::complete_symbols(request.prefix, request.prior_args, request.git_root, out);
        }

        static node_task execute_symbol() {
            auto const head_lines = head_lines_or_throw();
            auto       request    = parse_symbol_args(context.args());

            // A modifier-only step (`.symbol +deps.all`) continues the previous symbol
            // step instead of failing, so `.symbol X .symbol +deps` means `.symbol X .symbol X +deps`.
            if (request.symbols.empty()) {
                if (auto const prior = context.prior().get(fact_keys::symbol_names)) {
                    request.symbols = text::split_lines(*prior);
                }
            }
            if (request.symbols.empty()) {
                throw usage_error{
                  "Usage: prompt symbol [--head N] [--engine auto|ts|clang] [+modifiers] <symbol> [symbol...]\n"};
            }

            std::filesystem::path const root = context.env().git_root;

            std::string output;

            std::vector<toolkit::symbol_entry> dep_direct;
            std::vector<toolkit::symbol_entry> dep_all;
            std::vector<toolkit::symbol_entry> caller_direct;
            std::vector<toolkit::symbol_entry> caller_all;
            std::vector<std::string>           file_paths;

            // The files this step emits, published as `keys::symbol_files` so a later
            // `.verify` can narrow its change context to them. Seeded from any prior
            // value so several `.symbol` steps accumulate instead of overwriting.
            std::vector<std::string>        scope_paths;
            std::unordered_set<std::string> scope_seen;
            auto const                      add_scope = [&](std::string const& path) {
                if (!path.empty() && scope_seen.insert(path).second) {
                    scope_paths.push_back(path);
                }
            };
            if (auto const prior = context.prior().get(fact_keys::symbol_files)) {
                for (auto const& path : text::split_lines(*prior)) {
                    add_scope(path);
                }
            }

            // The source ranges this step emits, published as `keys::symbol_ranges`
            // so `.verify` can keep only the diff hunks that touch the symbols.
            std::vector<std::string>        range_lines;
            std::unordered_set<std::string> range_seen;
            auto const add_range = [&](std::string const& path, std::size_t start, std::size_t end) {
                if (path.empty() || start == 0) {
                    return;
                }
                end             = std::max(end, start);
                std::string key = std::format("{}\t{}\t{}", path, start, end);
                if (range_seen.insert(key).second) {
                    range_lines.push_back(std::move(key));
                }
            };
            auto const add_entry_range = [&](toolkit::symbol_entry const& entry) {
                add_range(entry.path, entry.line, entry.end_line == 0 ? entry.line : entry.end_line);
            };
            auto const text_line_count = [](std::string_view text) -> std::size_t {
                if (text.empty()) {
                    return 0;
                }
                auto count = static_cast<std::size_t>(std::ranges::count(text, '\n'));
                if (!text.ends_with('\n')) {
                    ++count;
                }
                return count;
            };
            if (auto const prior = context.prior().get(fact_keys::symbol_ranges)) {
                for (auto const& line : text::split_lines(*prior)) {
                    if (range_seen.insert(line).second) {
                        range_lines.push_back(line);
                    }
                }
            }

            toolkit::symbol_options options;
            options.root   = root;
            options.engine = request.engine;
            for (auto const& symbol : request.symbols) {
                auto const expansion = toolkit::expand_symbol(symbol, options);
                append_expansion(output, symbol, expansion, head_lines, context.api_mode());

                for (auto const& part : expansion.parts) {
                    if (std::ranges::find(file_paths, part.location.path) == file_paths.end()) {
                        file_paths.push_back(part.location.path);
                    }
                    add_scope(part.location.path);
                    auto const lines = text_line_count(part.text);
                    if (lines != 0) {
                        add_range(part.location.path, part.location.line, part.location.line + lines - 1);
                    }
                }

                auto const entry = entry_for(symbol, expansion, root);
                if (!entry) {
                    continue;
                }
                add_scope(entry->path);
                add_entry_range(*entry);

                if (request.deps || request.deps_all || request.deps_outline || request.deps_all_outline) {
                    toolkit::dependency_options options;
                    options.transitive = request.deps_all || request.deps_all_outline;
                    auto  found        = toolkit::dependencies(*entry, root, options);
                    auto& target       = (request.deps_all || request.deps_all_outline) ? dep_all : dep_direct;
                    target.insert(target.end(),
                                  std::make_move_iterator(found.begin()),
                                  std::make_move_iterator(found.end()));
                }
                if (request.callers || request.callers_all || request.callers_outline || request.callers_all_outline) {
                    toolkit::dependency_options options;
                    options.transitive = request.callers_all || request.callers_all_outline;
                    auto  found        = toolkit::callers(*entry, root, options);
                    auto& target = (request.callers_all || request.callers_all_outline) ? caller_all : caller_direct;
                    target.insert(target.end(),
                                  std::make_move_iterator(found.begin()),
                                  std::make_move_iterator(found.end()));
                }
            }

            dep_direct    = unique_entries(dep_direct);
            dep_all       = unique_entries(dep_all);
            caller_direct = unique_entries(caller_direct);
            caller_all    = unique_entries(caller_all);

            for (auto const* entries : {&dep_direct, &dep_all, &caller_direct, &caller_all}) {
                for (auto const& entry : *entries) {
                    add_scope(entry.path);
                    add_entry_range(entry);
                }
            }

            if (request.deps) {
                append_uncompressed_entries(
                  output,
                  "Dependencies (uncompressed)",
                  dep_direct,
                  root,
                  head_lines,
                  context.api_mode());
            }
            if (request.deps_all) {
                append_uncompressed_entries(
                  output,
                  "Dependencies (transitive, uncompressed)",
                  dep_all,
                  root,
                  head_lines,
                  context.api_mode());
            }
            if (request.callers) {
                append_uncompressed_entries(
                  output,
                  "Callers (uncompressed)",
                  caller_direct,
                  root,
                  head_lines,
                  context.api_mode());
            }
            if (request.callers_all) {
                append_uncompressed_entries(
                  output,
                  "Callers (transitive, uncompressed)",
                  caller_all,
                  root,
                  head_lines,
                  context.api_mode());
            }

            std::unordered_set<std::string> emitted_outlines;
            if (request.deps_outline) {
                append_outline_entries(
                  output,
                  "Dependencies (outline)",
                  dep_direct,
                  root,
                  context.env(),
                  emitted_outlines,
                  context.api_mode());
            }
            if (request.deps_all_outline) {
                append_outline_entries(
                  output,
                  "Dependencies (transitive, outline)",
                  dep_all,
                  root,
                  context.env(),
                  emitted_outlines,
                  context.api_mode());
            }
            if (request.callers_outline) {
                append_outline_entries(
                  output,
                  "Callers (outline)",
                  caller_direct,
                  root,
                  context.env(),
                  emitted_outlines,
                  context.api_mode());
            }
            if (request.callers_all_outline) {
                append_outline_entries(
                  output,
                  "Callers (transitive, outline)",
                  caller_all,
                  root,
                  context.env(),
                  emitted_outlines,
                  context.api_mode());
            }
            if (request.file) {
                output += "## File context (outline)\n\n";
                for (auto const& path : file_paths) {
                    if (emitted_outlines.insert(path).second) {
                        append_outline(output, path, root, context.env(), context.api_mode());
                    }
                }
            }

            // An outline represents the whole file, so `.verify` should not narrow it
            // to the symbol ranges that happen to be in the outline.
            for (auto const& path : emitted_outlines) {
                add_range(path, 1, std::numeric_limits<std::size_t>::max());
            }

            // Remember the symbols so a later modifier-only `.symbol` can continue them.
            std::string symbol_fact;
            for (auto const& symbol : request.symbols) {
                symbol_fact += symbol;
                symbol_fact.push_back('\n');
            }
            context.published().set(fact_keys::symbol_names, symbol_fact);

            if (!scope_paths.empty()) {
                std::string fact;
                for (auto const& path : scope_paths) {
                    fact += path;
                    fact.push_back('\n');
                }
                context.published().set(fact_keys::symbol_files, fact);
            }
            if (!range_lines.empty()) {
                std::string fact;
                for (auto const& line : range_lines) {
                    fact += line;
                    fact.push_back('\n');
                }
                context.published().set(fact_keys::symbol_ranges, fact);
            }

            // output += "Use the symbol context above when analyzing the issue.";
            co_yield output;
            context.diagnostic_buffer() = {};
        }

        constexpr std::string_view help_symbol =
          R"HELP(Usage: prompt symbol [--head N] [--engine auto|ts|clang] [+modifiers] <symbol> [symbol...]

Builds a debugging prompt and expands the given symbols through `symbol`.
The symbol's declaration file and line are printed before each expansion, and
the expanded lines are numbered from that declaration line.

A step with only modifiers (for example `.symbol +deps.all`) reuses the symbols
expanded by the previous `.symbol`, so `.symbol X .symbol +deps` equals
`.symbol X .symbol X +deps`.

Modifiers (order-independent, apply to every symbol on the line):
  +file                 Compressed outline of the file(s) defining the symbol
  +deps                 Direct dependencies, uncompressed
  +deps.all             Transitive dependencies, uncompressed
  +deps.outline         Direct dependencies, compressed outline
  +deps.all.outline     Transitive dependencies, compressed outline
  +callers              Direct callers/usages, uncompressed
  +callers.all          Transitive callers/usages, uncompressed
  +callers.outline      Direct callers, compressed outline
  +callers.all.outline  Transitive callers, compressed outline

A later `.verify` narrows its change context to the files and source ranges
emitted here, so only changes inside these symbols are verified; add
`+deps`/`+callers` to widen that scope, `+file` to `.verify` to keep whole
files, or `+all` to ignore the selection entirely.

Options:
  --head N             Keep only the first N lines of each uncompressed expansion
  --engine auto|ts|clang
                       Expansion backend. `ts` uses the tree-sitter symbol index,
                       `clang` uses the C/C++ AST printer, `auto` prefers the index
                       and falls back to clang for C/C++.

The old `.spp` name is accepted as an alias.
)HELP";

        std::string symbol_title(tool_title_context const& ctx) {
            auto const operand = first_title_operand(ctx.args, {"--head", "--engine"});
            if (!operand.empty()) {
                return "Inspect " + std::string(operand);
            }
            if (ctx.prior != nullptr) {
                if (auto const symbols = ctx.prior->get(fact_keys::symbol_names); symbols && !symbols->empty()) {
                    auto const names = text::split_lines(*symbols);
                    if (!names.empty() && !names.front().empty()) {
                        return "Inspect " + names.front();
                    }
                }
            }
            return "Inspect symbols";
        }
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "symbol",
      .aliases        = kSymbolAliases,
      .summary        = "Builds a debugging prompt and expands the given symbols through `symbol`.",
      .render_help_fn = help_symbol | dana::as_help,
      .step_fn        = &execute_symbol,
      .complete_fn    = &complete_symbol,
      .title_fn       = &symbol_title,
      // A modifier-only step reads the symbols the previous `.symbol` published.
      .sequential     = true,
      .category       = dana::tool_category::code,
    });

} // namespace dana
