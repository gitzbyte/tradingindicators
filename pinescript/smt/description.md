# SMT+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/smt/](https://stopgettingscammed.vercel.app/indicators/smt/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/J90lLAj5-SMT/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Compares swing highs and lows on the chart symbol with a correlated market to show divergence.

## How it works

SMT+ compares confirmed swing highs and lows on the chart symbol with the same swings on one correlated market. A higher high on one chart without a matching higher high on the other can mark bearish divergence; the inverse comparison at lows can mark bullish divergence.

An automatic pair is available for common symbols, or a comparison market can be selected manually. An optional higher-timeframe view adds another layer of the same comparison.

### Features

- Bullish and bearish swing-to-swing divergence marks.
- Automatic or manual comparison symbol; NQ uses ES by default.
- Low, Medium, High or custom swing sensitivity, plus optional higher-timeframe SMT.
- Merged nearby marks, hover details, history controls and alerts.

### How to use

Choose a benchmark that makes sense for the chart, then tune swing sensitivity to the pace you study. Compare the paired charts around each marked swing rather than reading the line alone.

### Important details

Pivots appear only after the selected bars confirm, so the mark is delayed by design. Missing or misaligned data can affect comparisons, and correlation between markets can change over time.
