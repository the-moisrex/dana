#include "schema_normalize.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dana::schema_normalize {

    namespace {

        using nlohmann::json;

        constexpr int         max_depth      = 64;
        constexpr std::size_t max_ref_depth  = 32;
        constexpr auto        defs_key       = "$defs";
        constexpr auto        ref_key        = "$ref";
        constexpr auto        all_of_key     = "allOf";
        constexpr auto        safe_int_bound = 9'007'199'254'740'991LL; // 2^53 - 1

        bool is_object(json const& value) {
            return value.is_object();
        }

        // A `$ref` that points at this schema's own `$defs`, e.g.
        // `#/$defs/Node`. Returns the definition name, or empty when external.
        std::string local_ref_name(json const& value) {
            if (!is_object(value)) {
                return {};
            }
            auto const entry = value.find(ref_key);
            if (entry == value.end() || !entry->is_string()) {
                return {};
            }
            auto const&                ref    = entry->get_ref<std::string const&>();
            constexpr std::string_view prefix = "#/$defs/";
            if (!ref.starts_with(prefix)) {
                return {};
            }
            return ref.substr(prefix.size());
        }

        // Recursively resolve local `$defs` references. `stack` holds the def
        // names currently being expanded, so a recursive schema keeps its
        // `$ref` instead of expanding forever.
        json inline_refs(json value, json const& defs, std::vector<std::string>& stack, int depth) {
            if (depth > max_depth) {
                return value;
            }
            if (value.is_array()) {
                for (auto& item : value) {
                    item = inline_refs(std::move(item), defs, stack, depth + 1);
                }
                return value;
            }
            if (!value.is_object()) {
                return value;
            }

            if (auto const name = local_ref_name(value); !name.empty()) {
                auto const def = defs.find(name);
                if (def != defs.end() && std::find(stack.begin(), stack.end(), name) == stack.end() &&
                    stack.size() < max_ref_depth)
                {
                    stack.push_back(name);
                    json expanded = inline_refs(*def, defs, stack, depth + 1);
                    stack.pop_back();
                    return expanded;
                }
                // Recursive or unknown: keep the reference untouched.
                return value;
            }

            for (auto const& [key, child] : value.items()) {
                if (key == defs_key) {
                    continue;
                }
                child = inline_refs(std::move(child), defs, stack, depth + 1);
            }
            return value;
        }

        bool same_type(json const& a, json const& b) {
            if (!a.contains("type") || !b.contains("type")) {
                return true;
            }
            return a.at("type") == b.at("type");
        }

        // Merge `source` into `target` when no key would be lost. `properties`
        // merge, `required` unions and `additionalProperties` takes the stricter
        // false. A collision on any other key aborts the merge.
        bool merge_into(json& target, json const& source) {
            if (!is_object(target) || !is_object(source)) {
                return false;
            }
            if (!same_type(target, source)) {
                return false;
            }
            for (auto const& [key, value] : source.items()) {
                if (key == "properties") {
                    if (!value.is_object()) {
                        return false;
                    }
                    auto& properties = target["properties"];
                    if (properties.is_null()) {
                        properties = json::object();
                    }
                    if (!properties.is_object()) {
                        return false;
                    }
                    for (auto const& [name, schema] : value.items()) {
                        if (properties.contains(name) && properties.at(name) != schema) {
                            return false;
                        }
                        properties[name] = schema;
                    }
                    continue;
                }
                if (key == "required") {
                    if (!value.is_array()) {
                        return false;
                    }
                    auto& required = target["required"];
                    if (required.is_null()) {
                        required = json::array();
                    }
                    if (!required.is_array()) {
                        return false;
                    }
                    for (auto const& name : value) {
                        if (std::find(required.begin(), required.end(), name) == required.end()) {
                            required.push_back(name);
                        }
                    }
                    continue;
                }
                if (key == "additionalProperties") {
                    if (value.is_boolean() && !value.get<bool>()) {
                        target[key] = false;
                    } else if (!target.contains(key)) {
                        target[key] = value;
                    }
                    continue;
                }
                if (target.contains(key) && target.at(key) != value) {
                    return false;
                }
                target[key] = value;
            }
            return true;
        }

        // Flatten `allOf` when every member merges cleanly. A schema that does
        // not flatten is left alone, so the pass is always semantics-preserving.
        json flatten_all_of(json value, int depth) {
            if (depth > max_depth) {
                return value;
            }
            if (value.is_array()) {
                for (auto& item : value) {
                    item = flatten_all_of(std::move(item), depth + 1);
                }
                return value;
            }
            if (!is_object(value)) {
                return value;
            }
            auto const all_of = value.find(all_of_key);
            if (all_of != value.end() && all_of->is_array() && !all_of->empty()) {
                json merged = json::object();
                bool ok     = true;
                for (auto const& member : *all_of) {
                    json flattened = flatten_all_of(member, depth + 1);
                    if (!merge_into(merged, flattened)) {
                        ok = false;
                        break;
                    }
                }
                if (ok) {
                    value.erase(all_of_key);
                    // The wrapper's own keys win over the flattened members.
                    for (auto const& [key, child] : value.items()) {
                        merged[key] = child;
                    }
                    value = std::move(merged);
                }
            }
            for (auto const& [key, child] : value.items()) {
                if (key == defs_key) {
                    continue;
                }
                child = flatten_all_of(std::move(child), depth + 1);
            }
            return value;
        }

        bool safe_bound(json const& value, std::int64_t bound) {
            return value.is_number_integer() && value.get<std::int64_t>() == bound;
        }

        // Drop the `-2^53+1 .. 2^53-1` bounds that some generators add to every
        // integer. They are value-set no-ops for JSON numbers and only add noise.
        json strip_safe_integer_bounds(json value, int depth) {
            if (depth > max_depth) {
                return value;
            }
            if (value.is_array()) {
                for (auto& item : value) {
                    item = strip_safe_integer_bounds(std::move(item), depth + 1);
                }
                return value;
            }
            if (!is_object(value)) {
                return value;
            }
            auto const type = value.find("type");
            if (type != value.end() && type->is_string() && type->get<std::string>() == "integer") {
                auto const minimum = value.find("minimum");
                if (minimum != value.end() && safe_bound(*minimum, -safe_int_bound)) {
                    value.erase(minimum);
                }
                auto const maximum = value.find("maximum");
                if (maximum != value.end() && safe_bound(*maximum, safe_int_bound)) {
                    value.erase(maximum);
                }
            }
            for (auto const& [key, child] : value.items()) {
                if (key == defs_key) {
                    continue;
                }
                child = strip_safe_integer_bounds(std::move(child), depth + 1);
            }
            return value;
        }

        void collect_refs(json const& value, std::unordered_set<std::string>& used) {
            if (value.is_array()) {
                for (auto const& item : value) {
                    collect_refs(item, used);
                }
                return;
            }
            if (!value.is_object()) {
                return;
            }
            if (auto const name = local_ref_name(value); !name.empty()) {
                used.insert(name);
            }
            for (auto const& [key, child] : value.items()) {
                if (key == defs_key) {
                    continue;
                }
                collect_refs(child, used);
            }
        }

        // Keep only the definitions a remaining `$ref` still points at.
        void prune_defs(json& root) {
            auto const defs = root.find(defs_key);
            if (defs == root.end() || !defs->is_object()) {
                return;
            }
            std::unordered_set<std::string> used;
            collect_refs(root, used);
            json kept = json::object();
            for (auto const& [name, schema] : defs->items()) {
                if (used.contains(name)) {
                    kept[name] = schema;
                }
            }
            if (kept.empty()) {
                root.erase(defs_key);
            } else {
                root[defs_key] = std::move(kept);
            }
        }

    } // namespace

    json normalize(json schema) {
        if (!schema.is_object()) {
            return schema;
        }
        auto const defs_it = schema.find(defs_key);
        json const defs    = defs_it != schema.end() && defs_it->is_object() ? *defs_it : json::object();

        std::vector<std::string> stack;
        schema = inline_refs(std::move(schema), defs, stack, 0);
        schema = flatten_all_of(std::move(schema), 0);
        schema = strip_safe_integer_bounds(std::move(schema), 0);
        // Inlining may have replaced the root (a top-level `$ref`) and dropped
        // the definitions. Re-attach them so a recursive reference that could
        // not be expanded still resolves; `prune_defs` then removes the unused
        // ones.
        if (!defs.empty()) {
            schema[defs_key] = defs;
        }
        prune_defs(schema);
        return schema;
    }

} // namespace dana::schema_normalize
