// Flat user/project config loader.
#include "../../core/config.hpp"
#include "../../core/env.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <print>
#include <string>
#include <unistd.h>

using namespace dana;

namespace {

    int failures = 0;

    void check(bool cond, char const* what) {
        if (!cond) {
            std::println(stderr, "FAIL: {}", what);
            ++failures;
        }
    }

    void test_apply_json() {
        app_config config;
        check(!config.title.ai_enabled, "disabled by default");
        check(config.cli_description, "cli descriptions enabled by default");

        apply_config_json(config,
                          nlohmann::json{
                            {"title_ai", true}
        });
        check(config.title.ai_enabled, "true enables AI titles");
        check(config.title.provider.empty(), "true leaves provider empty");

        apply_config_json(config,
                          nlohmann::json{
                            {   "title_ai", "gap-api"},
                            {"title_model",    "fast"}
        });
        check(config.title.ai_enabled, "string enables AI titles");
        check(config.title.provider == "gap-api", "string selects provider");
        check(config.title.model == "fast", "model override is stored");

        apply_config_json(config,
                          nlohmann::json{
                            {"title_ai", false}
        });
        check(!config.title.ai_enabled, "false disables AI titles");
        check(config.title.provider.empty(), "false clears provider");

        apply_config_json(config,
                          nlohmann::json{
                            {"title_ai", ""}
        });
        check(!config.title.ai_enabled, "empty string disables AI titles");

        apply_config_json(config,
                          nlohmann::json{
                            {"title_ai", "chat.gap"}
        });
        check(config.title.ai_enabled && config.title.provider == "chat.gap", "chat provider is accepted");

        apply_config_json(config,
                          nlohmann::json{
                            {"cli_description", false}
        });
        check(!config.cli_description, "false disables cli descriptions");

        apply_config_json(config,
                          nlohmann::json{
                            {"cli_description", true}
        });
        check(config.cli_description, "true enables cli descriptions");

        apply_config_json(config,
                          nlohmann::json{
                            {"cli_description", nullptr}
        });
        check(config.cli_description, "null resets cli descriptions to default");

        apply_config_json(config,
                          nlohmann::json{
                            {"cli_description", "no"}
        });
        check(config.cli_description, "non-boolean cli_description is ignored");

        apply_config_json(config, nlohmann::json::array());
        check(config.title.provider == "chat.gap", "non-object JSON is ignored");
    }

    void test_load_project_override() {
        auto const root = std::filesystem::temp_directory_path() / ("dana-config-test-" + std::to_string(::getpid()));
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "project" / ".prompt");
        std::filesystem::create_directories(root / "xdg" / "prompt");

        {
            std::ofstream out(root / "xdg" / "prompt" / "config.json");
            out << R"({"title_ai":"user-provider","title_model":"user-model"})";
        }
        {
            std::ofstream out(root / "project" / ".prompt" / "config.json");
            out << R"({"title_ai":"project-provider","cli_description":false})";
        }

        auto const        old_xdg = std::getenv("XDG_CONFIG_HOME");
        std::string const saved   = old_xdg != nullptr ? old_xdg : "";
        env::set("XDG_CONFIG_HOME", (root / "xdg").string());

        auto const config = load_config(root / "project");
        check(config.title.ai_enabled, "project config enables AI titles");
        check(config.title.provider == "project-provider", "project config overrides provider");
        check(config.title.model == "user-model", "project config keeps user model");
        check(!config.cli_description, "project config disables cli descriptions");

        if (old_xdg != nullptr) {
            env::set("XDG_CONFIG_HOME", saved);
        } else {
            env::unset("XDG_CONFIG_HOME");
        }
        std::filesystem::remove_all(root);
    }

} // namespace

int main() {
    test_apply_json();
    test_load_project_override();
    if (failures != 0) {
        std::println(stderr, "{} failure(s)", failures);
        return 1;
    }
    return 0;
}
