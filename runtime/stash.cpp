#include "stash.hpp"

#include "../core/sanitize.hpp"
#include "../core/state.hpp"
#include "../core/strings.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <format>
#include <nlohmann/json.hpp>
#include <string>
#include <system_error>

namespace dana::stash {

    namespace {

        using nlohmann::json;

        constexpr int kFormat = 1;

        // The store keeps one scope key per stash: "global" or
        // "here/<terminal scope>". The split mirrors the old file layout so a
        // terminal-scoped stash still shadows a global one.
        std::string scope_key(bool here) {
            if (!here) {
                return "global";
            }
            return "here/" + terminal::scope(terminal::current());
        }

        json to_json(record const& value, bool runtime) {
            json j;
            j["format"]     = kFormat;
            j["name"]       = value.name;
            j["created"]    = value.created;
            j["created_ts"] = value.created_ts;
            j["updated"]    = value.updated;
            j["updated_ts"] = value.updated_ts;
            j["cwd"]        = value.cwd;
            j["git_root"]   = value.git_root;
            json terminal_json{
              {"sid", value.terminal.sid},
              {"tty", value.terminal.tty},
            };
            if (!value.terminal.key.empty()) {
                terminal_json["key"] = value.terminal.key;
            }
            j["terminal"]       = std::move(terminal_json);
            j["source_run"]     = value.source_run;
            j["redacted"]       = value.redacted;
            j["incomplete"]     = value.incomplete;
            j["facts_redacted"] = value.facts_redacted;

            json facts_json = json::object();
            for (auto const& entry : value.known.entries()) {
                facts_json[to_string(entry.key)] = entry.value;
            }
            j["facts"] = std::move(facts_json);
            j["text"]  = value.text;

            if (runtime) {
                j["path"]  = value.path.string();
                j["scope"] = value.here ? "here" : "global";
            }
            return j;
        }

        std::optional<record> from_json(std::string const& data, std::string_view fallback_name, std::string& error) {
            auto parsed = json::parse(data, nullptr, false);
            if (parsed.is_discarded() || !parsed.is_object()) {
                error = "not a valid stash file";
                return std::nullopt;
            }
            if (parsed.value("format", 0) != kFormat) {
                error = "uses an unsupported stash format";
                return std::nullopt;
            }

            record value;
            value.name       = parsed.value("name", std::string(fallback_name));
            value.created    = parsed.value("created", std::string{});
            value.created_ts = parsed.value("created_ts", 0LL);
            value.updated    = parsed.value("updated", std::string{});
            value.updated_ts = parsed.value("updated_ts", 0LL);
            value.cwd        = parsed.value("cwd", std::string{});
            value.git_root   = parsed.value("git_root", std::string{});
            if (parsed.contains("terminal") && parsed["terminal"].is_object()) {
                auto const& term   = parsed["terminal"];
                value.terminal.sid = term.value("sid", 0LL);
                value.terminal.tty = term.value("tty", std::string{});
                value.terminal.key = term.value("key", std::string{});
            }
            value.source_run     = parsed.value("source_run", std::string{});
            value.redacted       = parsed.value("redacted", false);
            value.incomplete     = parsed.value("incomplete", false);
            value.facts_redacted = parsed.value("facts_redacted", false);
            value.text           = parsed.value("text", std::string{});
            if (parsed.contains("facts") && parsed["facts"].is_object()) {
                for (auto const& [key, item] : parsed["facts"].items()) {
                    if (item.is_string()) {
                        value.known.set(key, item.get<std::string>());
                    }
                }
            }

            // Defence in depth: a hand-edited stash must not inject unsanitized state
            // into the chain. The writer already sanitizes facts, and the dispatcher
            // sanitizes the text as it accumulates, so this is normally a no-op.
            auto clean_text = sanitize::sanitize(value.text);
            value.text      = std::move(clean_text.text);
            value.redacted  = value.redacted || clean_text.redacted;

            facts clean_facts;
            bool  facts_redacted = value.facts_redacted;
            for (auto const& entry : value.known.entries()) {
                auto const clean = sanitize::sanitize(entry.value);
                if (clean.redacted) {
                    facts_redacted = true;
                }
                clean_facts.set(entry.key, clean.text);
            }
            value.known          = std::move(clean_facts);
            value.facts_redacted = facts_redacted;
            return value;
        }

