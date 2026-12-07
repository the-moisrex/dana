#include "prompt_registry.hpp"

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
        // Every prompt is native. The catalog is fixed at build time; register_prompt
        // aborts if it ever outgrows this, because a dropped registration would
        // silently remove a prompt from the command.
        std::array<prompt_descriptor, prompt_registry_capacity> prompts_storage{};
        std::size_t                                             prompts_count = 0;

        // Dynamic prompts (MCP tools) live in deques: a deque never invalidates
        // references to existing elements on growth, so a descriptor pointer
        // stays valid and the borrowed strings it points at do too. Function-local
        // statics avoid a throwing static initializer.
        struct dynamic_store {
            std::deque<prompt_descriptor> prompts;
            std::deque<std::string>       strings;
        };

        dynamic_store& dynamic() {
            static dynamic_store store;
            return store;
        }
    } // namespace

    std::string_view to_string(prompt_category value) {
        switch (value) {
            case prompt_category::core: return "core";
            case prompt_category::ai: return "ai";
            case prompt_category::history: return "history";
            case prompt_category::catalog: return "catalog";
            case prompt_category::code: return "code";
            case prompt_category::git: return "git";
            case prompt_category::tse: return "tse";
            case prompt_category::mcp: return "mcp";
            case prompt_category::other: return "other";
        }
        return "other";
    }

    prompt_category category_for(std::string_view name) {
        if (name.starts_with("ai.")) {
            return prompt_category::ai;
        }
        if (name == "tse" || name.starts_with("tse.")) {
            return prompt_category::tse;
        }
        if (name == "last" || name == "last.ai" || name.starts_with("history")) {
            return prompt_category::history;
        }
        if (name == "commit" || name == "repo" || name == "verify" || name == "gh.issue" || name.starts_with("git.")) {
            return prompt_category::git;
        }
        if (name == "list" || name == "list-prompts" || name == "tools" || name == "auto") {
            return prompt_category::catalog;
        }

        static constexpr auto kCore = std::to_array<std::string_view>({
          "note",    "files", "stdin",   "clipboard",  "c.p",        "c.c",        "length",        "save",
          "flush",   "stash", "stashed", "stash.list", "stash.show", "stash.drop", "clear",         "expect",
          "extract", "exec",  "each",    "delegate",   "skill.gen",  "compress",   "compress.list", "compress.delegate",
          "project", "glob",  "grep",    "read",       "paths",      "cli",
        });
        for (auto const entry : kCore) {
            if (name == entry) {
                return prompt_category::core;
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
                return prompt_category::code;
            }
        }

        return prompt_category::other;
    }

    bool prompt_descriptor_less(prompt_descriptor const* a, prompt_descriptor const* b) noexcept {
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

    std::span<prompt_descriptor const> get_all_prompts() {
        return {prompts_storage.data(), prompts_count};
    }

    std::vector<prompt_descriptor const*> get_dynamic_prompts() {
        // A deque has no contiguous `data()`, so hand out stable pointers.
        std::vector<prompt_descriptor const*> pointers;
        pointers.reserve(dynamic().prompts.size());
        for (auto const& desc : dynamic().prompts) {
            pointers.push_back(&desc);
        }
        return pointers;
    }

    prompt_descriptor const* register_dynamic_prompt(prompt_descriptor desc) {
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
        store.prompts.push_back(std::move(desc));
        return &store.prompts.back();
    }

    void clear_dynamic_prompts() {
        dynamic().prompts.clear();
        dynamic().strings.clear();
    }

    prompt_descriptor const* find_prompt(std::string_view name) {
        for (std::size_t i = 0; i < prompts_count; ++i) {
            if (prompts_storage[i].name == name) {
                return &prompts_storage[i];
            }
        }
        for (auto const& desc : dynamic().prompts) {
            if (desc.name == name) {
                return &desc;
            }
        }
        return nullptr;
    }

    std::vector<std::string_view> list_prompt_names() {
        std::vector<prompt_descriptor const*> sorted;
        sorted.reserve(prompts_count);
        for (std::size_t i = 0; i < prompts_count; ++i) {
            sorted.push_back(&prompts_storage[i]);
        }
        std::sort(sorted.begin(), sorted.end(), prompt_descriptor_less);
        std::vector<std::string_view> names;
        names.reserve(sorted.size());
        for (auto const* desc : sorted) {
            names.push_back(desc->name);
        }
        return names;
    }

    bool register_prompt(prompt_descriptor desc) noexcept try {
        if (desc.name.empty() || desc.execute_fn == nullptr) [[unlikely]] {
            std::println(stderr, "prompt: register_prompt: a prompt needs a name and an executor");
            std::abort();
        }

        if (desc.role == chain_role::sink && desc.files != file_effect::none) [[unlikely]] {
            std::println(stderr,
                         "prompt: '{:.{}}': a sink cannot publish file facts",
                         desc.name.data(),
                         static_cast<int>(desc.name.size()));
            std::abort();
        }

        if (prompts_count >= prompts_storage.size()) [[unlikely]] {
            // Static-init registration cannot report an error to anyone: aborts with
            // a message a developer can act on.
            std::println(stderr, "prompt: prompt registry is full; raise prompt_registry_capacity");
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

        desc.category                       = category_for(desc.name);
        prompts_storage.at(prompts_count++) = std::move(desc);
        return true;
    } catch (std::exception const& err) {
        std::println(stderr, "could not register '{}': {}", desc.name, err.what());
        std::abort();
    } catch (...) {
        std::println(stderr, "could not register '{}'; unknown reason", desc.name);
        std::abort();
    }

} // namespace dana
