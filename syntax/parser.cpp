#include "parser.hpp"

#include "registry.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tree_sitter/api.h>
#include <utility>
#include <vector>

namespace dana::syntax {

    class query::impl {
      public:
        impl(language_id language, TSQuery* query_ptr) noexcept : language_(language), query_(query_ptr) {}

        impl(impl const&)            = delete;
        impl& operator=(impl const&) = delete;
        impl(impl&&)                 = delete;
        impl& operator=(impl&&)      = delete;

        ~impl() {
            if (query_ != nullptr) {
                ts_query_delete(query_);
            }
        }

      private:
        friend class query;
        friend class document;

        language_id language_ = language_id::none;
        TSQuery*    query_    = nullptr;
    };

    query::query(std::unique_ptr<impl> state) noexcept : state_(std::move(state)) {}

    query::query(query&& other) noexcept            = default;
    query& query::operator=(query&& other) noexcept = default;
    query::~query()                                 = default;

    bool query::valid() const noexcept {
        return state_ != nullptr && state_->query_ != nullptr;
    }

    std::uint32_t query::capture_count() const noexcept {
        if (!valid()) {
            return 0;
        }
        return ts_query_capture_count(state_->query_);
    }

    std::string_view query::capture_name(std::uint32_t capture) const noexcept {
        if (!valid() || capture >= capture_count()) {
            return {};
        }
        std::uint32_t length = 0;
        char const*   name   = ts_query_capture_name_for_id(state_->query_, capture, &length);
        if (name == nullptr) {
            return {};
        }
        return {name, length};
    }

    std::optional<std::uint32_t> query::capture_id(std::string_view name) const noexcept {
        auto const count = capture_count();
        for (std::uint32_t capture = 0; capture < count; ++capture) {
            if (capture_name(capture) == name) {
                return capture;
            }
        }
        return std::nullopt;
    }

    class document::impl {
      public:
        impl(language_id                language,
             std::string_view           text,
             std::optional<std::string> owned,
             TSParser*                  parser_ptr,
             TSTree*                    tree_ptr)
          : language_(language),
            owned_(std::move(owned)),
            parser_(parser_ptr),
            tree_(tree_ptr),
            text_(owned_.has_value() ? std::string_view(*owned_) : text) {}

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

        language_id                language_ = language_id::none;
        std::optional<std::string> owned_;
        TSParser*                  parser_ = nullptr;
        TSTree*                    tree_   = nullptr;
        std::string_view           text_;
    };

    namespace {

        constexpr std::size_t kQueryKindCount = 2;

        TSParser* make_parser(language_id language) {
            auto const* entry = detail::find_language(language);
            if (entry == nullptr) {
                return nullptr;
            }
            TSParser* parser = ts_parser_new();
            if (parser == nullptr) {
                return nullptr;
            }
            if (!ts_parser_set_language(parser, entry->grammar())) {
                ts_parser_delete(parser);
                return nullptr;
            }
            return parser;
        }

        TSTree* parse_tree(TSParser* parser, TSTree const* old_tree, std::string_view text) {
            if (text.size() > std::numeric_limits<std::uint32_t>::max()) {
                return nullptr;
            }
            return ts_parser_parse_string(parser, old_tree, text.data(), static_cast<std::uint32_t>(text.size()));
        }

        point point_from(TSPoint value) noexcept {
            return point{.row = value.row, .column = value.column};
        }

        point point_for_offset(std::string_view text, std::size_t offset) noexcept {
            auto const limit = std::min<std::size_t>(offset, text.size());
            point      result;
            for (char const character : text.substr(0, limit)) {
                if (character == '\n') {
                    ++result.row;
                    result.column = 0;
                } else {
                    ++result.column;
                }
            }
            return result;
        }

