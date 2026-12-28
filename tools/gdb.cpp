#include "../core/fs.hpp"
#include "../core/process.hpp"
#include "../runtime/args.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace dana {

    namespace {

        static node_task execute_gdb() {
            auto const opts = file_options_or_throw();

            auto const files = positional_args();

            // gdb.sh: a fixed instruction block (echoes + a quoted heredoc) followed by
            // the sample `gdb ... | grep` probe, whose stdout is streamed verbatim. The
            // three markdown hard-break list items end with two trailing spaces, so
            // they are emitted as ordinary literals (a raw string would drop them).
            std::string output;
            output +=
              R"GDBEOF(Write a short GDB script to help debug the core function or algorithm in the provided code.
IMPORTANT: Do NOT provide a generic or generalized GDB template. You must specifically target the code provided below, using the actual function names, variable names, and logic present in these exact snippets.

To ensure the script actually works and doesn't fail due to minor line number mismatches or hanging, use the following techniques:
1. **Breakpoints**: Avoid guessing exact line numbers. Prefer function names (`tbreak actual_func_name`), relative line numbers (`tbreak +5`), or `rbreak`.
2. **Tracing Execution**: Instead of standard breakpoints that halt execution, highly prefer `dprintf` for tracing loops and states (e.g., `dprintf actual_func_name, "actual_var=%d\n", actual_var`). If using standard breakpoints, remember to add a `commands` block ending with `continue`.
3. **Loop Debugging**: Use conditional breakpoints (`break my_loop if i == 50`) or the `ignore <bnum> <count>` command to skip the noise of early loop iterations.
4. **Loop Debugging**: Use tbreaks and other logging breaks or conditional breaks to log and print anomolies or verifiy the loops outputs.
5. **Data Inspection**: Use GDB's array slice syntax to print dynamically allocated arrays (e.g., `p *actual_array@10`).

Be mindful of errors like 'No symbol ... in current context.' Try to break at locations where the variables are definitely in scope.
Avoid using the Python GDB API unless you are absolutely confident; stick to native GDB commands.

**Important GDB reliability requirement:**
Do not use `commands` immediately after `rbreak` unless you first verify that `rbreak` actually created at least one breakpoint. `rbreak` can print `No breakpoints made` for templated C++ functions if no matching instantiation exists in the current binary/debug symbols, and then a following `commands` block fails with `Argument required`.

For templated functions either:

)GDBEOF";
            output +=
              " 1. use `set breakpoint pending on` with a concrete mangled/demangled instantiated symbol if known, or  "
              "\n";
            output += " 2. use `break file:function` only if supported, or  \n";
            output +=
              " 3. use `rbreak ...` only as a standalone optional command and do **not** attach a `commands` block to "
              "it, or  \n";
            output +=
              R"GDBEOF( 4. break on a nearby caller or on a non-template helper function that is actually emitted, then step into the templated function.

The script must be robust when the breakpoint pattern matches nothing. It should not contain a `commands` block that depends on a possibly nonexistent `rbreak` result.

Avoid `rbreak ...` followed by `commands` for templated functions. If `rbreak` finds no instantiated symbol, the script will fail with `Argument required`. Use a concrete existing symbol or make the `rbreak` optional and do not attach commands unless a breakpoint number is guaranteed.

We probably run it using `gdb -batch` as well.


Running the command: `gdb -q --nh -batch -ex "help" -ex "help data" -ex "help breakpoints" -ex "help tracepoint" | grep -Ev "^(Type|Command name|Making program|set )"``
)GDBEOF";

            std::vector<std::string> storage = {"bash", "-c"};
            storage.emplace_back(
              "gdb -q --nh -batch -ex \"help\" -ex \"help data\" -ex \"help breakpoints\" -ex "
              "\"help tracepoint\" | grep -Ev \"^(Type|Command name|Making program|set )\"");
            output += dana::process::run_command(storage).stdout_data;

            std::string error;
            for (auto const& file : files) {
                std::filesystem::path const path(file);
                if (std::filesystem::is_regular_file(path)) {
                    output += embed_file_block(path, opts, context.api_mode());
                } else {
                    error += std::format("Warning: File '{}' not found.\n", file);
                }
            }

            co_yield output;
            context.diagnostic_buffer() = std::move(error);
        }

        static std::string render_help_gdb() {
            std::string out;
            out += file_usage_help("gdb");
            out += R"EOF(
Generates a prompt asking the LLM to write a GDB script that helps debug the specified code (e.g., tracking variables in loops, pretty-printing).

Options:
)EOF";
            out += file_options_help("the embedded context");
            return out;
        }
    } // namespace

    std::string gdb_title(tool_title_context const& ctx) {
        auto const operand = first_title_operand(ctx.args, {"--head", "--input-head"});
        if (!operand.empty()) {
            return "Debug " + title_basename(operand);
        }
        return "GDB script";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "gdb",
      .summary        = "Generates a prompt asking the LLM to write a GDB script that helps debug the specified "
                        "code (e.g., tracking variables in loops, pretty-printing).",
      .render_help_fn = &render_help_gdb,
      .step_fn        = &execute_gdb,
      .title_fn       = &gdb_title,
      .category       = dana::tool_category::code,
    });

} // namespace dana
