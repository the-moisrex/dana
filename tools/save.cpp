#include "../core/env.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iomanip>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>

namespace dana {

    namespace {

        static std::string render_help_save();
        static std::string render_help_flush();

    } // namespace

    namespace {

        enum struct [[nodiscard]] target_kind : std::uint8_t {
            auto_detect,
            directory,
            file,
        };

        // `.flush` is `.save` followed by `.clear`: the same parsing, preflight and
        // write path, with a different command name in messages and a context reset
        // after a successful write.
        struct command_info {
            std::string_view name;
            std::string (*render_help)();
            bool clear_after = false;
        };

        command_info const kSave{.name = "save", .render_help = &render_help_save};
        command_info const kFlush{.name = "flush", .render_help = &render_help_flush, .clear_after = true};

        std::string prefix(command_info const& cmd) {
            return std::format("prompt {}: ", cmd.name);
        }

        struct save_config {
            std::optional<std::filesystem::path> target;
            bool                                 force       = false;
            bool                                 allow_empty = false;
            target_kind                          kind        = target_kind::auto_detect;
        };

        struct target_plan {
            std::filesystem::path                directory;
            std::optional<std::filesystem::path> file;
        };

        std::string now_stamp() {
            auto const        now   = std::chrono::system_clock::now();
            std::time_t const value = std::chrono::system_clock::to_time_t(now);
            std::tm           local{};
            localtime_r(&value, &local);
            std::ostringstream out;
            out << std::put_time(&local, "%Y%m%d-%H%M%S");
            return out.str();
        }

        std::string safe_stem(std::string_view raw) {
            std::string out;
            for (char const ch : raw) {
                auto const c    = static_cast<std::uint8_t>(ch);
                bool const keep = c >= 0x80U || std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.';
                if (keep) {
                    out.push_back(static_cast<char>(c));
                } else if (!out.empty() && out.back() != '-') {
                    out.push_back('-');
                }
            }
            while (!out.empty() && (out.back() == '-' || out.back() == '.')) {
                out.pop_back();
            }
            while (!out.empty() && (out.front() == '-' || out.front() == '.')) {
                out.erase(out.begin());
            }
            if (out.empty() || out == "." || out == "..") {
                return "prompt-" + now_stamp();
            }
            return out;
        }

        std::filesystem::path derived_name() {
            std::filesystem::path const hinted{std::string(context.prior().get(fact_keys::save_stem).value_or(""))};
            std::filesystem::path       name{safe_stem(hinted.filename().string())};
            if (name.extension().empty()) {
                name += ".md";
            }
            return name;
        }

        std::string xdg_data_home() {
            return env::data_home().value_or(std::filesystem::path{}).string();
        }

        // The directory a `.skill.gen` chain saves into: the same layout the `skill`
        // prompt loads (`<XDG_DATA_HOME>/agents/skills/<name>/SKILL.md`). Nullopt when
        // the chain is not saving a skill or the home directory is unknown.
        std::optional<std::filesystem::path> skill_directory() {
            auto const kind = context.prior().get(fact_keys::save_kind);
            if (!kind || *kind != "skill") {
                return std::nullopt;
            }
            std::string const base = xdg_data_home();
            if (base.empty()) {
                return std::nullopt;
            }
            std::string raw = std::string(context.prior().get(fact_keys::save_stem).value_or(""));
            if (raw.empty()) {
                raw = "skill-" + now_stamp();
            }
            std::string stem = safe_stem(raw);
            if (stem.ends_with(".md")) {
                stem.resize(stem.size() - 3);
            }
            return std::filesystem::path(base) / "agents" / "skills" / stem;
        }

        // A target is a directory when it exists as one, ends in '/', or has no file
        // extension. An existing non-directory (including a regular file) or a name
        // with an extension is an exact file path. --dir/--file override this.
        bool looks_like_directory(std::filesystem::path const& target) {
            std::error_code ec;
            if (std::filesystem::is_directory(target, ec)) {
                return true;
            }
            if (target.string().ends_with('/')) {
                return true;
            }
            if (std::filesystem::exists(target, ec)) {
                return false;
            }
            auto const name = target.filename().string();
            if (!name.empty() && name.front() == '.') {
                return false;
            }
            return target.extension().empty();
        }

        target_plan plan_target(save_config const& cfg) {
            auto const cwd = std::filesystem::current_path();
            if (!cfg.target) {
                return target_plan{.directory = cwd, .file = std::nullopt};
            }

            auto const& target    = *cfg.target;
            bool const  directory = cfg.kind == target_kind::directory ||
                                    (cfg.kind == target_kind::auto_detect && looks_like_directory(target));
            if (directory) {
                return target_plan{.directory = target, .file = std::nullopt};
            }

            auto parent = target.parent_path();
            if (parent.empty()) {
                parent = cwd;
            }
            return target_plan{.directory = parent, .file = target};
        }

