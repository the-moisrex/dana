// `question`: ask the user a structured question and return the answer.
//
// The tool is the model-facing half; the channel is the transport's. The CLI
// installs `question::tty_ask`, the ACP server can install an editor round-trip,
// and an unattended run leaves it empty. A dismissed prompt is a `cancelled`
// result, which the loop treats as the user ending the turn.

#include "../runtime/question.hpp"

#include "../runtime/catalog_context.hpp"
#include "../runtime/prompt_registry.hpp"
#include "../runtime/stage.hpp"
#include "../runtime/tool_call.hpp"
#include "../runtime/tool_result.hpp"

#include <cstddef>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dana {

    namespace {

        constexpr int kCancelledExit = 130;

        tool_result fail(tool_call::call const& call, error_kind kind, std::string message) {
            tool_result out;
            out.call_id       = call.id;
            out.name          = call.name;
            out.error         = kind;
            out.error_message = std::move(message);
            out.content       = out.error_message;
            out.exit_code     = kind == error_kind::cancelled ? kCancelledExit : 2;
            return out;
        }

        std::optional<question::item> parse_item(nlohmann::json const& raw) {
            if (!raw.is_object()) {
                return std::nullopt;
            }
            auto const text = raw.find("question");
            if (text == raw.end() || !text->is_string() || text->get<std::string>().empty()) {
                return std::nullopt;
            }
            question::item item;
            item.question = text->get<std::string>();
            if (auto const header = raw.find("header"); header != raw.end() && header->is_string()) {
                item.header = header->get<std::string>();
            }
            if (auto const multiple = raw.find("multiple"); multiple != raw.end() && multiple->is_boolean()) {
                item.multiple = multiple->get<bool>();
            }
            if (auto const options = raw.find("options"); options != raw.end() && options->is_array()) {
                for (auto const& option : *options) {
                    if (!option.is_object()) {
                        return std::nullopt;
                    }
                    auto const label = option.find("label");
                    if (label == option.end() || !label->is_string() || label->get<std::string>().empty()) {
                        return std::nullopt;
                    }
                    question::option parsed;
                    parsed.label = label->get<std::string>();
                    if (auto const description = option.find("description");
                        description != option.end() && description->is_string())
                    {
                        parsed.description = description->get<std::string>();
                    }
                    item.options.push_back(std::move(parsed));
                }
            }
            return item;
        }

        tool_result execute_question(tool_call::call const& call, catalog_context const& ctx) {
            if (!call.input.is_object()) {
                return fail(call, error_kind::invalid_arguments, "question: input must be an object\n");
            }
            auto const questions = call.input.find("questions");
            if (questions == call.input.end() || !questions->is_array() || questions->empty()) {
                return fail(call, error_kind::invalid_arguments, "question: `questions` must be a non-empty array\n");
            }

            std::vector<question::item> items;
            items.reserve(questions->size());
            for (auto const& raw : *questions) {
                auto parsed = parse_item(raw);
                if (!parsed) {
                    return fail(call,
                                error_kind::invalid_arguments,
                                "question: every question needs a non-empty `question` and valid `options`\n");
                }
                items.push_back(std::move(*parsed));
            }

            if (ctx.ask_question == nullptr || !*ctx.ask_question) {
                return fail(call,
                            error_kind::cancelled,
                            "question: no interactive client is available to answer this question\n");
            }

            auto const answers = (*ctx.ask_question)(items);
            if (!answers) {
                return fail(call, error_kind::cancelled, "question: dismissed by the user\n");
            }

            nlohmann::json value = nlohmann::json::array();
            std::string    content;
            for (std::size_t index = 0; index < items.size(); ++index) {
                auto const&    asked = items[index];
                nlohmann::json entry = {
                  {  "header",   asked.header},
                  {"question", asked.question}
                };
                std::string reply;
                if (index < answers->selected.size() && !answers->selected[index].empty()) {
                    entry["selected"] = answers->selected[index];
                    for (auto const& label : answers->selected[index]) {
                        if (!reply.empty()) {
                            reply += ", ";
                        }
                        reply += label;
                    }
                }
                if (index < answers->custom.size() && !answers->custom[index].empty()) {
                    entry["custom"] = answers->custom[index];
                    if (!reply.empty()) {
                        reply += "; ";
                    }
                    reply += answers->custom[index];
                }
                if (reply.empty()) {
                    reply = "(no answer)";
                }
                entry["answer"] = reply;
                value.push_back(std::move(entry));

                content += asked.header.empty() ? asked.question : asked.header;
                content += ": ";
                content += reply;
                content += '\n';
            }

            tool_result out;
            out.call_id   = call.id;
            out.name      = call.name;
            out.value     = std::move(value);
            out.exit_code = 0;
            out.content   = std::move(content);
            return out;
        }

        // The registry requires every static prompt to have a chain executor.
        // `question` is tool-only; a bare chain invocation explains the contract.
        void execute_question_prompt(view const& /*v*/, result& r) {
            r.out = "question is a tool: pass a JSON `questions` array through the tool-call interface.\n";
        }

    } // namespace

    // NOLINTNEXTLINE(bugprone-throwing-static-initialization, cert-err58-cpp)
    DANA_PROMPT(
      {.name              = "question",
       .summary           = "Ask the user a structured question and return the answer.",
       .tool_summary      = "Ask the user a structured question and return the answer.",
       .execute_fn        = &execute_question_prompt,
       .role              = chain_role::sink,
       .permission_action = "question",
       .remote_input_schema_json =
         R"({"type":"object","properties":{"questions":{"type":"array","items":{"type":"object","properties":{"question":{"type":"string"},"header":{"type":"string"},"options":{"type":"array","items":{"type":"object","properties":{"label":{"type":"string"},"description":{"type":"string"}},"required":["label","description"],"additionalProperties":false}},"multiple":{"type":"boolean"}},"required":["question","header","options"],"additionalProperties":false}}},"required":["questions"],"additionalProperties":false})",
       .remote_exec_fn = &execute_question});

} // namespace dana
