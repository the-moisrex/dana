#include "ast.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>


#ifdef PROMPT_HAVE_LIBCLANG
#    include <clang-c/Index.h>
#endif

namespace dana::cpp_core {

    namespace {

#ifdef PROMPT_HAVE_LIBCLANG

        [[nodiscard]] bool contains_text(std::string_view text, std::string_view needle) {
            return text.contains(needle);
        }

        [[nodiscard]] bool contains_text(std::string_view text, char needle) {
            return text.contains(needle);
        }

        [[nodiscard]] std::string lower_ascii(std::string_view text) {
            std::string out(text);
            for (char& c : out) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return out;
        }

        [[nodiscard]] std::string spelling(CXCursor cursor) {
            CXString const value = clang_getCursorSpelling(cursor);
            char const*    text  = clang_getCString(value);
            std::string    out   = text == nullptr ? std::string{} : std::string(text);
            clang_disposeString(value);
            return out;
        }

        [[nodiscard]] std::size_t line_of(CXCursor cursor) {
            unsigned line = 0;
            clang_getSpellingLocation(clang_getCursorLocation(cursor), nullptr, &line, nullptr, nullptr);
            return line;
        }

        struct [[nodiscard]] analysis_context {
            std::string_view     text;
            CXFile               file = nullptr;
            std::vector<finding> findings;
        };

        [[nodiscard]] std::string_view cursor_text(analysis_context const& ctx, CXCursor cursor) {
            unsigned begin = 0;
            unsigned end   = 0;
            clang_getSpellingLocation(
              clang_getRangeStart(clang_getCursorExtent(cursor)),
              nullptr,
              nullptr,
              nullptr,
              &begin);
            clang_getSpellingLocation(
              clang_getRangeEnd(clang_getCursorExtent(cursor)),
              nullptr,
              nullptr,
              nullptr,
              &end);
            if (begin >= end || end > ctx.text.size()) {
                return {};
            }
            return ctx.text.substr(begin, end - begin);
        }

        [[nodiscard]] std::string_view line_text(analysis_context const& ctx, std::size_t line) {
            if (line == 0) {
                return {};
            }
            std::size_t current = 1;
            for (std::size_t i = 0; i < ctx.text.size(); ++i) {
                if (current == line) {
                    auto const end = ctx.text.find('\n', i);
                    return ctx.text.substr(i, end == std::string_view::npos ? ctx.text.size() - i : end - i);
                }
                if (ctx.text[i] == '\n') {
                    ++current;
                }
            }
            return {};
        }

        // `clang_Cursor_getVarDeclInitializer` is null when the initializer does
        // not type-check (for example an undeclared macro), and the VarDecl
        // extent then stops at the name. Scan the rest of the statement so
        // `int x = INT_MAX;` is not reported as uninitialized.
        [[nodiscard]] bool declaration_has_initializer(analysis_context const& ctx, CXCursor cursor) {
            auto const initializer = clang_Cursor_getVarDeclInitializer(cursor);
            if (clang_Cursor_isNull(initializer) == 0) {
                return true;
            }
            unsigned end = 0;
            clang_getSpellingLocation(
              clang_getRangeEnd(clang_getCursorExtent(cursor)),
              nullptr,
              nullptr,
              nullptr,
              &end);
            for (std::size_t i = end; i < ctx.text.size(); ++i) {
                auto const c = ctx.text[i];
                if (c == '=' || c == '{' || c == '(') {
                    return true;
                }
                if (c == ';' || c == '}' || c == ',') {
                    return false;
                }
            }
            return false;
        }

        void add(analysis_context& ctx, std::string_view rule, CXCursor cursor, std::string_view reason, bool direct) {
            auto const line = line_of(cursor);
            if (line == 0) {
                return;
            }
            auto const duplicate = std::ranges::any_of(ctx.findings, [&](finding const& value) {
                return value.rule == rule && value.line == line && value.reason == reason;
            });
            if (!duplicate) {
                ctx.findings.push_back(
                  {.rule = std::string(rule), .line = line, .reason = std::string(reason), .direct = direct});
            }
        }