        TSTree*
        parse_updated(TSParser* parser, TSTree const* old_tree, std::string_view old_text, std::string_view new_text) {
            if (old_tree == nullptr || old_text.size() > std::numeric_limits<std::uint32_t>::max() ||
                new_text.size() > std::numeric_limits<std::uint32_t>::max())
            {
                return parse_tree(parser, nullptr, new_text);
            }
            auto const  limit  = std::min(old_text.size(), new_text.size());
            std::size_t prefix = 0;
            while (prefix < limit && old_text.at(prefix) == new_text.at(prefix)) {
                ++prefix;
            }
            std::size_t suffix = 0;
            while (suffix < limit - prefix &&
                   old_text.at(old_text.size() - 1 - suffix) == new_text.at(new_text.size() - 1 - suffix))
            {
                ++suffix;
            }
            auto const old_end = old_text.size() - suffix;
            auto const new_end = new_text.size() - suffix;
            if (prefix == old_end && prefix == new_end) {
                return parse_tree(parser, old_tree, new_text);
            }
            TSTree* edited = ts_tree_copy(old_tree);
            if (edited == nullptr) {
                return parse_tree(parser, nullptr, new_text);
            }
            auto const        start_point   = point_for_offset(old_text, prefix);
            auto const        old_end_point = point_for_offset(old_text, old_end);
            auto const        new_end_point = point_for_offset(new_text, new_end);
            TSInputEdit const edit{
              .start_byte    = static_cast<std::uint32_t>(prefix),
              .old_end_byte  = static_cast<std::uint32_t>(old_end),
              .new_end_byte  = static_cast<std::uint32_t>(new_end),
              .start_point   = {  .row = start_point.row,   .column = start_point.column},
              .old_end_point = {.row = old_end_point.row, .column = old_end_point.column},
              .new_end_point = {.row = new_end_point.row, .column = new_end_point.column},
            };
            ts_tree_edit(edited, &edit);
            TSTree* tree = parse_tree(parser, edited, new_text);
            ts_tree_delete(edited);
            return tree;
        }

        TSFieldId field_id_of_child(TSLanguage const* grammar, TSNode parent, TSNode child) {
            auto const count = ts_node_child_count(parent);
            for (std::uint32_t index = 0; index < count; ++index) {
                if (ts_node_eq(ts_node_child(parent, index), child)) {
                    char const* name = ts_node_field_name_for_child(parent, index);
                    if (name == nullptr) {
                        return 0;
                    }
                    return ts_language_field_id_for_name(grammar, name, static_cast<std::uint32_t>(std::strlen(name)));
                }
            }
            return 0;
        }

        std::uint8_t flags_for_node(TSNode node, bool has_field) noexcept {
            std::uint8_t flags = 0;
            auto const   add   = [&flags](capture_flag flag) noexcept {
                flags = static_cast<std::uint8_t>(flags | static_cast<std::uint8_t>(flag));
            };
            if (ts_node_is_named(node)) {
                add(capture_flag::named);
            }
            if (ts_node_is_missing(node)) {
                add(capture_flag::missing);
            }
            if (ts_node_is_extra(node)) {
                add(capture_flag::extra);
            }
            if (ts_node_is_error(node)) {
                add(capture_flag::error);
            }
            if (ts_node_has_error(node)) {
                add(capture_flag::has_error);
            }
            if (has_field) {
                add(capture_flag::has_field);
            }
            return flags;
        }

    } // namespace

    document::document(std::unique_ptr<impl> state) noexcept : state_(std::move(state)) {}

    document::document(document&& other) noexcept            = default;
    document& document::operator=(document&& other) noexcept = default;
    document::~document()                                    = default;

    std::optional<document> document::parse(std::string_view language, std::string_view text) {
        auto const language_value = language_id_for_name(language);
        if (language_value == language_id::none) {
            return std::nullopt;
        }
        TSParser* parser = make_parser(language_value);
        if (parser == nullptr) {
            return std::nullopt;
        }
        TSTree* tree = parse_tree(parser, nullptr, text);
        if (tree == nullptr) {
            ts_parser_delete(parser);
            return std::nullopt;
        }
        return document(std::make_unique<impl>(language_value, text, std::nullopt, parser, tree));
    }

    std::optional<document> document::parse_owned(std::string_view language, std::string text) {
        auto const language_value = language_id_for_name(language);
        if (language_value == language_id::none) {
            return std::nullopt;
        }
        TSParser* parser = make_parser(language_value);
        if (parser == nullptr) {
            return std::nullopt;
        }
        std::string_view const view = text;
        TSTree*                tree = parse_tree(parser, nullptr, view);
        if (tree == nullptr) {
            ts_parser_delete(parser);
            return std::nullopt;
        }
        return document(std::make_unique<impl>(language_value, view, std::move(text), parser, tree));
    }

    language_id document::language() const noexcept {
        return state_ == nullptr ? language_id::none : state_->language_;
    }

    std::string_view document::language_name() const noexcept {
        return syntax::language_name(language());
    }

    std::string_view document::text() const noexcept {
        return state_ == nullptr ? std::string_view{} : state_->text_;
    }

