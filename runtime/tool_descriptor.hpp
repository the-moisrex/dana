#pragma once

// The stable tool API: descriptor, category, registration macro and small
// helpers every tool needs. Runtime registry queries live in tool_registry.hpp.

#include "access.hpp"
#include "co_task.hpp"
#include "completion.hpp"
#include "errors.hpp"
#include "schema.hpp"
#include "sink_types.hpp"
#include "stage.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana::json_schema {
    class Schema;
} // namespace dana::json_schema

namespace dana {
    struct catalog_context;
    struct declaration;
    struct finalize_view;
    struct tool_batch_result;
    struct tool_hook_context;
    struct tool_result;
    struct tool_title_context;

    namespace tool_call {
        struct call;
    } // namespace tool_call

    // The catalog grouping `.tools` filters on. It is a bit mask, so a tool can
    // belong to more than one grouping (`tool_category::ai | tool_category::code`).
    // Every tool declares its own category in its `DANA_TOOL` registration; the
    // registry rejects a tool that leaves it unset.
    enum struct [[nodiscard]] tool_category : std::uint16_t {
        none    = 0,
        core    = 1U << 0U, // chaining primitives and context builders
        ai      = 1U << 1U, // AI sinks
        history = 1U << 2U, // browsing the store
        catalog = 1U << 3U, // list, list.tools, tools, auto
        code    = 1U << 4U, // fix, review, refactor, run, ...
        git     = 1U << 5U, // commit, repo, verify, git.*
        tse     = 1U << 6U, // market data
        mcp     = 1U << 7U, // tools discovered from a remote MCP server
        other   = 1U << 8U, // everything else
    };

    [[nodiscard]] constexpr auto operator+(tool_category const& cat) noexcept {
        return std::to_underlying(cat);
    }

    [[nodiscard]] constexpr tool_category operator|(tool_category const lhs, tool_category const rhs) noexcept {
        return static_cast<tool_category>(+lhs | +rhs);
    }

    [[nodiscard]] constexpr tool_category operator&(tool_category const lhs, tool_category const rhs) noexcept {
        return static_cast<tool_category>(+lhs & +rhs);
    }

    constexpr tool_category& operator|=(tool_category& lhs, tool_category const rhs) noexcept {
        lhs = lhs | rhs;
        return lhs;
    }

    // True when `set` contains `bit` (or any of the bits in `bit`).
    [[nodiscard]] constexpr bool has_category(tool_category const set, tool_category const bit) noexcept {
        return (set & bit) != tool_category::none;
    }

    // Comma-separated names of the set bits, or "none".
    [[nodiscard]] std::string to_string(tool_category value);

    // One execute signature for every segment, sinks included: a sink is a role in
    // the descriptor, not a different function type. The dispatcher owns the
    // barrier, the shared flags and the scheduling.
    using node_fn      = std::copyable_function<node_task() const>;
    using preflight_fn = void (*)();
    using declare_fn   = void (*)(declaration&);
    using finalize_fn  = void (*)(finalize_view const&);

    // What a post-call or post-batch hook contributes to the model-facing
    // result. `extra` is appended to the tool blocks, `status` is a progress
    // line for stderr.
    struct [[nodiscard]] tool_hook_output {
        std::string extra;
        std::string status;
    };

    // Execution hooks a tool owns. The agent loop calls them generically for
    // every call; none of them may be keyed on a tool name in the agent layer.
    //
    // `guard_fn` rejects a call before authorization (e.g. a blind line edit).
    // `after_call_fn` observes a finished call and may append text (e.g. nearby
    // instruction files after a read). `after_batch_fn` runs once per batch for
    // each visible tool that declares one (e.g. a clang-tidy recheck).
    // `repeat_key_fn` contributes tool-specific identity to repeat detection.
    using tool_guard_fn = bool (*)(tool_call::call const&, tool_hook_context const&, std::string& reason);
    using tool_after_call_fn =
      void (*)(tool_call::call const&, tool_result const&, tool_hook_context const&, tool_hook_output&);
    using tool_after_batch_fn = void (*)(tool_batch_result const&, tool_hook_context const&, tool_hook_output&);
    using tool_repeat_key_fn  = std::string (*)(tool_call::call const&, tool_hook_context const&);
    // Optional cheap, read-only title hint for the offline session-title
    // manager. It sees the invocation args, environment and prior facts; it
    // must not throw, touch the network or mutate anything.
    using tool_title_fn       = std::string (*)(tool_title_context const&);
    // Additional capability a specific call needs beyond the descriptor's static
    // `required` mask (e.g. a mutating `cli` command needs `write`).
    using tool_required_fn    = access (*)(tool_call::call const&);