        // Find the first existing path component that is not a directory, so an
        // ENOTDIR from create_directories can be reported against the real offender
        // (for example `/tmp/test` when `/tmp/test` is a regular file).
        std::filesystem::path first_non_directory(std::filesystem::path path) {
            while (!path.empty()) {
                std::error_code ec;
                if (std::filesystem::exists(path, ec) && !std::filesystem::is_directory(path, ec)) {
                    return path;
                }
                auto const parent = path.parent_path();
                if (parent.empty() || parent == path) {
                    break;
                }
                path = parent;
            }
            return {};
        }

        void ensure_directory(std::filesystem::path const& directory, command_info const& cmd) {
            std::error_code ec;
            std::filesystem::create_directories(directory, ec);
            if (ec) {
                auto const offender = first_non_directory(directory);
                if (!offender.empty()) {
                    throw soft_error{
                      std::format("{}{} exists but is not a directory\n", prefix(cmd), offender.string())};
                }
                throw soft_error{
                  std::format("{}cannot create {}: {}\n", prefix(cmd), directory.string(), ec.message())};
            }
            if (!std::filesystem::is_directory(directory, ec)) {
                throw soft_error{std::format("{}{} is not a directory\n", prefix(cmd), directory.string())};
            }
        }

        // Creating and removing a probe catches read-only mounts and ACLs, which
        // access(W_OK) would miss. The probe is never the saved file.
        void check_writable_directory(std::filesystem::path const& directory, command_info const& cmd) {
            static std::atomic<unsigned int> counter{0};

            std::filesystem::path probe;
            int                   fd = -1;
            for (int attempt = 0; attempt < 100; ++attempt) {
                probe = directory / (".prompt-save-check-" + std::to_string(static_cast<std::int64_t>(::getpid())) +
                                     "-" + std::to_string(counter.fetch_add(1)));
                fd    = ::open(probe.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
                if (fd >= 0 || errno != EEXIST) {
                    break;
                }
            }
            if (fd < 0) {
                throw soft_error{
                  std::format("{}cannot write in {}: {}\n", prefix(cmd), directory.string(), std::strerror(errno))};
            }

            char const    byte        = '\n';
            ssize_t const written     = ::write(fd, &byte, 1);
            int const     write_error = errno;
            ::close(fd);
            std::error_code ignored;
            std::filesystem::remove(probe, ignored);
            if (written != 1) {
                throw soft_error{std::format(
                  "{}cannot write in {}: {}\n",
                  prefix(cmd),
                  directory.string(),
                  std::strerror(write_error))};
            }
        }

        save_config parse_args(command_info const& cmd) {
            save_config cfg;
            bool        options = true;
            auto        help    = [&] {
                return cmd.render_help();
            };
            auto const set_kind = [&](target_kind kind) {
                if (cfg.kind != target_kind::auto_detect && cfg.kind != kind) {
                    throw usage_error{std::format("{}--dir and --file cannot be combined\n{}", prefix(cmd), help())};
                }
                cfg.kind = kind;
            };

            for (std::string_view const arg : context.args()) {
                if (options && arg == "--") {
                    options = false;
                    continue;
                }
                if (options && arg == "--force") {
                    cfg.force = true;
                    continue;
                }
                if (options && arg == "--allow-empty") {
                    cfg.allow_empty = true;
                    continue;
                }
                if (options && (arg == "--dir" || arg == "--directory")) {
                    set_kind(target_kind::directory);
                    continue;
                }
                if (options && arg == "--file") {
                    set_kind(target_kind::file);
                    continue;
                }
                if (options && arg.starts_with('-')) {
                    throw usage_error{std::format("{}unknown option: {}\n{}", prefix(cmd), arg, help())};
                }
                if (cfg.target) {
                    throw usage_error{std::format("{}provide at most one file or directory\n{}", prefix(cmd), help())};
                }
                if (arg.empty()) {
                    throw usage_error{std::format("{}the target path is empty\n", prefix(cmd))};
                }
                cfg.target = std::filesystem::path{std::string(arg)};
            }

            if (cfg.kind == target_kind::file && cfg.target && cfg.target->string().ends_with('/')) {
                throw usage_error{
                  std::format("{}--file needs a file name, not a directory path\n{}", prefix(cmd), help())};
            }
            return cfg;
        }

        void preflight_impl(command_info const& cmd) {
            save_config const cfg  = parse_args(cmd);
            target_plan const plan = plan_target(cfg);

            ensure_directory(plan.directory, cmd);
            if (plan.file) {
                std::error_code ec;
                if (std::filesystem::is_directory(*plan.file, ec)) {
                    throw soft_error{std::format("{}{} is a directory (pass --dir to save inside it)\n",
                                                 prefix(cmd),
                                                 plan.file->string())};
                }
                if (!cfg.force && std::filesystem::exists(*plan.file, ec)) {
                    throw soft_error{std::format("{}{} already exists (pass --force to overwrite)\n",
                                                 prefix(cmd),
                                                 plan.file->string())};
                }
            }
            check_writable_directory(plan.directory, cmd);
        }

        void preflight_save() {
            preflight_impl(kSave);
        }

        void preflight_flush() {
            preflight_impl(kFlush);
        }

        // Whether the arguments name an explicit file/directory. `--dir`/`--file` take
        // no value, and no other save option does, so the first non-option token is the
        // target.
        bool has_positional_target(text::string_views args) {
            bool options = true;
            for (auto const arg : args) {
                if (options && arg == "--") {
                    options = false;
                    continue;
                }
                if (options && (arg == "--force" || arg == "--allow-empty" || arg == "--dir" || arg == "--directory" ||
                                arg == "--file"))
                {
                    continue;
                }
                if (options && arg.starts_with('-')) {
                    continue;
                }
                return true;
            }
            return false;
        }

        // The cheap pre-pass: `.save` with no explicit target wants a derived name, so
        // `.delegate` (a later-executed prompt that already sees every declaration) can
        // ask the AI for one and publish it as `keys::save_stem`.
        void declare_save(declaration& d) {
            if (!has_positional_target(d.args)) {
                declared_of(d).set(fact_keys::save_wants_name, "1");
            }
        }

        void run_save(command_info const& cmd) {
            save_config const cfg = parse_args(cmd);
            std::string const content(context.text());
            if (content.empty() && !cfg.allow_empty) {
                throw soft_error{
                  std::format("{}no context to save (pass --allow-empty to write an empty file)\n", prefix(cmd))};
            }

            target_plan const plan = plan_target(cfg);
            ensure_directory(plan.directory, cmd);

            // An explicit target wins. A nameless `.save` in a `.skill.gen` chain writes
            // the skill into the loader's directory instead of the working directory.
            std::filesystem::path target;
            if (plan.file) {
                target = *plan.file;
            } else if (!cfg.target) {
                if (auto skill_dir = skill_directory()) {
                    ensure_directory(*skill_dir, cmd);
                    target = *skill_dir / "SKILL.md";
                } else {
                    target = plan.directory / derived_name();
                }
            } else {
                target = plan.directory / derived_name();
            }
            std::error_code ec;
            if (std::filesystem::is_directory(target, ec)) {
                throw soft_error{std::format("{}{} is a directory\n", prefix(cmd), target.string())};
            }
            if (!cfg.force && std::filesystem::exists(target, ec)) {
                throw soft_error{
                  std::format("{}{} already exists (pass --force to overwrite)\n", prefix(cmd), target.string())};
            }

            std::filesystem::path temp  = target;
            temp                       += ".tmp." + std::to_string(static_cast<std::int64_t>(::getpid()));
            for (unsigned int attempt = 0; std::filesystem::exists(temp, ec) && attempt < 100; ++attempt) {
                temp  = target;
                temp += ".tmp." + std::to_string(static_cast<std::int64_t>(::getpid())) + "." + std::to_string(attempt);
            }

            std::ofstream file(temp, std::ios::binary | std::ios::trunc);
            if (!file) {
                throw soft_error{std::format("{}cannot write {}\n", prefix(cmd), temp.string())};
            }
            file.write(content.data(), static_cast<std::streamsize>(content.size()));
            if (!content.empty() && content.back() != '\n') {
                file.put('\n');
            }
            file.close();
            if (!file) {
                std::filesystem::remove(temp, ec);
                throw soft_error{std::format("{}failed while writing {}\n", prefix(cmd), target.string())};
            }

            if (!cfg.force && std::filesystem::exists(target, ec)) {
                std::filesystem::remove(temp, ec);
                throw soft_error{
                  std::format("{}{} already exists (pass --force to overwrite)\n", prefix(cmd), target.string())};
            }
            std::filesystem::rename(temp, target, ec);
            if (ec) {
                std::error_code ignored;
                std::filesystem::remove(temp, ignored);
                throw soft_error{std::format("{}cannot write {}: {}\n", prefix(cmd), target.string(), ec.message())};
            }

            context.set_no_clipboard(true);
            context.diagnostic_buffer() = std::format("{}wrote {}\n", prefix(cmd), target.string());
            // `.flush` is `.save` + `.clear`: only a completed write discards the
            // context (a failed save throws above and leaves it intact).
            context.set_clear(cmd.clear_after);
        }

        static node_task execute_save() {
            run_save(kSave);

            co_return;
        }

        static node_task execute_flush() {
            run_save(kFlush);

            co_return;
        }

        static std::string render_save_options() {
            return render_sink_help() +
                   "\nSave options:\n"
                   "  --force         Overwrite an existing file (default: refuse)\n"
                   "  --allow-empty   Write an empty file when the chain context is empty\n"
                   "  --dir, --directory\n"
                   "                  Treat the target as a directory and create it\n"
                   "  --file          Treat the target as the exact file name\n"
                   "  -h, --help      Show this help message\n"
                   "\nNotes:\n"
                   "  - The filename hint is only a basename; directories and unsafe characters\n"
                   "    are sanitized.\n"
                   "  - --with-context has no effect because this sink produces no answer.\n"
                   "  - The saved text is the same sanitized context an AI sink would receive,\n"
                   "    including --head trimming and the redaction legend when applicable.\n";
        }

        static std::string render_help_save() {
            std::string out =
              R"EOF(Usage: prompt <other prompts...> .save [FILE|DIR] [--force] [--allow-empty] [--dir|--file]

Save the accumulated chain context to a file. The sink is passthrough: it writes
the file and leaves the chain context unchanged, so it can sit before another
sink such as `.chat.grok`.

Without a target, the sink uses the filename hint from the nearest successful
preceding prompt (for example `.tse khodro` suggests `tse-khodro`) and writes it
in the current directory with a `.md` extension.

A target that is an existing directory, ends in `/`, or has no file extension
is treated as a directory and created automatically. An existing non-directory,
or a path with an extension such as `report.md`, is the exact file name. Use
--dir or --file to override this. Missing parent directories are created.

The destination directory is created and checked for writability before any
prompt runs, so an invalid target fails fast.

Examples:
  prompt .tse khodro .save
  prompt .tse khodro .tse.codal .save /tmp
  prompt .tse khodro .save /tmp/test        # /tmp/test/tse-khodro.md
  prompt .note "review this" .files a.cpp .save report.md
  prompt .note "review this" .files a.cpp .save --file notes
  prompt .note "review this" .files a.cpp .save .chat.grok

See also: `.flush` saves and then clears, and `.clear` only clears.

)EOF";
            out += render_save_options();
            return out;
        }

