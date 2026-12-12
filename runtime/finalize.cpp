#include "finalize.hpp"

#include <algorithm>
#include <exception>
#include <iostream>
#include <print>
#include <vector>

namespace dana {

    int run_finalizers(
      std::span<finalize_target const> targets,
      environment const&               env,
      facts const&                     known,
      std::string_view                 text,
      bool                             incomplete) {
        int                                   code = 0;
        std::vector<prompt_descriptor const*> ran;
        for (auto const& target : targets) {
            auto const* desc = target.desc;
            if (desc == nullptr || desc->finalize == nullptr || std::ranges::find(ran, desc) != ran.end()) {
                continue;
            }
            ran.push_back(desc);
            finalize_view const hook_view{
              .args       = target.args,
              .env_       = &env,
              .known_     = &known,
              .text       = text,
              .incomplete = incomplete,
            };
            try {
                desc->finalize(hook_view);
            } catch (prompt_error const& err) {
                if (!err.partial_output().empty()) {
                    std::print(std::cout, "{}", err.partial_output());
                }
                std::print(std::cerr, "{}", err.what());
                if (code == 0) {
                    code = err.exit_code();
                }
            } catch (std::exception const& err) {
                std::print(std::cerr, "{}\n", err.what());
                if (code == 0) {
                    code = 1;
                }
            }
        }
        return code;
    }

} // namespace dana
