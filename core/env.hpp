#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace dana::env {

    // Look up an environment variable. Returns nullopt when the variable is unset;
    // a set-but-empty variable yields an empty string so callers can tell the two
    // apart when it matters.
    [[nodiscard]] std::optional<std::string> get(std::string_view name);

    // The variable's value, or an empty string when unset.
    [[nodiscard]] std::string value(std::string_view name);

    // The variable's value when set and non-empty, otherwise nullopt.
    [[nodiscard]] std::optional<std::string> get_nonempty(std::string_view name);

    // The variable's value when set and non-empty, otherwise fallback.
    [[nodiscard]] std::string get_or(std::string_view name, std::string_view fallback);

    // True when the variable is set to a non-empty value.
    [[nodiscard]] bool is_set(std::string_view name);

    // True when the variable is present, even if its value is empty.
    [[nodiscard]] bool exists(std::string_view name);

    // True when the variable is set and equals expected.
    [[nodiscard]] bool equals(std::string_view name, std::string_view expected);

    // Parse a base-10 integer. Returns nullopt when unset, empty, or not a
    // complete valid integer.
    [[nodiscard]] std::optional<std::int64_t> get_long(std::string_view name);

    // Parse a base-10 integer, returning fallback when unset or invalid.
    [[nodiscard]] std::int64_t get_long(std::string_view name, std::int64_t fallback);

    // Base directories from the XDG Base Directory specification. Each returns
    // nullopt when neither the XDG variable nor HOME is set.
    [[nodiscard]] std::optional<std::filesystem::path> home_dir();
    [[nodiscard]] std::optional<std::filesystem::path> config_home();
    [[nodiscard]] std::optional<std::filesystem::path> cache_home();
    [[nodiscard]] std::optional<std::filesystem::path> data_home();
    [[nodiscard]] std::optional<std::filesystem::path> state_home();
    [[nodiscard]] std::optional<std::filesystem::path> runtime_dir();

    // Set or remove a process environment variable.
    void set(std::string_view name, std::string_view value);
    void unset(std::string_view name);

} // namespace dana::env
