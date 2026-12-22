#include "env.hpp"

#include <array>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <utility>

namespace dana::env {

    namespace {

        // Environment variable names are short in practice, so the common case
        // avoids allocating a temporary std::string just to get a C string.
        template <typename Function>
        auto with_env_name(std::string_view const name, Function&& function)
          -> decltype(function(static_cast<char const*>(nullptr))) {
            constexpr std::size_t kInlineCapacity = 128;
            if (name.size() < kInlineCapacity) {
                std::array<char, kInlineCapacity> buffer{};
                std::memcpy(buffer.data(), name.data(), name.size());
                return std::forward<Function>(function)(buffer.data());
            }
            std::string const key(name);
            return std::forward<Function>(function)(key.c_str());
        }

        template <typename Function>
        auto with_env(std::string_view const name, Function&& function)
          -> decltype(function(static_cast<char const*>(nullptr))) {
            if (name.empty() || name.contains('\0')) {
                return std::forward<Function>(function)(nullptr);
            }
            return with_env_name(name, [&](char const* key) {
                // Concurrent environment reads are safe provided no thread modifies
                // the environment; env::set/unset are for single-threaded setup.
                // NOLINTNEXTLINE(concurrency-mt-unsafe)
                char const* const raw = std::getenv(key);
                return std::forward<Function>(function)(raw);
            });
        }

        [[nodiscard]] std::optional<std::filesystem::path> xdg_or_home(
          std::string_view const variable,
          std::string_view const fallback) {
            if (auto dir = get_nonempty(variable)) {
                return std::filesystem::path(std::move(*dir));
            }
            if (auto home = home_dir()) {
                return *home / std::filesystem::path(std::string(fallback));
            }
            return std::nullopt;
        }

    } // namespace

    std::optional<std::string> get(std::string_view const name) {
        return with_env(name, [](char const* raw) -> std::optional<std::string> {
            if (raw == nullptr) {
                return std::nullopt;
            }
            return std::string(raw);
        });
    }

    std::string value(std::string_view const name) {
        return get(name).value_or(std::string{});
    }

    std::optional<std::string> get_nonempty(std::string_view const name) {
        auto found = get(name);
        if (!found || found->empty()) {
            return std::nullopt;
        }
        return found;
    }

    std::string get_or(std::string_view const name, std::string_view const fallback) {
        if (auto found = get_nonempty(name)) {
            return std::move(*found);
        }
        return std::string(fallback);
    }

    bool is_set(std::string_view const name) {
        return with_env(name, [](char const* raw) {
            return raw != nullptr && *raw != '\0';
        });
    }

    bool exists(std::string_view const name) {
        return with_env(name, [](char const* raw) {
            return raw != nullptr;
        });
    }

    bool equals(std::string_view const name, std::string_view const expected) {
        return with_env(name, [expected](char const* raw) {
            return raw != nullptr && expected == raw;
        });
    }

    std::optional<std::int64_t> get_long(std::string_view const name) {
        return with_env(name, [](char const* raw) -> std::optional<std::int64_t> {
            if (raw == nullptr || *raw == '\0') {
                return std::nullopt;
            }
            std::string_view const text(raw);
            std::int64_t           parsed = 0;
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            auto const [end, error]       = std::from_chars(text.data(), text.data() + text.size(), parsed);
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            if (error != std::errc{} || end != text.data() + text.size()) {
                return std::nullopt;
            }
            return parsed;
        });
    }

    std::int64_t get_long(std::string_view const name, std::int64_t const fallback) {
        return get_long(name).value_or(fallback);
    }

    std::optional<std::filesystem::path> home_dir() {
        if (auto home = get_nonempty("HOME")) {
            return std::filesystem::path(std::move(*home));
        }
        return std::nullopt;
    }

    std::optional<std::filesystem::path> config_home() {
        return xdg_or_home("XDG_CONFIG_HOME", ".config");
    }

    std::optional<std::filesystem::path> cache_home() {
        return xdg_or_home("XDG_CACHE_HOME", ".cache");
    }

    std::optional<std::filesystem::path> data_home() {
        return xdg_or_home("XDG_DATA_HOME", ".local/share");
    }

    std::optional<std::filesystem::path> state_home() {
        return xdg_or_home("XDG_STATE_HOME", ".local/state");
    }

    std::optional<std::filesystem::path> runtime_dir() {
        if (auto dir = get_nonempty("XDG_RUNTIME_DIR")) {
            return std::filesystem::path(std::move(*dir));
        }
        return std::nullopt;
    }

    void set(std::string_view const name, std::string_view const value_text) {
        if (name.empty() || name.contains('\0')) {
            return;
        }
        with_env_name(name, [&](char const* key) {
            std::string const text(value_text);
            // NOLINTNEXTLINE(concurrency-mt-unsafe) -- single-threaded setup only.
            ::setenv(key, text.c_str(), 1);
        });
    }

    void unset(std::string_view const name) {
        if (name.empty() || name.contains('\0')) {
            return;
        }
        with_env_name(name, [](char const* key) {
            // NOLINTNEXTLINE(concurrency-mt-unsafe) -- single-threaded setup only.
            ::unsetenv(key);
        });
    }

} // namespace dana::env
