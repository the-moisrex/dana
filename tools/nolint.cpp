#include "../runtime/basic_context.hpp"
#include "../runtime/catalog_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <charconv>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        struct nolint_options {
            std::string                file;
            std::optional<std::size_t> line;
            std::optional<std::size_t> end;
            std::string                checks; // normalized, comma+space separated; "" = bare NOLINT
            bool                       dry_run = false;
        };

        std::size_t parse_line(std::string_view flag, std::string_view value) {
            std::size_t value_out = 0;
            auto const [ptr, ec]  = std::from_chars(value.data(), value.data() + value.size(), value_out);
            if (value.empty() || value.front() < '0' || value.front() > '9' || ec != std::errc{} ||
                ptr != value.data() + value.size() || value_out == 0)
            {
                throw usage_error{"nolint: " + std::string(flag) + " needs a positive line number\n"};
            }
            return value_out;
        }

        std::string normalize_checks(std::string_view raw) {
            std::vector<std::string> parts;
            std::size_t              pos = 0;
            while (pos <= raw.size()) {
                auto const       comma = raw.find(',', pos);
                auto const       end   = comma == std::string_view::npos ? raw.size() : comma;
                std::string_view piece = raw.substr(pos, end - pos);
                while (!piece.empty() && (piece.front() == ' ' || piece.front() == '\t')) {
                    piece.remove_prefix(1);
                }
                while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t')) {
                    piece.remove_suffix(1);
                }
                if (!piece.empty()) {
                    parts.emplace_back(piece);
                }
                if (comma == std::string_view::npos) {
                    break;
                }
                pos = comma + 1;
            }
            std::string out;
            for (std::size_t i = 0; i < parts.size(); ++i) {
                if (i != 0) {
                    out += ", ";
                }
                out += parts[i];
            }
            return out;
        }

        nolint_options parse_nolint_args() {
            nolint_options opts;
            for (std::size_t i = 0; i < context.args().size();) {
                std::string_view const arg       = context.args()[i];
                auto const             value_arg = [&](std::string_view flag) -> std::string_view {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"nolint: " + std::string(flag) + " requires a value\n"};
                    }
                    return context.args()[i + 1];
                };

                if (arg == "--line") {
                    opts.line  = parse_line("--line", value_arg("--line"));
                    i         += 2;
                } else if (arg == "--end") {
                    opts.end  = parse_line("--end", value_arg("--end"));
                    i        += 2;
                } else if (arg == "--check") {
                    opts.checks  = normalize_checks(value_arg("--check"));
                    i           += 2;
                } else if (arg == "--dry-run") {
                    opts.dry_run = true;
                    ++i;
                } else if (arg == "-h" || arg == "--help") {
                    throw usage_error{"nolint: see `prompt nolint --help`\n"};
                } else if (arg.size() > 1 && arg.front() == '-') {
                    throw usage_error{"nolint: unknown option " + std::string(arg) + "\n"};
                } else {
                    if (!opts.file.empty()) {
                        throw usage_error{"nolint: only one <file> may be given\n"};
                    }
                    opts.file = std::string{arg};
                    ++i;
                }
            }

            if (opts.file.empty()) {
                throw usage_error{"nolint: missing <file>\n"};
            }
            if (!opts.line) {
                throw usage_error{"nolint: --line is required\n"};
            }
            if (opts.end && *opts.end < *opts.line) {
                throw usage_error{"nolint: --end must be greater than or equal to --line\n"};
            }
            return opts;
        }

        std::string read_all(std::filesystem::path const& path) {
            std::ifstream input(path, std::ios::binary);
            if (!input) {
                throw soft_error{"nolint: cannot open " + path.string() + "\n"};
            }
            return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        }

        std::vector<std::string> split_lines(std::string_view text) {
            std::vector<std::string> lines;
            std::size_t              pos = 0;
            while (pos < text.size()) {
                auto const  newline = text.find('\n', pos);
                auto const  end     = newline == std::string_view::npos ? text.size() : newline;
                std::string line{text.substr(pos, end - pos)};
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                lines.push_back(std::move(line));
                if (newline == std::string_view::npos) {
                    break;
                }
                pos = newline + 1;
            }
            return lines;
        }

        std::string indent_of(std::string const& line) {
            std::size_t index = 0;
            while (index < line.size() && (line[index] == ' ' || line[index] == '\t')) {
                ++index;
            }
            return line.substr(0, index);
        }

        bool already_suppressed(std::string_view line) {
            return line.find("NOLINT") != std::string_view::npos;
        }

        // Apply one `edit --line N --expect <old> --new <new>` in the same process.
        // Reusing `edit` means nolint inherits its atomic write, stale-snapshot guard
        // and error messages instead of duplicating them.
        void
        run_edit(std::string const& file, std::size_t line, std::string const& old_line, std::string const& new_line) {
            std::vector<std::string>
              argv{"--line", std::to_string(line), "--expect", old_line, "--new", new_line, file};
            text::string_views const args(argv);
            (void) run_sub_tool("edit", args, std::nullopt, nullptr, false);
        }

        std::string comment(std::string_view keyword, std::string const& checks) {
            std::string out  = "// ";
            out             += keyword;
            if (!checks.empty()) {
                out += '(';
                out += checks;
                out += ')';
            }
            return out;
        }

        // `nolint` belongs to a clang-tidy session. The session publishes
        // `tool_extra` (and the legacy marker); either is enough. Availability
        // never authorizes: a direct call still goes through policy.
        bool nolint_tool_available(catalog_context const& ctx) {
            if (ctx.prior == nullptr) {
                return false;
            }
            return ctx.prior->get(fact_keys::clang_tidy).has_value() || tool_extra_contains(ctx, "clang-tidy") ||
                   tool_extra_contains(ctx, "nolint");
        }

        static node_task execute_nolint() {
            nolint_options const opts = parse_nolint_args();
            auto const           path = std::filesystem::path{opts.file};

            auto const        text  = read_all(path);
            auto const        lines = split_lines(text);
            std::size_t const last  = lines.size();

            auto const in_range = [&](std::size_t line) {
                return line >= 1 && line <= last;
            };

            if (!in_range(*opts.line) || (opts.end && !in_range(*opts.end))) {
                throw soft_error{"nolint: " + opts.file + " has only " + std::to_string(last) + " lines\n"};
            }

            std::string const bare = opts.checks.empty() ? "NOLINT" : "NOLINT(" + opts.checks + ")";

            if (!opts.end) {
                std::string const& old_line = lines[*opts.line - 1];
                if (already_suppressed(old_line)) {
                    co_yield "nolint: " + opts.file + ":" + std::to_string(*opts.line) +
                      " already carries a NOLINT comment; no change.\n";
                    co_return;
                }
                std::string const new_line = old_line + " " + comment("NOLINT", opts.checks);
                if (!opts.dry_run) {
                    run_edit(opts.file, *opts.line, old_line, new_line);
                }
                co_yield std::string{opts.dry_run ? "nolint (dry-run): would add " : "nolint: added "} + bare + " to " +
                  opts.file + ":" + std::to_string(*opts.line) + "\n" + new_line + "\n";
                co_return;
            }

            std::string const& first = lines[*opts.line - 1];
            std::string const& back  = lines[*opts.end - 1];
            if (already_suppressed(first) || already_suppressed(back)) {
                co_yield "nolint: " + opts.file + ":" + std::to_string(*opts.line) + "-" + std::to_string(*opts.end) +
                  " already carries a NOLINT comment; no change.\n";
                co_return;
            }

            std::string const begin_line =
              indent_of(first) +
              comment(
                "NOLINT"
                "BEGIN",
                opts.checks);
            std::string const end_line =
              indent_of(back) +
              comment(
                "NOLINT"
                "END",
                opts.checks);
            if (!opts.dry_run) {
                // END first, then BEGIN: inserting before `--line` shifts every later line.
                run_edit(opts.file, *opts.end, back, back + "\n" + end_line);
                run_edit(opts.file, *opts.line, first, begin_line + "\n" + first);
            }
            std::string const wrap = opts.checks.empty() ? std::string{"NOLINT" "BEGIN/NOLINT" "END"}
                                                     : "NOLINT" "BEGIN/NOLINT" "END(" + opts.checks + ")";
            co_yield std::string{opts.dry_run ? "nolint (dry-run): would wrap " : "nolint: wrapped "} + opts.file +
              ":" + std::to_string(*opts.line) + "-" + std::to_string(*opts.end) + " in " + wrap + "\n";
        }

        static std::string render_help_nolint() {
            std::string out;
            out +=
              "Usage: prompt nolint <file> --line N [--end M] [--check NAME[,NAME...]] [--dry-run]\n"
              "\n"
              "Add the proper clang-tidy suppression comment for a diagnostic without a full\n"
              "`edit` call: `// NOLINT(check)` at the end of line N, or wrap lines N..M in a\n"
              "NOLINT block directive when `--end` is given. The line is left untouched if it\n"
              "already carries a NOLINT comment.\n"
              "\n"
              "Options:\n"
              "  --line N      The 1-based line the diagnostic is reported on (required)\n"
              "  --end M       Last line of a range; wraps N..M in a NOLINT block directive\n"
              "  --check NAME  clang-tidy check name(s) to allow, comma-separated (bare NOLINT if omitted)\n"
              "  --dry-run     Report the placement without writing\n"
              "  -h, --help    Show this help\n";
            return out;
        }
    } // namespace

    std::string nolint_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--line", "--end", "--check"});
        if (!operand.empty()) {
            return "Nolint " + title_basename(operand);
        }
        return "Nolint";
    }

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "nolint",
      .summary           = "Add a `// NOLINT(check)` (or NOLINTBEGIN/NOLINTEND range) to a file at a given line, so a "
                           "clang-tidy diagnostic can be suppressed without a full edit.",
      .tool_summary      = "Silence clang-tidy on a line (or a `line`..`end` range) by adding the proper "
                           "NOLINT comment (per-line, or a block directive for a range), so a diagnostic can be "
                           "suppressed without sending the line text through an `edit` call.",
      .render_help_fn    = &render_help_nolint,
      .step_fn           = &execute_nolint,
      .title_fn          = &nolint_title,
      .permission_action = "edit",
      .edits_files       = true,
      .input             = schema::make_input(
        {
          schema::int_flag("line", "The 1-based line the diagnostic is reported on (required)."),
          schema::int_flag("end", "Last line of a range; wraps `line`..`end` in a NOLINT block directive."),
          schema::str_flag("check",
                           "clang-tidy check name(s) to allow, comma-separated; omit for a bare NOLINT.",
                           "CHECK"),
          schema::bool_flag("dry-run", "Report the placement without writing."),
        },
        {schema::argument("file", "The file to annotate.", true)}),
      .tool_available_fn = &nolint_tool_available,
      .category          = dana::tool_category::code,
      .required          = access::write,
    });

} // namespace dana
