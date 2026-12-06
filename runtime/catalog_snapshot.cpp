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
        // object. `input_to_json` returns `ordered_json` (insertion order), but
        // the loop parses the advertised catalog into ordinary `nlohmann::json`
        // (sorted keys). Convert to the same representation so both sides agree.
        auto const input = schema::input_to_json(desc.name, {}, *desc.input).at("input");
        return nlohmann::json(input).dump();
    }

} // namespace dana
