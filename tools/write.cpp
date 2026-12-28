#include "../core/fs.hpp"
#include "../runtime/basic_context.hpp"
#include "../runtime/errors.hpp"
#include "../runtime/schema.hpp"
#include "../runtime/sink.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/title.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_descriptor.hpp"
#include "../runtime/tool_hooks.hpp"
#include "../runtime/tool_result.hpp"

#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace dana {

    namespace {

        static std::string render_help_write();

    } // namespace

    namespace {

        struct write_args {
            std::filesystem::path target;
            // Set by --content: the text to write instead of the chain context. That is
            // what makes `.write` usable as a tool call, where the child prompt starts
            // with an empty context.
            std::optional<std::string> content;
        };

        // `.write` takes exactly one path. The dispatcher strips the shared sink flags
        // before the sink runs, but keeps a literal `--` in the remaining arguments, so
        // skip it before counting.
        write_args parse_args() {
            std::size_t first = 0;
            if (!context.args().empty() && context.args().front() == "--") {
                first = 1;
            }

            write_args                    parsed;
            std::vector<std::string_view> positional;
            for (std::size_t i = first; i < context.args().size(); ++i) {
                std::string_view const arg = context.args()[i];
                if (arg == "--content") {
                    if (i + 1 >= context.args().size()) {
                        throw usage_error{"prompt write: --content needs a value\n"};
                    }
                    parsed.content = std::string{context.args()[++i]};
                    continue;
                }
                if (arg.starts_with("--content=")) {
                    parsed.content = std::string{arg.substr(std::string_view{"--content="}.size())};
                    continue;
                }
                // A leading `--` already told the dispatcher the next token is a path, so
                // only an option-looking token without it is an error.
                if (first == 0 && arg.size() > 1 && arg.front() == '-') {
                    throw usage_error{std::format(
                      "prompt write: unknown option: {} (use -- before a path that starts with '-')\n",
                      arg)};
                }
                positional.push_back(arg);
            }

            if (positional.size() != 1) {
                throw usage_error{"prompt write: expected exactly one FILE argument\n" + render_help_write()};
            }
            if (positional.front().empty()) {
                throw usage_error{"prompt write: the target path is empty\n"};
            }
            parsed.target = std::filesystem::path{std::string{positional.front()}};
            return parsed;
        }

        // Create the parent directories and reject a directory target. Shared by the
        // preflight (fail before the expensive batch runs) and the write itself.
        void prepare_target(std::filesystem::path const& target) {
            auto const parent = target.parent_path();
            if (!parent.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(parent, ec);
                if (ec) {
                    throw soft_error{
                      std::format("prompt write: cannot create {}: {}\n", parent.string(), ec.message())};
                }
            }

            std::error_code ec;
            if (std::filesystem::is_directory(target, ec)) {
                throw soft_error{std::format("prompt write: {} is a directory\n", target.string())};
            }
        }

        void preflight_write() {
            prepare_target(parse_args().target);
        }

        static node_task execute_write() {
            auto const parsed = parse_args();
            prepare_target(parsed.target);

            std::ofstream file(parsed.target, std::ios::binary | std::ios::trunc);
            if (!file) {
                throw soft_error{std::format("prompt write: cannot write {}\n", parsed.target.string())};
            }

            if (parsed.content) {
                // An explicit --content is written byte for byte: a tool call asked for
                // exactly this file, so no newline is appended behind its back.
                file.write(parsed.content->data(), static_cast<std::streamsize>(parsed.content->size()));
            } else {
                file.write(context.text().data(), static_cast<std::streamsize>(context.text().size()));
                if (!context.text().empty() && context.text().back() != '\n') {
                    file.put('\n');
                }
            }
            file.close();
            if (!file) {
                throw soft_error{std::format("prompt write: failed while writing {}\n", parsed.target.string())};
            }

            // A silent passthrough sink: no stdout answer, so the dispatcher keeps the
            // chain context for later segments. Status goes to stderr only.
            context.set_no_clipboard(true);
            context.diagnostic_buffer() = std::format("prompt write: wrote {}\n", parsed.target.string());

            co_return;
        }

        static std::string render_help_write() {
            std::string out;
            out += R"EOF(Usage: prompt <other prompts...> .write [--content TEXT] FILE

Write the accumulated chain context to FILE, overwriting it if it exists.

`.write` is a passthrough sink: it writes the file and leaves the chain context
unchanged, so it can sit before another sink such as `.chat.grok`. Unlike `.save`
it takes no filename hint and derives nothing: FILE is used exactly as given,
and an existing file is replaced. Missing parent directories are created.

With --content TEXT the file receives exactly that text instead of the chain
context (byte for byte, with no newline added), which is how an AI tool call
writes a file: the child prompt starts with an empty context.

The context form receives the same sanitized text an AI sink would receive,
including --head trimming and the redaction legend when applicable. Status goes
to stderr and is never copied to the clipboard.

Options:
  --content TEXT           Write TEXT instead of the chain context.

Examples:
  prompt .files app/prompt/main.cpp .write /tmp/context.txt
  prompt .note "review this" .files a.cpp .chat.grok .write review.md
  prompt .write --content "hello" /tmp/hello.txt

)EOF";
            out += render_sink_help();
            return out;
        }

    } // namespace

    namespace {
        // Writing a file makes its new content the current version for the
        // read-before-edit guard.
        void write_after_call(
          tool_call::call const&   call,
          tool_result const&       result,
          tool_hook_context const& ctx,
          tool_hook_output& /*out*/) {
            if (!ok(result)) {
                return;
            }
            auto& state = file_read_state_for(ctx);
            for (auto const& file : tool_call::input_strings(call.input, "file")) {
                auto const key   = fs::path_key(file);
                auto const stamp = fs::file_stamp(key);
                if (!stamp.empty()) {
                    state.versions[key] = stamp;
                }
            }
        }

        std::string write_title(tool_title_context const& ctx) {
            auto const operand = first_title_operand(ctx.args, {"--content"});
            if (!operand.empty()) {
                return "Write " + title_basename(operand);
            }
            return "Write file";
        }
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_TOOL({
      .name              = "write",
      .summary           = "Write the accumulated chain context (or --content) to FILE, overwriting it if it exists.",
      .tool_summary      = "Write text to a file, creating parent directories and overwriting an existing file.",
      .render_help_fn    = &render_help_write,
      .step_fn           = &execute_write,
      .role              = chain_role::sink,
      .preflight         = &preflight_write,
      .title_fn          = &write_title,
      .stream_output     = false,
      .permission_action = "edit",
      .edits_files       = true,
      .input             = schema::make_input(
        {
          schema::str_flag("content", "The exact text to write (byte for byte).", "TEXT"),
        },
        {schema::argument("file", "The file to write.", true)}),
      .after_call_fn = &write_after_call,
      .category      = dana::tool_category::code,
      .required      = access::write,
    });

} // namespace dana
