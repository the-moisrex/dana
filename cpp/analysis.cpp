#include "analysis.hpp"

#include "patterns.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dana::cpp_core {

    namespace {

        [[nodiscard]] bool is_identifier(std::string_view text) {
            if (text.empty()) {
                return false;
            }
            auto const first = static_cast<unsigned char>(text.front());
            if (std::isalpha(first) == 0 && first != '_' && first < 128) {
                return false;
            }
            return std::ranges::all_of(text, [](char const c) {
                auto const value = static_cast<unsigned char>(c);
                return std::isalnum(value) != 0 || c == '_' || value >= 128;
            });
        }

        [[nodiscard]] bool
        matches_pattern(std::vector<token> const& tokens, std::size_t index, pattern const& candidate) {
            std::size_t offset = 0;
            for (; offset < candidate.tokens.size() && !candidate.tokens[offset].empty(); ++offset) {
                if (index + offset >= tokens.size() ||
                    std::string_view(tokens[index + offset].text) != candidate.tokens[offset])
                {
                    return false;
                }
            }
            return offset != 0;
        }

    } // namespace

    std::vector<hit> analyze(index const& idx, std::span<snippet_block const> blocks) {
        std::vector<hit> hits;

        auto const record = [&](std::string_view   rule_key,
                                bool               direct,
                                std::string const& label,
                                std::size_t        line,
                                std::string_view   reason) {
            auto const rule = std::ranges::find_if(idx.rows, [&](section const& row) {
                return std::string_view(row.key) == rule_key;
            });
            if (rule == idx.rows.end()) {
                return;
            }

            auto existing = std::ranges::find_if(hits, [&](hit const& value) {
                return value.rule == &*rule;
            });
            if (existing == hits.end()) {
                hits.push_back({.rule = &*rule, .direct = direct, .items = {}});
                existing = hits.end() - 1;
            }
            existing->direct = existing->direct || direct;

            auto const duplicate = std::ranges::any_of(existing->items, [&](evidence const& value) {
                return value.label == label && value.line == line && value.reason == reason;
            });
            if (!duplicate) {
                existing->items.push_back({.label = label, .line = line, .reason = std::string(reason)});
            }
        };

        for (auto const& block : blocks) {
            auto const                      tokens = tokenize(block.code);
            std::unordered_set<std::string> allocated;

            for (std::size_t i = 0; i < tokens.size(); ++i) {
                auto const& current  = tokens[i].text;
                auto const  previous = i == 0 ? std::string_view{} : std::string_view(tokens[i - 1].text);
                auto const  next = i + 1 >= tokens.size() ? std::string_view{} : std::string_view(tokens[i + 1].text);
                auto const  line = block.first_line + tokens[i].line - 1;

                // operator new/delete, placement new, deleted functions and a
                // cast without a template argument list are not the constructs
                // the catalog is about.
                if (previous == "operator" || (current == "new" && next == "(") ||
                    (current == "delete" && previous == "=") || (current.ends_with("_cast") && next != "<"))
                {
                    continue;
                }

                if (current == "new" && previous == "=" && i >= 2 && is_identifier(tokens[i - 2].text)) {
                    allocated.insert(tokens[i - 2].text);
                }
                if (current == "delete" && !next.empty() && allocated.erase(std::string(next)) != 0) {
                    record("R.5",
                           false,
                           block.label,
                           line,
                           "A name assigned from new also appears after delete; consider a scoped object if its "
                           "lifetime permits.");
                }

                for (auto const& candidate : kPatterns) {
                    if (matches_pattern(tokens, i, candidate)) {
                        record(candidate.rule, candidate.direct, block.label, line, candidate.reason);
                    }
                }
            }
        }

        std::ranges::sort(hits, [&](hit const& a, hit const& b) {
            if (a.direct != b.direct) {
                return a.direct;
            }
            auto const a_line = a.items.empty() ? 0 : a.items.front().line;
            auto const b_line = b.items.empty() ? 0 : b.items.front().line;
            if (a_line != b_line) {
                return a_line < b_line;
            }
            return a.rule < b.rule;
        });
        return hits;
    }

} // namespace dana::cpp_core
