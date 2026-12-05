#include "tool_accumulator.hpp"

#include <format>
#include <stdexcept>
#include <string>
#include <utility>

namespace dana::ai {

    namespace {

        std::int64_t index_of(nlohmann::json const& call, std::size_t fallback) {
            if (call.contains("index") && call.at("index").is_number_integer()) {
                return call.at("index").get<std::int64_t>();
            }
            return static_cast<std::int64_t>(fallback);
        }

        std::string string_field(nlohmann::json const& object, char const* key) {
            if (object.contains(key) && object.at(key).is_string()) {
                return object.at(key).get<std::string>();
            }
            return {};
        }

    } // namespace

    bool tool_call_accumulator::feed(nlohmann::json const& delta_tool_calls) {
        if (!delta_tool_calls.is_array()) {
            return false;
        }
        std::size_t position = 0;
        for (auto const& entry : delta_tool_calls) {
            if (!entry.is_object() || !entry.contains("function") || !entry.at("function").is_object()) {
                return false;
            }
            std::int64_t const index    = index_of(entry, position);
            auto const&        function = entry.at("function");
            auto [slot, inserted]       = calls_.try_emplace(index);
            if (inserted) {
                order_.push_back(index);
            }
            partial& call = slot->second;
            // `id` and `name` arrive once, on the first chunk for the call.
            if (call.id.empty()) {
                call.id = string_field(entry, "id");
            }
            if (call.name.empty()) {
                call.name = string_field(function, "name");
            }
            // `arguments` is incremental: append every fragment in order.
            call.arguments += string_field(function, "arguments");
            ++position;
        }
        return true;
    }

    std::vector<native_call> tool_call_accumulator::finish() const {
        std::vector<native_call> out;
        out.reserve(order_.size());
        for (std::int64_t const index : order_) {
            auto const& call = calls_.at(index);
            if (call.name.empty()) {
                throw std::runtime_error{std::format("native tool call {} has no name", index)};
            }
            nlohmann::json arguments = nlohmann::json::object();
            if (!call.arguments.empty()) {
                arguments = nlohmann::json::parse(call.arguments, nullptr, false);
                if (arguments.is_discarded() || !arguments.is_object()) {
                    throw std::runtime_error{std::format("native tool call '{}' has malformed arguments", call.name)};
                }
            }
            native_call result;
            result.id        = call.id.empty() ? std::format("call_{}", index) : call.id;
            result.name      = call.name;
            result.arguments = std::move(arguments);
            out.push_back(std::move(result));
        }
        return out;
    }

    bool tool_call_accumulator::empty() const {
        return calls_.empty();
    }

    std::size_t tool_call_accumulator::size() const {
        return calls_.size();
    }

} // namespace dana::ai
