#include "../cpp/analysis.hpp"
#include "../cpp/guidelines.hpp"
#include "../cpp/snippet.hpp"
#include "../cpp/source.hpp"
#include "../runtime/completion.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_registry.hpp"
#include "core/strings.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dana {

    static void render_help_cpp_core(std::ostream& os);

    namespace {

        using cpp_core::analyze;
        using cpp_core::extract_cpp_blocks;
        using cpp_core::hit;
        using cpp_core::index;
        using cpp_core::index_cache_path;
        using cpp_core::load_guidelines;
        using cpp_core::load_or_build;
        using cpp_core::render_section;
        using cpp_core::resolve;
        using cpp_core::search;
        using cpp_core::section;
        using cpp_core::source_file;
        using cpp_core::try_load_guidelines;

        struct [[nodiscard]] core_flags {
            bool                       list       = false;
            bool                       sections   = false;
            bool                       brief      = false;
            bool                       refresh    = false;
            bool                       rebuild    = false;
            bool                       verify     = false;
            bool                       required   = false;
            bool                       exhaustive = false;
            bool                       coverage   = false;
            std::optional<std::string> search;
            std::optional<std::string> info;
            std::optional<std::string> suggest_file;
            std::optional<std::string> snippet_file;
            std::size_t                max_sections = 8;
            std::vector<std::string>   positional;
        };

        using dana::text::lower;

        [[nodiscard]] std::vector<std::string_view> words(std::string_view text) {
            std::vector<std::string_view> result;
            std::size_t                   pos = 0;
            while (pos < text.size()) {
                while (pos < text.size() && std::isspace(static_cast<std::uint8_t>(text[pos])) != 0) {
                    ++pos;
                }
                auto const begin = pos;
                while (pos < text.size() && std::isspace(static_cast<std::uint8_t>(text[pos])) == 0) {
                    ++pos;
                }
                if (begin != pos) {
                    result.push_back(text.substr(begin, pos - begin));
                }
            }
            return result;
        }

        [[nodiscard]] core_flags parse_flags(text::string_views args) {
            core_flags flags;
            auto const count = static_cast<std::ptrdiff_t>(args.size());
            for (std::ptrdiff_t i = 0; i < count; ++i) {
                auto const arg = args[i];
                if (arg == "--list") {
                    flags.list = true;
                } else if (arg == "--sections") {
                    flags.sections = true;
                } else if (arg == "--brief") {
                    flags.brief = true;
                } else if (arg == "--required") {
                    flags.required = true;
                } else if (arg == "--exhaustive") {
                    flags.exhaustive = true;
                } else if (arg == "--coverage") {
                    flags.coverage = true;
                } else if (arg == "--search") {
                    if (i + 1 >= count) {
                        throw usage_error{"cpp.core: --search requires a query\n"};
                    }
                    flags.search = std::string(args[++i]);
                } else if (arg == "--info") {
                    if (i + 1 >= count) {
                        throw usage_error{"cpp.core: --info requires a slug, key, or title\n"};
                    }
                    flags.info = std::string(args[++i]);
                } else if (arg == "--suggest") {
                    if (i + 1 < count && !args[i + 1].starts_with('-') && !args[i + 1].starts_with('+')) {
                        flags.suggest_file = std::string(args[++i]);
                    }
                } else if (arg == "--snippet") {
                    if (i + 1 >= count) {
                        throw usage_error{"cpp.core: --snippet requires a file\n"};
                    }
                    flags.snippet_file = std::string(args[++i]);
                } else if (arg == "--max-sections") {
                    if (i + 1 >= count) {
                        throw usage_error{"cpp.core: --max-sections requires a number\n"};
                    }
                    flags.max_sections = text::to_size(args[++i], 0);
                } else if (arg == "+refresh") {
                    flags.refresh = true;
                } else if (arg == "+rebuild") {
                    flags.rebuild = true;
                } else if (arg == "+verify") {
                    flags.verify = true;
                } else if (arg.starts_with('-') || arg.starts_with('+')) {
                    throw usage_error{
                      std::format("cpp.core: unknown option {}\n{}", arg, help_text(render_help_cpp_core))};
                } else {
                    flags.positional.emplace_back(arg);
                }
            }
            return flags;
        }

        [[nodiscard]] std::string display_key(section const& row) {
            return row.key.empty() ? row.slug : row.key;
        }

        [[nodiscard]] std::string display_heading(section const& row) {
            if (!row.key.empty() && row.title.starts_with(row.key)) {
                return row.title;
            }
            return std::format("{}: {}", display_key(row), row.title);
        }

        [[nodiscard]] std::string render_listing(index const& idx, std::string_view filter) {
            auto const  needle = lower(filter);
            std::string out;
            for (auto const& row : idx.rows) {
                auto const key = display_key(row);
                if (!needle.empty()) {
                    auto const haystack = lower(std::format("{} {}", key, row.title));
                    if (!haystack.contains(needle)) {
                        continue;
                    }
                }
                out += std::format("{}\n", display_heading(row));
            }
            return out;
        }

        [[nodiscard]] std::string render_sections(index const& idx) {
            std::string out;
            for (auto const& row : idx.rows) {
                if (row.depth > 2) {
                    continue;
                }
                out += std::format("{}: {}\n", row.slug, row.title);
            }
            return out;
        }

        [[nodiscard]] std::string render_info(section const& row) {
            std::string out = std::format("slug:   {}\n", row.slug);
            if (!row.key.empty()) {
                out += std::format("key:    {}\n", row.key);
            }
            if (!row.anchor.empty()) {
                out += std::format("anchor: {}\n", row.anchor);
            }
            out += std::format("title:  {}\n", row.title);
            out += std::format("lines:  {}-{}\n", row.first_line, row.last_line);
            if (!row.aliases.empty()) {
                out += "aliases:";
                for (auto const& alias : row.aliases) {
                    out += ' ';
                    out += alias;
                }
                out += '\n';
            }
            return out;
        }

        [[nodiscard]] std::string
        render_hits(std::string_view document, std::vector<hit> const& hits, bool brief, std::size_t max_sections) {
            auto const count = std::min(max_sections, hits.size());
            if (count == 0) {
                return std::string{};
            }

            std::string out = "Related C++ Core Guidelines:\n\n";
            for (std::size_t i = 0; i < count; ++i) {
                auto const& hit  = hits[i];
                out             += std::format("- {}{}\n", hit.rule->title, hit.direct ? " [direct]" : "");
                for (auto const& item : hit.items) {
                    auto const label  = item.label.empty() ? std::string_view{"snippet"} : std::string_view{item.label};
                    out              += std::format("    {}:{}: {}\n", label, item.line, item.reason);
                }
            }

            if (!brief) {
                out += '\n';
                for (std::size_t i = 0; i < count; ++i) {
                    auto const text  = render_section(document, *hits[i].rule, false);
                    out             += text;
                    if (!text.empty() && text.back() != '\n') {
                        out += '\n';
                    }
                    if (i + 1 < count) {
                        out += '\n';
                    }
                }
            }
            return out;
        }

        [[nodiscard]] std::string render_resolved(
          std::string_view                   document,
          std::vector<section const*> const& rows,
          std::size_t                        max_sections,
          bool                               brief) {
            auto const  count = std::min(max_sections, rows.size());
            std::string out;
            for (std::size_t i = 0; i < count; ++i) {
                auto const& row = *rows[i];
                if (brief) {
                    out += std::format("{}\n", display_heading(row));
                    continue;
                }
                auto const text  = render_section(document, row, false);
                out             += text;
                if (!text.empty() && text.back() != '\n') {
                    out += '\n';
                }
                if (i + 1 < count) {
                    out += '\n';
                }
            }
            return out;
        }

        [[nodiscard]] std::string read_snippet_file(std::filesystem::path const& path) {
            auto const text = read_file(path);
            if (text.empty()) {
                throw soft_error{std::format("cpp.core: cannot read snippet file {}\n", path.string())};
            }
            return text;
        }

        [[nodiscard]] index build_index(source_file const& source, environment const& env, core_flags const& flags) {
            return load_or_build(
              source.path,
              source.text,
              index_cache_path(source.path, env),
              flags.rebuild || flags.refresh,
              flags.verify);
        }

        void complete_cpp_core(completion_request const& request, std::ostream& out) {
            if (!request.prior_args.empty() &&
                (request.prior_args.back() == "--snippet" || request.prior_args.back() == "--suggest"))
            {
                write_file_candidates(out, request.prefix, request.git_root, request.prior_args);
                return;
            }

            // Completion must never touch the network: only a local source (an
            // override, the repo copy, or the cache) is used.
            environment env;
            env.git_root    = request.git_root;
            env.working_dir = request.git_root;

            std::optional<source_file> source;
            try {
                source = try_load_guidelines(env);
            } catch (...) {
                return;
            }
            if (!source) {
                return;
            }

            index idx;
            try {
                idx = load_or_build(source->path, source->text, index_cache_path(source->path, env), false, false);
            } catch (...) {
                return;
            }

            std::unordered_set<std::string> seen;
            for (auto const& row : idx.rows) {
                std::vector<std::string> candidates;
                candidates.push_back(row.slug);
                if (!row.key.empty()) {
                    candidates.push_back(row.key);
                }
                if (!row.anchor.empty()) {
                    candidates.push_back(row.anchor);
                }
                for (auto const& alias : row.aliases) {
                    candidates.push_back(alias);
                }
                for (auto const& value : candidates) {
                    if (!completion::matches(request.prefix, value) || !seen.insert(value).second) {
                        continue;
                    }
                    completion::write_item(out, value, row.title);
                }
            }
        }

    } // namespace

    static node_task execute_cpp_core(basic_context& v) {
        auto const flags = parse_flags(v.args());

        // Listing and completion are cheap paths that do not need a snippet.
        source_file source = load_guidelines(v.env(), flags.refresh);
        auto const  idx    = build_index(source, v.env(), flags);

        if (flags.list) {
            std::string filter;
            for (auto const& value : flags.positional) {
                if (!filter.empty()) {
                    filter += ' ';
                }
                filter += value;
            }
            {
                std::string const dana_yield_chunk(render_listing(idx, filter));
                co_yield std::string_view(dana_yield_chunk);
            }
            co_return;
        }
        if (flags.sections) {
            {
                std::string const dana_yield_chunk(render_sections(idx));
                co_yield std::string_view(dana_yield_chunk);
            }
            co_return;
        }
        if (flags.coverage) {
            auto const  specific = cpp_core::specific_rule_keys();
            std::string out;
            for (auto const& row : idx.rows) {
                if (row.key.empty()) {
                    continue;
                }
                auto const kind  = specific.contains(row.key)      ? "specific"
                                   : cpp_core::title_has_code(row) ? "title"
                                                                   : "category";
                out             += std::format("{}: {}\n", row.key, kind);
            }
            co_yield out;
            co_return;
        }
        if (flags.info) {
            auto const rows = resolve(idx, *flags.info);
            if (rows.empty()) {
                if (flags.required) {
                    throw soft_error{std::format("cpp.core: no section matches '{}'\n", *flags.info)};
                }
                co_return;
            }
            {
                std::string const dana_yield_chunk(render_info(*rows.front()));
                co_yield std::string_view(dana_yield_chunk);
            }
            co_return;
        }
        if (flags.search) {
            auto const terms = words(*flags.search);
            auto const rows  = search(idx, source.text, terms, flags.max_sections);
            if (rows.empty()) {
                if (flags.required) {
                    throw soft_error{std::format("cpp.core: no section matches '{}'\n", *flags.search)};
                }
                co_return;
            }
            {
                std::string const dana_yield_chunk(render_resolved(source.text, rows, flags.max_sections, flags.brief));
                co_yield std::string_view(dana_yield_chunk);
            }
            co_return;
        }
        if (!flags.positional.empty()) {
            std::string query;
            for (auto const& value : flags.positional) {
                if (!query.empty()) {
                    query += ' ';
                }
                query += value;
            }
            auto const rows = resolve(idx, query);
            if (rows.empty()) {
                if (flags.required) {
                    throw soft_error{std::format("cpp.core: no section matches '{}'\n", query)};
                }
                co_return;
            }
            {
                std::string const dana_yield_chunk(render_resolved(source.text, rows, flags.max_sections, flags.brief));
                co_yield std::string_view(dana_yield_chunk);
            }
            co_return;
        }

        // Analysis mode: --suggest FILE, --snippet FILE, then the accumulated chain
        // context (which already includes any piped stdin), then a pending pipe.
        std::string snippet;
        if (flags.suggest_file) {
            snippet = read_snippet_file(*flags.suggest_file);
        } else if (flags.snippet_file) {
            snippet = read_snippet_file(*flags.snippet_file);
        } else if (!v.text().empty()) {
            snippet = std::string(v.text());
        } else if (v.input().available()) {
            snippet = std::string(v.input().text());
        }

        if (snippet.empty()) {
            if (flags.required) {
                throw usage_error{
                  std::format("cpp.core: no C++ snippet to analyze\n{}", help_text(render_help_cpp_core))};
            }
            co_return;
        }

        auto const blocks = extract_cpp_blocks(snippet);
        auto const hits   = analyze(idx, blocks, flags.exhaustive);
        if (hits.empty() && flags.required) {
            throw soft_error{"cpp.core: no Core Guidelines rule matched the snippet\n"};
        }
        {
            std::string const dana_yield_chunk(render_hits(source.text, hits, flags.brief, flags.max_sections));
            co_yield std::string_view(dana_yield_chunk);
        }
    }

    static void render_help_cpp_core(std::ostream& os) {
        os << R"EOF(Usage: prompt cpp.core [QUERY...]
       prompt cpp.core --list [FILTER]
       prompt cpp.core --sections
       prompt cpp.core --search TERMS
       prompt cpp.core --info QUERY
       prompt cpp.core --coverage
       prompt cpp.core --suggest [FILE]
       prompt cpp.core --snippet FILE
       prompt <chain context...> .cpp.core

Look up C++ Core Guidelines sections, or analyze a C++ snippet and append the
related guideline sections to the chain context.

A QUERY is a slug (`state-preconditions`), a rule key (`I.5`), an anchor
(`ri-pre`), a title, or a prefix of one. With no query, the accumulated chain
context (for example the output of `.spp`) is analyzed.

The Guidelines Markdown is downloaded and cached on first use. Set
PROMPT_CPP_GUIDELINES to a local CppCoreGuidelines.md, or place one at
cpp/Guidelines.md. PROMPT_CPP_CACHE_DIR overrides the cache directory.

Options:
  --list [FILTER]      List every section, optionally filtered by text
  --sections           List the top-level sections
  --search TERMS       Search titles and bodies (all terms must match)
  --info QUERY         Show the slug, key, anchor, aliases, and line range
  --coverage           Show how each rule is detected (specific/title/category)
  --suggest [FILE]     Analyze FILE (or the chain context) and list related rules
  --snippet FILE       Analyze FILE instead of the chain context
  --brief              Omit the full guideline text from analysis output
  --required           Fail when a lookup or analysis finds no rule
  --exhaustive         Also report every rule in a category the snippet exercises
  --max-sections N     Cap the number of sections emitted (default 8)
  +refresh             Re-download the Guidelines, then rebuild the index
  +rebuild             Rebuild the index cache from the current source
  +verify              Re-hash the source even when its size and mtime match

Examples:
  prompt .cpp.core state-preconditions
  prompt .cpp.core "State preconditions"
  prompt .cpp.core I.5
  prompt .cpp.core --search ownership
  prompt .spp function_name .cpp.core
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name             = "cpp.core",
      .summary          = "Look up C++ Core Guidelines sections or append the ones related to a snippet.",
      .render_help_fn   = &render_help_cpp_core,
      .step_fn          = &execute_cpp_core,
      .role             = chain_role::sink,
      .complete_fn      = &complete_cpp_core,
      .append_context   = true,
      .files_completion = file_completion::none,
      .category         = dana::tool_category::code,
    });

} // namespace dana
