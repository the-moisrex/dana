#include "facts.hpp"

#include "codec.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace dana {
    namespace {

        // The wire name of every key, in the same order as `keys`. Adding a key to the
        // enum without adding its spelling here leaves an empty name, which `decode`
        // rejects instead of silently producing a wrong key.
        constexpr std::array<std::pair<fact_keys, std::string_view>, 30> key_names{
          {
           {fact_keys::save_stem, "save.stem"},
           {fact_keys::expect, "prompt.expect"},
           {fact_keys::save_wants_name, "save.want_name"},
           {fact_keys::save_kind, "save.kind"},
           {fact_keys::tse_symbol, "tse.instrument.symbol"},
           {fact_keys::ai_provider, "ai.provider"},
           {fact_keys::ai_answer, "ai.answer"},
           {fact_keys::mode, "prompt.mode"},
           {fact_keys::focus, "prompt.focus"},
           {fact_keys::files, "files.emitted"},
           {fact_keys::symbol_names, "symbol.names"},
           {fact_keys::symbol_files, "symbol.files"},
           {fact_keys::symbol_ranges, "symbol.ranges"},
           {fact_keys::no_changes, "changes.none"},
           {fact_keys::excluded_files, "files.excluded"},
           {fact_keys::included_files, "files.included"},
           {fact_keys::file_root, "files.root"},
           {fact_keys::path_alias, "paths.alias"},
           {fact_keys::project_language, "project.language"},
           {fact_keys::project_build, "project.build"},
           {fact_keys::project_build_dir, "project.build_dir"},
           {fact_keys::project_package, "project.package"},
           {fact_keys::project_tests, "project.tests"},
           {fact_keys::tool_extra, "tool.extra"},
           {fact_keys::tool_exclude, "tool.exclude"},
           {fact_keys::clang_tidy, "clang_tidy"},
           {fact_keys::clang_tidy_baseline, "clang_tidy.baseline"},
           {fact_keys::commit_apply, "commit.apply"},
           {fact_keys::commit_paths, "commit.paths"},
           {fact_keys::agent, "agent"},
           },
        };

        [[nodiscard]] std::string_view name_of(fact_keys const key) {
            for (auto const& [k, name] : key_names) {
                if (k == key) {
                    return name;
                }
            }
            return {};
        }

        [[nodiscard]] std::optional<fact_keys> key_from_name(std::string_view const name) {
            for (auto const& [k, n] : key_names) {
                if (n == name) {
                    return k;
                }
            }
            return std::nullopt;
        }

    } // namespace

    [[nodiscard]] std::string_view to_string(fact_keys const key) noexcept {
        for (auto const& [k, name] : key_names) {
            if (k == key) {
                return name;
            }
        }
        return {};
    }

    void facts::set(fact_keys const key, std::string_view const value) {
        auto const it = std::ranges::find_if(m_entries, [key](entry const& e) {
            return e.key == key;
        });
        if (it == m_entries.end()) {
            m_entries.push_back(entry{.key = key, .value = std::string(value)});
        } else {
            it->value.assign(value);
        }
    }

    void facts::set(std::string_view const key_str, std::string_view const value) {
        auto const key = key_from_name(key_str);
        if (!key) [[unlikely]] {
            throw std::invalid_argument("invalid key");
        }
        set(*key, value);
    }

    std::optional<std::string_view> facts::get(fact_keys const key) const noexcept {
        auto const it = std::ranges::find_if(m_entries, [key](entry const& e) {
            return e.key == key;
        });
        if (it == m_entries.end()) {
            return std::nullopt;
        }
        return it->value;
    }

    std::optional<std::string_view> facts::get(std::string_view const key_str) const noexcept {
        auto const key = key_from_name(key_str);
        if (!key) [[unlikely]] {
            return std::nullopt;
        }
        return get(*key);
    }

    void facts::erase(fact_keys key) {
        std::erase_if(m_entries, [key](entry const& e) {
            return e.key == key;
        });
    }

    void facts::erase(std::string_view const key_str) {
        auto const key = key_from_name(key_str);
        if (!key) [[unlikely]] {
            return;
        }
        erase(*key);
    }

    void facts::merge(facts const& other, bool overwrite) {
        for (auto const& item : other.m_entries) {
            if (overwrite) {
                set(item.key, item.value);
                continue;
            }
            if (!get(item.key)) {
                set(item.key, item.value);
            }
        }
    }

    std::string facts::encode() const {
        std::string out;
        out.reserve(m_entries.size() * 32);
        codec::append_u32(out, m_entries.size());
        for (auto const& item : m_entries) {
            std::string_view const key = name_of(item.key);
            codec::append_u32(out, key.size());
            out += key;
            codec::append_u32(out, item.value.size());
            out += item.value;
        }
        return out;
    }

    facts facts::decode(std::string_view blob) {
        facts         out;
        std::size_t   offset = 0;
        std::uint32_t count  = 0;
        if (!codec::read_u32(blob, offset, count)) {
            return out;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            std::uint32_t key_size = 0;
            if (!codec::read_u32(blob, offset, key_size) || blob.size() - offset < key_size) {
                return out;
            }
            std::string_view const key_name  = blob.substr(offset, key_size);
            offset                          += key_size;

            std::uint32_t value_size = 0;
            if (!codec::read_u32(blob, offset, value_size) || blob.size() - offset < value_size) {
                return out;
            }
            std::string_view const value  = blob.substr(offset, value_size);
            offset                       += value_size;

            // An unknown name means the blob came from a newer build: stop rather than
            // invent a key. Everything read so far is kept.
            auto const key = key_from_name(key_name);
            if (!key) {
                return out;
            }
            out.set(*key, value);
        }
        return out;
    }

    [[nodiscard]] bool list_contains(std::optional<std::string_view> const list, std::string_view const value) {
        if (!list || list->empty()) {
            return false;
        }
        std::size_t start = 0;
        while (start <= list->size()) {
            std::size_t const      end = list->find('\n', start);
            std::string_view const item =
              list->substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
            if (item == value) {
                return true;
            }
            if (end == std::string_view::npos) {
                break;
            }
            start = end + 1;
        }
        return false;
    }

} // namespace dana