        [[nodiscard]] bool is_all_caps(std::string_view name) {
            bool has_alpha = false;
            for (char const c : name) {
                if (c >= 'a' && c <= 'z') {
                    return false;
                }
                if (c >= 'A' && c <= 'Z') {
                    has_alpha = true;
                }
            }
            return has_alpha;
        }

        struct [[nodiscard]] unit_findings {
            std::vector<finding> findings;
            bool                 has_declaration = false;
        };

        // A snippet that is only a statement sequence parses as a set of
        // translation-unit variables, which would wrongly look like globals.
        // Track whether the unit has a real top-level declaration; if not, the
        // wrapped (function-body) parse is the authoritative one.
        CXChildVisitResult declaration_visitor(CXCursor cursor, CXCursor, CXClientData data) {
            auto* has_declaration = static_cast<bool*>(data);
            switch (clang_getCursorKind(cursor)) {
                case CXCursor_VarDecl:
                case CXCursor_MacroDefinition:
                case CXCursor_InclusionDirective:
                case CXCursor_UsingDirective:
                case CXCursor_UsingDeclaration:
                case CXCursor_TypedefDecl:
                case CXCursor_TypeAliasDecl:
                case CXCursor_StaticAssert: break;
                default: *has_declaration = true; break;
            }
            return CXChildVisit_Continue;
        }

        struct [[nodiscard]] record_state {
            bool has_virtual        = false;
            bool has_destructor     = false;
            bool destructor_virtual = false;
            bool has_protected_data = false;
            bool has_private_data   = false;
            bool has_pointer_member = false;
        };

        CXChildVisitResult record_visitor(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
            auto&      state = *static_cast<record_state*>(data);
            auto const kind  = clang_getCursorKind(cursor);
            if (kind == CXCursor_CXXMethod && clang_CXXMethod_isVirtual(cursor) != 0) {
                state.has_virtual = true;
            }
            if (kind == CXCursor_Destructor) {
                state.has_destructor     = true;
                state.destructor_virtual = clang_CXXMethod_isVirtual(cursor) != 0;
            }
            if (kind == CXCursor_FieldDecl) {
                auto const access        = clang_getCXXAccessSpecifier(cursor);
                state.has_protected_data = state.has_protected_data || access == CX_CXXProtected;
                state.has_private_data   = state.has_private_data || access == CX_CXXPrivate;
                auto const type          = clang_getCursorType(cursor);
                state.has_pointer_member = state.has_pointer_member || type.kind == CXType_Pointer;
            }
            return CXChildVisit_Recurse;
        }

        CXChildVisitResult default_visitor(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
            if (clang_getCursorKind(cursor) == CXCursor_DefaultStmt) {
                *static_cast<bool*>(data) = true;
                return CXChildVisit_Break;
            }
            return CXChildVisit_Recurse;
        }