    // What a tool does to the chain-wide file selection. `embeds` is a tool
    // that embeds file content; `filters` is one that publishes a new selection
    // filter (`.files.only`, `.files.exclude`, `.files.scope`). Both serialize a
    // batch so a later segment sees the fact. They are mutually exclusive, so one
    // enum replaces the pair of bools.
    enum struct [[nodiscard]] file_effect : std::uint8_t {
        none,
        embeds,
        filters,
    };

    // What a file tool's positional argument completes to. `all` is the
    // repository listing; `changed` offers only the paths with staged, unstaged or
    // untracked changes (`.verify`, `.commit`); `none` suppresses path completion.
    enum struct [[nodiscard]] file_completion : std::uint8_t {
        all,
        changed,
        none,
    };

    // Help text returned by a tool's `render_help_fn`: either a borrowed
    // compile-time string (no allocation) or an owned string built at runtime.
    struct [[nodiscard]] help_text {
      private:
        std::string_view static_text;
        std::string      owned;

      public:
        help_text() = default;

        constexpr explicit(false) help_text(std::string_view const text) noexcept : static_text(text) {}

        explicit(false) help_text(std::string text) : owned(std::move(text)) {}

        help_text(help_text const&)                = default;
        help_text(help_text&&) noexcept            = default;
        help_text& operator=(help_text const&)     = default;
        help_text& operator=(help_text&&) noexcept = default;
        ~help_text() noexcept                      = default;

        [[nodiscard]] std::string_view view() const noexcept {
            return owned.empty() ? static_text : std::string_view(owned);
        }

        // A `help_text` holding static text is itself the callable stored in
        // `render_help_fn`; calling it yields a copy of the view, not an allocation.
        [[nodiscard]] help_text operator()() const {
            return *this;
        }

        // Factory form: `as_help(text)`.
        [[nodiscard]] constexpr help_text operator()(std::string_view const text) const noexcept {
            return help_text{text};
        }
    };

    constexpr help_text as_help{};

    constexpr struct [[nodiscard]] basic_noop {
        [[nodiscard]] node_task operator()() const {
            throw usage_error("You're calling noop node function");
        }
    } noop;

    constexpr struct [[nodiscard]] basic_noop_help {
        [[nodiscard]] help_text operator()() const {
            throw usage_error("You're calling noop help function");
        }
    } noop_help;

    struct [[nodiscard]] tool_descriptor {
        // Identity & documentation. `summary` is what `prompt list` and the help
        // header show; `tool_summary` is the model-facing description `.tools`
        // advertises and defaults to `summary` when empty.
        std::string_view name{};
        // Alternative names accepted by find_tool() (for example after a rename).
        std::span<std::string_view const> aliases{};
        // todo: do we need both of these summaries?
        std::string_view summary{};
        std::string_view tool_summary{};

        // Core callbacks. Every segment, sinks included, has the same signature: a
        // sink is a role in the descriptor, not a different function type.
        std::copyable_function<help_text() const> render_help_fn = noop_help;
        // Middleware entry (D10): every tool is a node function over the merged
        // invocation context.
        node_fn step_fn                                          = noop;

        chain_role role = chain_role::normal;

        // Optional hooks. `complete_fn` adds positional/value completion on top of
        // the flags the dispatcher derives from the schema. `preflight` runs after
        // chain parsing but before any tool executes. `declare` runs before a
        // batch forks. `finalize` runs once after the whole chain.
        completion_fn complete_fn = nullptr;
        preflight_fn  preflight   = nullptr;
        declare_fn    declare     = nullptr;
        finalize_fn   finalize    = nullptr;
        // Cheap, read-only title hint for the offline session-title manager.
        tool_title_fn title_fn    = nullptr;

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
        // this instead of hard-coding the edit/write tool names. It is narrower
        // than the permission layer's mutating actions: shell tools mutate too,
        // but a read-only agent must not treat them as an editing capability.
        bool            edits_files      = false;
        file_effect     files            = file_effect::none;
        file_completion files_completion = file_completion::all;
        // Reads a fact an earlier segment publishes (`.symbol` continuing a symbol
        // list), so a batch containing it runs in argv order even without a file
        // effect.
        bool sequential                  = false;

        // The tool's optional typed input declaration. A tool that declares one
        // is a *callable tool*: `.tools --for chat` advertises it and `.tools.run`
        // can execute a model's JSON call against it. Empty means catalog-only.
        std::optional<schema::input> input = std::nullopt;

