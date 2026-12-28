#include "../core/fs.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace dana {

    namespace fs_std = std::filesystem;

    namespace {

        static void collect_regular_files_from_dir(
          fs_std::path const&        dir_path,
          std::vector<fs_std::path>& out_files,
          std::string&               errors) {
            std::error_code                            ec;
            auto const                                 iter_opts = fs_std::directory_options::skip_permission_denied;
            fs_std::recursive_directory_iterator       it(dir_path, iter_opts, ec);
            fs_std::recursive_directory_iterator const end;

            if (ec) {
                errors +=
                  std::format("prompt files: cannot read directory: \"{}\" ({})\n", dir_path.string(), ec.message());
                return;
            }

            std::vector<fs_std::path> dir_files;
            while (it != end) {
                // Skip hidden directories like .git, .cache, etc.
                auto const& p = it->path();
                if (it->is_directory(ec) && p.filename().string().starts_with('.')) {
                    it.disable_recursion_pending();
                    it.increment(ec);
                    continue;
                }

                if (!ec && it->is_regular_file(ec)) {
                    if (::access(p.c_str(), R_OK) == 0) {
                        dir_files.push_back(p);
                    } else {
                        errors += std::format("prompt files: file not readable: \"{}\"\n", p.string());
                    }
                }
                it.increment(ec);
            }

            // Sort to guarantee deterministic output ordering across runs/filesystems
            std::sort(dir_files.begin(), dir_files.end());
            out_files.insert(out_files.end(), dir_files.begin(), dir_files.end());
        }

        static node_task execute_files() {
            auto              opts      = file_options_or_throw();
            auto const        file_args = positional_args();
            file_filter const filter    = file_filter::from(context.prior(), context.env());

            std::vector<fs_std::path> selected_files;
            std::string               errors;

            if (file_args.empty()) [[unlikely]] {
                selected_files = filter.empty() ? select_files(context.env()) : select_files(context.env(), filter);
            } else {
                for (auto const& arg : file_args) {
                    auto resolved = filter.resolve(context.env(), arg);
                    if (!resolved) {
                        errors += std::format("prompt files: file or directory not found: {}\n", std::string(arg));
                        continue;
                    }

                    std::error_code ec;
                    auto const      status = fs_std::status(*resolved, ec);
                    if (ec) {
                        errors +=
                          std::format("prompt files: cannot stat \"{}\": {}\n", resolved->string(), ec.message());
                        continue;
                    }

                    if (fs_std::is_directory(status)) {
                        collect_regular_files_from_dir(*resolved, selected_files, errors);
                    } else if (fs_std::is_regular_file(status)) {
                        if (::access(resolved->c_str(), R_OK) != 0) {
                            errors += "prompt files: file not readable: \"" + std::string(arg) + "\"; resolved to \"" +
                                      resolved->string() + "\"\n";
                            continue;
                        }
                        selected_files.push_back(*resolved);
                    } else {
                        errors += std::format("prompt files: unsupported file type: \"{}\"\n", resolved->string());
                    }
                }
            }

            std::string              output;
            std::vector<std::string> embedded_paths;
            file_scope               scope(context.prior());

            for (auto const& file : selected_files) {
                if (!fs_std::exists(file) || !fs_std::is_regular_file(file)) {
                    continue;
                }
                if (!filter.selected(file)) {
                    continue;
                }
                if (opts.dedup && scope.seen(file)) {
                    continue;
                }

                auto const rel = fs::relative_path(
                  file,
                  context.env().git_root.empty() ? std::nullopt : std::optional(context.env().git_root));
                auto const lang    = infer_lang(file);
                auto const content = read_file(file);

                if (!content.empty()) {
                    embedded_paths.push_back(file.string());
                    scope.mark(file);
                    std::string     header;
                    file_attributes attrs;
                    if (opts.head_lines) {
                        header = std::format("File {} (first {} lines)\n\n", rel.string(), *opts.head_lines);
                        attrs.emplace_back("lines", std::format("1-{}", *opts.head_lines));
                    } else {
                        header = std::format("File {}\n\n", rel.string());
                    }
                    std::string const body =
                      fenced_file_body(lang, number_lines(trim_context(content, opts.head_lines), opts.numbered), true);
                    output += render_file_block(rel.string(), header, body, attrs, context.api_mode());
                }
            }

            if (!errors.empty()) {
                context.diagnostic_buffer() = std::move(errors);
            }
            co_yield output;
            if (!embedded_paths.empty()) {
                context.published().set(fact_keys::save_stem, fs_std::path(embedded_paths.front()).stem().string());
            }
            context.published().set(fact_keys::files, scope.fact());
        }

        static std::string render_help_files() {
            std::string out;
            out += file_usage_help("files [path...]");
            out += R"EOF(
Appends the given fuzzily found files or directory contents as Markdown code blocks.
If a directory is passed, it is recursively traversed for regular files.
If you're inside a Git repository, file headings are printed relative to the
repository root.
If no files are provided, `fzf -m` is used to choose them interactively.
Files excluded by `.files.exclude` (or outside `.files.only`) are skipped, and a relative path is resolved
against `.files.scope` first when that step set one.

Options:
)EOF";
            out += file_options_help("each embedded file");
            return out;
        }

        std::string files_title(tool_title_context const& ctx) {
            auto const operand = first_title_operand(ctx.args, {"--input-head", "--head"});
            if (!operand.empty()) {
                return "Read " + title_basename(operand);
            }
            return "Read files";
        }
    } // namespace

    // The tool declaration: a descriptor keeps a pointer to it, so it is a static.

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "files",
      .summary           = "Appends the given fuzzily found files or directory contents as Markdown code blocks. "
                           "If you're inside a Git repository, file headings are printed relative to the repository root. "
                           "If no files are provided, `fzf -m` is used to choose them interactively.",
      .tool_summary      = "Appends the given fuzzily found files or directory contents as Markdown code blocks. "
                           "If you're inside a Git repository, file headings are printed relative to the repository root.",
      .render_help_fn    = &render_help_files,
      .step_fn           = &execute_files,
      .title_fn          = &files_title,
      .permission_action = "read",
      .files             = file_effect::embeds,
      .input             = schema::make_input(
        {
          schema::int_flag("input-head", "Keep only the first N lines of each embedded file"),
          schema::bool_flag("num", "Number the lines"),
        },
        {
          schema::argument("FILE", "File or directory to embed", false, true),
        }),
      .category = dana::tool_category::core,
      .required = access::read,
    });

} // namespace dana