        static std::string render_help_flush() {
            std::string out =
              R"EOF(Usage: prompt <other prompts...> .flush [FILE|DIR] [--force] [--allow-empty] [--dir|--file]

Save the accumulated chain context to a file, then clear it so later prompts and
sinks start a new, independent section. This is exactly `.save [FILE|DIR]
[options] .clear`: the file is written and the output so far is kept, while the
context later segments see starts empty.

The context is cleared only after the write succeeds; a refused or failed save
leaves it intact. The target rules, filename hint and preflight are `.save`'s: an
existing directory, a trailing `/` or an extensionless target is created as a
directory, a name with an extension is the exact file (`--dir`/`--file` override).

Examples:
  prompt .tse khodro .flush
  prompt .tse khodro .chat.grok .flush khodro.md .tse foolad .chat.grok .flush foolad.md
  prompt .note "review this" .files a.cpp .flush review.md .note "now fix it" .files a.cpp
)EOF";
            out += render_save_options();
            return out;
        }
    } // namespace

    std::string save_title(tool_title_context const&) {
        return "Save context";
    }

    std::string flush_title(tool_title_context const&) {
        return "Flush context";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name = "save",
      .summary =
        "Save the accumulated chain context to a file, then pass the context through unchanged to later sinks.",
      .render_help_fn = &render_help_save,
      .step_fn        = &execute_save,
      .role           = chain_role::sink,
      .preflight      = &preflight_save,
      .declare        = &declare_save,
      .title_fn       = &save_title,
      .stream_output  = false,
      .category       = dana::tool_category::core,
    });

    // `.flush` shares this file because it is the same write path plus the
    // context reset declared through result::clear.
    DANA_TOOL({
      .name    = "flush",
      .summary = "Save the accumulated chain context to a file, then clear it so later prompts and sinks start a new, "
                 "independent section.",
      .render_help_fn = &render_help_flush,
      .step_fn        = &execute_flush,
      .role           = chain_role::sink,
      .preflight      = &preflight_flush,
      .declare        = &declare_save,
      .title_fn       = &flush_title,
      .stream_output  = false,
      .category       = dana::tool_category::core,
    });

} // namespace dana
