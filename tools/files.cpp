#include "../core/fs.hpp"
#include "../core/git.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace dana {

    namespace fs_std = std::filesystem;

    namespace {

        bool path_is_under(fs_std::path const& path, fs_std::path const& root) {
            auto const rel = path.lexically_normal().lexically_relative(root.lexically_normal());
            if (rel.empty()) {
                return false;
            }
            auto const first = rel.begin();
            return first != rel.end() && *first != "..";
        }

        // Read a regular file as text, returning nullopt for binary content (a NUL
        // byte in the first chunk). Reading in chunks avoids loading a large binary
        // into memory before discovering it is not text.
        std::optional<std::string> read_text_file(fs_std::path const& path) {
            constexpr std::size_t kChunkSize = 64U * 1024U;
            std::ifstream         file(path, std::ios::binary);
            if (!file) {
                return std::nullopt;
            }

            std::string                  content;
            std::array<char, kChunkSize> buffer{};
            while (file) {
                file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                auto const count = file.gcount();
                if (count <= 0) {
                    break;
                }
                std::string_view const chunk(buffer.data(), static_cast<std::size_t>(count));
                if (chunk.contains('\0')) {
                    return std::nullopt;
                }
                content.append(chunk);
            }
            return content;
        }

        void collect_regular_files_from_dir(
          fs_std::path const&        dir_path,
          bool const                 include_all,
          environment const&         env,
          file_filter const&         filter,
          std::vector<fs_std::path>& out_files,
          std::string&               errors) {
            // Inside a Git repository, directory arguments select only tracked files
            // by default. The index lookup is fast and never walks ignored build
            // trees. `+all` opts into a full filesystem walk.
            if (!include_all && !env.git_root.empty() && path_is_under(dir_path, fs_std::path{env.git_root})) {
                try {
                    auto const tracked = git::tracked_files(dir_path.string());
                    for (auto const& relative : tracked) {
                        auto file = dir_path / relative;
                        if (filter.selected(file)) {
                            out_files.push_back(std::move(file));
                        }
                    }
                    return;
                } catch (...) { // NOLINT(bugprone-empty-catch) — fall back to the native walk below.
                }
            }

            std::error_code                            error;
            auto const                                 iter_opts = fs_std::directory_options::skip_permission_denied;
            fs_std::recursive_directory_iterator       iterator(dir_path, iter_opts, error);
            fs_std::recursive_directory_iterator const end;

            if (error) {
                errors +=
                  std::format("prompt files: cannot read directory: \"{}\" ({})\n", dir_path.string(), error.message());
                return;
            }

            while (iterator != end) {
                auto const&     entry_path = iterator->path();
                std::error_code entry_error;
                // Skip hidden directories like .git, .cache, etc., and prune any
                // subtree the active filter excludes instead of visiting its files.
                if (iterator->is_directory(entry_error) &&
                    (entry_path.filename().string().starts_with('.') || filter.excluded(entry_path)))
                {
                    iterator.disable_recursion_pending();
                    iterator.increment(error);
                    if (error) {
                        errors += std::format("prompt files: cannot read directory: \"{}\" ({})\n",
                                              entry_path.string(),
                                              error.message());
                        break;
                    }
                    continue;
                }

                if (iterator->is_regular_file(entry_error) && filter.selected(entry_path)) {
                    if (::access(entry_path.c_str(), R_OK) == 0) {
                        out_files.push_back(entry_path);
                    } else {
                        errors += std::format("prompt files: file not readable: \"{}\"\n", entry_path.string());
                    }
                }
                iterator.increment(error);
                if (error) {
                    errors += std::format("prompt files: cannot read directory: \"{}\" ({})\n",
                                          entry_path.string(),
                                          error.message());
                    break;
                }
            }
        }

        node_task execute_files() {
            auto                          opts        = file_options_or_throw();
            auto const                    raw_args    = context.args();
            bool                          include_all = false;
            std::vector<std::string_view> file_args;
            file_args.reserve(raw_args.size());
            for (std::size_t i = 0; i < raw_args.size(); ++i) {
                auto const arg = raw_args.at(i);
                if (arg == "+all") {
                    include_all = true;
                    continue;
                }
                if (arg == "--head" || arg == "--input-head") {
                    ++i;
                    continue;
                }
                if (is_number_flag(arg) || arg == kNoDedupFlag) {
                    continue;
                }
                file_args.push_back(arg);
            }

            file_filter const filter = file_filter::from(context.prior(), context.env());

            std::vector<fs_std::path> selected_files;
            std::string               errors;

            if (file_args.empty()) [[unlikely]] {
                selected_files = filter.empty() ? select_files(context.env()) : select_files(context.env(), filter);
            } else {
                for (auto const arg : file_args) {
                    auto resolved = filter.resolve(context.env(), arg);
                    if (!resolved) {
                        errors += std::format("prompt files: file or directory not found: {}\n", std::string(arg));
                        continue;
                    }

                    std::error_code error;
                    auto const      status = fs_std::status(*resolved, error);
                    if (error) {
                        errors +=
                          std::format("prompt files: cannot stat \"{}\": {}\n", resolved->string(), error.message());
                        continue;
                    }

                    if (fs_std::is_directory(status)) {
                        collect_regular_files_from_dir(
                          *resolved,
                          include_all,
                          context.env(),
                          filter,
                          selected_files,
                          errors);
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

            std::ranges::sort(selected_files);
            selected_files.erase(std::ranges::unique(selected_files).begin(), selected_files.end());

            std::string              output;
            std::vector<std::string> embedded_paths;
            file_scope               scope(context.prior());

            constexpr std::size_t kMaxReserve   = std::size_t{64} * 1024U * 1024U;
            std::size_t           reserve_bytes = 0;
            for (auto const& file : selected_files) {
                std::error_code error;
                auto const      size = fs_std::file_size(file, error);
                if (!error && size <= kMaxReserve - reserve_bytes) {
                    reserve_bytes += static_cast<std::size_t>(size);
                }
            }
            output.reserve(reserve_bytes);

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
                auto const content = read_text_file(file);
                if (!content || content->empty()) {
                    continue;
                }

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
                append_file_block(output, rel.string(), header, lang, *content, opts, attrs, context.api_mode(), true);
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

        std::string render_help_files() {
            std::string out;
            out += file_usage_help("files [path...]");
            out += R"EOF(
Appends the given fuzzily found files or directory contents as Markdown code blocks.
If a directory is passed, it is recursively traversed for regular files.
Inside a Git repository, a directory selects only Git-tracked files by default;
pass `+all` to walk the filesystem and include untracked and ignored files too.
If you're inside a Git repository, file headings are printed relative to the
repository root.
If no files are provided, `fzf -m` is used to choose them interactively.
Files excluded by `.files.exclude` (or outside `.files.only`) are skipped, and a relative path is resolved
against `.files.scope` first when that step set one.

Options:
  +all            Include untracked and ignored files when walking a directory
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
          schema::mode_flag("all", "Include untracked and ignored files when walking a directory"),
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
