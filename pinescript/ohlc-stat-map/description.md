# OHLC Stat Map

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/ohlc-stat-map/](https://stopgettingscammed.vercel.app/indicators/ohlc-stat-map/).
> Download link: https://stopgettingscammed.vercel.app/scripts/ohlc-stat-map.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Session

Maps average movement against and with a candle's close, with open-based levels, time guides, and a touch table.

## How it works

OHLC Stat Map measures completed candles against their open. On bullish candles it records the move below the open as manipulation and the move above it as distribution; bearish candles reverse those sides. Dojis are skipped. A mean or median of past samples is then projected around the current candle's open.

The five levels are +DIS, −MAN, OPEN, +MAN and −DIS. Average timing guides show when each phase typically reached its extreme, and a table records which quarter of the current candle touched each level. Optional liquidity mode maps recent swing and prior-day/week pools through a raid.

### Features

- Up to three timeframe slots and three session slots, with separate colors.
- Mean or median in points or percent, optional weekday splits and timezone controls.
- Quarter-by-quarter level-touch table, historical mapping and timing guides.
- Optional swing and prior-day/week liquidity pools with raid markers and alerts.

### How to use

A 1–15 minute chart works well when the selected candle or session is at least as long as the chart bar. Start with the daily timeframe slot, then add another timeframe or session if you need it. Use the table to review where price traded within the current candle.

### Important details

Timeframe statistics use prior completed candles; sessions and timing guides depend on loaded chart history. Unsupported non-time-based chart types are blocked, and short slots are turned off. Past ranges and timing describe history, not the next candle.
