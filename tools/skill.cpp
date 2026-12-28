#include "../ai/http.hpp"
#include "../core/env.hpp"
#include "../core/fs.hpp"
#include "../core/process.hpp"
#include "../core/strings.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../toolkit/find_skills.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <nlohmann/json.hpp>
#include <regex>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace dana {

    namespace {

        std::string home_dir() {
            return env::value("HOME");
        }

        std::string skills_dir() {
            auto const base = env::data_home().value_or(std::filesystem::path("/") / ".local" / "share");
            return (base / "agents" / "skills").string();
        }

        std::vector<std::string> legacy_dirs() {
            auto const home = home_dir();
            return {home + "/.agents/skills", home + "/.claude/skills"};
        }

        std::vector<std::string> cache_dirs() {
            auto dirs = legacy_dirs();
            dirs.insert(dirs.begin(), skills_dir());
            return dirs;
        }

        // Project-local skill locations used by the common agent tools. A skill
        // lives at `<dir>/<name>/SKILL.md`, so these are searched before the
        // global cache and let a repo override a personal skill.
        std::vector<std::string> project_skill_dirs(std::filesystem::path const& working_dir,
                                                    std::filesystem::path const& git_root) {
            static constexpr std::array<std::string_view, 6> kRelativeDirs = {
              ".agents/skills",
              ".claude/skills",
              ".opencode/skills",
              ".github/skills",
              ".cursor/skills",
              ".codex/skills",
            };

            if (working_dir.empty()) {
                return {};
            }

            // Walk from the working directory up to the repository root (like the
            // agent tools do), nearest directory first so a nested skill wins.
            std::vector<std::filesystem::path> ancestors;
            auto const                         stop         = git_root.empty() ? working_dir : git_root;
            auto                               dir          = working_dir;
            bool                               reached_stop = false;
            while (true) {
                ancestors.push_back(dir);
                if (dir == stop) {
                    reached_stop = true;
                    break;
                }
                auto const parent = dir.parent_path();
                if (parent.empty() || parent == dir) {
                    break;
                }
                dir = parent;
            }
            if (!reached_stop && !git_root.empty()) {
                // The git root is not an ancestor of the working directory, so
                // only the working directory itself is relevant.
                ancestors.resize(1);
            }

            std::vector<std::string> dirs;
            for (auto const& ancestor : ancestors) {
                for (auto const& relative : kRelativeDirs) {
                    dirs.push_back((ancestor / relative).string());
                }
            }
            return dirs;
        }

        std::vector<std::string> search_dirs(std::filesystem::path const& working_dir,
                                             std::filesystem::path const& git_root) {
            auto       dirs   = project_skill_dirs(working_dir, git_root);
            auto const global = cache_dirs();
            dirs.insert(dirs.end(), global.begin(), global.end());
            return dirs;
        }

        std::vector<std::string> search_dirs(environment const& env) {
            return search_dirs(env.working_dir, env.git_root);
        }

        std::vector<std::string> search_dirs(completion_request const& req) {
            std::error_code error;
            auto const      cwd = std::filesystem::current_path(error);
            return search_dirs(error ? std::filesystem::path{} : cwd, req.git_root);
        }

        // Run a command, capturing stdout. stderr is inherited like a plain `$(...)`
        // capture, or discarded (`2>/dev/null`) when the bash call site redirects it.
        // Returns stdout and the exit code.
        std::string run_capture(
          text::string_views     cmd,
          std::string_view const stdin_data,
          int&                   exit_code,
          bool                   discard_stderr = false) {
            process::command c(cmd);
            c.stdin_data(std::string(stdin_data));
            if (discard_stderr) {
                c.discard_stderr();
            }
            auto const res = c.run();
            exit_code      = res.exit_code;
            return res.stdout_data;
        }

        template <std::size_t N>
        std::string run_capture(
          std::array<std::string, N> cmd,
          std::string_view const     stdin_data,
          int&                       exit_code,
          bool                       discard_stderr = false) {
            return run_capture(text::string_views(cmd), stdin_data, exit_code, discard_stderr);
        }

        template <std::size_t N>
        std::string run_capture(
          std::array<std::string_view, N> cmd,
          std::string_view const          stdin_data,
          int&                            exit_code,
          bool                            discard_stderr = false) {
            return run_capture(text::string_views(cmd), stdin_data, exit_code, discard_stderr);
        }

        // Port of parse_frontmatter: collect lines between the first two "---" lines,
        // then parse them with the same Python one-liner the script uses.
        nlohmann::ordered_json parse_frontmatter(std::filesystem::path const& file) {
            std::ifstream in(file, std::ios::binary);
            if (!in) {
                return nlohmann::ordered_json::object();
            }
            std::string fm;
            bool        in_fm = false;
            std::string line;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (line == "---") {
                    if (in_fm) {
                        break;
                    }
                    in_fm = true;
                    continue;
                }
                if (in_fm) {
                    fm += line + "\n";
                }
            }
            // bash pipes `echo "$fm_lines"`, i.e. fm + an extra trailing newline.
            std::string const stdin_data = fm + "\n";

            // Port of the python one-liner the script pipes the frontmatter into:
            // `^(\w[\w_-]*):\s*(.*)` per line, value stripped and unquoted once when it
            // is wrapped in matching quotes. The result is a flat JSON object —
            // downstream consumers read it with jq, so the exact serialization does
            // not matter, only the keys and values.
            nlohmann::ordered_json data = nlohmann::ordered_json::object();
            std::istringstream     lines_in(stdin_data);
            for (std::string raw; std::getline(lines_in, raw);) {
                if (!raw.empty() && raw.back() == '\r') {
                    raw.pop_back();
                }
                raw              = dana::text::rstrip(raw);
                auto const colon = raw.find(':');
                if (colon == std::string::npos || colon == 0) {
                    continue;
                }
                std::string key = raw.substr(0, colon);
                bool        ok  = (std::isalnum(static_cast<std::uint8_t>(key[0])) != 0) || key[0] == '_';
                for (char const c : key) {
                    if (std::isalnum(static_cast<std::uint8_t>(c)) == 0 && c != '_' && c != '-') {
                        ok = false;
                    }
                }
                if (!ok) {
                    continue;
                }
                std::string value = dana::text::trim(raw.substr(colon + 1));
                if (
                  value.size() >= 2 && value.front() == value.back() && (value.front() == '"' || value.front() == '\''))
                {
                    value = value.substr(1, value.size() - 2);
                }
                data[key] = value;
            }
            return data;
        }

        // The body of a SKILL.md after its YAML frontmatter. A file without
        // frontmatter is returned unchanged. Opencode's skill loader strips the
        // frontmatter the same way before handing the skill to the model.
        std::string read_skill_body(std::filesystem::path const& file) {
            std::ifstream in(file, std::ios::binary);
            if (!in) {
                return {};
            }
            std::string out;
            std::string line;
            bool        started = false;
            bool        closed  = false;
            while (std::getline(in, line)) {
                std::string clean = line;
                if (!clean.empty() && clean.back() == '\r') {
                    clean.pop_back();
                }
                if (!started) {
                    started = true;
                    if (clean == "---") {
                        continue;
                    }
                    closed = true;
                }
                if (!closed) {
                    if (clean == "---") {
                        closed = true;
                    }
                    continue;
                }
                out += line;
                out += '\n';
            }
            return out;
        }

        // The files shipped beside a skill's SKILL.md, sorted and sampled to ten
        // paths, matching opencode's <skill_files> block. Paths are absolute so
        // the model can read them directly (the dispatcher's path alias layer
        // hides the workspace prefix when needed).
        std::vector<std::string> skill_files(std::filesystem::path const& directory) {
            std::vector<std::string> files;
            std::error_code          ec;
            if (!std::filesystem::is_directory(directory, ec)) {
                return files;
            }
            std::filesystem::recursive_directory_iterator it(
              directory,
              std::filesystem::directory_options::skip_permission_denied,
              ec);
            std::filesystem::recursive_directory_iterator const end;
            for (; !ec && it != end; it.increment(ec)) {
                std::error_code fec;
                if (!it->is_regular_file(fec) || fec) {
                    continue;
                }
                if (it->path().filename() == "SKILL.md") {
                    continue;
                }
                files.push_back(it->path().string());
            }
            std::sort(files.begin(), files.end());
            if (files.size() > 10) {
                files.resize(10);
            }
            return files;
        }

        // Wrap a loaded skill in an explicit <skill_content> block, the same
        // shape opencode uses for the skill tool and user-invoked skills. Without
        // the delimiters the chain context would just concatenate raw Markdown
        // with the next segment (a .note, another skill, ...), leaving the model
        // unable to tell where the skill instructions end.
        std::string format_skill(std::filesystem::path const& skill_file, std::string_view fallback_name) {
            auto const        meta      = parse_frontmatter(skill_file);
            std::string const name      = meta.value("name", std::string(fallback_name));
            auto const        directory = skill_file.parent_path();
            auto const        files     = skill_files(directory);

            std::string out;
            out += std::format("<skill_content name=\"{}\">\n", name);
            out += std::format("# Skill: {}\n\n", name);
            out += text::trim(read_skill_body(skill_file));
            out += "\n\n";
            out += std::format("Base directory for this skill: {}\n", directory.string());
            out += "Relative paths in this skill (e.g., scripts/, reference/) are relative to this base directory.\n";
            out += "Note: file list is sampled.\n\n";
            out += "<skill_files>\n";
            for (auto const& file : files) {
                out += std::format("<file>{}</file>\n", file);
            }
            out += "</skill_files>\n";
            out += "</skill_content>";
            return out;
        }

        std::string find_skill_file(std::string_view name, std::vector<std::string> const& dirs) {
            for (auto const& dir : dirs) {
                std::error_code ec;
                auto const      f = std::filesystem::path(dir) / name / "SKILL.md";
                if (std::filesystem::is_regular_file(f, ec)) {
                    return f.string();
                }
            }
            return {};
        }

        void list_cached_skills(std::string& out, std::vector<std::string> const& dirs) {
            bool found = false;
            for (auto const& dir : dirs) {
                std::error_code ec;
                if (!std::filesystem::is_directory(dir, ec)) {
                    continue;
                }
                // bash iterates `"$dir"/*/` (glob => sorted by name).
                std::vector<std::filesystem::path> subdirs;
                std::error_code                    it_ec;
                for (std::filesystem::directory_iterator it(dir, it_ec), end; !it_ec && it != end; it.increment(it_ec))
                {
                    if (it_ec) {
                        break;
                    }
                    if (std::filesystem::is_directory(it->path())) {
                        subdirs.push_back(it->path());
                    }
                }
                std::sort(subdirs.begin(), subdirs.end());
                for (auto const& skill_path : subdirs) {
                    std::error_code fec;
                    auto const      skill_file = skill_path / "SKILL.md";
                    if (!std::filesystem::is_regular_file(skill_file, fec)) {
                        continue;
                    }
                    auto const  meta = parse_frontmatter(skill_file);
                    std::string name = meta.value("name", std::string{});
                    if (name.empty()) {
                        name = skill_path.filename().string();
                    }
                    std::string desc = meta.value("description", std::string{});
                    if (desc.size() > 80) {
                        desc = desc.substr(0, 77) + "...";
                    }
                    std::string field = name;
                    if (field.size() < 24) {
                        field += std::string(24 - field.size(), ' ');
                    }
                    out   += std::format("  {} {}\n", field, desc);
                    found  = true;
                }
            }
            if (!found) {
                out += "  (no cached skills found)\n\n";
                out += std::format("  Skills are cached in: {}\n", skills_dir());
                out += "  Use 'prompt skill <query>' to search and download skills.\n";
            }
        }

        std::vector<std::string> skill_names(std::vector<std::string> const& dirs) {
            std::vector<std::string> names;
            for (auto const& dir : dirs) {
                std::error_code ec;
                if (!std::filesystem::is_directory(dir, ec)) {
                    continue;
                }
                for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                    if (!std::filesystem::is_directory(it->path())) {
                        continue;
                    }
                    std::error_code fec;
                    if (!std::filesystem::is_regular_file(it->path() / "SKILL.md", fec)) {
                        continue;
                    }
                    names.push_back(it->path().filename().string());
                }
            }
            std::sort(names.begin(), names.end());
            names.erase(std::unique(names.begin(), names.end()), names.end());
            return names;
        }

        // Flatten the three registries into one indexed result list. The field
        // shape mirrors what the download path consumes: skills.sh carries a repo
        // and slug, clawhub has no repo, and GitHub has no slug or install count.
        // `flatten_skill_results` keeps the registry's nulls as nulls, so a
        // missing slug/repo/installs never throws.
        nlohmann::json search_skills(std::string_view query) {
            return toolkit::flatten_skill_results(toolkit::find_skills(query, {.scan = 0}));
        }

        // Exact name first, then a case-insensitive regex match, like the jq
        // `select(.name | test($n; "i"))` fallback.
        nlohmann::json find_rec(nlohmann::json const& results, std::string_view name) {
            if (!results.is_array()) {
                return nullptr;
            }
            for (auto const& rec : results) {
                if (rec.value("name", std::string{}) == name) {
                    return rec;
                }
            }
            try {
                std::regex const pattern(std::string(name), std::regex::ECMAScript | std::regex::icase);
                for (auto const& rec : results) {
                    if (std::regex_search(rec.value("name", std::string{}), pattern)) {
                        return rec;
                    }
                }
            } catch (std::regex_error const&) {
                // An invalid pattern simply matches nothing.
                (void) 0;
            }
            return nullptr;
        }

        // Fetch a registry record's SKILL.md into the skills directory. Returns
        // false (leaving no partial directory behind) when the download fails.
        bool download_skill(nlohmann::json const& rec, std::string& err) {
            std::string const           skill_name = rec.value("name", std::string{});
            std::error_code             ec;
            std::filesystem::path const target = std::filesystem::path(skills_dir()) / skill_name;
            std::filesystem::create_directories(target, ec);

            ai::http_request request;
            request.url             = rec.value("url", std::string{});
            request.timeout_seconds = 15;
            std::string body;
            try {
                body = ai::request_text(request);
            } catch (...) {
                body.clear();
            }
            if (body.empty()) {
                std::filesystem::remove_all(target, ec);
                return false;
            }
            std::ofstream out(target / "SKILL.md", std::ios::binary);
            out << body;
            err += "Installed '" + skill_name + "' to " + (target / "SKILL.md").string() + "\n";
            return true;
        }

        std::string
        resolve_or_download_skill(std::string_view skill_name, std::vector<std::string> const& dirs, std::string& err) {
            std::string skill_file = find_skill_file(skill_name, dirs);
            if (!skill_file.empty()) {
                return skill_file;
            }

            err            += std::format("Skill '{}' not cached, downloading...\n", skill_name);
            auto const rec  = find_rec(search_skills(skill_name), skill_name);
            if (rec.is_null()) {
                err += std::format("error: skill '{}' not found in cache or registries\n", skill_name);
                err += std::format("Use 'prompt skill list --remote {}' to search registries.\n", skill_name);
                return {};
            }

            std::string const downloaded_skill  = rec.value("name", std::string{});
            err                                += std::format("Downloading {}...\n", downloaded_skill);
            if (!download_skill(rec, err)) {
                err += std::format("error: failed to download SKILL.md for '{}'\n", downloaded_skill);
                return {};
            }

            return (std::filesystem::path(skills_dir()) / downloaded_skill / "SKILL.md").string();
        }

        static node_task execute_skill() {
            using namespace std::string_literals;
            auto const opts = file_options_or_throw();
            auto const dirs = search_dirs(context.env());

            std::string const first = context.args().empty() ? std::string() : std::string(context.args()[0]);

            // Build the positional arg list (parse_arguments drops --head + value and
            // the value-less --num/--numbered line-number flags).
            auto const positionals = [&] {
                std::vector<std::string> pos;
                for (std::size_t i = 0; i < context.args().size();) {
                    if (context.args()[i] == "--head") {
                        ++i;
                        if (i < context.args().size()) {
                            ++i;
                        }
                    } else if (is_number_flag(context.args()[i])) {
                        ++i;
                    } else {
                        pos.emplace_back(context.args()[i++]);
                    }
                }
                return pos;
            };

            if (first == "list" || first == "install" || first == "uninstall") {
                auto const        pos        = positionals();
                std::string const subcommand = pos.empty() ? std::string() : pos[0];

                if (subcommand == "list") {
                    std::string out;
                    out += "Cached skills:\n\n";
                    list_cached_skills(out, dirs);
                    co_yield out;
                    context.set_folded(true);
                    co_return;
                }

                if (subcommand == "uninstall") {
                    // uninstall_skill uses the raw $1, which for this subcommand is the
                    // word "uninstall" itself.
                    std::string name  = "uninstall";
                    bool        found = false;
                    std::string out;
                    for (auto const& dir : cache_dirs()) {
                        std::error_code ec;
                        auto const      target = std::filesystem::path(dir) / name;
                        if (std::filesystem::is_directory(target, ec)) {
                            std::uintmax_t removed = std::filesystem::remove_all(target, ec);
                            (void) removed;
                            out   += std::format("Uninstalled '{}' from {}\n",
                                                 name,
                                                 (std::filesystem::path(dir) / name).string());
                            found  = true;
                        }
                    }
                    if (!found) {
                        throw soft_error{"error: skill '" + name + "' not found in any cache directory\n"};
                    }
                    co_yield out;
                    context.set_folded(true);
                    co_return;
                }

                if (subcommand == "install") {
                    // install_skill uses the raw $1 ("install"); this hits the network.
                    std::string name = "install";
                    std::string err;
                    err            += std::format("Searching for '{}'...\n", name);
                    auto const rec  = find_rec(search_skills(name), name);
                    if (rec.is_null()) {
                        throw soft_error{err + "error: skill '" + name + "' not found in any registry\n"};
                    }
                    err                          += std::format("Found: {} on {}\n",
                                                                rec.value("name", std::string{}),
                                                                rec.value("board", std::string{}));
                    std::string const skill_name  = rec.value("name", std::string{});
                    err                          += std::format("Downloading {}...\n", skill_name);
                    if (!download_skill(rec, err)) {
                        throw soft_error{err + "error: failed to download SKILL.md for '" + skill_name + "'\n"};
                    }
                    std::string out;
                    out += "\nInstalled skill content:\n\n";
                    out += read_file(std::filesystem::path(skills_dir()) / skill_name / "SKILL.md");
                    context.diagnostic_buffer() = std::move(err);
                    context.set_folded(true);
                    co_yield out;
                    co_return;
                }
            }

            // Default mode: prompt skill <name...> [FILE...]
            auto const pos = positionals();
            if (pos.empty()) {
                throw usage_error{
                  "error: skill name required\n"
                  "Usage: prompt skill <name...> [FILE...]\n"
                  "       prompt skill list   # to see cached skills\n"};
            }

            std::vector<std::string> skill_names_to_load;
            std::vector<std::string> files_to_embed;

            for (auto const& arg : pos) {
                std::error_code             ec;
                std::filesystem::path const file_p(arg);

                // If it exists as a local file and is not an explicitly cached skill name,
                // or if it contains a directory separator, treat as file.
                if (!find_skill_file(arg, dirs).empty()) {
                    skill_names_to_load.push_back(arg);
                } else if (std::filesystem::is_regular_file(file_p, ec)) {
                    files_to_embed.push_back(arg);
                } else {
                    // Not an existing regular file; treat as skill name (to resolve/download)
                    skill_names_to_load.push_back(arg);
                }
            }

            if (skill_names_to_load.empty()) {
                throw usage_error{
                  "error: skill name required\n"
                  "Usage: prompt skill <name...> [FILE...]\n"};
            }

            std::string err;
            std::string out;

            for (auto const& skill_name : skill_names_to_load) {
                auto const skill_file = resolve_or_download_skill(skill_name, dirs, err);
                if (skill_file.empty()) {
                    throw soft_error{std::move(err)};
                }
                if (!out.empty() && out.back() != '\n') {
                    out += '\n';
                }
                out += format_skill(std::filesystem::path(skill_file), skill_name);
                if (!out.empty() && out.back() != '\n') {
                    out += '\n';
                }
            }

            if (context.input().piped()) {
                std::string content(context.input().text());
                while (!content.empty() && content.back() == '\n') {
                    content.pop_back();
                }
                if (!content.empty()) {
                    out += '\n';
                    out += content;
                    out += '\n';
                }
            }

            for (auto const& file : files_to_embed) {
                std::error_code             ec;
                std::filesystem::path const file_p(file);
                if (std::filesystem::is_regular_file(file_p, ec)) {
                    std::string const file_name = file_p.filename().string();
                    std::string const header    = std::format("File: {}\n\n", file_name);
                    std::string const body      = fenced_file_body(
                      infer_lang(std::string_view{file_name}),
                      number_lines(trim_context_nl(read_file(file_p), opts.head_lines), opts.numbered));
                    out += render_file_block(file_name, header, body, {}, context.api_mode());
                } else {
                    err += std::format("Warning: File '{}' not found.\n", file);
                }
            }

            context.diagnostic_buffer() = std::move(err);
            context.set_folded(!out.empty());
            co_yield out;
        }

        static std::string render_help_skill() {
            std::string out;
            out += file_usage_help("skill", "[FILE...]", "some-command", "<name>");
            out += R"EOF(       prompt skill list [--remote <query>]
       prompt skill install <name>
       prompt skill uninstall <name>

Loads a cached skill and outputs its content as an AI prompt.
Searches project-local skill directories (.agents/skills, .claude/skills,
.opencode/skills, .github/skills, .cursor/skills, .codex/skills) from the
working directory up to the repository root, then the global cache.
If the skill is not cached, it is downloaded automatically.
Piped stdin and file arguments are embedded as context.
It also manages skills: list, install, and uninstall (see below).

Subcommands:
  list              List locally cached skills
  list --remote Q   Search remote registries for skills matching Q
  install <name>    Download a specific skill by exact name
  uninstall <name>  Remove a cached skill

Options:
)EOF";
            out += file_options_help("the embedded context", true);
            out += R"EOF(
