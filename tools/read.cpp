#include "../ai/http.hpp"
#include "../core/env.hpp"
#include "../core/fs.hpp"
#include "../core/hash.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/file_filter.hpp"
#include "../runtime/file_scope.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../runtime/tool_hooks.hpp"
#include "../runtime/tool_result.hpp"
#include "read_url.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dana {

    std::string read_url::raw(std::string_view url) {
        constexpr std::string_view gh = "https://github.com/";
        constexpr std::string_view gl = "https://gitlab.com/";
        constexpr std::string_view bb = "https://bitbucket.org/";
        if (url.starts_with(gh)) {
            std::string_view const rest   = url.substr(gh.size());
            auto const             marker = rest.find("/blob/");
            if (marker != std::string_view::npos) {
                return std::format("https://raw.githubusercontent.com/{}/{}",
                                   rest.substr(0, marker),
                                   rest.substr(marker + 6));
            }
        }
        if (url.starts_with(gl)) {
            std::string_view const rest   = url.substr(gl.size());
            auto const             marker = rest.find("/-/blob/");
            if (marker != std::string_view::npos) {
                return std::format("https://gitlab.com/{}/-/raw/{}", rest.substr(0, marker), rest.substr(marker + 8));
            }
        }
        if (url.starts_with(bb)) {
            std::string_view const rest   = url.substr(bb.size());
            auto const             marker = rest.find("/src/");
            if (marker != std::string_view::npos) {
                return std::format("https://bitbucket.org/{}/raw/{}", rest.substr(0, marker), rest.substr(marker + 5));
            }
        }
        return std::string(url);
    }

    namespace {

        [[nodiscard]] std::filesystem::path download_cache_path(std::string_view url) {
            std::filesystem::path root;
            if (auto override_dir = env::get_nonempty("PROMPT_READ_CACHE_DIR")) {
                root = *override_dir;
            } else if (auto base = env::cache_home()) {
                root = *base / "prompt" / "read";
            } else {
                root = std::filesystem::temp_directory_path() / "prompt-read-cache";
            }
            return root / std::format("{:08x}.cache", hash::fnv1a_32(url));
        }

        [[nodiscard]] std::optional<std::filesystem::path> download_url(
          std::string_view input_url,
          std::string&     error) {
            std::string const url   = read_url::raw(input_url);
            auto              cache = download_cache_path(url);
            std::error_code   ec;
            if (std::filesystem::is_regular_file(cache, ec)) {
                return cache;
            }
            try {
                ai::http_request request;
                request.url             = url;
                request.timeout_seconds = 60;
                request.retries         = 1;
                auto const body         = ai::request_text(request);
                std::filesystem::create_directories(cache.parent_path(), ec);
                if (ec) {
                    error += std::format("read: {}: cannot create download cache: {}\n", input_url, ec.message());
                    return std::nullopt;
                }
                auto const temp = cache.string() + ".tmp";
                {
                    std::ofstream file(temp, std::ios::binary | std::ios::trunc);
                    file.write(body.data(), static_cast<std::streamsize>(body.size()));
                    if (!file) {
                        error += std::format("read: {}: cannot write download cache\n", input_url);
                        return std::nullopt;
                    }
                }
                std::filesystem::rename(temp, cache, ec);
                if (ec) {
                    std::filesystem::remove(temp, ec);
                    if (!std::filesystem::is_regular_file(cache, ec)) {
                        error += std::format("read: {}: cannot save download cache: {}\n", input_url, ec.message());
                        return std::nullopt;
                    }
                }
            } catch (std::exception const& failure) {
                error += std::format("read: {}: download failed: {}\n", input_url, failure.what());
                return std::nullopt;
            }
            return cache;
        }

        // A per-process record of what a file read already returned, so an agent
        // loop that re-reads an unchanged file gets a one-line note instead of the
        // whole body again. Tool calls run in-process (`run_sub_tool`), so this
        // survives across them. A file whose size/mtime changed is re-read, and
        // `--force` bypasses the note entirely.
        struct read_record {
            std::string version;
            std::size_t covered_start = 0; // 1-based first line already shown
            std::size_t covered_end   = 0; // 1-based last line already shown
        };

        std::unordered_map<std::string, read_record>& read_records() {
            static std::unordered_map<std::string, read_record> records;
            return records;
        }

        [[nodiscard]] std::string file_version(std::filesystem::path const& path) {
            std::error_code ec;
            auto const      size = std::filesystem::file_size(path, ec);
            auto const      time = std::filesystem::last_write_time(path, ec);
            return std::to_string(size) + ":" + std::to_string(time.time_since_epoch().count());
        }

        [[nodiscard]] bool has_force_flag(text::string_views args) {
            return std::ranges::find(args, std::string_view{"--force"}) != args.end();
        }

        // --offset N: the 1-based starting position of the read window.
        [[nodiscard]] std::size_t parse_offset(text::string_views args) {
            std::optional<std::size_t> offset;

            for (std::size_t i = 0; i < args.size(); ++i) {
                if (args[i] != "--offset") {
                    continue;
                }

                if (offset || i + 1 >= args.size()) [[unlikely]] {
                    throw usage_error("read: --offset requires exactly one positive integer value\n");
                }

                std::string_view const value  = args[++i];
                std::size_t            parsed = 0;

                auto const [ptr, ec] = std::from_chars(value.begin(), value.end(), parsed);

                if (value.empty() || value.front() < '0' || value.front() > '9' || ec != std::errc{} ||
                    ptr != value.end()) [[unlikely]]
                {
                    throw usage_error(std::format("read: invalid --offset value: {}\n", value));
                }

                if (parsed == 0) [[unlikely]] {
                    throw usage_error(std::format("read: --offset out of range: {}\n", value));
                }

                offset = parsed;
            }

            return offset.value_or(1);
        }

        // Extract FILE... while removing options and their values.
        [[nodiscard]] std::vector<std::string> read_positionals(text::string_views args) {
            std::vector<std::string> result;
            result.reserve(args.size());

            for (std::size_t i = 0; i < args.size(); ++i) {
                std::string_view const arg = args[i];

                if ((arg == "--head" || arg == "--input-head") || arg == "--offset") {
                    ++i;
                } else if (is_number_flag(arg) || arg == kNoDedupFlag || arg == "--force") {
                    continue;
                } else if (arg.size() > 1 && arg.front() == '-' && arg != "-") [[unlikely]] {
                    throw usage_error(std::format("read: unknown option: {}\n", arg));
                } else {
                    result.emplace_back(arg);
                }
            }

            return result;
        }

        // A NUL byte in the first 8 KiB indicates binary content.
        [[nodiscard]] bool is_binary(std::filesystem::path const& path) {
            std::ifstream file(path, std::ios::binary);
            if (!file) [[unlikely]] {
                return false;
            }

            std::array<char, 8192> buffer{};
            file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));

            auto const  count = file.gcount();
            auto* const end   = std::next(buffer.begin(), count);
            return std::find(buffer.begin(), end, '\0') != end;
        }

        void append_truncation(std::string& output, std::size_t next_offset) {
            output += std::format("[Output truncated. Continue reading with offset: {}]\n", next_offset);
        }

        static node_task execute_read() {
            file_options const opts   = file_options_or_throw();
            std::size_t const  offset = parse_offset(context.args());

            // Preserve the existing --head 0 behavior.
            std::size_t const limit = opts.head_lines == 0 ? 1 : opts.head_lines.value_or(2000);

            std::string output;
            std::string error;
            auto const  paths = read_positionals(context.args());
            bool const  force = has_force_flag(context.args());

            // Piped stdin is consumed once and shared with subsequent chain segments.
            if (context.input().available() && paths.empty()) {
                std::string_view const text = context.input().text();
                context.input().spend();

                std::vector<std::string_view> lines;
                lines.reserve(static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n')) + 1);

                for (std::size_t pos = 0; pos < text.size();) {
                    auto const newline = text.find('\n', pos);

                    if (newline == std::string_view::npos) {
                        lines.push_back(text.substr(pos));
                        break;
                    }

                    lines.push_back(text.substr(pos, newline - pos));
                    pos = newline + 1;
                }

                std::size_t const begin = offset - 1;

                std::string     header;
                std::string     body;
                file_attributes attrs;
                // Check before subtracting: size_t arithmetic would otherwise underflow.
                if (begin >= lines.size()) [[unlikely]] {
                    header = "Read stdin, 0 lines\n";
                    attrs.emplace_back("lines", "0");
                } else {
                    std::size_t const end = begin + std::min(limit, lines.size() - begin);

                    header = std::format("Read stdin, lines {}-{}\n", begin + 1, end);
                    attrs.emplace_back("lines", std::format("{}-{}", begin + 1, end));

                    for (std::size_t i = begin; i < end; ++i) {
                        append_numbered_line(body, i + 1, lines[i]);
                    }

                    if (end < lines.size()) {
                        append_truncation(body, end + 1);
                    }
                }

                std::string const out       = render_file_block("stdin", header, body, attrs, context.api_mode());
                context.diagnostic_buffer() = std::move(error);
                context.set_folded(!out.empty());
                co_yield out;
                co_return;
            }

            if (paths.empty()) [[unlikely]] {
                throw usage_error("read: no FILE or DIRECTORY arguments\n");
            }

            file_scope        scope(context.prior());
            file_filter const filter = file_filter::from(context.prior(), context.env());

            for (auto const& original_path : paths) {
                std::string const&                   path_str = original_path;
                std::optional<std::filesystem::path> resolved;
                if (path_str.starts_with("http://") || path_str.starts_with("https://")) {
                    if (!has(context.granted(), access::network_read)) {
                        error += "read: network access is not granted\n";
                        continue;
                    }
                    resolved = download_url(path_str, error);
                } else {
                    resolved = filter.resolve(context.env(), path_str);
                }
                if (!resolved) {
                    warn_missing_file(error, path_str);
                    continue;
                }

                auto const&     path = *resolved;
                std::error_code ec;
                auto const      status = std::filesystem::status(path, ec);

                if (ec) {
                    error += std::format("read: {}: cannot stat \"{}\": {}\n", path_str, path.string(), ec.message());
                    continue;
                }

                if (std::filesystem::is_directory(status)) {
                    std::vector<std::string>                  entries;
                    std::filesystem::directory_iterator       it(path, ec);
                    std::filesystem::directory_iterator const end_it;

                    if (ec) [[unlikely]] {
                        error += std::format("read: {}: {}\n", path_str, ec.message());
                        continue;
                    }

                    for (; it != end_it; it.increment(ec)) {
                        if (ec) [[unlikely]] {
                            break;
                        }
                        entries.push_back(it->path().string());
                    }

                    if (ec) [[unlikely]] {
                        error += std::format("read: {}: {}\n", path_str, ec.message());
                        continue;
                    }

                    std::ranges::sort(entries);

                    std::size_t const begin = offset - 1;

                    std::string     header;
                    std::string     body;
                    file_attributes attrs;
                    if (begin >= entries.size()) [[unlikely]] {
                        header = std::format("Read directory {}, 0 entries\n", path_str);
                        attrs.emplace_back("entries", "0");
                    } else {
                        std::size_t const end = begin + std::min(limit, entries.size() - begin);

                        header = std::format("Read directory {}, entries {}-{}\n", path_str, begin + 1, end);
                        attrs.emplace_back("entries", std::format("{}-{}", begin + 1, end));

                        for (std::size_t i = begin; i < end; ++i) {
                            body += entries[i];
                            body += '\n';
                        }

                        if (end < entries.size()) {
                            append_truncation(body, end + 1);
                        }
                    }
                    output += render_directory_block(path_str, header, body, attrs, context.api_mode());
                } else if (std::filesystem::is_regular_file(status)) {
                    if (!filter.selected(path)) {
                        continue;
                    }
                    if (opts.dedup && scope.seen(path)) {
                        continue;
                    }

                    if (is_binary(path)) [[unlikely]] {
                        error += std::format("read: {}: binary content, skipped\n", path_str);
                        continue;
                    }

                    std::ifstream file(path);
                    if (!file) [[unlikely]] {
                        warn_missing_file(error, path_str);
                        continue;
                    }

                    // Read the whole file once: the total line count is needed for the
                    // delta note and the cache, and the requested window is a slice.
                    std::vector<std::string> lines;
                    {
                        std::string line;
                        while (std::getline(file, line)) {
                            lines.push_back(std::move(line));
                        }
                    }

                    std::size_t const total     = lines.size();
                    std::size_t const begin0    = offset - 1 < total ? offset - 1 : total;
                    std::size_t       requested = begin0 + limit;
                    requested                   = std::min(requested, total);
                    std::string const version   = file_version(path);
                    std::string const key       = path.string();

                    read_record* cached = nullptr;
                    if (opts.dedup && !force) {
                        auto const it = read_records().find(key);
                        if (it != read_records().end() && it->second.version == version) {
                            cached = &it->second;
                        }
                    }

                    std::string     header;
                    file_attributes attrs;
                    std::size_t     show_start = begin0;    // 0-based first line to emit
                    std::size_t     show_end   = requested; // 0-based one past the last line
                    bool            redundant  = false;

                    if (cached != nullptr && requested > begin0) {
                        std::size_t const want_first = begin0 + 1;
                        if (want_first >= cached->covered_start && requested <= cached->covered_end) {
                            // The whole window was already shown: say so instead of
                            // re-sending the body.
                            redundant = true;
                            header    = std::format(
                              "Read file {}, lines {}-{} unchanged since the earlier read "
                              "(already shown above; pass --force to see it again)\n",
                              path_str,
                              cached->covered_start,
                              cached->covered_end);
                            attrs.emplace_back("lines",
                                               std::format("{}-{}", cached->covered_start, cached->covered_end));
                            attrs.emplace_back("status", "unchanged");
                        } else if (want_first >= cached->covered_start && want_first <= cached->covered_end &&
                                   requested > cached->covered_end)
                        {
                            // The window overlaps what was shown and runs past it: emit
                            // only the tail so the model still sees the new lines.
                            show_start = cached->covered_end;
                            header     = std::format(
                              "Read file {}, lines {}-{} (continuing; lines {}-{} already shown)\n",
                              path_str,
                              show_start + 1,
                              show_end,
                              cached->covered_start,
                              cached->covered_end);
                            attrs.emplace_back("lines", std::format("{}-{}", show_start + 1, show_end));
                            attrs.emplace_back("status", "continuing");
                            attrs.emplace_back("shown",
                                               std::format("{}-{}", cached->covered_start, cached->covered_end));
                        }
                    }

                    std::string body;
                    if (total == 0 || begin0 >= total) {
                        header = std::format("Read file {}, 0 lines\n", path_str);
                        attrs.clear();
                        attrs.emplace_back("lines", "0");
                    } else if (redundant) {
                        // The header carries the unchanged note; there is no body.
                    } else {
                        if (header.empty()) {
                            header = std::format("Read file {}, lines {}-{}\n", path_str, show_start + 1, show_end);
                            attrs.emplace_back("lines", std::format("{}-{}", show_start + 1, show_end));
                        }
                        for (std::size_t index = show_start; index < show_end; ++index) {
                            append_numbered_line(body, index + 1, lines[index]);
                        }

                        if (show_end < total) {
                            append_truncation(body, show_end + 1);
                        }

                        if (opts.dedup && !force) {
                            read_record&      record     = read_records()[key];
                            std::size_t const first_line = show_start + 1;
                            std::size_t const last_line  = show_end;
                            // A new version replaces the old coverage: the old line
                            // range described different content, so keeping it would
                            // mark lines the model never saw in this version as shown.
                            bool const same_version      = record.version == version;
                            record.version               = version;
                            if (!same_version || record.covered_end == 0) {
                                record.covered_start = first_line;
                                record.covered_end   = last_line;
                            } else {
                                record.covered_start = std::min(record.covered_start, first_line);
                                record.covered_end   = std::max(record.covered_end, last_line);
                            }
                        }
                    }

                    output += render_file_block(path_str, header, body, attrs, context.api_mode());
                    scope.mark(path);
                } else [[unlikely]] {
                    error += std::format("read: {}: unsupported file type: \"{}\"\n", path_str, path.string());
                }
            }

            context.diagnostic_buffer() = std::move(error);
            context.set_folded(!output.empty());
            context.published().set(fact_keys::files, scope.fact());
            co_yield output;
        }

    } // namespace

    namespace {

        // Instruction files discovered on demand. The names mirror the initial
        // discovery in `tools/agents.cpp`; the `.opencode/*.md` files are only
        // injected up front.
        constexpr std::array<std::string_view, 7> kInstructionNames = {
          "AGENTS.md",
          "CLAUDE.md",
          "COPILOT.md",
          ".cursorrules",
          ".github/copilot-instructions.md",
          "CONVENTIONS.md",
          "ARCHITECTURE.md",
        };

        std::string canonical_key(std::filesystem::path const& path) {
            return fs::path_key(path.string());
        }

        // True when `dir` is `root` or a descendant of it. Comparing path
        // components avoids the `/repo2` vs `/repo` prefix trap.
        bool is_under(std::filesystem::path const& dir, std::filesystem::path const& root) {
            auto const relative = dir.lexically_relative(root);
            if (relative.empty()) {
                return false;
            }
            auto const first = relative.begin();
            return first == relative.end() || *first != "..";
        }

        // The directories from `dir` up to `root`, nearest first. Empty when
        // `dir` is not under `root`.
        std::vector<std::filesystem::path> upward_chain(std::filesystem::path dir, std::filesystem::path const& root) {
            std::vector<std::filesystem::path> chain;
            if (root.empty() || !is_under(dir, root)) {
                return chain;
            }
            while (!dir.empty()) {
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
            return chain;
        }

        std::string read_instruction(std::filesystem::path const& path, bool api_mode) {
            std::ifstream in(path, std::ios::binary);
            if (!in.good()) {
                return {};
            }
            std::string const body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            auto const        name   = path.filename().string();
            std::string const header = std::format("File: {}\n", name);
            std::string const fenced = fenced_file_body("text", body);
            return render_file_block(name, header, fenced, {}, api_mode);
        }

        // Record the file's current version after a successful read/write, and
        // inject nearby instruction files after a read so a file's own directory
        // instructions reach the model without a separate call.
        void read_after_call(tool_call::call const&   call,
                             tool_result const&       result,
                             tool_hook_context const& ctx,
                             tool_hook_output&        out) {
            if (!ok(result)) {
                return;
            }
            auto& state = file_read_state_for(ctx);
            if (!state.instructions_seeded) {
                state.instructions_seeded = true;
                for (auto const& dir : upward_chain(context.env().working_dir, context.env().git_root)) {
                    for (auto const name : kInstructionNames) {
                        state.seen_instructions.insert(canonical_key(dir / name));
                    }
                }
            }
            for (auto const& file : tool_call::input_strings(call.input, "file")) {
                auto const key   = fs::path_key(file);
                auto const stamp = fs::file_stamp(key);
                if (!stamp.empty()) {
                    state.versions[key] = stamp;
                }

                std::filesystem::path const path{file};
                for (auto const& dir : upward_chain(path.parent_path(), context.env().git_root)) {
                    for (auto const name : kInstructionNames) {
                        auto const      candidate = dir / name;
                        std::error_code ec;
                        if (!std::filesystem::is_regular_file(candidate, ec) || ec) {
                            continue;
                        }
                        auto const canonical = canonical_key(candidate);
                        if (!state.seen_instructions.insert(canonical).second) {
                            continue;
                        }
                        out.extra += read_instruction(candidate, context.api_mode());
                    }
                }
            }
        }

        access read_required_for_call(tool_call::call const& call) {
            for (auto const& file : tool_call::input_strings(call.input, "file")) {
                if (file.starts_with("http://") || file.starts_with("https://")) {
                    return access::network_read;
                }
            }
            return access::none;
        }

        std::string read_repeat_key(tool_call::call const& call, tool_hook_context const& /*ctx*/) {
            std::string key;
            for (auto const& path : tool_call::input_strings(call.input, "file")) {
                auto const canonical  = fs::path_key(path);
                key                  += canonical;
                key                  += '=';
                key                  += fs::file_stamp(canonical);
                key                  += '\0';
            }
            return key;
        }

        static std::string render_help_read() {
            std::string out;
            out += file_usage_help("read", "[--offset N] [FILE...]");
            out += R"EOF(
Read the contents of a file, directory, or HTTP(S) URL, with each text line prefixed by its 1-based line number. Downloads are cached under the user's cache directory.

Directory entries are returned one per line. Use --offset to start at line or entry N and --input-head to limit how many lines or entries are read (default 2000); --head limits the printed output. Files excluded by `.files.exclude` (or outside `.files.only`) are skipped, and a relative path is resolved against `.files.scope` first when that step set one.

Re-reading an unchanged file (same size and mtime) prints a one-line note instead of the body again, so an agent loop does not re-send what it already saw; pass --force to get the full body anyway.

Options:
--offset N        Start reading from line or entry N (1-based, default 1)
--force           Re-read the full body even if an unchanged note was shown
)EOF";
            out += file_options_help("the file or directory content");
            return out;
        }

        std::string read_title(tool_title_context const& ctx) {
            auto const operand = first_title_operand(ctx.args, {"--offset", "--input-head", "--head", "--limit"});
            if (operand.empty()) {
                return "Read";
            }
            if (operand.starts_with("http://") || operand.starts_with("https://")) {
                return "Read URL";
            }
            return "Read " + title_basename(operand);
        }
    } // namespace

    // The tool declaration: a descriptor keeps a pointer to it, so it is a static.

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name = "read",
      .summary =
        "Read the contents of a file, directory, or HTTP(S) URL, with each text line prefixed by its 1-based line "
        "number.",
      .render_help_fn    = &render_help_read,
      .step_fn           = &execute_read,
      .title_fn          = &read_title,
      .permission_action = "read",
      .files             = file_effect::embeds,
      .input             = schema::make_input(
        {
          schema::int_flag("offset", "Start reading from line or entry N (1-based, default 1)"),
          schema::with_input_alias(
            schema::int_flag("input-head", "Keep only the first N lines or entries read (input alias: limit)"),
            "limit"),
          schema::bool_flag("num", "Number the lines"),
          schema::bool_flag("force", "Re-read the full body even if an unchanged note was shown."),
        },
        {
          schema::argument("FILE", "File or directory to read", true, true),
        }),
      .after_call_fn        = &read_after_call,
      .repeat_key_fn        = &read_repeat_key,
      .category             = dana::tool_category::core,
      .required_for_call_fn = &read_required_for_call,
      .required             = access::read,
    });

} // namespace dana