        // A JSON Schema literal for the tool's structured stdout. Parsed and
        // validated once at registry finalization; execution only reads the cache.
        char const* output_schema                              = nullptr;
        // The compiled form of `output_schema`; filled by the registry.
        json_schema::Schema const* compiled_output_schema      = nullptr;
        // Context-dependent description / availability. A null summary falls back
        // to `tool_summary`, then `summary`. Availability never authorizes.
        std::string (*tool_summary_fn)(catalog_context const&) = nullptr;
        bool (*tool_available_fn)(catalog_context const&)      = nullptr;
        // Model-facing usage guidance, appended to the system prompt when the
        // tool is visible. A tool owns its own instructions; the builder never
        // hard-codes tool-specific text. Empty means the tool needs none.
        std::string (*guidance_fn)(catalog_context const&)     = nullptr;
        // Per-call execution hooks (see `tool_hook_context`).
        tool_guard_fn       guard_fn                           = nullptr;
        tool_after_call_fn  after_call_fn                      = nullptr;
        tool_after_batch_fn after_batch_fn                     = nullptr;
        tool_repeat_key_fn  repeat_key_fn                      = nullptr;

        // MCP-backed tools: the canonical JSON Schema for the remote input and
        // the executor. Both are empty/null for native tools. The dynamic
        // registry owns the schema string; `execute_tool` calls
        // `remote_exec_fn` with the raw JSON input instead of parsing argv and
        // running a sub-tool.
        std::string remote_input_schema_json{};
        tool_result (*remote_exec_fn)(tool_call::call const&, catalog_context const&) = nullptr;

        // Chosen by the tool itself. `none` means the tool forgot to declare it,
        // and `register_tool` aborts rather than silently filing it under `other`.
        tool_category category = tool_category::none;

        // Per-call capability refinement. The effective requirement is
        // `required | required_for_call_fn(call)`.
        tool_required_fn required_for_call_fn = nullptr;

        // The minimum capability mask a run must grant for this tool to be
        // visible and executable. `none` means the tool needs no filesystem,
        // execution or network capability.
        access required = access::none;
    };

    // The capability mask a specific call needs: the descriptor's static
    // requirement plus any call-dependent bits.
    [[nodiscard]] inline access required_for_call(tool_descriptor const& descriptor,
                                                  tool_call::call const& call) noexcept {
        return descriptor.required |
               (descriptor.required_for_call_fn != nullptr ? descriptor.required_for_call_fn(call) : access::none);
    }

    // Every tool registers itself: each tools/<name>.cpp ends with one
    // `DANA_TOOL({ .name = ..., ... });` call, which runs at static-init time,
    // before main. Nothing centralizes the list, so adding a tool means editing
    // exactly one file. A registration only fails when the catalog outgrows
    // tool_registry_capacity, and it aborts rather than returning false, so a
    // silently missing tool is impossible.
    bool register_tool(tool_descriptor desc) noexcept;

    // `__LINE__` keeps the variable unique per call site without the `__COUNTER__`
    // extension (clang warns about it under `-pedantic`). One tool per line, which
    // is what every registration does.
#define DANA_CAT_I(a, b) a##b
#define DANA_CAT(a, b)   DANA_CAT_I(a, b)
    /// Register a tool
#define DANA_TOOL(...)                                                                                  \
    namespace {                                                                                         \
        [[maybe_unused]] bool const DANA_CAT(dana_reg_, __LINE__) = ::dana::register_tool(__VA_ARGS__); \
    }

    constexpr help_text operator|(std::string_view const text, help_text const&) noexcept {
        return help_text{text};
    }

    constexpr struct [[nodiscard]] prompt_text {
      private:
        std::string_view str;

      public:
        prompt_text() = default;

        constexpr explicit(false) prompt_text(std::string_view const inp_str) : str(inp_str) {}

        constexpr prompt_text(prompt_text const&)                = default;
        constexpr prompt_text(prompt_text&&) noexcept            = default;
        constexpr prompt_text& operator=(prompt_text const&)     = default;
        constexpr prompt_text& operator=(prompt_text&&) noexcept = default;
        ~prompt_text() noexcept                                  = default;

        [[nodiscard]] node_task operator()() const noexcept {
            co_yield str;
        }
    } as_prompt;

    consteval prompt_text operator|(std::string_view inp_str, prompt_text) noexcept {
        return {inp_str};
    }



} // namespace dana