        // Merge a freshly built snapshot into an existing record: the text is appended
        // with the chain's one blank-line rule, facts are last-writer-wins, and the
        // provenance timestamps/identity follow the newest invocation.
        record append_record(record existing, record const& value) {
            existing.name = value.name;
            text::append_block(existing.text, value.text);
            existing.known.merge(value.known, true);
            existing.redacted       = existing.redacted || value.redacted;
            existing.incomplete     = existing.incomplete || value.incomplete;
            existing.facts_redacted = existing.facts_redacted || value.facts_redacted;
            existing.updated        = value.updated;
            existing.updated_ts     = value.updated_ts;
            existing.cwd            = value.cwd;
            existing.git_root       = value.git_root;
            existing.terminal       = value.terminal;
            existing.source_run     = value.source_run;
            return existing;
        }

        // Sanitize every fact value before it reaches the store, recording whether any
        // value changed so `--facts` can say so.
        facts sanitize_facts(facts const& source, bool& facts_redacted) {
            facts clean;
            for (auto const& entry : source.entries()) {
                auto const result = sanitize::sanitize(entry.value);
                if (result.redacted) {
                    facts_redacted = true;
                }
                clean.set(entry.key, result.text);
            }
            return clean;
        }

        std::optional<record> load_scope(std::string_view name, bool here, std::string& error) {
            auto stored = state::stash_get(scope_key(here), name, error);
            if (!stored) {
                return std::nullopt;
            }
            auto value = from_json(stored->data, name, error);
            if (!value) {
                return std::nullopt;
            }
            value->here = here;
            value->path = path_for(name, here);
            return value;
        }

    } // namespace

    std::string now_iso() {
        auto const        now   = std::chrono::system_clock::now();
        std::time_t const value = std::chrono::system_clock::to_time_t(now);
        std::tm           local{};
        (void) localtime_r(&value, &local);
        std::array<char, 32> buffer{};
        (void) std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%S", &local);
        return {buffer.data()};
    }

