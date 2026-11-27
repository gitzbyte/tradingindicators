# EQHL+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/eqhl/](https://stopgettingscammed.vercel.app/indicators/eqhl/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/AgsChCsy-EQHL/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Compares confirmed swing pivots to mark potential equal highs and lows, with optional higher-timeframe levels and alerts.

## How it works

EQHL+ compares confirmed swing pivots to mark potential equal highs and equal lows. The second pivot has to confirm before a level is shown, while the drawn reference begins at the first pivot.

Nearby pivots can be grouped using tick- or ATR-based tolerance. Higher-timeframe groups can be added to a lower chart, with their own swing strength and spacing settings.

### Features

- Chart-timeframe levels plus up to four higher-timeframe groups.
- Swing strength, pivot spacing, tolerance and nearby-level merging.
- Controls for swept levels, labels, line style and visible history.
- Alerts for newly confirmed equal highs/lows and level sweeps.

### How to use

Set the swing strength and tolerance first, then choose only the timeframes you want to compare. Higher-timeframe levels update after their source candles close.

### Important details

A pivot is confirmed several bars after it forms, so marks are delayed by design. A wick must pass through a level for a sweep, which is confirmed at chart-bar close.
