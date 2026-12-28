#include "../core/fs.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "core/strings.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace dana {

    namespace {

        using dana::text::strip_trailing_newlines;

        static node_task execute_git_files() {
            auto opts = file_options_or_throw();

            auto const        file_args = positional_args();
            file_filter const filter    = file_filter::from(context.prior(), context.env());

            // Resolve inputs. With no args the script falls back to `select_files`
            // (fzf -m); the native dispatcher wires select_files(env_of(v)) to that.
            std::vector<std::filesystem::path> selected;
            std::string                        errors;
            if (file_args.empty()) {
                selected = filter.empty() ? select_files(context.env()) : select_files(context.env(), filter);
            } else {
                for (auto const& arg : file_args) {
                    auto resolved = filter.resolve(context.env(), arg);
                    if (!resolved) {
                        errors += std::format("prompt git.files: file not found: {}\n", arg);
                        continue;
                    }
                    if (::access(resolved->c_str(), R_OK) != 0) {
                        errors += "prompt git.files: file not readable: \"" + arg + "\"; resolved to \"" +
                                  resolved->string() + "\"\n";
                        continue;
                    }
                    selected.push_back(*resolved);
                }
            }

            std::optional<std::filesystem::path> git_root;
            if (!context.env().git_root.empty()) {
                git_root = context.env().git_root;
            }

            std::string output;
            file_scope  scope(context.prior());
            for (auto const& file : selected) {
                if (!std::filesystem::exists(file) || !std::filesystem::is_regular_file(file)) {
                    continue;
                }
                if (!filter.selected(file)) {
                    continue;
                }
                if (opts.dedup && scope.seen(file)) {
                    continue;
                }

                auto const rel  = fs::relative_path(file, git_root);
                auto const lang = infer_lang(file.filename());
                auto const raw  = read_file(file);

                // [ -n "$content" ] where content = $(cat) with trailing newlines stripped.
                if (strip_trailing_newlines(raw).empty()) {
                    continue;
                }

                scope.mark(file);
                std::string     header = std::format("File {}", rel.string());
                file_attributes attrs;
                if (opts.head_lines) {
                    header += " (first " + std::to_string(*opts.head_lines) + " lines)";
                    attrs.emplace_back("lines", std::format("1-{}", *opts.head_lines));
                }
                header += "\n\n";
                std::string const body =
                  fenced_file_body(lang, number_lines(trim_context_nl(raw, opts.head_lines), opts.numbered), true);
                output += render_file_block(rel.string(), header, body, attrs, context.api_mode());
            }

            if (!errors.empty()) {
                context.diagnostic_buffer() = std::move(errors);
            }
            co_yield output;
            context.published().set(fact_keys::files, scope.fact());
        }

        static std::string render_help_git_files() {
            std::string out;
            out += file_usage_help("git.files");
            out += R"EOF(
Embeds the given files as Markdown code blocks.
File headings are printed relative to the Git repository root.
If no files are provided, `fzf -m` is used to choose from tracked files.

Options:
)EOF";
            out += file_options_help("each embedded file");
            return out;
        }
    } // namespace

    std::string git_files_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--head", "--input-head"});
        if (!operand.empty()) {
            return "Git files " + title_basename(operand);
        }
        return "Git files";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "git.files",
      .summary        = "Embeds the given files as Markdown code blocks. File headings are printed relative to the Git "
                        "repository root. If no files are provided, `fzf -m` is used to choose from tracked files.",
      .render_help_fn = &render_help_git_files,
      .step_fn        = &execute_git_files,
      .title_fn       = &git_files_title,
      .files          = file_effect::embeds,
      .category       = dana::tool_category::git,
    });

} // namespace dana
