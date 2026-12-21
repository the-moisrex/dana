#include "../toolkit/tse_codal.hpp"

#include "../core/fs.hpp"
#include "../runtime/args.hpp"
#include "../runtime/embed.hpp"
#include "../runtime/tool_registry.hpp"
#include "tse_data.hpp"

#include <format>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace dana {

    static void render_help_tse_codal(std::ostream& os);

    namespace {

        struct tse_codal_prompt_config {
            std::optional<std::size_t> head_lines;
            std::string                symbol;
            bool                       fund    = false;
            bool                       refresh = false;
            std::string                top;
            bool                       failed    = false;
            int                        exit_code = 2;
            std::string                error;
        };

        tse_codal_prompt_config parse_tse_codal_args(basic_context const& v) {
            tse_codal_prompt_config config;
            std::string const       pfx = "prompt tse.codal: ";

            if (auto msg = parse_head_option(v.args(), config.head_lines); !msg.empty()) {
                config.failed = true;
                config.error  = std::move(msg);
                return config;
            }

            for (std::size_t i = 0; i < v.args().size(); ++i) {
                std::string_view arg = v.args()[i];
                if (arg == "--head") {
                    ++i; // value consumed by parse_head_option
                    continue;
                }
                if (arg == "--top") {
                    if (i + 1 >= v.args().size() || !tse_data::is_positive_int(v.args()[i + 1])) {
                        config.failed = true;
                        config.error  = pfx + "--top requires a positive integer\n";
                        return config;
                    }
                    if (v.args()[i + 1].size() > 2) {
                        config.failed = true;
                        config.error  = pfx + "--top must be between 1 and 20\n";
                        return config;
                    }
                    int const top = std::stoi(std::string(v.args()[i + 1]));
                    if (top < 1 || top > 20) {
                        config.failed = true;
                        config.error  = pfx + "--top must be between 1 and 20\n";
                        return config;
                    }
                    config.top = std::string(v.args()[i + 1]);
                    ++i;
                    continue;
                }
                if (arg == "--fund") {
                    config.fund = true;
                    continue;
                }
                if (arg == "--refresh") {
                    config.refresh = true;
                    continue;
                }
                if (arg == "--") {
                    continue;
                }
                if (arg.starts_with('-')) {
                    config.failed = true;
                    config.error  = pfx + "unknown option: " + std::string(arg) + "\n";
                    return config;
                }
                if (!config.symbol.empty()) {
                    config.failed = true;
                    config.error  = pfx + "provide exactly one symbol or identifier\n";
                    return config;
                }
                config.symbol = std::string(arg);
            }

            if (config.symbol.empty()) {
                if (auto id = tse_data::prior_identifier(v)) {
                    config.symbol = *id;
                }
                if (config.symbol.empty()) {
                    if (auto id = clipboard_identifier(v.env())) {
                        config.symbol = *id;
                    }
                }
                if (config.symbol.empty()) {
                    config.failed  = true;
                    config.error   = pfx + "no symbol given and no identifier found in the chain or clipboard\n";
                    config.error  += help_text(render_help_tse_codal);
                    return config;
                }
            }

            return config;
        }

    } // namespace

    // Raw Codal dataset, without analysis instructions — so it can be piped or
    // chained into any workflow. Codal is opt-in: `prompt tse` no longer fetches
    // it. The analysis lens is the data-free `tse.analyze`.
    static void execute_tse_codal_impl(basic_context& v) {
        auto config = parse_tse_codal_args(v);
        if (config.failed) {
            throw tool_error{config.exit_code, std::move(config.error), ""};
        }

        // The prompt and the tool share a name on purpose: `prompt tse.codal`
        // embeds exactly the Markdown the snapshot renderer prints.
        toolkit::tse::codal_options options;
        options.fund    = config.fund;
        options.refresh = config.refresh;
        if (!config.top.empty()) {
            options.top = std::stoi(config.top);
        }
        std::string output;
        try {
            output = toolkit::tse::codal_snapshot(config.symbol, options);
        } catch (toolkit::tse::error const& exc) {
            throw soft_error{std::format("prompt tse.codal: {}\n", exc.what())};
        }

        v.published().set(fact_keys::save_stem, tse_data::save_stem(config.symbol));
        tse_data::publish_identity(v, config.symbol);
        v.out() = trim_context(output, config.head_lines);
    }

    static node_task execute_tse_codal(basic_context& ctx) {
        execute_tse_codal_impl(ctx);
        co_return;
    }

    static void render_help_tse_codal(std::ostream& os) {
        os
          << R"EOF(Usage: prompt tse.codal [<symbol|finglish|ISIN|insCode|URL>] [--top N] [--fund] [--refresh] [--head N]

Fetch the raw Codal.ir dataset for an Iranian بورس instrument — recent announcements, extracted income-statement and balance-sheet rows, monthly portfolio reports for funds, and ratios derived from those statement rows — as Markdown, with no analysis instructions attached. Codal is opt-in: `prompt tse` fetches market data only, so chain `.tse.codal` when the filings matter (it borrows a neighbouring `.tse`/`.tse.intraday` symbol unless given its own) and then `.tse.analyze` for the institutional analysis. Accepts a Persian symbol, a finglish name (`foolad`, `khodro`), a fuzzy/company-name fragment, an ISIN (e.g. IRT1DARA0001), a TSETMC insCode, an easytrader/tsetmc/codal URL, or a composite `فولاد-IRO1FOLD0001` token — all resolved through `tse.resolve`; with no argument the other `.tse*` data prompts in the chain are searched, then the clipboard.

An Iranian IP is required. Codal results are cached for six hours; `--refresh` forces a live fetch.

Examples:
  prompt tse.codal فولاد
  prompt tse.codal foolad
  prompt tse.codal IRT1DARA0001
  prompt tse.codal فولاد --top 10
  prompt .tse فولاد .tse.codal .tse.analyze
  prompt .tse.codal فولاد --refresh

Options:
  --top N          Number of recent announcements (1-20; default: 5)
  --fund           Force monthly portfolio reports (auto-detected for funds/ETFs)
  --refresh        Ignore the Codal cache and fetch live data
  --head N         Limit lines of collected context
  -h, --help       Show this help
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name = "tse.codal",
      .summary =
        "Fetch the raw Codal.ir dataset for an Iranian بورس instrument — recent announcements, extracted statement "
        "rows, monthly fund portfolio reports and derived ratios — as Markdown, with no analysis instructions "
        "attached. "
        "Codal is opt-in: chain `.tse.codal` after `tse` (it borrows `tse`'s symbol), then `.tse.analyze` for the "
        "institutional "
        "analysis. Accepts a Persian symbol, a finglish name (`foolad`, `khodro`), a fuzzy/company-name fragment, an "
        "ISIN (e.g. IRT1DARA0001), a TSETMC insCode, an easytrader/tsetmc/codal URL, or a composite "
        "`فولاد-IRO1FOLD0001` token — all resolved through `tse.resolve`; with no argument the other `.tse*` data "
        "prompts in the chain are searched, then the clipboard.",
      .render_help_fn = &render_help_tse_codal,
      .step_fn        = &execute_tse_codal,
      .complete_fn    = &tse_data::complete_instrument,
      .declare        = &tse_data::declare_identifier,
      .category       = dana::tool_category::tse,
    });

} // namespace dana
