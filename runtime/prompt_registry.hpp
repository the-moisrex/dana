#pragma once

#include "catalog_context.hpp"
#include "completion.hpp"
#include "errors.hpp"
#include "schema.hpp"
#include "sink_types.hpp"
#include "stage.hpp"

#include <cstdint>
#include <optional>
#include <ostream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    // Forward declarations for the MCP executor hook on `prompt_descriptor`.
    struct tool_result;

    namespace tool_call {
        struct call;
    } // namespace tool_call

    // The catalog grouping `.tools` filters on. It is metadata on the prompt, so it
    // lives on the descriptor; `category_for` derives it from the name at
    // registration time, and a prompt that wants an explicit grouping is one line
    // in that lookup.
    enum struct [[nodiscard]] prompt_category : std::uint8_t {
        core,    // chaining primitives and context builders
        ai,      // AI sinks
        history, // browsing the store
        catalog, // list, list-prompts, tools, auto
        code,    // fix, review, refactor, run, ...
        git,     // commit, repo, verify, git.*
        tse,     // market data
        mcp,     // tools discovered from a remote MCP server
        other,   // everything else
    };

    [[nodiscard]] std::string_view to_string(prompt_category value) noexcept;
    prompt_category                category_for(std::string_view name) noexcept;

    // One execute signature for every segment, sinks included: a sink is a role in
    // the descriptor, not a different function type. The dispatcher owns the
    // barrier, the shared flags and the scheduling.
    using exec_fn      = void (*)(view const&, result&);
    using preflight_fn = void (*)(view const&);
    using declare_fn   = void (*)(declaration&);
    using finalize_fn  = void (*)(finalize_view const&);

    // What a prompt does to the chain-wide file selection. `embeds` is a prompt
    // that embeds file content; `filters` is one that publishes a new selection
    // filter (`.files.only`, `.files.exclude`, `.files.scope`). Both serialize a
    // batch so a later segment sees the fact. They are mutually exclusive, so one
    // enum replaces the pair of bools.
    enum struct [[nodiscard]] file_effect : std::uint8_t {
        none,
        embeds,
        filters,
    };

    // What a file prompt's positional argument completes to. `all` is the
    // repository listing; `changed` offers only the paths with staged, unstaged or
    // untracked changes (`.verify`, `.commit`); `none` suppresses path completion.
    enum struct [[nodiscard]] file_completion : std::uint8_t {
        all,
        changed,
        none,
    };

    struct [[nodiscard]] prompt_descriptor {
        // Identity & documentation. `summary` is what `prompt list` and the help
        // header show; `tool_summary` is the model-facing description `.tools`
        // advertises and defaults to `summary` when empty.
        std::string_view name;
        std::string_view summary;
        std::string_view tool_summary{};

        // Core callbacks. Every segment, sinks included, has the same signature: a
        // sink is a role in the descriptor, not a different function type.
        exec_fn execute_fn                    = nullptr;
        void (*render_help_fn)(std::ostream&) = nullptr;

        chain_role role = chain_role::normal;

        // Optional hooks. `complete_fn` adds positional/value completion on top of
        // the flags the dispatcher derives from the schema. `preflight` runs after
        // chain parsing but before any prompt executes. `declare` runs before a
        // batch forks. `finalize` runs once after the whole chain.
        completion_fn complete_fn = nullptr;
        preflight_fn  preflight   = nullptr;
        declare_fn    declare     = nullptr;
        finalize_fn   finalize    = nullptr;

        // Behavior flags. `stream_output` false is a silent/passthrough sink.
        // `keeps_stdin` leaves a pending stdin pipe for a later sink. `takes_body`
        // is a block opener (`.each`). `record` false opts out of the history store.
        bool stream_output  = true;
        bool keeps_stdin    = false;
        bool takes_body     = false;
        bool record         = true;
        // Sink-only: append this sink's output to the accumulated context instead
        // of replacing it. A context-enrichment sink (`.cpp.core`) uses this so a
        // later AI sink sees both the original context and the added material.
        bool append_context = false;
        // The semantic permission action this tool asserts. Empty means the
        // tool name is the action. The permission layer maps it to a resource
        // (a path, a command, a URL) and evaluates the rule set, so a tool's
        // category is metadata rather than a hard-coded name check.
        std::string_view permission_action{};
        // True when the tool can mutate the workspace. The agent catalog uses
        // this instead of hard-coding the edit/write tool names.
        // todo: this is an stupid idea to have `edits_files`. This should be a free function that uses permission system, and the permissions that the tools themselves provide.
        bool            edits_files      = false;
        file_effect     files            = file_effect::none;
        file_completion files_completion = file_completion::all;
        // Reads a fact an earlier segment publishes (`.spp` continuing a symbol
        // list), so a batch containing it runs in argv order even without a file
        // effect.
        bool sequential                  = false;

        // The prompt's optional typed input declaration. A prompt that declares one
        // is a *callable tool*: `.tools --for chat` advertises it and `.tools.run`
        // can execute a model's JSON call against it. Empty means catalog-only.
        std::optional<schema::input> input{};

        // A JSON Schema literal for the tool's structured stdout. Parsed and
        // validated once at registry finalization; execution only reads the cache.
        char const* output_schema                              = nullptr;
        // The compiled form of `output_schema`; filled by the registry.
        json_schema::Schema const* compiled_output_schema      = nullptr;
        // Safe to repeat the same call. Default false.
        bool idempotent                                        = false;
        // Explicit opt-in; the default is sequential.
        bool parallel_safe                                     = false;
        // May start a durable background job. Default false (jobs are deferred).
        bool background                                        = false;
        // Bypasses ordinary automatic catalog omission, never authorization.
        bool pinned                                            = false;
        // Context-dependent description / availability. A null summary falls back
        // to `tool_summary`, then `summary`. Availability never authorizes.
        std::string (*tool_summary_fn)(catalog_context const&) = nullptr;
        bool (*tool_available_fn)(catalog_context const&)      = nullptr;

        // MCP-backed tools: the canonical JSON Schema for the remote input and
        // the executor. Both are empty/null for native prompts. The dynamic
        // registry owns the schema string; `execute_tool` calls
        // `remote_exec_fn` with the raw JSON input instead of parsing argv and
        // running a sub-prompt.
        std::string remote_input_schema_json{};
        tool_result (*remote_exec_fn)(tool_call::call const&, catalog_context const&) = nullptr;

        // Derived from the name at registration time; never set by a prompt.
        prompt_category category = prompt_category::other;
    };

    std::span<prompt_descriptor const> get_all_prompts();

    // Dynamic prompts discovered at runtime (MCP tools). They live beside the
    // fixed registry, are found by `find_prompt`, and are advertised by `.tools`.
    // `register_dynamic_prompt` copies the descriptor's borrowed strings into
    // stable storage and returns the stored copy.
    prompt_descriptor const*              register_dynamic_prompt(prompt_descriptor desc);
    void                                  clear_dynamic_prompts();
    std::vector<prompt_descriptor const*> get_dynamic_prompts();

    prompt_descriptor const* find_prompt(std::string_view name);

    // Locale-aware name ordering (LC_COLLATE from the environment), shared by
    // list/list-prompts/delegate so the catalog has one order.
    bool prompt_descriptor_less(prompt_descriptor const* a, prompt_descriptor const* b) noexcept;

    std::vector<std::string_view> list_prompt_names();

    // The fixed registry capacity. A build that registers more prompts than this
    // fails loudly (see register_prompt) instead of silently dropping one.
    inline constexpr std::size_t prompt_registry_capacity = 512;

    // Every prompt registers itself: each prompts/<name>.cpp ends with one
    // `DANA_PROMPT({ .name = ..., ... });` call, which runs at static-init time,
    // before main. Nothing centralises the list, so adding a prompt means editing
    // exactly one file. A registration only fails when the catalog outgrows
    // prompt_registry_capacity, and it aborts rather than returning false, so a
    // silently missing prompt is impossible.
    bool register_prompt(prompt_descriptor desc) noexcept;

    // `__LINE__` keeps the variable unique per call site without the `__COUNTER__`
    // extension (clang warns about it under `-pedantic`). One prompt per line, which
    // is what every registration does.
#define DANA_CAT_I(a, b) a##b
#define DANA_CAT(a, b)   DANA_CAT_I(a, b)
    /// Register a tool/prompt
#define DANA_PROMPT(...)                                                                                  \
    namespace {                                                                                           \
        [[maybe_unused]] bool const DANA_CAT(dana_reg_, __LINE__) = ::dana::register_prompt(__VA_ARGS__); \
    }

    // Captures a prompt's own `render_help_*` output into a string, for prompts
    // that append it to a failure message (cli, man, tse.analyze, tse.intraday)
    // instead of printing it directly (`help_text(render_help_cli)` instead of the
    // ostringstream dance).
    template <typename RenderFn>
    std::string help_text(RenderFn render) {
        std::ostringstream oss;
        render(oss);
        return oss.str();
    }

} // namespace dana
