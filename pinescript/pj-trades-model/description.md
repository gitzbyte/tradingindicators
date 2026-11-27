# PJ Trades Model+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/pj-trades-model/](https://stopgettingscammed.vercel.app/indicators/pj-trades-model/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/E3cs9de3-PJ-Trades-Model/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Marks continuation setups when higher-timeframe bias, a mid-timeframe imbalance, and a lower-timeframe gap flip align.

## How it works

PJ Trades Model+ marks continuation setups in the direction of a higher-timeframe bias. A move leaves a mid-timeframe imbalance, price pulls back into it, and a lower-timeframe gap formed during that pullback flips. That flip is the trigger.

The chart keeps the tapped imbalance, flipped gap and trade plan together. Long and short versions use the same sequence in opposite directions, while the selected bias and optional SMT filter help narrow which side is considered.

### Features

- Separate setup versions with their own gap timeframe and tap rules.
- Core or Filtered rules, higher-timeframe bias and optional SMT comparison.
- Entry, stop, target and break-even levels, with optional pending previews.
- History, display controls and long/short alerts.

### How to use

Check the bias first, then follow the imbalance tap and gap flip in order. A waiting gap is context; the marker is reserved for the selected confirmation or limit fill.

### Important details

The bias is a mechanical stand-in for a discretionary read. A newer setup can replace an older waiting gap, and the indicator does not place orders or report trading performance.
