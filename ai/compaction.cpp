#include "compaction.hpp"

#include "../compress/compress.hpp"
#include "../runtime/signals.hpp"

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dana::ai::compaction {

    namespace {

        using nlohmann::json;

        constexpr std::size_t      kMessageOverhead   = 4;
        constexpr std::string_view kToolHeading       = "### Tool: ";
        constexpr std::size_t      kApiContextTokens  = 128'000;
        constexpr std::size_t      kChatContextTokens = 32'000;
        // Bound the text handed to an LLM summarizer so the summarization call
        // itself cannot overflow its own context window.
        constexpr std::size_t kSummaryInputBytes      = std::size_t{64} * 1024;

        bool is_object_role(json const& message, std::string_view role) {
            return message.is_object() && message.value("role", "") == role;
        }

        bool is_tool(json const& message) {
            return is_object_role(message, "tool");
        }

        bool has_tool_calls(json const& message) {
            return message.is_object() && message.contains("tool_calls") && message["tool_calls"].is_array() &&
                   !message["tool_calls"].empty();
        }

        // The text of a `content` member: a string, or an array of `{type,text}`
        // parts (the multimodal form). Other shapes contribute nothing.
        std::string content_text(json const& message) {
            if (!message.is_object() || !message.contains("content")) {
                return {};
            }
            auto const& content = message["content"];
            if (content.is_string()) {
                return content.get<std::string>();
            }
            if (!content.is_array()) {
                return {};
            }
            std::string out;
            for (auto const& part : content) {
                if (part.is_object() && part.contains("text") && part["text"].is_string()) {
                    out += part["text"].get<std::string>();
                    out += '\n';
                }
            }
            return out;
        }

        std::size_t tool_call_tokens(json const& message) {
            if (!has_tool_calls(message)) {
                return 0;
            }
            std::size_t tokens = 0;
            for (auto const& call : message["tool_calls"]) {
                if (!call.is_object()) {
                    continue;
                }
                tokens += estimate_tokens(call.value("id", ""));
                if (call.contains("function") && call["function"].is_object()) {
                    auto const& function  = call["function"];
                    tokens               += estimate_tokens(function.value("name", ""));
                    tokens               += estimate_tokens(function.value("arguments", ""));
                }
            }
            return tokens;
        }

        std::size_t total_tokens(json const& messages) {
            if (!messages.is_array()) {
                return 0;
            }
            std::size_t tokens = 0;
            for (auto const& message : messages) {
                tokens += estimate_message_tokens(message);
            }
            return tokens;
        }

        bool mentions_focus(std::string_view content, std::vector<std::string> const& focus) {
            return std::ranges::any_of(focus, [content](std::string const& entry) {
                if (entry.empty()) {
                    return false;
                }
                if (content.contains(entry)) {
                    return true;
                }
                // `path:line` — the result may name only the path.
                auto const colon = entry.find(':');
                return colon != std::string::npos && colon != 0 &&
                       content.contains(std::string_view(entry).substr(0, colon));
            });
        }

        struct unit {
            std::size_t start  = 0;
            std::size_t end    = 0; // exclusive
            std::size_t tokens = 0;
            bool        pinned = false;
        };

        std::vector<unit> build_units(json const& messages, std::vector<std::string> const& focus) {
            std::vector<unit> units;
            std::size_t       index = 0;
            while (index < messages.size()) {
                unit current;
                current.start       = index;
                auto const& message = messages[index];
                bool const  pinned  = is_object_role(message, "system") || is_object_role(message, "developer");
                ++index;
                if (has_tool_calls(message)) {
                    // A call and its results are one unit, so a result can never
                    // be kept without the assistant message that issued it.
                    while (index < messages.size() && is_tool(messages[index])) {
                        ++index;
                    }
                }
                current.end    = index;
                current.pinned = pinned;
                for (std::size_t i = current.start; i < current.end; ++i) {
                    current.tokens += estimate_message_tokens(messages[i]);
                    if (is_tool(messages[i]) && mentions_focus(content_text(messages[i]), focus)) {
                        current.pinned = true;
                    }
                }
                units.push_back(current);
            }
            return units;
        }

        void append_range(json& out, json const& messages, unit const& range) {
            for (std::size_t i = range.start; i < range.end; ++i) {
                out.push_back(messages[i]);
            }
        }

        // The last resort: shrink the largest non-system string content until the
        // array fits. Structured fields are left intact; focal results are never
        // truncated.
        void enforce_budget(json& messages, std::size_t available, std::vector<std::string> const& focus) {
            while (total_tokens(messages) > available) {
                std::size_t best_index = std::string::npos;
                std::size_t best_size  = 0;
                for (std::size_t i = 0; i < messages.size(); ++i) {
                    auto const& message = messages[i];
                    if (!message.is_object() || is_object_role(message, "system") ||
                        is_object_role(message, "developer") || !message.contains("content") ||
                        !message["content"].is_string())
                    {
                        continue;
                    }
                    if (mentions_focus(content_text(message), focus)) {
                        continue;
                    }
                    auto const size = message["content"].get_ref<std::string const&>().size();
                    if (size > best_size) {
                        best_size  = size;
                        best_index = i;
                    }
                }
                if (best_index == std::string::npos || best_size == 0) {
                    break;
                }
                std::size_t const over  = total_tokens(messages) - available;
                std::size_t const trim  = over * 3 + 128;
                auto const        text  = messages[best_index]["content"].get<std::string>();
                std::size_t const keep  = text.size() > trim ? text.size() - trim : 0;
                std::string       kept  = text.substr(0, keep);
                kept                   += "\n[truncated: ";
                kept                   += std::to_string(text.size() - keep);
                kept                   += " bytes omitted to fit the context budget]\n";
                if (kept.size() >= text.size()) {
                    // The note alone is as large as what is left; use the minimal
                    // marker so the loop makes progress, then give up if even that
                    // does not shrink the message.
                    kept = "[truncated to fit the context budget]";
                    if (kept.size() >= text.size()) {
                        break;
                    }
                }
                messages[best_index]["content"] = std::move(kept);
            }
        }

        bool starts_tool_block(std::string_view text, std::size_t index) {
            if (text.substr(index, kToolHeading.size()) != kToolHeading) {
                return false;
            }
            return index == 0 || text[index - 1] == '\n';
        }

        struct text_segment {
            std::size_t start = 0;
            std::size_t end   = 0;
            bool        tool  = false;
        };

        std::vector<text_segment> split_text(std::string_view text) {
            std::vector<text_segment> segments;
            std::size_t               position = 0;
            std::size_t               cursor   = 0;
            while (position < text.size()) {
                if (!starts_tool_block(text, position)) {
                    ++position;
                    continue;
                }
                if (position > cursor) {
                    segments.push_back({.start = cursor, .end = position, .tool = false});
                }
                auto const        next = text.find("\n### Tool: ", position);
                std::size_t const end  = next == std::string_view::npos ? text.size() : next + 1;
                segments.push_back({.start = position, .end = end, .tool = true});
                cursor   = end;
                position = end;
            }
            if (cursor < text.size()) {
                segments.push_back({.start = cursor, .end = text.size(), .tool = false});
            }
            return segments;
        }

        // The text of the units that compaction is about to drop, bounded so the
        // summarizer call stays inside its own window. Assistant tool calls are
        // included because their `content` is often empty.
        std::string
        collect_dropped_text(json const& messages, std::vector<unit> const& units, std::vector<bool> const& keep) {
            std::string text;
            for (std::size_t index = 0; index < units.size() && text.size() < kSummaryInputBytes; ++index) {
                if (keep[index]) {
                    continue;
                }
                for (std::size_t i = units[index].start; i < units[index].end && text.size() < kSummaryInputBytes; ++i)
                {
                    auto const&       message = messages[i];
                    std::string const role    = message.value("role", "");
                    if (!role.empty()) {
                        text += role;
                        text += ": ";
                    }
                    text += content_text(message);
                    if (has_tool_calls(message)) {
                        for (auto const& call : message["tool_calls"]) {
                            if (!call.is_object() || !call.contains("function") || !call["function"].is_object()) {
                                continue;
                            }
                            auto const& function  = call["function"];
                            text                 += "\n[call] ";
                            text                 += function.value("name", "");
                            text                 += ' ';
                            text                 += function.value("arguments", "");
                        }
                    }
                    text += '\n';
                }
            }
            if (text.size() >= kSummaryInputBytes) {
                text += "[summary input truncated]\n";
            }
            return text;
        }

        std::string collect_dropped_blocks(
          std::string_view                 text,
          std::vector<text_segment> const& segments,
          std::vector<bool> const&         keep) {
            std::string collected;
            for (std::size_t index = 0; index < segments.size() && collected.size() < kSummaryInputBytes; ++index) {
                if (keep[index] || !segments[index].tool) {
                    continue;
                }
                collected.append(text.substr(segments[index].start, segments[index].end - segments[index].start));
                collected += '\n';
            }
            if (collected.size() >= kSummaryInputBytes) {
                collected += "[summary input truncated]\n";
            }
            return collected;
        }

        std::string summarize_or_empty(options const& opt, std::string_view text) {
            if (!opt.summarize || text.empty()) {
                return {};
            }
            try {
                return opt.summarize(text);
            } catch (...) {
                return {};
            }
        }

    } // namespace

    std::size_t estimate_tokens(std::string_view text) noexcept {
        if (text.empty()) {
            return 0;
        }
        return (text.size() + 2) / 3 + 1;
    }

    std::size_t estimate_message_tokens(json const& message) noexcept {
        try {
            std::size_t tokens  = kMessageOverhead;
            tokens             += estimate_tokens(message.value("role", ""));
            tokens             += estimate_tokens(content_text(message));
            tokens             += tool_call_tokens(message);
            tokens             += estimate_tokens(message.value("tool_call_id", ""));
            return tokens;
        } catch (...) {
            return kMessageOverhead;
        }
    }

    bool enabled(budget const& obj) noexcept {
        return obj.context_tokens > 0;
    }

    std::size_t available(budget const& obj) noexcept {
        if (obj.context_tokens == 0) {
            return 0;
        }
        std::size_t const reserved = obj.reserved_completion + obj.safety_margin + obj.fixed_tokens;
        return obj.context_tokens > reserved ? obj.context_tokens - reserved : 0;
    }

    std::string compress_fenced(std::string_view text, options const& opt) {
        if (!opt.compress || text.empty() || !text.contains("```")) {
            return std::string(text);
        }
        try {
            compress::signals base;
            base.focus = opt.focus;
            base.level = 1;
            compress::options engine_options;
            engine_options.level = 1;
            auto const report    = compress::compress_document(text, std::move(base), engine_options);
            return report.changed ? report.text : std::string(text);
        } catch (...) {
            return std::string(text);
        }
    }

    message_report compact_messages(json const& messages, budget const& limits, options const& opt) {
        message_report report;
        report.messages = messages;
        report.before   = total_tokens(messages);
        report.after    = report.before;
        if (!messages.is_array() || !enabled(limits) || report.before <= available(limits)) {
            return report;
        }

        auto const units = build_units(messages, opt.focus);
        if (units.empty()) {
            return report;
        }

        std::size_t const is_available = available(limits);
        std::vector<bool> keep(units.size(), false);
        std::size_t       used = 0;
        // Keep the newest units first; pinned (system/focal) units are always
        // kept, even when that pushes the result over the budget (the tail
        // truncation below then trims text, never structure).
        for (std::size_t index = units.size(); index-- > 0;) {
            bool const last = index + 1 == units.size();
            if (last || units[index].pinned || used + units[index].tokens <= is_available) {
                keep[index]  = true;
                used        += units[index].tokens;
            }
        }

        // Count the dropped messages first, so the single summary line reports
        // the whole omission rather than only the first dropped unit.
        std::size_t dropped_messages = 0;
        for (std::size_t index = 0; index < units.size(); ++index) {
            if (!keep[index]) {
                dropped_messages += units[index].end - units[index].start;
            }
        }

        json        out             = json::array();
        bool        summary_written = false;
        bool        summary_tried   = false;
        std::string summary_text;
        for (std::size_t index = 0; index < units.size(); ++index) {
            if (!keep[index]) {
                if (!summary_written) {
                    // Insert the summary after any leading system/developer
                    // messages, so the transcript still begins with them.
                    if (!summary_tried) {
                        summary_tried = true;
                        if (opt.summarize) {
                            summary_text = summarize_or_empty(opt, collect_dropped_text(messages, units, keep));
                        }
                    }
                    nlohmann::json summary;
                    summary["role"] = "user";
                    if (!summary_text.empty()) {
                        summary["content"] =
                          "[summary of " + std::to_string(dropped_messages) + " earlier message(s)]\n" + summary_text;
                    } else {
                        summary["content"] = "[compacted: " + std::to_string(dropped_messages) +
                                             " earlier message(s) omitted to fit the context budget]";
                    }
                    out.push_back(std::move(summary));
                    summary_written = true;
                }
                continue;
            }
            append_range(out, messages, units[index]);
        }

        // Compress fenced code in kept tool results. This is the file-content
        // integration: focal paths are passed through the compress signals and
        // are never compressed.
        if (opt.compress) {
            for (auto& message : out) {
                if (!is_tool(message)) {
                    continue;
                }
                auto const text       = content_text(message);
                auto const compressed = compress_fenced(text, opt);
                if (compressed != text) {
                    message["content"] = compressed;
                    ++report.compacted_results;
                }
            }
        }

        // If still over, replace old tool results with a one-line placeholder,
        // oldest first, keeping the newest unit's results and focal results intact.
        if (total_tokens(out) > is_available) {
            std::unordered_set<std::string> newest_ids;
            for (std::size_t i = units.back().start; i < units.back().end; ++i) {
                if (is_tool(messages[i])) {
                    newest_ids.insert(messages[i].value("tool_call_id", ""));
                }
            }
            std::unordered_set<std::string> focal_ids;
            for (auto const& unit : units) {
                if (!unit.pinned) {
                    continue;
                }
                for (std::size_t i = unit.start; i < unit.end; ++i) {
                    if (is_tool(messages[i])) {
                        focal_ids.insert(messages[i].value("tool_call_id", ""));
                    }
                }
            }
            for (auto& message : out) {
                auto const call_id = message.value("tool_call_id", "");
                if (is_tool(message) && !newest_ids.contains(call_id) && !focal_ids.contains(call_id)) {
                    message["content"] = "[compacted: tool result omitted to fit the context budget]";
                }
            }
        }

        enforce_budget(out, is_available, opt.focus);

        report.messages         = std::move(out);
        report.dropped_messages = dropped_messages;
        report.after            = total_tokens(report.messages);
        report.changed = report.after != report.before || dropped_messages != 0 || report.compacted_results != 0;
        return report;
    }

    text_report compact_text(std::string_view text, budget const& limits, options const& opt) {
        text_report report;
        report.text   = std::string(text);
        report.before = estimate_tokens(text);
        report.after  = report.before;
        if (!enabled(limits) || report.before <= available(limits) || text.empty()) {
            return report;
        }

        auto const segments = split_text(text);
        if (segments.empty()) {
            return report;
        }

        // Keep trailing tool blocks that fit; earlier ones become one summary.
        std::vector<bool> keep(segments.size(), true);
        std::size_t       used    = 0;
        std::size_t       dropped = 0;
        for (std::size_t index = segments.size(); index-- > 0;) {
            auto const& segment = segments[index];
            if (!segment.tool) {
                continue;
            }
            std::string_view const body = text.substr(segment.start, segment.end - segment.start);
            auto const             cost = estimate_tokens(body);
            if (used + cost <= available(limits)) {
                keep[index]  = true;
                used        += cost;
            } else {
                keep[index] = false;
                ++dropped;
            }
        }

        std::string out;
        bool        summary_written = false;
        bool        summary_tried   = false;
        std::string summary_text;
        for (std::size_t index = 0; index < segments.size(); ++index) {
            auto const&            segment = segments[index];
            std::string_view const body    = text.substr(segment.start, segment.end - segment.start);
            if (segment.tool && !keep[index]) {
                if (!summary_written) {
                    if (!summary_tried) {
                        summary_tried = true;
                        if (opt.summarize) {
                            summary_text = summarize_or_empty(opt, collect_dropped_blocks(text, segments, keep));
                        }
                    }
                    if (!summary_text.empty()) {
                        out += "### Tool: summary\n[summary of ";
                        out += std::to_string(dropped);
                        out += " earlier tool result(s)]\n";
                        out += summary_text;
                        if (!out.ends_with('\n')) {
                            out += '\n';
                        }
                    } else {
                        out += "### Tool: compacted\n[compacted: ";
                        out += std::to_string(dropped);
                        out += " earlier tool result(s) omitted to fit the context budget]\n";
                    }
                    summary_written = true;
                }
                continue;
            }
            if (segment.tool && opt.compress) {
                auto const compressed = compress_fenced(body, opt);
                if (compressed != body) {
                    out += compressed;
                    ++report.compressed_blocks;
                    continue;
                }
            }
            out += body;
        }

        report.text           = std::move(out);
        report.dropped_blocks = dropped;
        report.after          = estimate_tokens(report.text);
        report.changed        = report.after != report.before || dropped != 0 || report.compressed_blocks != 0;
        return report;
    }

    std::size_t default_context_tokens(bool const native_api) noexcept {
        return native_api ? kApiContextTokens : kChatContextTokens;
    }

} // namespace dana::ai::compaction
