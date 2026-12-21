#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/tool_registry.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <vector>

namespace dana {

    namespace {

        // agents.sh embeds with plain-text fences (never ```markdown) because AGENTS.md
        // frequently contains ``` blocks that would break an outer markdown fence.
        // Format matches embed_agent_file: "File: <basename>", ```text, file body
        // (head-capped), ```, wrapped in <file name="..."> delimiters.
        std::string embed_agent_file(std::filesystem::path const& path,
                                     std::optional<std::size_t>   head_lines,
                                     bool const                   api_mode) {
            auto const        name   = path.filename().string();
            std::string const header = std::format("File: {}\n", name);
            std::string const body   = fenced_file_body("text", trim_context_nl(read_file(path), head_lines));
            return render_file_block(name, header, body, {}, api_mode);
        }

        // `stat -Lc '%d:%i'` — device+inode of the target (symlinks followed), used to
        // dedup names that resolve to the same file. Empty on failure (skip).
        std::string target_inode_key(std::filesystem::path const& path) {
            struct stat st{};
            if (::stat(path.c_str(), &st) != 0) {
                return {};
            }
            return std::to_string(st.st_dev) + ":" + std::to_string(static_cast<std::int64_t>(st.st_ino));
        }

    } // namespace

    static void execute_agents_impl(basic_context& v) {
        auto       head_lines = head_lines_or_throw(v);
        bool const dedup      = std::ranges::none_of(v.args(), [](std::string_view arg) {
            return arg == kNoDedupFlag;
        });

        if (v.env().git_root.empty()) {
            throw soft_error{"Error: not inside a git repository.\n"};
        }

        static constexpr std::array<char const*, 7> agent_files = {
          "AGENTS.md",
          "CLAUDE.md",
          "COPILOT.md",
          ".cursorrules",
          ".github/copilot-instructions.md",
          "CONVENTIONS.md",
          "ARCHITECTURE.md",
        };

        std::string           output;
        std::set<std::string> seen;
        file_scope            scope(v.prior());

        // maybe_embed: -f (regular after following symlinks), dedup by inode.
        auto maybe_embed = [&](std::filesystem::path const& path) -> bool {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec) || ec) {
                return false;
            }
            if (dedup && scope.seen(path)) {
                return false;
            }
            auto key = target_inode_key(path);
            if (key.empty()) {
                return false;
            }
            if (!seen.insert(key).second) {
                return false;
            }
            scope.mark(path);
            output += embed_agent_file(path, head_lines, v.api_mode());
            return true;
        };

        for (auto const* name : agent_files) {
            maybe_embed(v.env().git_root / name);
        }

        // Walk upward from the working directory to the repository root, so a
        // nested package's own AGENTS.md is injected too. The root files above
        // are already embedded and deduplicated by inode.
        {
            std::filesystem::path              dir  = v.env().working_dir;
            std::filesystem::path              root = v.env().git_root;
            std::vector<std::filesystem::path> chain;
            auto const                         root_text = root.string();
            while (!dir.empty() && dir.string().starts_with(root_text)) {
                chain.push_back(dir);
                if (dir == root) {
                    break;
                }
                auto const parent = dir.parent_path();
                if (parent == dir) {
                    break;
                }
                dir = parent;
            }
            // Nearest first, so the most specific instructions win.
            for (auto const& entry : chain) {
                for (auto const* name : agent_files) {
                    maybe_embed(entry / name);
                }
            }
        }

        // .opencode/*.md, maxdepth 1, regular files only, sorted like `sort -z`.
        std::error_code ec;
        auto            opencode = v.env().git_root / ".opencode";
        if (std::filesystem::is_directory(opencode, ec)) {
            std::vector<std::string> md_paths;
            std::error_code          it_ec;
            for (std::filesystem::directory_iterator it(opencode, it_ec), end; !it_ec && it != end; it.increment(it_ec))
            {
                if (it_ec) {
                    break;
                }
                auto const& p = it->path();
                // find -L ... -name '*.md' -type f : follows symlinks, regular only.
                std::error_code sec;
                if (!std::filesystem::is_regular_file(p, sec) || sec) {
                    continue;
                }
                if (p.extension() != ".md") {
                    continue;
                }
                md_paths.push_back(p.string());
            }
            std::sort(md_paths.begin(), md_paths.end());
            for (auto const& p : md_paths) {
                maybe_embed(std::filesystem::path(p));
            }
        }

        v.out() = std::move(output);
        v.published().set(fact_keys::files, scope.fact());
    }

    static node_task execute_agents(basic_context& ctx) {
        execute_agents_impl(ctx);
        co_return;
    }

    static void render_help_agents(std::ostream& os) {
        os << R"EOF(Usage: prompt agents [--head N]

Find and embed agent instruction files (AGENTS.md, CLAUDE.md, etc.) from the current Git repository root.
This gives the AI project conventions, coding standards, and architectural context before it answers a question.

Searches the git root for any of these files:
  AGENTS.md, CLAUDE.md, COPILOT.md, .cursorrules,
  .github/copilot-instructions.md, CONVENTIONS.md, ARCHITECTURE.md,
  and any *.md inside .opencode/

Options:
  --head N   Keep only the first N lines of each embedded file
  --no-dedup Embed a file even when an earlier prompt already emitted it
  -h, --help Show this help
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "agents",
      .summary        = "Find and embed agent instruction files (AGENTS.md, CLAUDE.md, etc.) from the current Git "
                        "repository root. This gives the AI project conventions, coding standards, and architectural "
                        "context before it answers a question.",
      .render_help_fn = &render_help_agents,
      .step_fn        = &execute_agents,
      .files          = file_effect::embeds,
      .category       = dana::tool_category::core,
      .required       = access::read,
    });

} // namespace dana