        CXChildVisitResult visitor(CXCursor cursor, CXCursor /*parent*/, CXClientData data) {
            auto& ctx = *static_cast<analysis_context*>(data);

            CXFile file = nullptr;
            clang_getSpellingLocation(clang_getCursorLocation(cursor), &file, nullptr, nullptr, nullptr);
            if (file != nullptr && ctx.file != nullptr && file != ctx.file) {
                return CXChildVisit_Recurse;
            }

            switch (clang_getCursorKind(cursor)) {
                case CXCursor_CStyleCastExpr: add(ctx, "ES.48", cursor, "C-style cast; use a named cast.", true); break;
                case CXCursor_CXXReinterpretCastExpr: add(ctx, "ES.48", cursor, "reinterpret_cast.", true); break;
                case CXCursor_CXXConstCastExpr: add(ctx, "ES.50", cursor, "const_cast removes const.", true); break;
                case CXCursor_CXXStaticCastExpr: add(ctx, "ES.49", cursor, "static_cast.", false); break;
                case CXCursor_CXXDynamicCastExpr:
                    add(ctx, "ES.49", cursor, "dynamic_cast.", false);
                    add(ctx, "C.146", cursor, "dynamic_cast for hierarchy navigation.", false);
                    break;
                case CXCursor_CXXNewExpr: {
                    add(ctx, "R.11", cursor, "Explicit new.", true);
                    add(ctx, "R.5", cursor, "Heap allocation where a scoped object may do.", true);
                    add(ctx, "ES.60", cursor, "new outside a resource-management function.", false);
                    auto const text = cursor_text(ctx, cursor);
                    if (contains_text(text, '[')) {
                        add(ctx, "ES.61", cursor, "Array new; match it with delete[].", false);
                    }
                    break;
                }
                case CXCursor_CXXDeleteExpr: {
                    add(ctx, "R.11", cursor, "Explicit delete.", true);
                    add(ctx, "ES.60", cursor, "delete outside a resource-management function.", false);
                    auto const text = cursor_text(ctx, cursor);
                    if (contains_text(text, '[')) {
                        add(ctx, "ES.61", cursor, "Array delete; match it with new[].", false);
                    }
                    break;
                }
                case CXCursor_GotoStmt:
                    add(ctx, "ES.76", cursor, "goto statement.", true);
                    add(ctx, "NR.6", cursor, "goto-based cleanup.", false);
                    break;
                case CXCursor_DoStmt: add(ctx, "ES.75", cursor, "do-statement.", true); break;
                case CXCursor_BreakStmt: add(ctx, "ES.77", cursor, "break in a loop.", false); break;
                case CXCursor_ContinueStmt: add(ctx, "ES.77", cursor, "continue in a loop.", false); break;
                case CXCursor_SwitchStmt: {
                    add(ctx, "ES.70", cursor, "switch statement.", false);
                    bool has_default = false;
                    clang_visitChildren(cursor, &default_visitor, &has_default);
                    if (!has_default) {
                        add(ctx, "ES.79", cursor, "switch without a default label.", false);
                    }
                    break;
                }
                case CXCursor_ForStmt: {
                    auto const  text  = cursor_text(ctx, cursor);
                    auto const  open  = text.find('(');
                    std::size_t close = std::string_view::npos;
                    if (open != std::string_view::npos) {
                        int depth = 0;
                        for (std::size_t k = open; k < text.size(); ++k) {
                            if (text[k] == '(') {
                                ++depth;
                            } else if (text[k] == ')' && --depth == 0) {
                                close = k;
                                break;
                            }
                        }
                    }
                    if (open == std::string_view::npos || close == std::string_view::npos || close <= open) {
                        break;
                    }
                    auto const inner = text.substr(open + 1, close - open - 1);
                    auto const first = inner.find(';');
                    auto const second =
                      first == std::string_view::npos ? std::string_view::npos : inner.find(';', first + 1);
                    if (first == std::string_view::npos || second == std::string_view::npos) {
                        break;
                    }
                    auto const init = inner.substr(0, first);
                    auto const cond = inner.substr(first + 1, second - first - 1);
                    auto const incr = inner.substr(second + 1);
                    auto const body = text.substr(close + 1);

                    auto const has_compare = contains_text(cond, '<') || contains_text(cond, '>') ||
                                             contains_text(cond, "<=") || contains_text(cond, ">=");
                    auto const has_step    = contains_text(incr, "++") || contains_text(incr, "--") ||
                                             contains_text(incr, "+=") || contains_text(incr, "-=");
                    auto const has_index   = contains_text(body, '[');

                    if (has_compare && has_step) {
                        add(ctx, "ES.71", cursor, "Index-based for loop; a range-for may be clearer.", true);
                    }
                    if (has_compare && has_step && has_index) {
                        add(ctx, "ES.71", cursor, "The loop indexes a container; prefer a range-for.", true);
                    }
                    if (contains_text(cond, ".size()") || contains_text(cond, "size()")) {
                        add(ctx, "ES.71", cursor, "Loop bounded by size(); prefer a range-for.", true);
                    }

                    // `for (i = 0; ...)` does not declare its loop variable.
                    auto const eq    = init.find('=');
                    auto const space = init.find_first_of(" \t");
                    if (eq != std::string_view::npos && (space == std::string_view::npos || space > eq)) {
                        add(ctx, "ES.74", cursor, "Declare the loop variable in the for initializer.", false);
                    }

                    // Modifying the loop variable in the body is error-prone.
                    if (eq != std::string_view::npos) {
                        auto name = init.substr(0, eq);
                        while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) {
                            name.remove_suffix(1);
                        }
                        auto const word = name.find_last_of(" \t");
                        if (word != std::string_view::npos) {
                            name.remove_prefix(word + 1);
                        }
                        if (!name.empty()) {
                            auto const modified =
                              contains_text(body, std::string(name) + "++") ||
                              contains_text(body, "++" + std::string(name)) ||
                              contains_text(body, std::string(name) + "--") ||
                              contains_text(body, "--" + std::string(name));
                            if (modified) {
                                add(ctx, "ES.86", cursor, "Loop control variable modified in the body.", false);
                            }
                        }
                    }
                    break;
                }
                case CXCursor_WhileStmt: add(ctx, "ES.73", cursor, "while loop.", false); break;
                case CXCursor_VarDecl: {
                    auto const type = clang_getCursorType(cursor);
                    if (type.kind == CXType_ConstantArray || type.kind == CXType_IncompleteArray ||
                        type.kind == CXType_VariableArray)
                    {
                        add(ctx, "ES.27", cursor, "C-style array; prefer std::array or std::vector.", true);
                        add(ctx, "SL.con.1", cursor, "C-style array; prefer std::array or std::vector.", false);
                    }

                    auto const parent = clang_getCursorSemanticParent(cursor);
                    if (clang_getCursorKind(parent) == CXCursor_TranslationUnit) {
                        auto const text = cursor_text(ctx, cursor);
                        if (clang_isConstQualifiedType(type) == 0 && !contains_text(text, "constexpr")) {
                            add(ctx, "I.2", cursor, "Non-const global variable.", false);
                            add(ctx, "R.6", cursor, "Non-const global variable.", false);
                        }
                    }

                    bool const initialized = declaration_has_initializer(ctx, cursor);
                    if (!initialized && type.kind != CXType_Record && type.kind != CXType_ConstantArray &&
                        type.kind != CXType_IncompleteArray && type.kind != CXType_VariableArray)
                    {
                        add(ctx, "ES.20", cursor, "Variable is not initialized.", false);
                        add(ctx, "ES.22", cursor, "Declare a variable when you have a value.", false);
                    }
                    break;
                }
                case CXCursor_FieldDecl: {
                    auto const type = clang_getCursorType(cursor);
                    if (type.kind == CXType_Pointer || type.kind == CXType_LValueReference ||
                        type.kind == CXType_RValueReference)
                    {
                        add(ctx, "C.32", cursor, "Raw pointer/reference member; consider ownership.", false);
                    }
                    if (clang_isConstQualifiedType(type) != 0 || type.kind == CXType_LValueReference ||
                        type.kind == CXType_RValueReference)
                    {
                        add(ctx, "C.12", cursor, "const/reference member in a copyable type.", false);
                    }
                    break;
                }
                case CXCursor_ClassDecl:
                case CXCursor_StructDecl: {
                    record_state state;
                    clang_visitChildren(cursor, &record_visitor, &state);
                    if (state.has_virtual && (!state.has_destructor || !state.destructor_virtual)) {
                        add(ctx,
                            "C.35",
                            cursor,
                            "Class with virtual functions needs a virtual/protected destructor.",
                            false);
                        add(ctx,
                            "C.127",
                            cursor,
                            "Class with virtual functions needs a virtual/protected destructor.",
                            false);
                    }
                    if (clang_getCursorKind(cursor) == CXCursor_StructDecl && state.has_private_data) {
                        add(ctx, "C.8", cursor, "struct with non-public members.", false);
                    }
                    if (state.has_protected_data) {
                        add(ctx, "C.133", cursor, "protected data member.", false);
                        add(ctx, "NR.7", cursor, "protected data member.", false);
                    }
                    if (state.has_pointer_member && !state.has_destructor) {
                        add(ctx, "C.33", cursor, "Pointer member without a destructor; consider ownership.", false);
                    }
                    if (state.has_virtual) {
                        add(ctx, "C.132", cursor, "virtual function in a class.", false);
                    }
                    break;
                }
                case CXCursor_CXXMethod:
                    if (clang_CXXMethod_isVirtual(cursor) != 0) {
                        add(ctx, "C.132", cursor, "virtual function.", false);
                    }
                    if (clang_Cursor_isVariadic(cursor) != 0) {
                        add(ctx, "ES.34", cursor, "C-style variadic function.", true);
                        add(ctx, "F.55", cursor, "va_arg arguments.", false);
                    }
                    break;
                case CXCursor_FunctionDecl:
                    if (clang_Cursor_isVariadic(cursor) != 0) {
                        add(ctx, "ES.34", cursor, "C-style variadic function.", true);
                        add(ctx, "F.55", cursor, "va_arg arguments.", false);
                    }
                    break;
                case CXCursor_Constructor:
                    if (clang_Cursor_getNumArguments(cursor) == 1) {
                        auto const text = cursor_text(ctx, cursor);
                        if (!contains_text(text, "explicit")) {
                            add(ctx, "C.46", cursor, "Single-argument constructor should be explicit.", false);
                        }
                    }
                    break;
                case CXCursor_Destructor: {
                    auto const text = cursor_text(ctx, cursor);
                    if (!contains_text(text, "noexcept")) {
                        add(ctx, "C.37", cursor, "Destructor should be noexcept.", false);
                    }
                    if (contains_text(text, "throw")) {
                        add(ctx, "C.36", cursor, "Destructor must not throw.", true);
                    }
                    break;
                }
                case CXCursor_CallExpr: {
                    auto const name  = lower_ascii(spelling(cursor));
                    auto const plain = name.starts_with("std::") ? name.substr(5) : name;
                    if (plain == "malloc" || plain == "calloc" || plain == "realloc" || plain == "free") {
                        add(ctx, "R.10", cursor, "C-style allocation/deallocation.", true);
                        add(ctx, "R.1", cursor, "C-style resource management.", false);
                    }
                    if (plain == "printf" || plain == "fprintf" || plain == "sprintf" || plain == "snprintf" ||
                        plain == "scanf" || plain == "fscanf" || plain == "sscanf")
                    {
                        add(ctx, "SL.io.3", cursor, "printf-family I/O; prefer iostreams.", false);
                        add(ctx, "SL.4", cursor, "Use the standard library type-safely.", false);
                    }
                    if (plain == "strcpy" || plain == "strcat" || plain == "strncpy" || plain == "strncat" ||
                        plain == "gets")
                    {
                        add(ctx, "SL.str.1", cursor, "C-style string operation; prefer std::string.", false);
                        add(ctx, "SL.str.2", cursor, "C-style string operation; prefer string_view.", false);
                    }
                    if (plain == "memcpy" || plain == "memmove" || plain == "memset") {
                        add(ctx, "C.90", cursor, "memset/memcpy on a non-trivial type.", true);
                        add(ctx, "SL.con.4", cursor, "memset/memcpy on a non-trivial type.", true);
                    }
                    if (plain == "setjmp" || plain == "longjmp") {
                        add(ctx, "SL.C.1", cursor, "setjmp/longjmp.", true);
                    }
                    if (plain == "rand" || plain == "srand") {
                        add(ctx, "SL.4", cursor, "C-style random numbers; prefer <random>.", false);
                    }
                    if (plain == "system") {
                        add(ctx, "SL.4", cursor, "system() call.", false);
                    }
                    if (plain == "move") {
                        add(ctx, "ES.56", cursor, "std::move.", false);
                    }
                    if (plain == "forward") {
                        add(ctx, "F.19", cursor, "std::forward.", false);
                    }
                    if (plain == "make_shared") {
                        add(ctx, "R.22", cursor, "make_shared.", false);
                    }
                    if (plain == "make_unique") {
                        add(ctx, "R.23", cursor, "make_unique.", false);
                    }
                    if (plain == "detach") {
                        add(ctx, "CP.26", cursor, "thread::detach().", true);
                    }
                    if (plain == "async") {
                        add(ctx, "CP.61", cursor, "std::async.", false);
                    }
                    if (plain == "lock" || plain == "unlock" || plain == "try_lock") {
                        add(ctx, "CP.20", cursor, "plain lock()/unlock().", true);
                    }
                    break;
                }
                case CXCursor_LambdaExpr: {
                    auto const text  = cursor_text(ctx, cursor);
                    auto const open  = text.find('[');
                    auto const close = text.find(']');
                    if (open != std::string_view::npos && close != std::string_view::npos && close > open) {
                        auto const capture = text.substr(open + 1, close - open - 1);
                        if (contains_text(capture, '=') || contains_text(capture, '&')) {
                            add(ctx, "F.54", cursor, "Default lambda capture.", false);
                            add(ctx, "F.53", cursor, "Reference capture may outlive the referent.", false);
                        }
                    }
                    add(ctx, "F.11", cursor, "Lambda function object.", false);
                    break;
                }
                case CXCursor_EnumDecl: {
                    if (spelling(cursor).empty()) {
                        add(ctx, "Enum.6", cursor, "Unnamed enumeration.", false);
                    }
                    if (clang_EnumDecl_isScoped(cursor) == 0) {
                        add(ctx, "Enum.3", cursor, "Plain enum; prefer enum class.", false);
                    }
                    add(ctx, "Enum.2", cursor, "Enumeration.", false);
                    break;
                }
                case CXCursor_TypedefDecl: add(ctx, "T.43", cursor, "typedef; prefer using.", true); break;
                case CXCursor_UsingDirective: add(ctx, "SF.6", cursor, "using namespace directive.", false); break;
                case CXCursor_MacroDefinition: {
                    // A malformed snippet can make clang attribute fake macro
                    // definitions to ordinary lines; require an actual `#define`.
                    auto const source = line_text(ctx, line_of(cursor));
                    if (!contains_text(source, '#') || !contains_text(source, "define")) {
                        break;
                    }
                    auto const name = spelling(cursor);
                    if (!name.empty()) {
                        add(ctx, "ES.30", cursor, "Macro definition.", false);
                        if (!is_all_caps(name)) {
                            add(ctx, "ES.32", cursor, "Macro name is not ALL_CAPS.", false);
                        }
                        auto const text = cursor_text(ctx, cursor);
                        if (contains_text(text, '(')) {
                            add(ctx, "ES.31", cursor, "Function-like macro.", false);
                        }
                        if (text.find_first_of("0123456789") != std::string_view::npos) {
                            add(ctx, "ES.31", cursor, "Macro constant.", false);
                        }
                        add(ctx, "NL.9", cursor, "Macro name.", false);
                    }
                    break;
                }
                case CXCursor_InclusionDirective: {
                    auto const source = line_text(ctx, line_of(cursor));
                    if (contains_text(source, '#') && contains_text(source, "include")) {
                        add(ctx, "SF.12", cursor, "Include directive.", false);
                    }
                    break;
                }
                case CXCursor_UnionDecl:
                    add(ctx, "C.180", cursor, "union.", false);
                    add(ctx, "C.181", cursor, "naked union.", false);
                    add(ctx, "C.183", cursor, "union type punning.", false);
                    break;
                case CXCursor_StaticAssert:
                    add(ctx, "T.150", cursor, "static_assert.", false);
                    add(ctx, "P.5", cursor, "compile-time check.", false);
                    break;
                case CXCursor_CXXThrowExpr: {
                    add(ctx, "E.2", cursor, "throw statement.", false);
                    add(ctx, "E.3", cursor, "throw statement.", false);
                    auto const text = cursor_text(ctx, cursor);
                    if (contains_text(text, "throw 0") || contains_text(text, "throw 1") ||
                        contains_text(text, "throw -1"))
                    {
                        add(ctx, "E.14", cursor, "Throw a purpose-designed exception type.", false);
                    }
                    break;
                }
                case CXCursor_CXXCatchStmt: {
                    auto const text = cursor_text(ctx, cursor);
                    if (contains_text(text, "...")) {
                        add(ctx, "E.17", cursor, "catch (...).", false);
                    } else if (!contains_text(text, '&')) {
                        add(ctx, "E.15", cursor, "Catch by value; catch by reference.", false);
                    }
                    add(ctx, "E.31", cursor, "catch clause.", false);
                    break;
                }
                case CXCursor_ReturnStmt: {
                    auto const text = cursor_text(ctx, cursor);
                    if (contains_text(text, "std::move")) {
                        add(ctx, "F.48", cursor, "Do not return std::move(local).", false);
                    }
                    if (contains_text(text, "const ")) {
                        add(ctx, "F.49", cursor, "Do not return const T.", false);
                    }
                    if (contains_text(text, "&&")) {
                        add(ctx, "F.45", cursor, "Do not return T&&.", false);
                    }
                    break;
                }
                case CXCursor_BinaryOperator: {
                    auto const text = cursor_text(ctx, cursor);
                    if (contains_text(text, "/ 0") || contains_text(text, "/0")) {
                        add(ctx, "ES.105", cursor, "Division by zero.", true);
                    }
                    break;
                }
                case CXCursor_DeclRefExpr:
                    if (spelling(cursor) == "NULL") {
                        add(ctx, "ES.47", cursor, "NULL instead of nullptr.", true);
                    }
                    break;
                default: break;
            }
            return CXChildVisit_Recurse;
        }

#endif

    } // namespace

    std::vector<finding> analyze_ast(std::string_view code) {
#ifdef PROMPT_HAVE_LIBCLANG
        if (code.empty() || code.size() >= std::numeric_limits<unsigned>::max() - 64) {
            return {};
        }

        auto const analyze_unit = [](std::string_view unit_code, std::size_t line_offset) {
            unit_findings result;
            try {
                std::unique_ptr<void, decltype(&clang_disposeIndex)> const index(
                  clang_createIndex(0, 0),
                  clang_disposeIndex);
                if (!index) {
                    return result;
                }

                constexpr char const* name = "cpp-core-ast.cpp";
                CXUnsavedFile         input{
                  .Filename = name,
                  .Contents = unit_code.data(),
                  .Length   = static_cast<unsigned long>(unit_code.size()),
                };
                std::array<char const*, 5> const args = {
                  "-x",
                  "c++",
                  "-std=c++2c",
                  "-nostdinc",
                  "-nostdinc++",
                };

                CXTranslationUnit raw    = nullptr;
                auto const        status = clang_parseTranslationUnit2(
                  index.get(),
                  name,
                  args.data(),
                  static_cast<unsigned>(args.size()),
                  &input,
                  1,
                  CXTranslationUnit_KeepGoing | CXTranslationUnit_DetailedPreprocessingRecord,
                  &raw);
                std::unique_ptr<CXTranslationUnitImpl, decltype(&clang_disposeTranslationUnit)> const unit(
                  raw,
                  clang_disposeTranslationUnit);
                if (status != CXError_Success || !unit) {
                    return result;
                }

                analysis_context ctx{.text = unit_code, .file = clang_getFile(unit.get(), name), .findings = {}};
                clang_visitChildren(clang_getTranslationUnitCursor(unit.get()), &visitor, &ctx);
                clang_visitChildren(clang_getTranslationUnitCursor(unit.get()),
                                    &declaration_visitor,
                                    &result.has_declaration);
                for (auto& item : ctx.findings) {
                    if (item.line <= line_offset) {
                        continue;
                    }
                    item.line -= line_offset;
                    result.findings.push_back(std::move(item));
                }
            } catch (...) {
                // A malformed fragment must not fail the prompt.
                (void) 0;
            }
            return result;
        };

        // Top-level declarations parse as-is; a bare statement sequence does not.
        // A statement-only unit would make its variables look like globals, so
        // the wrapped (function-body) parse is authoritative in that case. When
        // the unit has real declarations, merge both shapes so a snippet can mix
        // functions, classes, and a trailing `for`/`switch`/`if` fragment.
        auto top = analyze_unit(code, 0);

        std::string wrapped;
        wrapped.reserve(code.size() + 48);
        wrapped               += "void __cpp_core_snippet() {\n";
        wrapped               += code;
        wrapped               += "\n}\n";
        auto wrapped_findings  = analyze_unit(wrapped, 1);

        std::vector<finding> findings;
        if (top.has_declaration) {
            findings = std::move(top.findings);
            for (auto& item : wrapped_findings.findings) {
                auto const duplicate = std::ranges::any_of(findings, [&](finding const& value) {
                    return value.rule == item.rule && value.line == item.line && value.reason == item.reason;
                });
                if (!duplicate) {
                    findings.push_back(std::move(item));
                }
            }
        } else {
            findings = std::move(wrapped_findings.findings);
        }
        return findings;
#else
        (void) code;
        return {};
#endif
    }

} // namespace dana::cpp_core
