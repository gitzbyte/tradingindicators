# CRT Turtle Soup+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/crt-turtle-soup/](https://stopgettingscammed.vercel.app/indicators/crt-turtle-soup/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/ZPRcDx38-CRT-Turtle-Soup/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Price action

Tracks a higher-timeframe candle range and marks failed sweeps when price closes back inside.

## How it works

CRT Turtle Soup+ uses the previous candle on a selected higher timeframe as a range. The current range candle must sweep above or below it, then price must close back inside and through the open of the candle run that made the sweep extreme.

The confirming close marks the entry stage. The stop sits beyond the sweep extreme; the first target is the range midpoint and the second is the opposite edge.

### Features

- Selectable CRT range timeframe with long and short directions.
- Sweep levels, confirmation guide, entry, stop and two range-based targets.
- Optional break-even move, time window, trade limits and pending preview.
- Minimal and Full display modes with alerts.

### How to use

Try a 1-hour range on a 1–5 minute chart, or a 4-hour range on a 5–15 minute chart. Wait for the return and confirmation close inside the range before reading the entry marker.

### Important details

The range must be higher than the execution chart. Signals are based on confirmed bars, and the script allows only one open trade at a time.
