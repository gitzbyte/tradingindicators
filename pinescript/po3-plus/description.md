# PO3 Plus

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/po3-plus/](https://stopgettingscammed.vercel.app/indicators/po3-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/po3-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Price action

Maps accumulation, manipulation, and distribution inside a higher-timeframe candle, with the range, sweep, and entry stages.

## How it works

PO3 Plus maps accumulation, manipulation and distribution within a selected higher-timeframe candle. It first looks for a consolidation, then a sweep beyond the range and a strong return before the entry stage can begin.

Choose an inversion close, a retest of the swept edge, or either trigger. The stop is based on the sweep extreme; targets can use an R multiple, prior liquidity or a standard-deviation projection.

### Features

- 30-minute, hourly, 4-hour, daily or weekly PO3 candles.
- ACC, MANIP and DIST stage boxes, range and open references, and optional projections.
- Pending gaps, retest level and stop can be shown before a trigger.
- Minimal or Full view, history limit, labels, prices and long/short alerts.

### How to use

Start with 4H PO3 on a 1–15 minute chart. Read the stages in order and wait for the selected entry trigger; a range or sweep by itself is still only context.

### Important details

The range is a mechanical estimate and may not match a range drawn by hand. Use standard candles. The indicator plots a plan and does not place or manage orders.
