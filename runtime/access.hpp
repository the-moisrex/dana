#pragma once

// Capability bits for tool execution. The model is Linux-permission style: a
// tool declares the minimum access mask it needs (`tool_descriptor::required`),
// and a run carries the mask it grants (`view::granted`). A tool is visible and
// executable only when the grant covers every bit the tool requires.
//
// Composite values live inside the enum so callers can reason about a whole
// capability (`access::read`, `access::write`, `access::worktree`) without
// remembering the individual atoms. `worktree` includes `repo`, and `repo`
// includes `cwd`; `read`/`write` are composite-only masks over the directory,
// repository, worktree, external and `.env` atoms.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace dana::capability {

    // NOLINTNEXTLINE(performance-enum-size) — the mask is a 32-bit permission word.
    enum struct [[nodiscard]] access : std::uint32_t {
        none = 0,

        // Atoms.
        read_dir        = 1U << 0U,
        write_dir       = 1U << 1U,
        read_repo       = 1U << 2U,
        write_repo      = 1U << 3U,
        read_worktree   = 1U << 4U,
        write_worktree  = 1U << 5U,
        read_external   = 1U << 6U,
        write_external  = 1U << 7U,
        read_env        = 1U << 8U,
        write_env       = 1U << 9U,
        network_read    = 1U << 10U,
        network_write   = 1U << 11U,
        executable      = 1U << 12U,
        subagent        = 1U << 13U,
        question        = 1U << 14U,
        clipboard_read  = 1U << 15U,
        clipboard_write = 1U << 16U,
        mcp             = 1U << 17U,
        lsp             = 1U << 18U,
        todo            = 1U << 19U,

        // Composites.
        cwd        = read_dir | write_dir,
        repo       = read_repo | write_repo | cwd,
        worktree   = read_worktree | write_worktree | repo,
        external   = read_external | write_external,
        env        = read_env | write_env,
        read       = read_dir | read_repo | read_worktree | read_external | read_env,
        write      = write_dir | write_repo | write_worktree | write_external | write_env,
        read_write = read | write,
        network    = network_read | network_write,
        clipboard  = clipboard_read | clipboard_write,
        all        = read_write | network | executable | subagent | question | clipboard | mcp | lsp | todo,
    };

    [[nodiscard]] constexpr auto operator+(access const value) noexcept {
        return std::to_underlying(value);
    }

    [[nodiscard]] constexpr access operator|(access const lhs, access const rhs) noexcept {
        return static_cast<access>(+lhs | +rhs);
    }

    [[nodiscard]] constexpr access operator&(access const lhs, access const rhs) noexcept {
        return static_cast<access>(+lhs & +rhs);
    }

    [[nodiscard]] constexpr access operator^(access const lhs, access const rhs) noexcept {
        return static_cast<access>(+lhs ^ +rhs);
    }

    [[nodiscard]] constexpr access operator~(access const value) noexcept {
        return static_cast<access>(~+value);
    }

    constexpr access& operator|=(access& lhs, access const rhs) noexcept {
        lhs = lhs | rhs;
        return lhs;
    }

    constexpr access& operator&=(access& lhs, access const rhs) noexcept {
        lhs = lhs & rhs;
        return lhs;
    }

    // True when any bit of `needed` is present in `granted`.
    [[nodiscard]] constexpr bool has(access const granted, access const needed) noexcept {
        return (granted & needed) != access::none;
    }

    // True when every bit of `needed` is present in `granted`.
    [[nodiscard]] constexpr bool covers(access const granted, access const needed) noexcept {
        return (granted & needed) == needed;
    }

} // namespace dana::capability

namespace dana {

    using capability::access;
    using capability::covers;
    using capability::has;

    // Human-readable capability name: an exact composite/atom name when the
    // mask matches one, otherwise the atom names joined with `|`.
    [[nodiscard]] std::string to_string(access value);

    // Parse a capability name, a comma/pipe-separated list of names, or a
    // composite (`read`, `write`, `worktree`, `all`, ...). Returns nullopt for
    // an unknown name.
    [[nodiscard]] std::optional<access> parse_access(std::string_view text);

    // The capability mask a read-only/inspection agent starts from: read access,
    // execution for read-only commands, and LSP. `extras` adds non-mutating
    // capabilities such as `question` or `todo`; no write, network, clipboard,
    // MCP or subagent bits are included.
    [[nodiscard]] access read_only_access(access extras = access::none) noexcept;

    // The capability mask a semantic permission action refers to. Existing
    // action names map onto the bits they require (`edit` -> write, `shell` ->
    // executable, `webfetch` -> network_read, ...); a capability name parses
    // directly.
    [[nodiscard]] access access_for_action(std::string_view action) noexcept;

} // namespace dana
