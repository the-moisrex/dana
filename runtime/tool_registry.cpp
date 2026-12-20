#include "tool_registry.hpp"

#include "json_schema.hpp"

#include <algorithm>
#include <array>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <print>
#include <string>
#include <vector>

namespace dana {

    namespace {
        // Every tool is native. The catalog is fixed at build time; register_tool
        // aborts if it ever outgrows this, because a dropped registration would
        // silently remove a tool from the command.
        std::array<tool_descriptor, tool_registry_capacity> tools_storage{};
        std::size_t                                         tools_count = 0;

        // Dynamic tools (MCP tools) live in deques: a deque never invalidates
        // references to existing elements on growth, so a descriptor pointer
        // stays valid and the borrowed strings it points at do too. Function-local
        // statics avoid a throwing static initializer.
        struct dynamic_store {
            std::deque<tool_descriptor> tools;
            std::deque<std::string>     strings;
        };

        dynamic_store& dynamic() {
            static dynamic_store store;
            return store;
        }
    } // namespace

    std::string to_string(tool_category const value) {
        if (value == tool_category::none) {
            return "none";
        }
        std::string out;
        auto const  append = [&out](std::string_view const name) {
            if (!out.empty()) {
                out.push_back(',');
            }
            out.append(name);
        };
        using enum tool_category;
        if (has_category(value, core)) {
            append("core");
        }
        if (has_category(value, ai)) {
            append("ai");
        }
        if (has_category(value, history)) {
            append("history");
        }
        if (has_category(value, catalog)) {
            append("catalog");
        }
        if (has_category(value, code)) {
            append("code");
        }
        if (has_category(value, git)) {
            append("git");
        }
        if (has_category(value, tse)) {
            append("tse");
        }
        if (has_category(value, mcp)) {
            append("mcp");
        }
        if (has_category(value, other)) {
            append("other");
        }
        return out;
    }

    bool tool_descriptor_less(tool_descriptor const* a, tool_descriptor const* b) noexcept {
        static bool const locale_set = std::setlocale(LC_COLLATE, "") != nullptr;
        (void) locale_set;
        std::string const ka(a->name);
        std::string const kb(b->name);
        int const         c = std::strcoll(ka.c_str(), kb.c_str());
        if (c != 0) {
            return c < 0;
        }
        return a->name < b->name; // collation-equal names: deterministic tiebreak
    }

    std::span<tool_descriptor const> all_tools() {
        return {tools_storage.data(), tools_count};
    }

    std::vector<tool_descriptor const*> dynamic_tools() {
        // A deque has no contiguous `data()`, so hand out stable pointers.
        std::vector<tool_descriptor const*> pointers;
        pointers.reserve(dynamic().tools.size());
        for (auto const& desc : dynamic().tools) {
            pointers.push_back(&desc);
        }
        return pointers;
    }

    tool_descriptor const* register_dynamic_tool(tool_descriptor desc) {
        // Copy the borrowed identity strings into stable storage. A dynamic
        // descriptor comes from a discovery response, so its strings are
        // temporaries that must not outlive this call.
        auto&      store = dynamic();
        auto const keep  = [&store](std::string_view value) -> std::string_view {
            store.strings.emplace_back(value);
            return store.strings.back();
        };
        desc.name         = keep(desc.name);
        desc.summary      = keep(desc.summary);
        desc.tool_summary = keep(desc.tool_summary);
        store.tools.push_back(std::move(desc));
        return &store.tools.back();
    }

    void clear_dynamic_tools() {
        dynamic().tools.clear();
        dynamic().strings.clear();
    }

    tool_descriptor const* find_tool(std::string_view const name) noexcept try {
        for (auto const& desc : tools_storage) {
            if (desc.name == name) [[likely]] {
                return &desc;
            }
        }
        for (auto const& desc : dynamic().tools) {
            if (desc.name == name) {
                return &desc;
            }
        }
        [[unlikely]] { return nullptr; }
    } catch (...) {
        return nullptr;
    }

    std::vector<std::string_view> list_tool_names() {
        // todo: jesus optimize this:
        std::vector<tool_descriptor const*> sorted;
        sorted.reserve(tools_count);
        for (std::size_t i = 0; i < tools_count; ++i) {
            sorted.push_back(&tools_storage[i]);
        }
        std::sort(sorted.begin(), sorted.end(), tool_descriptor_less);
        std::vector<std::string_view> names;
        names.reserve(sorted.size());
        for (auto const* desc : sorted) {
            names.push_back(desc->name);
        }
        return names;
    }

    bool register_tool(tool_descriptor desc) noexcept try {
        if (desc.name.empty() || (desc.execute_fn == nullptr && desc.step_fn == nullptr)) [[unlikely]] {
            std::println(stderr, "prompt: register_tool: a tool needs a name and an executor");
            std::abort();
        }

        if (desc.category == tool_category::none) [[unlikely]] {
            std::println(stderr,
                         "prompt: '{:.{}}': a tool must declare its category",
                         desc.name.data(),
                         static_cast<int>(desc.name.size()));
            std::abort();
        }

        if (desc.role == chain_role::sink && desc.files != file_effect::none) [[unlikely]] {
            std::println(stderr,
                         "prompt: '{:.{}}': a sink cannot publish file facts",
                         desc.name.data(),
                         static_cast<int>(desc.name.size()));
            std::abort();
        }

        if (tools_count >= tools_storage.size()) [[unlikely]] {
            // Static-init registration cannot report an error to anyone: aborts with
            // a message a developer can act on.
            std::println(stderr, "prompt: tool registry is full; raise tool_registry_capacity");
            std::abort();
        }

        // Parse and compile every declared schema once, here, so a malformed
        // literal can never reach a model or a call and execution never re-parses
        // it. This is the registry finalization point.
        auto const compile_schema = [&](char const* literal, char const* what) -> json_schema::Schema const* {
            // Compiled schemas live for the process lifetime. A deque never
            // invalidates references on growth, so a descriptor can keep a pointer
            // into it. Registration runs once, single-threaded, during static init.
            static std::deque<json_schema::Schema> compiled_schemas;
            try {
                return &compiled_schemas.emplace_back(json_schema::Schema::parse_literal(literal));
            } catch (std::exception const& err) {
                std::println(stderr,
                             "prompt: '{:.{}}': invalid {}: {}",
                             desc.name.data(),
                             static_cast<int>(desc.name.size()),
                             what,
                             err.what());
                std::abort();
            }
        };
        if (desc.output_schema != nullptr) {
            desc.compiled_output_schema = compile_schema(desc.output_schema, "output_schema");
        }

        tools_storage.at(tools_count++) = std::move(desc);
        return true;
    } catch (std::exception const& err) {
        std::println(stderr, "could not register '{}': {}", desc.name, err.what());
        std::abort();
    } catch (...) {
        std::println(stderr, "could not register '{}'; unknown reason", desc.name);
        std::abort();
    }

} // namespace dana
