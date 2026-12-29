#include "highlight.hpp"

#include "parser.hpp"
#include "registry.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::syntax {

    namespace {

        struct cache_entry {
            std::string                 key;
            std::vector<highlight_span> spans;
        };

        struct highlight_cache {
            std::vector<cache_entry> entries;
            std::size_t              bytes = 0;
        };

        constexpr std::size_t kMaxCacheEntries = 64;
        constexpr std::size_t kMaxCacheBytes   = std::size_t{2} * std::size_t{1024} * std::size_t{1024};

        highlight_cache& thread_cache() {
            thread_local highlight_cache cache;
            return cache;
        }

        void cache_store(std::string key, std::vector<highlight_span> spans) {
            auto& cache  = thread_cache();
            cache.bytes += key.size();
            cache.entries.push_back(cache_entry{.key = std::move(key), .spans = std::move(spans)});
            while (
              cache.entries.size() > kMaxCacheEntries || (cache.bytes > kMaxCacheBytes && cache.entries.size() > 1))
            {
                cache.bytes -= cache.entries.front().key.size();
                cache.entries.erase(cache.entries.begin());
            }
        }

        bool starts_with(std::string_view value, std::string_view prefix) noexcept {
            return value.starts_with(prefix);
        }

        using interval_map = std::map<std::size_t, std::pair<std::size_t, token_kind>>;

        void paint(interval_map& intervals, std::size_t begin, std::size_t end, token_kind kind) {
            if (begin >= end) {
                return;
            }
            auto position = intervals.upper_bound(begin);
            if (position != intervals.begin()) {
                auto const previous = std::prev(position);
                if (previous->second.first > begin) {
                    auto const [previous_end, previous_kind] = previous->second;
                    previous->second.first                   = begin;
                    position = intervals.emplace(begin, std::pair{previous_end, previous_kind}).first;
                }
            }
            while (position != intervals.end() && position->first < end) {
                if (position->second.first > end) {
                    auto const [old_end, old_kind] = position->second;
                    position->second               = std::pair{end, old_kind};
                    intervals.emplace(end, std::pair{old_end, old_kind});
                    break;
                }
                position = intervals.erase(position);
            }
            intervals[begin] = std::pair{end, kind};
        }

        std::vector<highlight_span> build_spans(std::string_view language, std::string_view text) {
            auto doc = document::parse(language, text);
            if (!doc.has_value()) {
                return {};
            }
            auto const* entry = detail::find_language(doc->language());
            if (entry == nullptr) {
                return {};
            }
            auto const captures = doc->query(entry->query);

            struct ordered {
                std::size_t begin;
                std::size_t end;
                token_kind  kind;
                std::size_t order;
            };

            std::vector<ordered> spans;
            spans.reserve(captures.size());
            for (std::size_t index = 0; index < captures.size(); ++index) {
                auto const& capture = captures.at(index);
                auto const  kind    = token_kind_for_capture(capture.name);
                if (kind == token_kind::plain || capture.begin >= capture.end || capture.end > text.size()) {
                    continue;
                }
                spans.push_back(ordered{.begin = capture.begin, .end = capture.end, .kind = kind, .order = index});
            }
            std::ranges::sort(spans, [](ordered const& left, ordered const& right) {
                if (left.begin != right.begin) {
                    return left.begin < right.begin;
                }
                if (left.end != right.end) {
                    return left.end > right.end;
                }
                return left.order < right.order;
            });

            interval_map intervals;
            auto const   paint_matching = [&](bool diff_kind) {
                for (auto const& span : spans) {
                    bool const is_diff = span.kind == token_kind::added || span.kind == token_kind::removed;
                    if (is_diff == diff_kind) {
                        paint(intervals, span.begin, span.end, span.kind);
                    }
                }
            };
            paint_matching(false);
            // Diff line captures cover the whole line; paint them last so the
            // added/removed tint wins over inner punctuation and path captures.
            paint_matching(true);
            std::vector<highlight_span> result;
            for (auto const& [begin, value] : intervals) {
                auto const [end, kind] = value;
                if (kind == token_kind::plain || begin >= end) {
                    continue;
                }
                if (!result.empty() && result.back().kind == kind && result.back().end == begin) {
                    result.back().end = end;
                } else {
                    result.push_back(highlight_span{.begin = begin, .end = end, .kind = kind});
                }
            }
            return result;
        }

    } // namespace

    token_kind token_kind_for_capture(std::string_view capture) {
        if (capture.starts_with('@')) {
            capture.remove_prefix(1);
        }
        if (capture == "markup.inserted" || capture == "diff.plus") {
            return token_kind::added;
        }
        if (capture == "markup.deleted" || capture == "diff.minus") {
            return token_kind::removed;
        }
        if (capture == "diff.delta") {
            return token_kind::keyword;
        }
        if (capture == "string.special.key") {
            return token_kind::property;
        }
        if (starts_with(capture, "keyword")) {
            return token_kind::keyword;
        }
        if (starts_with(capture, "string") || starts_with(capture, "character") || starts_with(capture, "escape")) {
            return token_kind::string;
        }
        if (starts_with(capture, "number") || starts_with(capture, "integer") || starts_with(capture, "float")) {
            return token_kind::number;
        }
        if (starts_with(capture, "comment")) {
            return token_kind::comment;
        }
        if (starts_with(capture, "function") || starts_with(capture, "method") || starts_with(capture, "constructor")) {
            return token_kind::function;
        }
        if (starts_with(capture, "type") || starts_with(capture, "class") || starts_with(capture, "struct") ||
            starts_with(capture, "enum") || starts_with(capture, "interface") || starts_with(capture, "namespace") ||
            starts_with(capture, "module"))
        {
            return token_kind::type;
        }
        if (starts_with(capture, "constant") || starts_with(capture, "boolean") || starts_with(capture, "null")) {
            return token_kind::constant;
        }
        if (starts_with(capture, "variable") || starts_with(capture, "parameter")) {
            return token_kind::variable;
        }
        if (starts_with(capture, "property") || starts_with(capture, "field")) {
            return token_kind::property;
        }
        if (starts_with(capture, "operator")) {
            return token_kind::operator_;
        }
        if (starts_with(capture, "punctuation") || starts_with(capture, "delimiter") || starts_with(capture, "bracket"))
        {
            return token_kind::punctuation;
        }
        if (
          starts_with(capture, "preproc") || starts_with(capture, "preprocessor") || starts_with(capture, "directive"))
        {
            return token_kind::preprocessor;
        }
        if (starts_with(capture, "tag")) {
            return token_kind::tag;
        }
        if (starts_with(capture, "attribute")) {
            return token_kind::attribute;
        }
        if (starts_with(capture, "label")) {
            return token_kind::function;
        }
        if (starts_with(capture, "markup.heading")) {
            return token_kind::keyword;
        }
        return token_kind::plain;
    }

    std::vector<highlight_span> highlight(std::string_view language, std::string_view text) {
        auto const canonical = canonical_language(language);
        if (canonical.empty() || text.empty()) {
            return {};
        }
        std::string key;
        key.reserve(canonical.size() + 1 + text.size());
        key += canonical;
        key.push_back('\0');
        key.append(text);

        auto const& cache = thread_cache();
        for (auto const& entry : cache.entries) {
            if (entry.key == key) {
                return entry.spans;
            }
        }
        auto spans = build_spans(canonical, text);
        cache_store(std::move(key), spans);
        return spans;
    }

} // namespace dana::syntax
