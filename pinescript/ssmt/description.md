# SSMT+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/ssmt/](https://stopgettingscammed.vercel.app/indicators/ssmt/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/qSdXzqGO-SSMT/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Compares whether two symbols take the previous period high or low across several time cycles.

## How it works

SSMT+ compares the current period's high and low with the previous period on a correlated symbol. It marks a divergence when one market takes the previous extreme and the other does not.

The comparison can run across Micro, 90-minute, Daily, Weekly and Monthly cycles. Daily cycles can be split into New York-time quarters, and the chart can show boxes to make those periods easier to read.

### Features

- Five independently selectable cycles, from short blocks to monthly ranges.
- Automatic or manual correlated symbol, with NQ paired to ES by default.
- Optional quarter/90-minute boxes, labels, lookback and visible-count controls.
- Alerts by cycle and by high-side or low-side divergence.

### How to use

Begin with the 90-minute and Daily cycles, then add Micro when reading a single session closely. Use the quarter filter to narrow the times you want to review.

### Important details

Cycles use the New York clock and roll at 18:00. Small intraday blocks may not align perfectly with every chart interval, and the comparison depends on correlated-symbol data.
