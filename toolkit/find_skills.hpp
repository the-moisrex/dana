#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

namespace dana::toolkit {

    struct [[nodiscard]] find_skills_options {
        int  limit   = 10;
        int  scan    = 2; // security-scan the top K per registry (0 = skip)
        bool verbose = false;
    };

    // Search skills.sh, clawhub.ai and GitHub, enrich each result with a match
    // percentage and an installed flag, and return the same JSON document the
    // `--json` mode exposes.
    [[nodiscard]] nlohmann::json find_skills(std::string_view query, find_skills_options const& options = {});

    // Flatten the three registry arrays from a `find_skills` document into one
    // indexed list for the skill prompt. Fields a registry does not carry stay
    // `null` (skills.sh has no slug, clawhub has no repo, GitHub has neither a
    // slug nor an install count), and missing/non-object input yields an empty
    // array instead of throwing.
    [[nodiscard]] nlohmann::json flatten_skill_results(nlohmann::json const& data);

} // namespace dana::toolkit
