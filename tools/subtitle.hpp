#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dana::tools {

    struct [[nodiscard]] subtitle_options {
        std::string lang    = "eng";
        std::string format  = "srt";
        bool        verbose = false;
        bool        cache   = false;
    };

    struct [[nodiscard]] subtitle_result {
        std::optional<std::string> text;   // the subtitle text, empty when every source failed
        std::vector<std::string>   errors; // one human-readable reason per failed source
    };

    // Download subtitles for a video URL. Tries yt-dlp directly, then with the
    // Firefox and Vivaldi cookie stores, and finally youtube_transcript_api when
    // it is installed. A subtitle file written by a partially failing yt-dlp run
    // still counts: yt-dlp exits non-zero when one requested language fails even
    // though another was downloaded. Returns the subtitle text plus the reasons
    // every source failed when nothing was found.
    [[nodiscard]] subtitle_result fetch_subtitles(std::string_view url, subtitle_options const& options = {});

} // namespace dana::tools
