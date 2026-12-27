#include "../core/fs.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../toolkit/srt2text.hpp"
#include "../toolkit/subtitle.hpp"
#include "../toolkit/yt_links.hpp"
#include "core/strings.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace dana {

    namespace {

        // Port of `trimmed="$(printf '%s' "$input" | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//')"`:
        // every line is stripped of leading/trailing whitespace (sed works line by
        // line), then command substitution drops the result's trailing newlines.
        using dana::text::trim_lines;

        using dana::text::strip_trailing_newlines;

        // Port of grep -Eq '^https?://[^[:space:]]+$' (summarize.sh's URL test).
        // todo: move this into `core/url` file
        bool is_url(std::string_view trimmed) {
            if (trimmed.contains('\n')) {
                return false; // multi-line input
            }
            std::string_view rest;
            if (trimmed.starts_with("http://")) {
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
                return std::isspace(static_cast<std::uint8_t>(c)) == 0;
            });
        }

        // `yt.links "$url" | xargs subtitle | srt2text`, stopping at the first
        // failing stage.
        // todo: move this into `core/url`
        std::string transform_url(std::string_view const url, bool& ok) {
            auto const link = toolkit::extract_link(url);
            if (link.url.empty() || link.failed) {
                ok = false;
                return {};
            }
            auto const subtitle = toolkit::fetch_subtitles(link.url);
            if (!subtitle.text) {
                ok = false;
                return {};
            }
            ok = true;
            return strip_trailing_newlines(toolkit::srt_to_text(*subtitle.text));
        }

        static node_task execute_summarize() {
            // bash checks `[ -t 0 ]`: a piped stdin wins over the clipboard.
            std::string input;
            if (context.input().piped()) {
                input = strip_trailing_newlines(context.input().text());
            } else {
                input = strip_trailing_newlines(clipboard_content(context.env()));
                if (input.empty()) {
                    throw soft_error{"No input. Pipe a URL or clipboard content.\n"};
                }
            }

            std::string output;
            output += "Summarize this and remove the ads, repetition, meaningless stuff: \n\n";

            auto const trimmed = trim_lines(input);
            if (is_url(trimmed)) {
                bool       is_ok  = false;
                auto const result = transform_url(trimmed, is_ok);
                if (is_ok) {
                    output += result;
                    co_yield output;
                    co_return;
                }
                // transform_url failed: fall back to the raw input.
            }

            output += input;
            co_yield output;
        }

        constexpr std::string_view help_summarize = R"HELP(Usage: prompt summarize

Builds a prompt that summarizes stdin.
If stdin is a single URL, it tries to fetch subtitles/text first.
)HELP";
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "summarize",
      .summary        = "Builds a prompt that summarizes stdin. If stdin is a single URL, it tries to "
                        "fetch subtitles/text first.",
      .render_help_fn = help_summarize | dana::as_help,
      .step_fn        = &execute_summarize,
      .category       = dana::tool_category::other,
    });

} // namespace dana
