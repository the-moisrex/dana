#include "../runtime/tool_descriptor.hpp"

constexpr std::string_view prompt = R"PROMPT(Replace conditional logic in this C++ code with precomputed table lookups.

TECHNIQUES:
- Small enum/bool switch → array indexed by value. const T table[] = {...}; result = table[expr];
- Bool condition → 2-element table. table[(bool)cond] gives one of two precomputed values.
- Integer range mapping → direct-index array. table[value] precomputed for every possible input.
- Character classification → 256-byte bitmap. std::uint8_t table[256] = {...}; flag = table[(std::uint8_t)c];
- Arithmetic expression with limited inputs → precomputed result array.
- Nested ternary chains → flat table. Replace chain of ?: with table[condition].
- Function with few discrete return paths → table of return values indexed by path selector.
- Bitfield / flag combinations → 2^N table. table[flags] where flags is a small bitmask.
- Lookup replaces branching only when table fits in cache. If table is huge, it defeats the purpose.
- Use constexpr tables for compile-time evaluation when possible.
- For variable-length mappings, use std::array or std::unordered_map only if the branch cost exceeds hash cost.

RULES:
- Only convert branches where the input domain is small and bounded.
- Do NOT create a table for a continuous range (e.g. every int) — it wastes memory.
- Prefer constexpr tables so the compiler can fold them at compile time.
- Ensure the table index cannot be out-of-bounds — use safe casts (e.g. std::uint8_t for char).
- Keep the original logic as a comment if the table is non-obvious.
- Preserve correctness exactly.
- Prefer readability: a well-named constexpr table is clearer than a chain of ifs.

OUTPUT:
- Briefly explain what conditional logic you replaced and why a table is faster.
- Provide a git diff for the changes.

)PROMPT";

constexpr std::string_view summary = R"PROMPT(Replace conditional logic with precomputed table lookups.)PROMPT";

DANA_TOOL({
  .name           = "table-lookup",
  .summary        = summary,
  .render_help_fn = summary | dana::as_prompt,
  .step_fn        = prompt | dana::as_prompt,
  .category       = dana::tool_category::code,
});
