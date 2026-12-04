#include "../core/fs.hpp"
#include "../runtime/prompt_registry.hpp"
#include "../tools/srt2text.hpp"
#include "../tools/subtitle.hpp"
#include "../tools/yt_links.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    namespace {

        // `trimmed="$(printf '%s' "$input" | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//')"`:
        // every line is stripped of leading/trailing whitespace, then command
        // substitution drops the result's trailing newlines.
        std::string trim_lines(std::string_view input) {
            std::string out;
            std::size_t pos = 0;
            while (pos <= input.size()) {
                std::size_t      nl    = input.find('\n', pos);
                bool             last  = nl == std::string_view::npos;
                std::string_view line  = last ? input.substr(pos) : input.substr(pos, nl - pos);
                std::size_t      begin = 0;
                std::size_t      end   = line.size();
                while (begin < end && std::isspace(static_cast<unsigned char>(line[begin])) != 0) {
                    ++begin;
                }
                while (end > begin && std::isspace(static_cast<unsigned char>(line[end - 1])) != 0) {
                    --end;
                }
                out.append(line.substr(begin, end - begin));
                if (last) {
                    break;
                }
                out += '\n';
                pos  = nl + 1;
            }
            while (!out.empty() && out.back() == '\n') {
                out.pop_back();
            }
            return out;
        }

        std::string drop_trailing_newlines(std::string_view text) {
            while (!text.empty() && text.back() == '\n') {
                text.remove_suffix(1);
            }
            return std::string(text);
        }

        // `grep -Eq '^(https?|file)://[^[:space:]]+$'`.
        bool is_url(std::string_view trimmed) {
            if (trimmed.contains('\n')) {
                return false; // multi-line input
            }
            std::string_view rest;
            if (trimmed.starts_with("http://") || trimmed.starts_with("file://")) {
                rest = trimmed.substr(7);
            } else if (trimmed.starts_with("https://")) {
                rest = trimmed.substr(8);
            } else {
                return false;
            }
            if (rest.empty()) {
                return false; // the + needs at least one character
            }
            return std::ranges::all_of(rest, [](char c) {
                return std::isspace(static_cast<unsigned char>(c)) == 0;
            });
        }

        struct fetch_result {
            bool                     ok = false;
            std::string              text;   // srt2text output, trailing newlines dropped
            std::string              link;   // readable video URL, empty when unknown
            std::vector<std::string> errors; // why each subtitle source failed
        };

        bool is_youtube_link(std::string_view link) {
            return link.contains("youtube.com/") || link.contains("youtu.be/");
        }

        // The article request with an optional readable link. YouTube links keep
        // their specific label; every other platform is just a video.
        std::string article_request(std::string_view link) {
            std::string out = "Turn this";
            if (!link.empty()) {
                out += std::format(" [{}]({})", is_youtube_link(link) ? "youtube video" : "video", link);
            }
            out +=
              " into an article and remove the ads, repetition, meaningless stuff and add all key takeaways and "
              "summary notes at the end as well: \n\n\n";
            return out;
        }

        std::string join_errors(std::vector<std::string> const& errors, std::string_view separator) {
            std::string out;
            for (auto const& error : errors) {
                if (!out.empty()) {
                    out += separator;
                }
                out += error;
            }
            return out;
        }

        // `yt.links "$url" | xargs subtitle | srt2text`, stopping at the first
        // failing stage and reporting which one it was.
        fetch_result transform_url(std::string_view url) {
            auto const link = tools::extract_link(url);
            if (link.url.empty() || link.failed) {
                return {
                  .ok     = false,
                  .text   = {},
                  .link   = {},
                  .errors = {"could not extract a video link from the input"},
                };
            }

            auto const subtitle = tools::fetch_subtitles(link.url);
            if (!subtitle.text) {
                return {.ok = false, .text = {}, .link = link.url, .errors = subtitle.errors};
            }

            return {
              .ok     = true,
              .text   = drop_trailing_newlines(tools::srt_to_text(*subtitle.text)),
              .link   = link.url,
              .errors = {},
            };
        }

        // A downloaded media file: prefer the subtitle track embedded in the
        // container, otherwise resolve the file name/metadata to a video URL and
        // fetch its subtitles (works for YouTube, Aparat, Rumble and any other
        // site yt-dlp understands).
        fetch_result transform_file(std::filesystem::path const& file) {
            std::vector<std::string> errors;

            auto const embedded = tools::extract_embedded_subtitles(file);
            if (embedded.text && !embedded.text->empty()) {
                auto const link = tools::extract_link(file.string());
                return {
                  .ok     = true,
                  .text   = drop_trailing_newlines(tools::srt_to_text(*embedded.text)),
                  .link   = link.url,
                  .errors = {},
                };
            }
            errors.emplace_back(
              std::format("embedded subtitles: {}", embedded.error.empty() ? "none found" : embedded.error));

            auto const link = tools::extract_link(file.string());
            if (link.url.empty() || link.failed) {
                errors.emplace_back("could not extract a video link from the file name or metadata");
                return {.ok = false, .text = {}, .link = {}, .errors = std::move(errors)};
            }

            auto const subtitle = tools::fetch_subtitles(link.url);
            if (!subtitle.text) {
                for (auto const& error : subtitle.errors) {
                    errors.push_back(error);
                }
                return {.ok = false, .text = {}, .link = link.url, .errors = std::move(errors)};
            }

            return {
              .ok     = true,
              .text   = drop_trailing_newlines(tools::srt_to_text(*subtitle.text)),
              .link   = link.url,
              .errors = {},
            };
        }

    } // namespace

    static void execute_yt(view const& v, result& r) {
        bool fallback = false;
        for (auto const arg : v.args) {
            if (arg == "--fallback") {
                fallback = true;
            } else {
                throw usage_error{std::format("prompt yt: unexpected argument '{}'\n", arg)};
            }
        }

        // bash checks `[ -t 0 ]`: a piped stdin wins over the clipboard.
        std::string input;
        if (v.in.piped()) {
            input = drop_trailing_newlines(v.in.text());
        } else {
            input = drop_trailing_newlines(clipboard_content(v.env));
            if (input.empty()) {
                throw soft_error{"No input. Pipe a URL or clipboard content.\n"};
            }
        }

        std::string output;
        std::string trimmed = trim_lines(input);
        auto const  file    = tools::existing_file(trimmed);
        if (file || is_url(trimmed)) {
            auto const fetched = file ? transform_file(*file) : transform_url(trimmed);
            if (fetched.ok) {
                output += article_request(fetched.link);
                output += fetched.text;
                r.out   = std::move(output);
                return;
            }
            // A failed fetch is a failure, not a reason to hand the AI a bare URL:
            // --fallback is the explicit opt-in to the old behaviour.
            if (!fallback) {
                std::string details;
                for (auto const& error : fetched.errors) {
                    details += std::format("  {}\n", error);
                }
                if (details.empty()) {
                    details = "  no subtitles found\n";
                }
                throw soft_error{std::format(
                  "prompt yt: could not fetch subtitles for {}\n{}"
                  "  pass --fallback to build the prompt from the URL or file itself\n",
                  trimmed,
                  details)};
            }
            std::string reasons = join_errors(fetched.errors, "; ");
            if (reasons.empty()) {
                reasons = "no subtitles found";
            }
            r.err = std::format("prompt yt: could not fetch subtitles ({}); falling back to the raw {}\n",
                                reasons,
                                file ? "file" : "URL");
        }

        output += article_request({});
        output += input;
        r.out   = std::move(output);
    }

    static void render_help_yt(std::ostream& os) {
        os << R"EOF(Usage: prompt yt [--fallback]

Builds an article-writing prompt from stdin.
A single URL or local media file (plain path or file:// URL) is used to fetch
the subtitles/text first and the prompt fails when that fetch fails. For a local
file the subtitle track embedded in the container is preferred; otherwise the
video link is recovered from the file name or metadata (YouTube, Aparat, Rumble,
and any other site yt-dlp supports) and its subtitles are downloaded.
--fallback keeps the raw input instead of failing.

Options:
  --fallback   Emit the prompt with the raw URL or file instead of failing when the fetch fails
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/prompt_registry.hpp).
    DANA_PROMPT({
      .name = "yt",
      .summary =
        "Builds an article-writing prompt from stdin, fetching subtitles from a URL or a downloaded media file.",
      .execute_fn     = &execute_yt,
      .render_help_fn = &render_help_yt,
    });

} // namespace dana
