#include "symbols.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>

namespace dana::syntax {

    namespace {

        constexpr std::string_view kDefinitionPrefix = "definition.";
        constexpr std::string_view kNameCapture      = "name";

        bool is_declaration_parent(std::string_view type) noexcept {
            return type == "function_definition" || type == "declaration" || type == "field_declaration" ||
                   type == "template_declaration" || type == "type_declaration";
        }

        std::size_t trim_right(std::string_view text, std::size_t begin, std::size_t end) noexcept {
            while (end > begin) {
                char const character = text.at(end - 1);
                if (character != ' ' && character != '\t' && character != '\r' && character != '\n') {
                    break;
                }
                --end;
            }
            return end;
        }

        std::size_t
        signature_end(std::string_view text, std::size_t begin, std::size_t end, language_id language) noexcept {
            auto const limit = std::min<std::size_t>(end, text.size());
            if (language == language_id::python) {
                auto const newline = text.find('\n', begin);
                if (newline != std::string_view::npos && newline < limit) {
                    return trim_right(text, begin, newline);
                }
                return trim_right(text, begin, limit);
            }
            for (std::size_t index = begin; index < limit; ++index) {
                char const character = text.at(index);
                if (character == '{' || character == ';') {
                    return trim_right(text, begin, index);
                }
            }
            auto const newline = text.find('\n', begin);
            if (newline != std::string_view::npos && newline < limit) {
                return trim_right(text, begin, newline);
            }
            return trim_right(text, begin, limit);
        }

        class line_tracker {
          public:
            explicit line_tracker(std::string_view text) noexcept : text_(text) {}

            std::uint32_t line_for(std::uint32_t offset) noexcept {
                auto const target = std::min<std::size_t>(offset, text_.size());
                if (target < position_) {
                    position_ = 0;
                    line_     = 1;
                }
                while (position_ < target) {
                    if (text_.at(position_) == '\n') {
                        ++line_;
                    }
                    ++position_;
                }
                return line_;
            }

          private:
            std::string_view text_;
            std::size_t      position_ = 0;
            std::uint32_t    line_     = 1;
        };

        struct match_state {
            std::uint32_t match_id        = 0;
            std::uint32_t name_begin      = 0;
            std::uint32_t name_end        = 0;
            std::uint32_t def_begin       = 0;
            std::uint32_t def_end         = 0;
            std::uint32_t parent_begin    = 0;
            std::uint32_t parent_end      = 0;
            std::uint16_t def_node_type   = 0;
            std::uint16_t def_parent_type = 0;
            symbol_kind   kind            = symbol_kind::unknown;
            bool          has_name        = false;
            bool          has_def         = false;
        };

        symbol_kind refine_kind(symbol_kind kind, std::string_view node_type) noexcept {
            if (kind == symbol_kind::class_) {
                if (node_type.contains("struct") || node_type.contains("union")) {
                    return symbol_kind::struct_;
                }
                if (node_type.contains("enum")) {
                    return symbol_kind::enum_;
                }
            }
            if (kind == symbol_kind::type && node_type.contains("enum")) {
                return symbol_kind::enum_;
            }
            return kind;
        }

    } // namespace

    std::string_view symbol::name(std::string_view text) const noexcept {
        if (name_begin >= name_end || name_end > text.size()) {
            return {};
        }
        return text.substr(name_begin, name_end - name_begin);
    }

    std::string_view symbol::signature(std::string_view text) const noexcept {
        if (signature_begin >= signature_end || signature_end > text.size()) {
            return {};
        }
        return text.substr(signature_begin, signature_end - signature_begin);
    }

    std::string_view symbol_kind_name(symbol_kind kind) noexcept {
        switch (kind) {
            case symbol_kind::function: return "function";
            case symbol_kind::method: return "method";
            case symbol_kind::class_: return "class";
            case symbol_kind::struct_: return "struct";
            case symbol_kind::enum_: return "enum";
            case symbol_kind::namespace_: return "namespace";
            case symbol_kind::module: return "module";
            case symbol_kind::interface: return "interface";
            case symbol_kind::type: return "type";
            case symbol_kind::variable: return "variable";
            case symbol_kind::constant: return "constant";
            case symbol_kind::macro: return "macro";
            case symbol_kind::concept_: return "concept";
            case symbol_kind::unknown: return "unknown";
        }
        return "unknown";
    }

