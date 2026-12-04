#include "subtitle.hpp"

#include "../core/process.hpp"
#include "yt_links.hpp"

#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace dana::tools {

    namespace {

        [[nodiscard]] std::string yt_lang(std::string_view lang) {
            if (lang == "eng" || lang == "en" || lang == "en-orig") {
                return "en";
            }
            if (lang == "spa" || lang == "es") {
                return "es";
            }
            if (lang == "fas" || lang == "fa") {
                return "fa";
            }
            if (lang == "fra" || lang == "fr") {
                return "fr";
            }
            if (lang == "ger" || lang == "de") {
                return "de";
            }
            if (lang == "zh-Hans" || lang == "zh") {
                return "zh-CN";
            }
            if (lang == "zh-Hant") {
                return "zh-TW";
            }
            return std::string(lang);
        }

        [[nodiscard]] std::filesystem::path make_temp_dir() {
            static unsigned counter = 0;
            auto const      stamp   = std::chrono::steady_clock::now().time_since_epoch().count();
            auto const path = std::filesystem::temp_directory_path() /
                              std::format("prompt-subtitles-{}-{}-{}", static_cast<long>(::getpid()), stamp, ++counter);
            std::error_code ec;
            std::filesystem::create_directories(path, ec);
            return path;
        }

        struct temp_dir_guard {
            std::filesystem::path path;

            ~temp_dir_guard() {
                std::error_code ec;
                std::filesystem::remove_all(path, ec);
            }
        };

        [[nodiscard]] std::optional<std::string> read_file(std::filesystem::path const& file) {
            std::ifstream in(file, std::ios::binary);
            if (!in) {
                return std::nullopt;
            }
            std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            return data;
        }

        [[nodiscard]] std::optional<std::filesystem::path> find_subtitle(
          std::filesystem::path const& dir,
          std::string_view const       format) {
            std::error_code ec;
            for (auto const& entry : std::filesystem::directory_iterator(dir, ec)) {
                if (ec) {
                    break;
                }
                if (entry.is_regular_file(ec) && entry.path().extension() == "." + std::string(format)) {
                    return entry.path();
                }
            }
            return std::nullopt;
        }

        [[nodiscard]] std::string_view trim_space(std::string_view text) noexcept {
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
                text.remove_prefix(1);
            }
            while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
                text.remove_suffix(1);
            }
            return text;
        }

        // Collapse whitespace to a single line and cap the length so a long
        // yt-dlp banner stays readable in an error message.
        [[nodiscard]] std::string one_line(std::string_view text) {
            constexpr std::size_t max_chars = 400;
            std::string           out;
            bool                  pending_space = false;
            for (char const character : text) {
                if (std::isspace(static_cast<unsigned char>(character)) != 0) {
                    pending_space = !out.empty();
                    continue;
                }
                if (pending_space) {
                    out           += ' ';
                    pending_space  = false;
                }
                out += character;
            }
            if (out.size() > max_chars) {
                out.resize(max_chars);
                out += "...";
            }
            return out;
        }

        // yt-dlp prints warnings and progress before the line that explains the
        // failure; prefer the last `ERROR:` line, else the last non-empty line.
        [[nodiscard]] std::string summarize_stderr(std::string_view text) {
            constexpr std::string_view error_prefix = "ERROR:";
            std::string                last_error;
            std::string                last_line;
            std::size_t                pos = 0;
            while (pos <= text.size()) {
                auto const newline = text.find('\n', pos);
                auto const line    = trim_space(
                  text.substr(pos, newline == std::string_view::npos ? std::string_view::npos : newline - pos));
                if (!line.empty()) {
                    if (line.starts_with(error_prefix)) {
                        last_error = one_line(trim_space(line.substr(error_prefix.size())));
                    } else {
                        last_line = one_line(line);
                    }
                }
                if (newline == std::string_view::npos) {
                    break;
                }
                pos = newline + 1;
            }
            return last_error.empty() ? last_line : last_error;
        }

        struct [[nodiscard]] yt_dlp_result {
            int         exit_code = 0;
            std::string error; // summarized stderr, empty when yt-dlp said nothing
        };

        [[nodiscard]] yt_dlp_result
        run_yt_dlp(std::vector<std::string> const& base, std::string_view const browser, bool const verbose) {
            std::vector<std::string> argv = base;
            if (!browser.empty()) {
                argv.emplace_back("--cookies-from-browser");
                argv.emplace_back(browser);
            }
            process::command command{argv};
            command.discard_stdout();
            command.capture_stderr();
            auto const result = command.run();
            if (verbose && !result.stderr_data.empty()) {
                (void) std::fwrite(result.stderr_data.data(), 1, result.stderr_data.size(), stderr);
            }
            return {.exit_code = result.exit_code, .error = summarize_stderr(result.stderr_data)};
        }

        struct [[nodiscard]] transcript_result {
            std::optional<std::string> text;
            std::string                error;
        };

        // youtube_transcript_api prints its explanation on stdout rather than
        // stderr, so check both when building the failure reason.
        [[nodiscard]] std::string transcript_failure_reason(std::string_view const out, std::string_view const err) {
            constexpr std::string_view marker = "This is most likely caused by:";
            std::string_view           rest   = out;
            if (auto const pos = out.find(marker); pos != std::string_view::npos) {
                rest = out.substr(pos + marker.size());
            } else if (auto const from_err = summarize_stderr(err); !from_err.empty()) {
                return from_err;
            }

            std::size_t pos = 0;
            while (pos <= rest.size()) {
                auto const newline = rest.find('\n', pos);
                auto const line    = trim_space(
                  rest.substr(pos, newline == std::string_view::npos ? std::string_view::npos : newline - pos));
                if (!line.empty()) {
                    return one_line(line);
                }
                if (newline == std::string_view::npos) {
                    break;
                }
                pos = newline + 1;
            }
            return {};
        }

        [[nodiscard]] transcript_result
        from_transcript_api(std::string_view const url, std::string const& lang, std::string const& format) {
            if (!process::tool_exists("youtube_transcript_api")) {
                return {.text = std::nullopt, .error = "not installed"};
            }
            auto const video_id = youtube_id_from_url(url);
            if (!video_id) {
                return {.text = std::nullopt, .error = "could not extract a YouTube video id"};
            }

            std::string api_format = "srt";
            if (format == "vtt" || format == "webvtt") {
                api_format = "webvtt";
            } else if (format == "txt") {
                api_format = "text";
            } else if (format == "json" || format == "pretty") {
                api_format = format;
            }

            std::vector<std::string> const
                       argv{"youtube_transcript_api", "--languages", lang, "--format", api_format, *video_id};
            auto const result = process::command{argv}.capture_stderr().run();
            if (result.exit_code != 0) {
                auto reason = transcript_failure_reason(result.stdout_data, result.stderr_data);
                if (reason.empty()) {
                    reason = std::format("exited {}", result.exit_code);
                }
                return {.text = std::nullopt, .error = std::move(reason)};
            }
            if (result.stdout_data.empty()) {
                return {.text = std::nullopt, .error = "produced no output"};
            }
            if (result.stdout_data.contains("Could not retrieve a transcript") ||
                result.stdout_data.contains("This is most likely caused by:"))
            {
                auto reason = transcript_failure_reason(result.stdout_data, result.stderr_data);
                if (reason.empty()) {
                    reason = "could not retrieve a transcript";
                }
                return {.text = std::nullopt, .error = std::move(reason)};
            }
            return {.text = result.stdout_data, .error = {}};
        }

    } // namespace

    subtitle_result fetch_subtitles(std::string_view url, subtitle_options const& options) {
        temp_dir_guard const guard{.path = make_temp_dir()};

        std::string const lang     = yt_lang(options.lang);
        std::string const outtmpl  = (guard.path / "subtitles.%(ext)s").string();
        std::string const sub_lang = lang + "-orig," + lang;

        std::vector<std::string> const base{
          "yt-dlp",
          "--skip-download",
          "--sub-lang",
          sub_lang,
          "--write-auto-sub",
          "--convert-subs",
          options.format,
          "--sub-format",
          options.format,
          "-o",
          outtmpl,
          std::string(url),
        };

        std::vector<std::string>              errors;
        std::array<std::string_view, 3> const browsers{std::string_view{}, "firefox", "vivaldi"};
        for (auto const browser : browsers) {
            auto const attempt = run_yt_dlp(base, browser, options.verbose);

            // yt-dlp exits non-zero when one requested language fails even when
            // another was downloaded successfully, so a written file wins over
            // the exit code.
            if (auto const file = find_subtitle(guard.path, options.format)) {
                if (auto text = read_file(*file); text && !text->empty()) {
                    return {.text = std::move(text), .errors = {}};
                }
            }

            std::string const label =
              browser.empty() ? "yt-dlp" : std::format("yt-dlp --cookies-from-browser {}", browser);
            std::string reason = attempt.error;
            if (reason.empty()) {
                reason = std::format("no usable {} subtitle file (exit {})", options.format, attempt.exit_code);
            }
            errors.push_back(std::format("{}: {}", label, reason));
        }

        auto transcript = from_transcript_api(url, lang, options.format);
        if (transcript.text) {
            return {.text = std::move(transcript.text), .errors = {}};
        }
        errors.push_back(std::format("youtube_transcript_api: {}",
                                     transcript.error.empty() ? "failed to retrieve a transcript" : transcript.error));
        return {.text = std::nullopt, .errors = std::move(errors)};
    }

    embedded_subtitle_result extract_embedded_subtitles(std::filesystem::path const& file) {
        if (!process::tool_exists("ffmpeg")) {
            return {.text = std::nullopt, .error = "ffmpeg not installed"};
        }

        std::vector<std::string> const
             argv{"ffmpeg", "-nostdin", "-v", "error", "-i", file.string(), "-map", "0:s:0", "-f", "srt", "-"};
        auto result = process::command{argv}.capture_stderr().run();
        if (result.exit_code != 0 || result.stdout_data.empty()) {
            std::string reason = summarize_stderr(result.stderr_data);
            if (reason.empty()) {
                reason = result.exit_code != 0 ? std::format("ffmpeg exited {}", result.exit_code)
                                               : "no embedded subtitle text";
            }
            return {.text = std::nullopt, .error = std::move(reason)};
        }
        return {.text = std::move(result.stdout_data), .error = {}};
    }

} // namespace dana::tools
