#include "source.hpp"

#include "../ai/http.hpp"
#include "../core/hash.hpp"
#include "../runtime/errors.hpp"
#include "io.hpp"

#include <cstdlib>
#include <exception>
#include <format>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

namespace dana::cpp_core {

    namespace {

        constexpr std::string_view kDefaultUrl =
          "https://raw.githubusercontent.com/isocpp/CppCoreGuidelines/master/CppCoreGuidelines.md";

        // todo: we do have duplicate version of this, and we should generalize this, and put in `core` directory.
        [[nodiscard]] std::optional<std::string> env_value(char const* name) {
            char const* value = std::getenv(name);
            if (value == nullptr || *value == '\0') {
                return std::nullopt;
            }
            return std::string(value);
        }

        [[nodiscard]] std::optional<source_file> read_source(std::filesystem::path const& path) noexcept try {
            if (std::error_code err; !is_regular_file(path, err) || err) [[unlikely]] {
                return std::nullopt;
            }

            std::ifstream const inp(path, std::ios::binary);
            if (!inp) [[unlikely]] {
                return std::nullopt;
            }
            std::ostringstream buffer;
            buffer << inp.rdbuf();
            if (!inp.good() && !inp.eof()) [[unlikely]] {
                return std::nullopt;
            }
            std::string text = std::move(buffer).str();
            if (text.empty()) [[unlikely]] {
                return std::nullopt;
            }
            return source_file{.path = path, .text = std::move(text)};
        } catch (...) {
            return std::nullopt;
        }

        [[nodiscard]] std::filesystem::path absolute_path(std::filesystem::path const& path) {
            std::error_code err;
            auto const      absolute = std::filesystem::absolute(path, err);
            return err ? path : absolute;
        }

        [[nodiscard]] source_file download(std::filesystem::path const& destination) {
            auto const url = env_value("PROMPT_CPP_GUIDELINES_URL").value_or(std::string(kDefaultUrl));

            std::string body;
            try {
                ai::http_request request;
                request.url             = url;
                request.timeout_seconds = 60;
                request.retries         = 1;
                body                    = ai::request_text(request);
            } catch (std::exception const& error) {
                throw soft_error{std::format(
                  "cpp.core: cannot download the C++ Core Guidelines from {}: {}\n"
                  "Provide a local copy with PROMPT_CPP_GUIDELINES=/path/to/CppCoreGuidelines.md "
                  "or place it at cpp/Guidelines.md.\n",
                  url,
                  error.what())};
            }

            if (body.empty()) {
                throw soft_error{std::format(
                  "cpp.core: the downloaded C++ Core Guidelines from {} were empty.\n"
                  "Provide a local copy with PROMPT_CPP_GUIDELINES=/path/to/CppCoreGuidelines.md.\n",
                  url)};
            }

            std::error_code ec;
            std::filesystem::create_directories(destination.parent_path(), ec);
            if (ec) {
                throw soft_error{std::format("cpp.core: cannot create the guidelines cache directory {}: {}\n",
                                             destination.parent_path().string(),
                                             ec.message())};
            }

            auto const temp = unique_temp_path(destination);
            {
                std::ofstream out(temp, std::ios::binary | std::ios::trunc);
                out.write(body.data(), static_cast<std::streamsize>(body.size()));
                if (!out) {
                    throw soft_error{std::format("cpp.core: cannot write the guidelines cache {}\n", temp.string())};
                }
            }
            std::filesystem::rename(temp, destination, ec);
            if (ec) {
                std::filesystem::remove(temp, ec);
                throw soft_error{std::format("cpp.core: cannot install the guidelines cache {}: {}\n",
                                             destination.string(),
                                             ec.message())};
            }

            return source_file{.path = destination, .text = std::move(body)};
        }

    } // namespace

    std::filesystem::path cache_dir(environment const& env) {
        (void) env;
        if (auto override_dir = env_value("PROMPT_CPP_CACHE_DIR")) {
            return {*override_dir};
        }
        if (auto xdg = env_value("XDG_CACHE_HOME")) {
            return std::filesystem::path(*xdg) / "prompt" / "cpp";
        }
        if (auto home = env_value("HOME")) {
            return std::filesystem::path(*home) / ".cache" / "prompt" / "cpp";
        }
        return std::filesystem::temp_directory_path() / "prompt-cpp";
    }

    std::filesystem::path index_cache_path(std::filesystem::path const& source, environment const& env) {
        auto const absolute = absolute_path(source);
        return cache_dir(env) / std::format("{:08x}.cgidx", hash::fnv1a_32(absolute.string()));
    }

    std::optional<source_file> try_load_guidelines(environment const& env) {
        if (auto explicit_path = env_value("PROMPT_CPP_GUIDELINES")) {
            return read_source(*explicit_path);
        }

        if (!env.git_root.empty()) {
            if (auto source = read_source(env.git_root / "cpp" / "Guidelines.md")) {
                return source;
            }
        }
        if (!env.working_dir.empty()) {
            if (auto source = read_source(env.working_dir / "cpp" / "Guidelines.md")) {
                return source;
            }
        }
        return read_source(cache_dir(env) / "CppCoreGuidelines.md");
    }

    source_file load_guidelines(environment const& env, bool const refresh) {
        if (auto explicit_path = env_value("PROMPT_CPP_GUIDELINES")) {
            if (auto source = read_source(*explicit_path)) {
                return std::move(*source);
            }
            throw soft_error{std::format(
              "cpp.core: PROMPT_CPP_GUIDELINES points to {}, but it is not a readable non-empty file.\n",
              *explicit_path)};
        }

        if (!refresh) {
            if (auto source = try_load_guidelines(env)) {
                return std::move(*source);
            }
        }

        return download(cache_dir(env) / "CppCoreGuidelines.md");
    }

    bool is_source_file(std::string_view const path) noexcept {
        auto const dot = path.rfind('.');
        if (dot == std::string_view::npos) {
            return false;
        }
        std::string_view const ext = path.substr(dot);
        for (
          std::string_view const candidate : {".c", ".cc", ".cpp", ".cxx", ".c++", ".h", ".hh", ".hpp", ".hxx", ".ixx"})
        {
            if (ext == candidate) {
                return true;
            }
        }
        return false;
    }

} // namespace dana::cpp_core