Examples:
  prompt skill docker                      # load cached docker skill
  cat file.cpp | prompt skill cpp-testing  # load skill + embed file
  prompt skill list                        # show cached skills
  prompt skill install docker              # download docker skill
)EOF";
            return out;
        }

        // Subcommands and cached skill names for `prompt skill <TAB>` /
        // `prompt skill install|uninstall <TAB>`.
        static void complete_skill(completion_request const& req, std::ostream& os) {
            static constexpr std::array<dana::completion::item, 3> kSubcommands = {
              {
               {.value = "list", .description = "List locally cached skills"},
               {.value = "install", .description = "Download a specific skill by exact name"},
               {.value = "uninstall", .description = "Remove a cached skill"},
               },
            };
            auto const dirs  = search_dirs(req);
            auto const first = req.prior_args.empty() ? std::string_view{} : req.prior_args.front();
            if (first == "install" || first == "uninstall") {
                // These subcommands only touch the global cache.
                for (auto const& name : skill_names(cache_dirs())) {
                    if (dana::completion::matches(req.prefix, name)) {
                        dana::completion::write_item(os, name, "cached skill");
                    }
                }
                return;
            }
            dana::completion::write_items(os, req.prefix, kSubcommands);
            for (auto const& name : skill_names(dirs)) {
                if (dana::completion::matches(req.prefix, name)) {
                    dana::completion::write_item(os, name, "cached skill");
                }
            }
        }
    } // namespace

    std::string skill_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--head", "--input-head", "--remote"});
        if (operand == "list") {
            return "List skills";
        }
        if (operand == "install") {
            return "Install skill";
        }
        if (operand == "uninstall") {
            return "Uninstall skill";
        }
        if (!operand.empty()) {
            return "Skill " + std::string(operand);
        }
        return "Load skill";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name    = "skill",
      .summary = "Loads a cached skill and outputs its content as an AI prompt. If the skill is not cached, it is "
                 "downloaded automatically. Piped stdin and file arguments are embedded as context. It also "
                 "manages skills: list, install, and uninstall (see below).",
      .render_help_fn = &render_help_skill,
      .step_fn        = &execute_skill,
      .complete_fn    = &complete_skill,
      .title_fn       = &skill_title,
      .category       = dana::tool_category::core,
    });

} // namespace dana
