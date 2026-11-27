# HTC Model+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/htc-model-plus/](https://stopgettingscammed.vercel.app/indicators/htc-model-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/htc-model-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Marks a higher-timeframe continuation after price reacts at a protected level, displaces away, and fails to reclaim it.

## How it works

HTC Model+ looks for a higher-timeframe continuation after price reacts near a protected swing level. A rejection or consolidation is followed by displacement; price then retraces and a stronger candle confirms the move away from the level.

The script uses one timeframe for market structure and another for the key levels. It can show nearby swing references, a setup in progress and a trade plan built from the rejection extreme or protected level.

### Features

- Structure bias can follow swings or be set to long or short.
- Configurable structure and level timeframes, with optional 4H levels.
- Retest depth, displacement, entry window and volume conditions are adjustable.
- Targets can use an R multiple or the next qualifying liquidity level; stop management is selectable.

### How to use

Use a chart below the structure timeframe. Watch for a reaction at a level first, then wait for displacement, the pullback and the confirming candle rather than treating the level touch as a setup by itself.

### Important details

Swing levels appear after their confirmation bars. The indicator draws a model-based plan; it does not send orders or account for a broker's fills and costs.
