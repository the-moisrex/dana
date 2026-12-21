#include "../runtime/tool_registry.hpp"
#include "tse_data.hpp"

#include <ostream>
#include <string>

namespace dana {

    static void render_help_tse(std::ostream& os);

    // Raw TSETMC data for one instrument, without analysis instructions — so it
    // can be piped or chained into any workflow (`prompt tse فولاد .note "compare
    // with فخوز"`). The analysis prompt is a separate, data-free lens:
    // `prompt .tse فولاد .tse.analyze`.
    static void execute_tse_impl(basic_context& v) {
        auto config = tse_data::parse_args(v, "tse", &render_help_tse);
        if (config.failed) {
            throw tool_error{config.exit_code, std::move(config.error), ""};
        }

        std::string errors;
        std::string output = tse_data::collect(v, config, errors);

        if (!errors.empty()) {
            v.diagnostic_buffer() = std::move(errors);
        }
        v.published().set(fact_keys::save_stem, tse_data::save_stem(config));
        tse_data::publish_identity(v, config.symbol);
        v.out() = std::move(output);
    }

    static node_task execute_tse(basic_context& ctx) {
        execute_tse_impl(ctx);
        co_return;
    }

    static void render_help_tse(std::ostream& os) {
        os
          << R"EOF(Usage: prompt tse [<symbol|finglish|ISIN|insCode|URL>] [--days N | --full] [--without NAME] [--unadjusted] [--refresh|--no-cache|--offline] [--head N]
       prompt tse <FILE.stock>... [--head N]

Fetch the raw TSETMC dataset for an Iranian بورس instrument — market data, fundamentals (price ranges, average volume, fund NAV), technicals (returns, volatility, ATR, moving averages, RSI, drawdown), historical corrections (structural mid-trend correction and consolidation episodes with their حقیقی/حقوقی flow and measured outcomes), market benchmarks, market context (free-market USD/IRR, Iran CPI inflation and GDP growth, whole-market breadth over the last sessions) and the last completed session's opening-auction and close order books — as Markdown, with no analysis instructions attached. Codal filings are not fetched by this prompt: chain `.tse.codal` when they are needed (it borrows this prompt's symbol unless given its own), then `.tse.analyze` for the institutional analysis, or `.tse.intraday`/`.tse.intraday.analysis` for a same-day verdict. Accepts a Persian symbol, a finglish name (`foolad`, `khodro`), a fuzzy/company-name fragment, an ISIN (e.g. IRT1DARA0001), a TSETMC insCode, an easytrader/tsetmc/codal URL, or a composite `فولاد-IRO1FOLD0001` token — all resolved through `tse.resolve`; with no argument the other `.tse*` data prompts in the chain are searched, then the clipboard. One or more legacy `.stock` snapshot files are rendered from cache instead, warning when a snapshot is older than 24 hours.

An Iranian IP is required for the public data sources. Prices are in rial.

Examples:
  prompt tse فولاد
  prompt tse foolad
  prompt tse IRT1DARA0001
  prompt tse فولاد --days 30
  prompt tse stocks/14050717_فولاد_IRO1FOLD0009.stock
  prompt tse فولاد .note "compare with فخوز"
  prompt .tse فولاد .tse.analyze
  prompt .tse فولاد .tse.analyze.history
  prompt .tse فولاد .tse.codal .tse.intraday .tse.analyze

Options:
  --days N         Number of daily trading records (max: 365; default: full history)
  --full           Include all available daily records (default; may be a large prompt)
  --without NAME   Skip a section: book, statistics, breadth, corrections
  --unadjusted     Show only unadjusted prices (default includes split/dividend-adjusted)
  --refresh        Ignore the cached daily history and refetch the requested window
  --no-cache       Bypass the on-disk cache entirely (neither read nor write)
  --offline        Use only cached data; fail if the instrument is not cached
  --head N         Limit lines of collected context
  -h, --help   Show this help

The daily history, حقیقی/حقوقی flow, corporate actions and slow-moving market
context are cached under ${TSE_CACHE_DIR:-${XDG_CACHE_HOME:-~/.cache}/tse}.
Subsequent runs fetch only the sessions published since the newest cached date
and merge them, so `--full` stays cheap after the first run.

Snapshot files are used as-is: --days/--full/--without/--unadjusted apply to live
fetches only and are rejected together with FILE arguments. Old snapshots that
already contain a Codal block still render it; new ones contain market data only.
)EOF";
    }

    // This file is the prompt: it implements it and registers it at static-init time
    // (no central list — see sdk/tool_registry.hpp).
    DANA_TOOL({
      .name = "tse",
      .summary =
        "Fetch the raw TSETMC dataset for an Iranian بورس instrument — market data, fundamentals (price ranges, "
        "average volume, fund NAV), technicals (returns, volatility, ATR, moving averages, RSI, drawdown), "
        "historical corrections (structural mid-trend correction and consolidation episodes with their حقیقی/حقوقی "
        "flow and measured outcomes), market benchmarks, market context (free-market USD/IRR, Iran CPI inflation and "
        "GDP "
        "growth, whole-market breadth over "
        "the last sessions) and the last completed session's opening-auction and close order books — as Markdown, with "
        "no analysis instructions attached. Codal filings are opt-in: chain `.tse.codal` (it borrows this prompt's "
        "symbol), then `.tse.analyze` for the analytical prompt, or use `.tse.intraday` + "
        "`.tse.intraday.analysis` for a same-day "
        "verdict. "
        "Accepts a Persian symbol, a finglish name (`foolad`, `khodro`), a fuzzy/company-name fragment, an ISIN "
        "(e.g. IRT1DARA0001), a TSETMC insCode, an easytrader/tsetmc/codal URL, or a composite "
        "`فولاد-IRO1FOLD0001` token — all resolved through `tse.resolve`; with "
        "no argument the other `.tse*` data prompts in the chain are searched, then the clipboard. One or more "
        "`.stock` snapshot files "
        "are rendered from cache instead, warning when a snapshot is older than 24 hours.",
      .render_help_fn = &render_help_tse,
      .step_fn        = &execute_tse,
      .complete_fn    = &tse_data::complete_instrument,
      .declare        = &tse_data::declare_identifier,
      .category       = dana::tool_category::tse,
    });

} // namespace dana