    symbol_kind symbol_kind_from_name(std::string_view name) noexcept {
        for (auto const kind :
             {
               symbol_kind::function,
               symbol_kind::method,
               symbol_kind::class_,
               symbol_kind::struct_,
               symbol_kind::enum_,
               symbol_kind::namespace_,
               symbol_kind::module,
               symbol_kind::interface,
               symbol_kind::type,
               symbol_kind::variable,
               symbol_kind::constant,
               symbol_kind::macro,
               symbol_kind::concept_,
             })
        {
            if (symbol_kind_name(kind) == name) {
                return kind;
            }
        }
        if (name == "union") {
            return symbol_kind::struct_;
        }
        if (name == "typedef" || name == "using") {
            return symbol_kind::type;
        }
        if (name == "extern") {
            return symbol_kind::variable;
        }
        return symbol_kind::unknown;
    }

    symbol_kind symbol_kind_for_capture(std::string_view capture) noexcept {
        if (!capture.starts_with(kDefinitionPrefix)) {
            return symbol_kind::unknown;
        }
        auto const kind = capture.substr(kDefinitionPrefix.size());
        if (kind == "function") {
            return symbol_kind::function;
        }
        if (kind == "method") {
            return symbol_kind::method;
        }
        if (kind == "class") {
            return symbol_kind::class_;
        }
        if (kind == "struct") {
            return symbol_kind::struct_;
        }
        if (kind == "enum") {
            return symbol_kind::enum_;
        }
        if (kind == "namespace") {
            return symbol_kind::namespace_;
        }
        if (kind == "module") {
            return symbol_kind::module;
        }
        if (kind == "interface") {
            return symbol_kind::interface;
        }
        if (kind == "type") {
            return symbol_kind::type;
        }
        if (kind == "variable") {
            return symbol_kind::variable;
        }
        if (kind == "constant") {
            return symbol_kind::constant;
        }
        if (kind == "macro") {
            return symbol_kind::macro;
        }
        if (kind == "concept") {
            return symbol_kind::concept_;
        }
        return symbol_kind::unknown;
    }

    void for_each_symbol(document const& doc, std::function_ref<void(symbol const&)> visit) {
        auto const* tags = doc.bundled_query(query_kind::tags);
        if (tags == nullptr) {
            return;
        }
        auto const   text = doc.text();
        line_tracker tracker(text);
        match_state  current;
        bool         active = false;

        auto const emit = [&] {
            if (!active || !current.has_name || !current.has_def) {
                return;
            }
            auto const parent_name = doc.type_name(current.def_parent_type);
            bool const expand      = is_declaration_parent(parent_name) && current.parent_end > current.parent_begin;
            auto const start       = expand ? current.parent_begin : current.def_begin;
            auto const end         = expand ? current.parent_end : current.def_end;
            if (start >= end) {
                return;
            }
            auto const   sig_end = signature_end(text, start, end, doc.language());
            auto const   kind    = refine_kind(current.kind, doc.type_name(current.def_node_type));
            symbol const result{
              .name_begin      = current.name_begin,
              .name_end        = current.name_end,
              .signature_begin = static_cast<std::uint32_t>(start),
              .signature_end   = static_cast<std::uint32_t>(sig_end),
              .start_byte      = start,
              .end_byte        = end,
              .start_line      = tracker.line_for(start),
              .end_line        = tracker.line_for(end > start ? end - 1 : end),
              .kind            = kind,
            };
            visit(result);
        };

        doc.for_each_capture(*tags, [&](query_capture const& capture) {
            if (active && capture.match_id != current.match_id) {
                emit();
                active = false;
            }
            if (!active) {
                current          = match_state{};
                current.match_id = capture.match_id;
                active           = true;
            }
            auto const capture_name = tags->capture_name(capture.capture_id);
            if (capture_name == kNameCapture) {
                if (!current.has_name) {
                    current.name_begin = capture.begin;
                    current.name_end   = capture.end;
                    current.has_name   = true;
                }
                return;
            }
            if (capture_name.starts_with(kDefinitionPrefix)) {
                current.has_def         = true;
                current.def_begin       = capture.begin;
                current.def_end         = capture.end;
                current.parent_begin    = capture.parent_begin;
                current.parent_end      = capture.parent_end;
                current.def_node_type   = capture.node_type;
                current.def_parent_type = capture.parent_type;
                current.kind            = symbol_kind_for_capture(capture_name);
            }
        });
        emit();
    }

} // namespace dana::syntax
