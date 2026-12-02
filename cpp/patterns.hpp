#pragma once

#include <array>
#include <string_view>
#include <utility>

namespace dana::cpp_core {

    // A token-sequence pattern. `tokens` is matched consecutively; an empty entry
    // marks the end of the sequence, so a one-token pattern is `{"new"}`.
    //
    // Add a rule here and it is picked up automatically: the analyzer skips a
    // pattern whose rule key is absent from the indexed document, so a catalog
    // entry is harmless even when the upstream Guidelines drop or rename a rule.
    struct [[nodiscard]] pattern {
        std::string_view                rule;
        std::string_view                reason;
        bool                            direct = false;
        std::array<std::string_view, 3> tokens{};
    };

    inline constexpr auto kPatterns = std::to_array<pattern>({
      // Resource management.
      {    .rule = "R.11",.reason = "Explicit allocation with new.",.direct = true,.tokens = {"new"}                                                                                                    },
      {    .rule = "R.11",          .reason = "Explicit deallocation with delete.",  .direct = true,             .tokens = {"delete"}},
      {    .rule = "R.10",        .reason = "C-style allocation with malloc/free.",  .direct = true,             .tokens = {"malloc"}},
      {    .rule = "R.10",        .reason = "C-style allocation with malloc/free.",  .direct = true,               .tokens = {"free"}},
      {    .rule = "R.20",         .reason = "Smart-pointer ownership vocabulary.", .direct = false,         .tokens = {"unique_ptr"}},
      {    .rule = "R.20",         .reason = "Smart-pointer ownership vocabulary.", .direct = false,         .tokens = {"shared_ptr"}},
      {    .rule = "R.20",            .reason = "Deprecated ownership vocabulary.", .direct = false,           .tokens = {"auto_ptr"}},
      {  .rule   = "R.22",
       .reason = "Prefer make_shared for shared ownership.",
       .direct = false,
       .tokens = {"make_shared"}                                                                                                     },
      {  .rule   = "R.23",
       .reason = "Prefer make_unique for unique ownership.",
       .direct = false,
       .tokens = {"make_unique"}                                                                                                     },

      // Expressions and statements.
      {   .rule = "ES.48",                   .reason = "Explicit cast expression.",  .direct = true,   .tokens = {"reinterpret_cast"}},
      {   .rule = "ES.50",                         .reason = "Casting away const.",  .direct = true,         .tokens = {"const_cast"}},
      {   .rule = "ES.49",                      .reason = "Named cast expression.", .direct = false,        .tokens = {"static_cast"}},
      {   .rule = "ES.49",                      .reason = "Named cast expression.", .direct = false,       .tokens = {"dynamic_cast"}},
      {   .rule = "ES.76",                    .reason = "Explicit goto statement.",  .direct = true,               .tokens = {"goto"}},
      {   .rule = "ES.47",                    .reason = "NULL instead of nullptr.",  .direct = true,               .tokens = {"NULL"}},
      { .rule   = "ES.56",
       .reason = "Explicit std::move; review whether the move is needed.",
       .direct = false,
       .tokens = {"move"}                                                                                                            },
      {.rule = "SL.io.50", .reason = "std::endl flushes explicitly; prefer '\\n'.",  .direct = true,               .tokens = {"endl"}},

      // Functions.
      {     .rule = "F.4",         .reason = "Compile-time evaluation vocabulary.", .direct = false,          .tokens = {"constexpr"}},
      {     .rule = "F.6",                     .reason = "Noexcept specification.", .direct = false,           .tokens = {"noexcept"}},
      {    .rule = "F.19",              .reason = "Perfect-forwarding vocabulary.", .direct = false,            .tokens = {"forward"}},
      { .rule   = "C.128",
       .reason = "Virtual-function override/final specification.",
       .direct = false,
       .tokens = {"override"}                                                                                                        },
      { .rule   = "C.128",
       .reason = "Virtual-function override/final specification.",
       .direct = false,
       .tokens = {"final"}                                                                                                           },

      // Concurrency.
      {   .rule = "CP.20",                       .reason = "RAII lock vocabulary.", .direct = false,         .tokens = {"lock_guard"}},
      {   .rule = "CP.20",                       .reason = "RAII lock vocabulary.", .direct = false,        .tokens = {"scoped_lock"}},
      {   .rule = "CP.20",                       .reason = "RAII lock vocabulary.", .direct = false,        .tokens = {"unique_lock"}},
      {   .rule = "CP.20",        .reason = "Plain mutex/lock usage; prefer RAII.", .direct = false,              .tokens = {"mutex"}},
      {   .rule = "CP.26",                            .reason = "Detached thread.", .direct = false,             .tokens = {"detach"}},
      {   .rule = "CP.60",        .reason = "Future-based concurrency vocabulary.", .direct = false,             .tokens = {"future"}},
      {   .rule = "CP.61",             .reason = "async() concurrency vocabulary.", .direct = false,              .tokens = {"async"}},
      {  .rule = "CP.200",                             .reason = "volatile usage.", .direct = false,           .tokens = {"volatile"}},

      // Templates and source files.
      {   .rule = "T.150",            .reason = "static_assert against a concept.", .direct = false,      .tokens = {"static_assert"}},
      {    .rule = "SF.6",                  .reason = "using namespace directive.", .direct = false, .tokens = {"using", "namespace"}},
    });

} // namespace dana::cpp_core
