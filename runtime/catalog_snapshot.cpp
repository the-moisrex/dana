#include "catalog_snapshot.hpp"

#include "prompt_registry.hpp"
#include "tool_call.hpp"

namespace dana {

    catalog_entry const* catalog_snapshot::find(std::string_view const name) const {
        for (auto const& entry : entries) {
            if (entry.name == name) {
                return &entry;
            }
        }
        return nullptr;
    }

    std::string tool_schema_fingerprint(prompt_descriptor const& desc) {
        if (!desc.input) {
            return {};
        }
        // The description and the internal `x-*` metadata are not part of the
        // execution contract, so fingerprint only the model-visible `input`
        // object. `ordered_json` makes the dump deterministic.
        return schema::input_to_json(desc.name, {}, *desc.input).at("input").dump();
    }

} // namespace dana
