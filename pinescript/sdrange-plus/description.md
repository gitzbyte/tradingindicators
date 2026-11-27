# SDRange+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/sdrange-plus/](https://stopgettingscammed.vercel.app/indicators/sdrange-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/sdrange-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Session

Measures a session window and projects range levels, extensions, and optional session highs and lows.

## How it works

SDRange+ records a chosen session's open, high and low, then projects levels and extensions using the completed range height. The latest range can extend forward while older ranges end at a configurable hour.

Optional session pivots add nearby liquidity context. They are separate from the range projections and can be kept after a sweep or stopped at the sweep.

### Features

- Configurable session window, with a 06:00–09:00 New York default.
- Range high and low, midpoint, quarter levels, open and selectable projections.
- Optional shaded extension zones and session-pivot levels.
- Controls for history, line extension, labels and keeping swept pivots.

### How to use

Let the selected session finish before using its range levels. Compare price with the range and projections as context; the tool does not decide whether a level will hold or break.

### Important details

Session times use New York time in the script. The projected levels are mathematical multiples of the measured range, not probability estimates.
