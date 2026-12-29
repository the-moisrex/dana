#include "syntax_theme.hpp"

#include "theme.hpp"

namespace dana::tui {

    style const& syntax_theme::for_kind(syntax::token_kind const kind) const noexcept {
        switch (kind) {
            case syntax::token_kind::keyword: return keyword_;
            case syntax::token_kind::type: return type_;
            case syntax::token_kind::string: return string_;
            case syntax::token_kind::number: return number_;
            case syntax::token_kind::comment: return comment_;
            case syntax::token_kind::function: return function_;
            case syntax::token_kind::operator_: return operator_style_;
            case syntax::token_kind::punctuation: return punctuation_;
            case syntax::token_kind::preprocessor: return preprocessor_;
            case syntax::token_kind::variable: return variable_;
            case syntax::token_kind::property: return property_;
            case syntax::token_kind::constant: return constant_;
            case syntax::token_kind::tag: return tag_;
            case syntax::token_kind::attribute: return attribute_;
            case syntax::token_kind::added: return added_;
            case syntax::token_kind::removed: return removed_;
            case syntax::token_kind::plain: break;
        }
        return base_;
    }

    syntax_theme make_syntax_theme(theme const& palette, style const& base) {
        syntax_theme out;
        out.base_           = base;
        out.keyword_        = base.with_fg(palette.syn_keyword).with_attrs(attr_bold);
        out.type_           = base.with_fg(palette.syn_type);
        out.string_         = base.with_fg(palette.syn_string);
        out.number_         = base.with_fg(palette.syn_number);
        out.comment_        = base.with_fg(palette.syn_comment).with_attrs(attr_italic);
        out.function_       = base.with_fg(palette.syn_function);
        out.operator_style_ = base.with_fg(palette.syn_operator);
        out.punctuation_    = base.with_fg(palette.muted);
        out.preprocessor_   = base.with_fg(palette.syn_preprocessor);
        out.variable_       = base.with_fg(palette.syn_variable);
        out.property_       = base.with_fg(palette.syn_property);
        out.constant_       = base.with_fg(palette.syn_constant);
        out.tag_            = base.with_fg(palette.syn_tag);
        out.attribute_      = base.with_fg(palette.syn_attribute);
        out.added_          = base.with_fg(palette.syn_added);
        out.removed_        = base.with_fg(palette.syn_removed);
        return out;
    }

} // namespace dana::tui
