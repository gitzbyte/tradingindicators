# OBX

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/obx/](https://stopgettingscammed.vercel.app/indicators/obx/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/OBSSagYS-OBX-arleay/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Maps order blocks on the chart and selected higher timeframes, tracking taps, invalidation, breakers, and mean levels.

## How it works

OBX maps order blocks on the chart timeframe and up to four higher timeframes. A block is defined from the last opposing candle before a move that meets the selected displacement rule. It tracks the block as active, tapped, invalidated or flipped into a breaker.

When overlapping same-direction blocks form on one move, the higher timeframe can absorb the lower one to keep the chart to one main zone. A mean threshold marks the 50% area of the block.

### Features

- Chart-timeframe blocks and up to four higher-timeframe layers.
- Selectable displacement test, zone boundaries and optional multi-candle run mode.
- Tap/mitigation tracking, breaker zones and configurable extension.
- Separate history limits, colors, direction filters and named alerts.

### How to use

Start with higher-timeframe blocks for the broader areas, then use chart-timeframe blocks for detail inside them. Watch whether price taps the near edge, reaches the mean, invalidates the zone or flips it into a breaker.

### Important details

Higher-timeframe zones use completed candles. Blocks identify a defined price pattern and do not imply that the zone will hold; the four timeframe requests are made regardless of which slots are visible.