    bool document::has_error() const noexcept {
        if (state_ == nullptr || state_->tree_ == nullptr) {
            return false;
        }
        return ts_node_has_error(ts_tree_root_node(state_->tree_));
    }

    std::optional<document> document::update(std::string_view text) const {
        if (state_ == nullptr || state_->tree_ == nullptr) {
            return std::nullopt;
        }
        TSParser* parser = make_parser(state_->language_);
        if (parser == nullptr) {
            return std::nullopt;
        }
        TSTree* tree = parse_updated(parser, state_->tree_, state_->text_, text);
        if (tree == nullptr) {
            ts_parser_delete(parser);
            return std::nullopt;
        }
        return document(std::make_unique<impl>(state_->language_, text, std::nullopt, parser, tree));
    }

    std::optional<document> document::update_owned(std::string text) const {
        if (state_ == nullptr || state_->tree_ == nullptr) {
            return std::nullopt;
        }
        TSParser* parser = make_parser(state_->language_);
        if (parser == nullptr) {
            return std::nullopt;
        }
        std::string_view const view = text;
        TSTree*                tree = parse_updated(parser, state_->tree_, state_->text_, view);
        if (tree == nullptr) {
            ts_parser_delete(parser);
            return std::nullopt;
        }
        return document(std::make_unique<impl>(state_->language_, view, std::move(text), parser, tree));
    }

    std::optional<query> document::compile_query_impl(language_id language, std::string_view source) {
        if (source.empty() || source.size() > std::numeric_limits<std::uint32_t>::max()) {
            return std::nullopt;
        }
        auto const* entry = detail::find_language(language);
        if (entry == nullptr) {
            return std::nullopt;
        }
        std::uint32_t error_offset = 0;
        TSQueryError  error_type   = TSQueryErrorNone;
        TSQuery*      compiled     = ts_query_new(
          entry->grammar(),
          source.data(),
          static_cast<std::uint32_t>(source.size()),
          &error_offset,
          &error_type);
        if (compiled == nullptr) {
            return std::nullopt;
        }
        return query(std::make_unique<query::impl>(language, compiled));
    }

    std::optional<query> document::compile_query(std::string_view source) const {
        if (state_ == nullptr) {
            return std::nullopt;
        }
        return compile_query_impl(state_->language_, source);
    }

    query const* document::bundled_query(query_kind kind) const {
        if (state_ == nullptr) {
            return nullptr;
        }
        static thread_local std::array<std::array<std::optional<query>, kQueryKindCount>, language_count()> cache{};
        auto const language_index = static_cast<std::size_t>(state_->language_);
        auto const kind_index     = static_cast<std::size_t>(kind);
        if (language_index >= cache.size() || kind_index >= kQueryKindCount) {
            return nullptr;
        }
        auto& slot = cache.at(language_index).at(kind_index);
        if (!slot.has_value()) {
            auto const* entry = detail::find_language(state_->language_);
            if (entry == nullptr) {
                return nullptr;
            }
            char const* source = kind == query_kind::highlights ? entry->query : entry->tags;
            if (source == nullptr || *source == '\0') {
                return nullptr;
            }
            auto compiled = compile_query_impl(state_->language_, std::string_view(source));
            if (!compiled.has_value()) {
                return nullptr;
            }
            slot = std::move(compiled);
        }
        return &slot.value();
    }

    void document::for_each_capture(query const& compiled, std::function_ref<void(query_capture const&)> visit) const {
        if (state_ == nullptr || state_->tree_ == nullptr || !compiled.valid() ||
            compiled.state_->language_ != state_->language_)
        {
            return;
        }
        auto const* entry = detail::find_language(state_->language_);
        if (entry == nullptr) {
            return;
        }
        TSQueryCursor* cursor = ts_query_cursor_new();
        if (cursor == nullptr) {
            return;
        }
        ts_query_cursor_exec(cursor, compiled.state_->query_, ts_tree_root_node(state_->tree_));
        TSQueryMatch match{};
        while (ts_query_cursor_next_match(cursor, &match)) {
            auto const captures = std::span<TSQueryCapture const>(match.captures, match.capture_count);
            for (std::uint32_t index = 0; index < match.capture_count; ++index) {
                auto const&  capture    = captures.at(index);
                TSNode const node       = capture.node;
                TSNode const parent     = ts_node_parent(node);
                bool const   has_parent = !ts_node_is_null(parent);
                TSFieldId    field      = 0;
                if (has_parent) {
                    field = field_id_of_child(entry->grammar(), parent, node);
                }
                query_capture const result{
                  .capture_id   = capture.index,
                  .match_id     = match.id,
                  .begin        = ts_node_start_byte(node),
                  .end          = ts_node_end_byte(node),
                  .parent_begin = has_parent ? ts_node_start_byte(parent) : 0,
                  .parent_end   = has_parent ? ts_node_end_byte(parent) : 0,
                  .node_type    = ts_node_symbol(node),
                  .field_id     = field,
                  .parent_type  = has_parent ? ts_node_symbol(parent) : static_cast<TSSymbol>(0),
                  .flags        = flags_for_node(node, field != 0),
                  .start        = point_from(ts_node_start_point(node)),
                  .end_point    = point_from(ts_node_end_point(node)),
                };
                visit(result);
            }
        }
        ts_query_cursor_delete(cursor);
    }

