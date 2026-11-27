# Tracked PO3

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/tracked-po3/](https://stopgettingscammed.vercel.app/indicators/tracked-po3/).
> Download link: https://stopgettingscammed.vercel.app/scripts/tracked-po3.pine
> TradingView: https://www.tradingview.com/script/YyoMsWxh-Tracked-PO3-arleay/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Displays a higher-timeframe candle beside price and labels its current phase as it develops.

How it works

## Tracked PO3

Start with the default 4H candle and follow the phase label as price forms a range, sweeps one side, and tests the opposite edge.

## How to read the labels

- **Waiting for range** — The candle is open and the script is looking for a qualifying consolidation.
- **Accumulating** — A qualifying range is forming.
- **Manipulating** — Price swept one side of the range. The script is watching for a strong close back inside.
- **Distributing?** — Price closed back inside after the sweep and still needs to clear the opposite edge. Hover over the label to see the exact price.
- **Distributing** — Price traded through the opposite edge. A wick through the level is enough.

## Settings

Choose 15m, 30m, 1H, 4H, Daily, or Weekly. The default is 4H, and you can display up to five candles.

Place monospace phase labels above, below, or beside the candle. Customize the optional bullish and bearish colors and toggle open, high, and low projections.

The Compact panel shows the candle title, countdown, and range. The Detailed panel adds phase information.
