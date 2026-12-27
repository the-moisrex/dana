#include "../runtime/basic_context.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_descriptor.hpp"

#include <string>

namespace dana {

    namespace {

        static node_task execute_tweets() {
            std::string output;

            // bash's `embed_stdin || true` prints a blank block for an empty (but
            // still piped) stdin too — the separator tweets.sh relies on.
            if (context.input().piped()) {
                output += embed_stdin(context.input().text(), std::nullopt);
            }

            output += R"PROMPT(Based on the input content, generate several high-quality tweet ideas.
Create a markdown table with columns: Tweet | Why this tweet | Expected impact
Write clean, natural tweets only — no hashtags and no weird emojis.
Focus on clear, engaging language that fits the source material.
Prefer 3–5 strong, ready-to-post ideas. Keep them concise.
)PROMPT";
            output += '\n';

            co_yield output;
        }

        constexpr std::string_view help_tweets = R"HELP(Usage: prompt tweets
       some-command | prompt tweets

Generate tweet ideas from the provided content.
Produce a table showing each tweet, why it works, and its expected impact.
No hashtags or weird emojis.
)HELP";
    } // namespace

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "tweets",
      .summary        = "Generate tweet ideas from the provided content. Produce a table showing each tweet, why "
                        "it works, and its expected impact. No hashtags or weird emojis.",
      .render_help_fn = help_tweets | dana::as_help,
      .step_fn        = &execute_tweets,
      .category       = dana::tool_category::other,
    });

} // namespace dana