    void document::for_each_error(std::function_ref<void(syntax_error const&)> visit) const {
        if (state_ == nullptr || state_->tree_ == nullptr) {
            return;
        }
        auto const* entry = detail::find_language(state_->language_);
        if (entry == nullptr) {
            return;
        }

        std::vector<TSNode> stack;
        stack.push_back(ts_tree_root_node(state_->tree_));
        while (!stack.empty()) {
            TSNode const node = stack.back();
            stack.pop_back();
            if (ts_node_is_null(node)) {
                continue;
            }
            bool const missing = ts_node_is_missing(node);
            bool const error   = ts_node_is_error(node);
            if (missing || error) {
                auto const         type = ts_node_symbol(node);
                char const*        name = ts_language_symbol_name(entry->grammar(), type);
                syntax_error const record{
                  .begin     = ts_node_start_byte(node),
                  .end       = ts_node_end_byte(node),
                  .start     = point_from(ts_node_start_point(node)),
                  .end_point = point_from(ts_node_end_point(node)),
                  .node_type = name == nullptr ? std::string_view{} : std::string_view(name),
                  .missing   = missing,
                };
                visit(record);
                if (missing) {
                    continue;
                }
            }
            if (!ts_node_has_error(node)) {
                continue;
            }
            auto const count = ts_node_child_count(node);
            for (std::uint32_t index = count; index > 0; --index) {
                stack.push_back(ts_node_child(node, index - 1));
            }
        }
    }

    std::optional<std::uint16_t> document::type_id(std::string_view name) const noexcept {
        if (state_ == nullptr || name.empty() || name.size() > std::numeric_limits<std::uint32_t>::max()) {
            return std::nullopt;
        }
        auto const* entry = detail::find_language(state_->language_);
        if (entry == nullptr) {
            return std::nullopt;
        }
        auto const symbol =
          ts_language_symbol_for_name(entry->grammar(), name.data(), static_cast<std::uint32_t>(name.size()), true);
        if (symbol == 0) {
            return std::nullopt;
        }
        return symbol;
    }

    std::string_view document::type_name(std::uint16_t type) const noexcept {
        if (state_ == nullptr || type == 0) {
            return {};
        }
        auto const* entry = detail::find_language(state_->language_);
        if (entry == nullptr) {
            return {};
        }
        char const* name = ts_language_symbol_name(entry->grammar(), type);
        return name == nullptr ? std::string_view{} : std::string_view(name);
    }

    std::optional<std::uint16_t> document::field_id(std::string_view name) const noexcept {
        if (state_ == nullptr || name.empty() || name.size() > std::numeric_limits<std::uint32_t>::max()) {
            return std::nullopt;
        }
        auto const* entry = detail::find_language(state_->language_);
        if (entry == nullptr) {
            return std::nullopt;
        }
        auto const field =
          ts_language_field_id_for_name(entry->grammar(), name.data(), static_cast<std::uint32_t>(name.size()));
        if (field == 0) {
            return std::nullopt;
        }
        return field;
    }

    std::string_view document::field_name(std::uint16_t field) const noexcept {
        if (state_ == nullptr || field == 0) {
            return {};
        }
        auto const* entry = detail::find_language(state_->language_);
        if (entry == nullptr) {
            return {};
        }
        char const* name = ts_language_field_name_for_id(entry->grammar(), field);
        return name == nullptr ? std::string_view{} : std::string_view(name);
    }

} // namespace dana::syntax
