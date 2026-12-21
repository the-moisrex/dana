#pragma once

#include "../runtime/co_task.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/stage.hpp"

namespace dana {

    // The chat/agentic command generator, the .tse snapshot review and the piped
    // tse.find output review shown by `prompt tse.find`.
    node_task execute_tse_find(basic_context& v);
    void      render_help_tse_find_impl(std::ostream& os);

} // namespace dana
