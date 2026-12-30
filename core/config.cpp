#include "config.hpp"

#include "env.hpp"

#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace dana {

    namespace {

        void load_file(app_config& config, std::filesystem::path const& path) {
            std::ifstream stream(path, std::ios::binary);
            if (!stream) {
                return;
            }
            nlohmann::json const data = nlohmann::json::parse(stream, nullptr, false);
            if (data.is_discarded()) {
                return;
            }
            apply_config_json(config, data);
        }

    } // namespace

    void apply_config_json(app_config& config, nlohmann::json const& data) {
        if (!data.is_object()) {
            return;
        }
        if (auto const entry = data.find("title_ai"); entry != data.end()) {
            if (entry->is_boolean()) {
                config.title.ai_enabled = entry->get<bool>();
                config.title.provider.clear();
            } else if (entry->is_string()) {
                std::string value = entry->get<std::string>();
                if (value.empty()) {
                    config.title.ai_enabled = false;
                    config.title.provider.clear();
                } else {
                    config.title.ai_enabled = true;
                    config.title.provider   = std::move(value);
                }
            } else if (entry->is_null()) {
                config.title.ai_enabled = false;
                config.title.provider.clear();
            }
        }
        if (auto const entry = data.find("title_model"); entry != data.end()) {
            if (entry->is_string()) {
                config.title.model = entry->get<std::string>();
            } else if (entry->is_null()) {
                config.title.model.clear();
            }
        }
        if (auto const entry = data.find("cli_description"); entry != data.end()) {
            if (entry->is_boolean()) {
                config.cli_description = entry->get<bool>();
            } else if (entry->is_null()) {
                config.cli_description = true;
            }
        }
    }

    app_config load_config(std::filesystem::path const& git_root) {
        app_config config;
        if (auto const home = env::config_home()) {
            load_file(config, *home / "prompt" / "config.json");
        }
        if (!git_root.empty()) {
            load_file(config, git_root / ".prompt" / "config.json");
        }
        return config;
    }

} // namespace dana
