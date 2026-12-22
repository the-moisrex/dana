#include "../../core/env.hpp"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <print>
#include <string>

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_basic_lookup() {
        ::setenv("DANA_ENV_TEST", "hello", 1);
        check(dana::env::get("DANA_ENV_TEST") == std::optional<std::string>{"hello"}, "get returns the value");
        check(dana::env::value("DANA_ENV_TEST") == "hello", "value returns the value");
        check(dana::env::get_nonempty("DANA_ENV_TEST") == std::optional<std::string>{"hello"},
              "get_nonempty returns a set value");
        check(dana::env::get_or("DANA_ENV_TEST", "fallback") == "hello", "get_or prefers the environment");
        check(dana::env::is_set("DANA_ENV_TEST"), "is_set is true for a non-empty value");
        check(dana::env::exists("DANA_ENV_TEST"), "exists is true for a set variable");
        check(dana::env::equals("DANA_ENV_TEST", "hello"), "equals matches the exact value");
        check(!dana::env::equals("DANA_ENV_TEST", "hell"), "equals rejects a different value");
    }

    void test_unset_and_empty() {
        ::unsetenv("DANA_ENV_TEST");
        check(!dana::env::get("DANA_ENV_TEST").has_value(), "get returns nullopt when unset");
        check(dana::env::value("DANA_ENV_TEST").empty(), "value returns empty when unset");
        check(!dana::env::get_nonempty("DANA_ENV_TEST").has_value(), "get_nonempty returns nullopt when unset");
        check(dana::env::get_or("DANA_ENV_TEST", "fallback") == "fallback", "get_or falls back when unset");
        check(!dana::env::is_set("DANA_ENV_TEST"), "is_set is false when unset");
        check(!dana::env::exists("DANA_ENV_TEST"), "exists is false when unset");

        ::setenv("DANA_ENV_TEST", "", 1);
        check(dana::env::get("DANA_ENV_TEST") == std::optional<std::string>{""},
              "get distinguishes an empty value from unset");
        check(dana::env::exists("DANA_ENV_TEST"), "exists is true for an empty value");
        check(!dana::env::is_set("DANA_ENV_TEST"), "is_set is false for an empty value");
        check(!dana::env::get_nonempty("DANA_ENV_TEST").has_value(), "get_nonempty rejects an empty value");
        check(dana::env::get_or("DANA_ENV_TEST", "fallback") == "fallback", "get_or falls back on empty");
    }

    void test_integer_parsing() {
        ::setenv("DANA_ENV_TEST", "42", 1);
        check(dana::env::get_long("DANA_ENV_TEST") == std::optional<std::int64_t>{42}, "get_long parses a number");
        check(dana::env::get_long("DANA_ENV_TEST", 7) == 42, "get_long fallback returns the parsed value");

        ::setenv("DANA_ENV_TEST", "12x", 1);
        check(!dana::env::get_long("DANA_ENV_TEST").has_value(), "get_long rejects trailing text");
        check(dana::env::get_long("DANA_ENV_TEST", 7) == 7, "get_long uses the fallback on invalid input");

        ::setenv("DANA_ENV_TEST", "", 1);
        check(!dana::env::get_long("DANA_ENV_TEST").has_value(), "get_long rejects an empty value");
    }

    void test_xdg_paths() {
        ::setenv("HOME", "/home/testuser", 1);
        ::unsetenv("XDG_CONFIG_HOME");
        ::unsetenv("XDG_CACHE_HOME");
        ::unsetenv("XDG_DATA_HOME");
        ::unsetenv("XDG_STATE_HOME");
        ::unsetenv("XDG_RUNTIME_DIR");

        check(dana::env::home_dir() == std::optional<std::filesystem::path>{"/home/testuser"}, "home_dir reads HOME");
        check(dana::env::config_home() == std::optional<std::filesystem::path>{"/home/testuser/.config"},
              "config_home falls back to HOME/.config");
        check(dana::env::cache_home() == std::optional<std::filesystem::path>{"/home/testuser/.cache"},
              "cache_home falls back to HOME/.cache");
        check(dana::env::data_home() == std::optional<std::filesystem::path>{"/home/testuser/.local/share"},
              "data_home falls back to HOME/.local/share");
        check(dana::env::state_home() == std::optional<std::filesystem::path>{"/home/testuser/.local/state"},
              "state_home falls back to HOME/.local/state");
        check(!dana::env::runtime_dir().has_value(), "runtime_dir is unset without XDG_RUNTIME_DIR");

        ::setenv("XDG_CONFIG_HOME", "/custom/config", 1);
        ::setenv("XDG_RUNTIME_DIR", "/run/user/1000", 1);
        check(dana::env::config_home() == std::optional<std::filesystem::path>{"/custom/config"},
              "config_home prefers XDG_CONFIG_HOME");
        check(dana::env::runtime_dir() == std::optional<std::filesystem::path>{"/run/user/1000"},
              "runtime_dir reads XDG_RUNTIME_DIR");

        ::unsetenv("HOME");
        check(!dana::env::home_dir().has_value(), "home_dir is unset without HOME");
        check(!dana::env::cache_home().has_value(), "cache_home is unset without HOME or XDG_CACHE_HOME");
    }

    void test_set_and_unset() {
        dana::env::set("DANA_ENV_TEST", "value");
        check(dana::env::value("DANA_ENV_TEST") == "value", "set writes the value");
        dana::env::unset("DANA_ENV_TEST");
        check(!dana::env::exists("DANA_ENV_TEST"), "unset removes the variable");
    }

} // namespace

int main() {
    test_basic_lookup();
    test_unset_and_empty();
    test_integer_parsing();
    test_xdg_paths();
    test_set_and_unset();

    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    std::println("env: all checks passed");
    return 0;
}
