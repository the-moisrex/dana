#include "parser.hpp"

#include "registry.hpp"

#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tree_sitter/api.h>
#include <utility>
#include <vector>

namespace dana::syntax {

    class document::impl {
      public:
        impl(std::string lang, std::string source, TSParser* parser_ptr, TSTree* tree_ptr)
          : language_(std::move(lang)),
            text_(std::move(source)),
            parser_(parser_ptr),
            tree_(tree_ptr) {}

        impl(impl const&)            = delete;
        impl& operator=(impl const&) = delete;
        impl(impl&&)                 = delete;
        impl& operator=(impl&&)      = delete;

        ~impl() {
            if (tree_ != nullptr) {
                ts_tree_delete(tree_);
            }
            if (parser_ != nullptr) {
                ts_parser_delete(parser_);
            }
        }

      private:
        friend class document;

        std::string language_;
        std::string text_;
        TSParser*   parser_ = nullptr;
        TSTree*     tree_   = nullptr;
    };

    document::document(std::unique_ptr<impl> state) noexcept : state_(std::move(state)) {}

    document::document(document&& other) noexcept            = default;
    document& document::operator=(document&& other) noexcept = default;
    document::~document()                                    = default;

    std::optional<document> document::parse(std::string_view language, std::string_view text) {
        auto const  canonical = canonical_language(language);
        auto const* entry     = detail::find_language(canonical);
        if (entry == nullptr || text.size() > std::numeric_limits<std::uint32_t>::max()) {
            return std::nullopt;
        }
        TSParser* parser = ts_parser_new();
        if (parser == nullptr) {
            return std::nullopt;
        }
        if (!ts_parser_set_language(parser, entry->grammar())) {
            ts_parser_delete(parser);
            return std::nullopt;
        }
        TSTree* tree = ts_parser_parse_string(parser, nullptr, text.data(), static_cast<std::uint32_t>(text.size()));
        if (tree == nullptr) {
            ts_parser_delete(parser);
            return std::nullopt;
        }
        return document(std::make_unique<impl>(canonical, std::string(text), parser, tree));
    }

    std::string_view document::language() const noexcept {
        return state_->language_;
    }

    std::string_view document::text() const noexcept {
        return state_->text_;
    }

    std::vector<query_capture> document::query(std::string_view source) const {
        std::vector<query_capture> captures;
        if (state_ == nullptr || state_->tree_ == nullptr ||
            state_->text_.size() > std::numeric_limits<std::uint32_t>::max() ||
            source.size() > std::numeric_limits<std::uint32_t>::max())
        {
            return captures;
        }
        auto const* entry = detail::find_language(state_->language_);
        if (entry == nullptr) {
            return captures;
        }
        std::uint32_t error_offset = 0;
        TSQueryError  error_type   = TSQueryErrorNone;
        TSQuery*      query        = ts_query_new(
          entry->grammar(),
          source.data(),
          static_cast<std::uint32_t>(source.size()),
          &error_offset,
          &error_type);
        if (query == nullptr) {
            return captures;
        }
        TSQueryCursor* cursor = ts_query_cursor_new();
        if (cursor == nullptr) {
            ts_query_delete(query);
            return captures;
        }
        ts_query_cursor_exec(cursor, query, ts_tree_root_node(state_->tree_));
        TSQueryMatch match;
        while (ts_query_cursor_next_match(cursor, &match)) {
            for (std::uint32_t index = 0; index < match.capture_count; ++index) {
                auto const&   capture = std::span<TSQueryCapture const>(match.captures, match.capture_count).at(index);
                std::uint32_t length  = 0;
                char const*   name    = ts_query_capture_name_for_id(query, capture.index, &length);
                if (name == nullptr) {
                    continue;
                }
                TSNode const node = capture.node;
                captures.push_back(query_capture{
                  .name  = std::string(name, length),
                  .begin = ts_node_start_byte(node),
                  .end   = ts_node_end_byte(node),
                });
            }
        }
        ts_query_cursor_delete(cursor);
        ts_query_delete(query);
        return captures;
    }

} // namespace dana::syntax