    std::int64_t now_ts() {
        return static_cast<std::int64_t>(std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
    }

    std::filesystem::path root() {
        auto const base = state::root();
        if (base.empty()) {
            return {};
        }
        return base / "stashes";
    }

    std::filesystem::path directory(bool here) {
        auto base = root();
        if (base.empty()) {
            return {};
        }
        if (!here) {
            return base;
        }
        return base / "terminals" / terminal::scope(terminal::current());
    }

    std::filesystem::path path_for(std::string_view name, bool here) {
        auto const dir = directory(here);
        if (dir.empty()) {
            return {};
        }
        return dir / (std::string(name) + ".json");
    }

    bool valid_name(std::string_view name) {
        if (name.empty() || name.size() > 200) {
            return false;
        }
        if (name == "." || name == "..") {
            return false;
        }
        if (name.front() == '-') {
            return false;
        }
        return std::ranges::all_of(name, [](char const ch) {
            auto const c = static_cast<std::uint8_t>(ch);
            return c >= 0x20U && c != 0x7fU && ch != '/' && ch != '\\';
        });
    }

    std::filesystem::path resolve_path(std::string_view name, std::optional<bool> here) {
        if (here) {
            return path_for(name, *here);
        }
        std::string error;
        if (state::stash_get(scope_key(true), name, error)) {
            return path_for(name, true);
        }
        return path_for(name, false);
    }

    bool exists(std::string_view name, bool here) {
        std::string error;
        return state::stash_get(scope_key(here), name, error).has_value();
    }

    std::optional<record> load(std::string_view name, std::optional<bool> here, std::string& error) {
        if (!valid_name(name)) {
            error = std::format("invalid stash name: {}", name);
            return std::nullopt;
        }

        if (here) {
            if (!exists(name, *here)) {
                error = std::format("no stash named '{}'", name);
                return std::nullopt;
            }
            return load_scope(name, *here, error);
        }

        if (exists(name, true)) {
            return load_scope(name, true, error);
        }
        if (exists(name, false)) {
            return load_scope(name, false, error);
        }
        error = std::format("no stash named '{}'", name);
        return std::nullopt;
    }

    bool save(record const& value, bool here, bool append, bool no_clobber, std::string& error) {
        if (!valid_name(value.name)) {
            error = std::format("invalid stash name: {}", value.name);
            return false;
        }

        auto sanitize_record = [](record merged) {
            auto clean_text = sanitize::sanitize(merged.text);
            merged.text     = std::move(clean_text.text);
            merged.redacted = merged.redacted || clean_text.redacted;

            bool facts_redacted   = merged.facts_redacted;
            merged.known          = sanitize_facts(merged.known, facts_redacted);
            merged.facts_redacted = facts_redacted;
            return merged;
        };

        if (append || no_clobber) {
            bool              refused = false;
            std::string const scope   = scope_key(here);
            std::string const dir     = here ? terminal::scope(terminal::current()) : std::string{};
            bool const        ok      = state::stash_update(
              scope,
              value.name,
              dir,
              [&](std::string const* existing) -> std::optional<std::string> {
                  record merged = value;
                  if (existing != nullptr) {
                      if (no_clobber) {
                          error   = std::format("{} already exists (pass --replace to overwrite)",
                                                path_for(value.name, here).string());
                          refused = true;
                          return std::nullopt;
                      }
                      std::string parse_error;
                      auto        prior = from_json(*existing, value.name, parse_error);
                      if (!prior) {
                          error   = parse_error;
                          refused = true;
                          return std::nullopt;
                      }
                      merged = append_record(std::move(*prior), value);
                  }
                  return encode(sanitize_record(std::move(merged)));
              },
              error);
            return ok && !refused;
        }

        record const merged = sanitize_record(value);

        state::stash_record stored;
        stored.name         = merged.name;
        stored.scope        = scope_key(here);
        stored.directory    = here ? terminal::scope(terminal::current()) : std::string{};
        stored.data         = encode(merged);
        stored.time_created = merged.created_ts;
        stored.time_updated = merged.updated_ts == 0 ? now_ts() : merged.updated_ts;
        return state::stash_put(stored, error);
    }

    std::vector<record> list(std::optional<bool> here, std::vector<std::string>& errors) {
        std::vector<record> out;
        auto const          scan = [&](bool scope) {
            std::string error;
            for (auto const& stored : state::stash_list(scope_key(scope), error)) {
                auto value = from_json(stored.data, stored.name, error);
                if (!value) {
                    errors.push_back(std::move(error));
                    continue;
                }
                value->here = scope;
                value->path = path_for(stored.name, scope);
                out.push_back(std::move(*value));
            }
        };
        if (!here || !*here) {
            scan(false);
        }
        if (!here || *here) {
            scan(true);
        }

        std::sort(out.begin(), out.end(), [](record const& a, record const& b) {
            if (a.updated_ts != b.updated_ts) {
                return a.updated_ts > b.updated_ts;
            }
            if (a.name != b.name) {
                return a.name < b.name;
            }
            return static_cast<int>(a.here) < static_cast<int>(b.here);
        });
        return out;
    }

    bool remove(std::string_view name, std::optional<bool> here, std::string& error) {
        if (!valid_name(name)) {
            error = std::format("invalid stash name: {}", name);
            return false;
        }

        auto const remove_scope = [&](bool scope) {
            std::string probe;
            if (!state::stash_get(scope_key(scope), name, probe)) {
                return false;
            }
            return state::stash_remove(scope_key(scope), name, error);
        };

        if (here) {
            if (!remove_scope(*here)) {
                error = std::format("no stash named '{}'", name);
                return false;
            }
            return true;
        }
        if (remove_scope(true)) {
            return true;
        }
        if (remove_scope(false)) {
            return true;
        }
        error = std::format("no stash named '{}'", name);
        return false;
    }

    bool ensure_directory(bool /*here*/, std::string& error) {
        // The stash store now lives in dana.db; the preflight just proves the
        // database can be opened and written.
        if (!state::open(error)) {
            return false;
        }
        return state::available();
    }

    std::string encode(record const& value) {
        return to_json(value, false).dump(2, ' ', false, json::error_handler_t::replace);
    }

    std::string display_json(record const& value) {
        return to_json(value, true).dump(2, ' ', false, json::error_handler_t::replace);
    }

} // namespace dana::stash
