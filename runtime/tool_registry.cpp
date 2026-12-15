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

    std::string_view to_string(tool_category const value) noexcept {
        using enum tool_category;
        switch (value) {
            case core: return "core";
            case ai: return "ai";
            case history: return "history";
            case catalog: return "catalog";
            case code: return "code";
            case git: return "git";
            case tse: return "tse";
            case mcp: return "mcp";
            case other: return "other";
        }
        return "other";
    }

    tool_category category_for(std::string_view const name) noexcept {
        if (name.starts_with("ai.")) {
            return tool_category::ai;
        }
        if (name == "tse" || name.starts_with("tse.")) {
            return tool_category::tse;
        }
        if (name == "last" || name == "last.ai" || name.starts_with("history")) {
            return tool_category::history;
        }
        if (name == "commit" || name == "repo" || name == "verify" || name == "gh.issue" || name.starts_with("git.")) {
            return tool_category::git;
        }
        if (name == "list" || name == "list.tools" || name == "tools" || name == "auto") {
            return tool_category::catalog;
        }

        static constexpr auto kCore = std::to_array<std::string_view>({
          "note",    "files", "stdin",   "clipboard",  "c.p",        "c.c",        "length",        "save",
          "flush",   "stash", "stashed", "stash.list", "stash.show", "stash.drop", "clear",         "expect",
          "extract", "exec",  "each",    "delegate",   "skill.gen",  "compress",   "compress.list", "compress.delegate",
          "project", "glob",  "grep",    "read",       "paths",      "cli",
        });
        for (auto const entry : kCore) {
            if (name == entry) {
                return tool_category::core;
            }
        }

        static constexpr auto kCode = std::to_array<std::string_view>({
          "fix",
          "review",
          "tests",
          "refactor",
          "cpp",
          "cpp.core",
          "cpp-reviewer",
          "run",
          "clang-tidy",
          "cmake",
          "gdb",
          "spp",
          "gtest",
          "gtest-case",
          "new",
          "debug",
          "benchmark",
          "bigo",
          "branchless",
          "comments",
          "compile-time",
          "docstring",
          "explain",
          "hoist-if",
          "migrate",
          "optimize-prompt",
          "overengineering",
          "perf",
          "security",
          "stupid",
          "table-lookup",
          "api",
          "ci",
          "docker",
          "readme",
          "symbols",
          "fs8.mod",
          "fs8.test",
          "de-export",
          "plan",
          "man",
          "cppman",
          "whatwg-url-specs",
        });
        for (auto const entry : kCode) {
            if (name == entry) {
                return tool_category::code;
            }
        }

        return tool_category::other;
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

    std::span<tool_descriptor const> get_all_tools() {
        return {tools_storage.data(), tools_count};
    }

    std::vector<tool_descriptor const*> get_dynamic_tools() {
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

    tool_descriptor const* find_tool(std::string_view name) {
        for (std::size_t i = 0; i < tools_count; ++i) {
            if (tools_storage[i].name == name) {
                return &tools_storage[i];
            }
        }
        for (auto const& desc : dynamic().tools) {
            if (desc.name == name) {
                return &desc;
            }
        }
        return nullptr;
    }

    std::vector<std::string_view> list_tool_names() {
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
        if (desc.name.empty() || desc.execute_fn == nullptr) [[unlikely]] {
            std::println(stderr, "prompt: register_tool: a tool needs a name and an executor");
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
        if (desc.input) {
            for (auto& par : desc.input->parameters) {
                if (par.kind == schema::type::json) {
                    if (par.subschema_json == nullptr) [[unlikely]] {
                        std::println(stderr,
                                     "prompt: '{:.{}}': json_blob '{}' has no subschema",
                                     desc.name.data(),
                                     static_cast<int>(desc.name.size()),
                                     par.name);
                        std::abort();
                    }
                    par.compiled_subschema = compile_schema(par.subschema_json, "json_blob subschema");
                }
            }
        }
        if (desc.output_schema != nullptr) {
            desc.compiled_output_schema = compile_schema(desc.output_schema, "output_schema");
        }

        desc.category                   = category_for(desc.name);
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
