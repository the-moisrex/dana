#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"

#include <string>

namespace dana {

    static void execute_tweets_impl(basic_context& v) {
        auto head_lines = head_lines_or_throw(v);

        std::string output;

        // bash's `embed_stdin || true` prints a blank block for an empty (but
        // still piped) stdin too — the separator tweets.sh relies on.
        if (v.input().piped()) {
            output += embed_stdin(v.input().text(), head_lines);
        }

        output += R"PROMPT(Based on the input content, generate several high-quality tweet ideas.
Create a markdown table with columns: Tweet | Why this tweet | Expected impact
Write clean, natural tweets only — no hashtags and no weird emojis.
Focus on clear, engaging language that fits the source material.
Prefer 3–5 strong, ready-to-post ideas. Keep them concise.
)PROMPT";
        output += '\n';

        v.out() = std::move(output);
    }

    static node_task execute_tweets(basic_context& ctx) {
        execute_tweets_impl(ctx);
        co_return;
    }

    static void render_help_tweets(std::ostream& os) {
        os << R"EOF(Usage: prompt tweets [--head N] [FILE...]
       some-command | prompt tweets [--head N] [FILE...]

Generate tweet ideas from the provided content.
Produce a table showing each tweet, why it works, and its expected impact.
No hashtags or weird emojis.

Options:
  --head N   Keep only the first N lines of the embedded context
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name           = "tweets",
      .summary        = "Generate tweet ideas from the provided content. Produce a table showing each tweet, why "
                        "it works, and its expected impact. No hashtags or weird emojis.",
      .render_help_fn = &render_help_tweets,
      .step_fn        = &execute_tweets,
      .category       = dana::tool_category::other,
    });

} // namespace dana
