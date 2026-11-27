# VShapeS+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/vshapes-plus/](https://stopgettingscammed.vercel.app/indicators/vshapes-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/vshapes-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Price action

Marks V-shaped turns that close through an inverse fair value gap toward a draw on liquidity.

## How it works

VShapeS+ scans 1-, 2-, 3-, and 5-minute candles for a three-candle V that closes through an inverse fair value gap. Reversal setups look for a higher-timeframe gap rejection and a liquidity sweep; continuation setups use lower-timeframe rejection and directional bias. Both need a clear draw on liquidity.

The setup is checked for displacement, candle shape, efficiency, timing, and available targets. A grade gates the signal. Qualified setups are marked at bar close with a simulated entry, stop, break-even level, and two targets.

### Features

- Normal and extended V-shapes from selectable 1m, 2m, 3m, and 5m timeframes.
- Session, opening, equal-high/low, trend-line, previous-day/week, and swing liquidity draws, with higher-timeframe gaps and key opens.
- Separate reversal and continuation checklists with A–C grades and tooltips for each check.
- Entry, stop, break-even and target lines, alerts, and a compact setup panel.

### How to use

Start on a 1-minute NQ or MNQ chart during the New York morning. Read the nearby liquidity draws first, then wait for a V-shape that meets the selected minimum grade. Hover the entry label to review its checklist and trade plan.

### Important details

Signals use confirmed bars and do not repaint. Only one simulated trade is tracked at a time; if a stop and target fall inside the same bar, the stop is assumed first. Thirty-second setups need seconds data and are not available. The indicator does not place orders, and no backtest is included. This rule-based version is separate from the screenshot-replica V-shape script.
