# ICT Unicorn Model+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/ict-unicorn-model/](https://stopgettingscammed.vercel.app/indicators/ict-unicorn-model/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/xMmRxt5h-ICT-Unicorn-Model/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Marks a three-swing liquidity setup when price closes through structure and a matching breaker zone.

## How it works

ICT Unicorn Model+ looks for three alternating swings, then defines a breaker from the opposing candle around the middle swing. Once the third swing confirms, price must close through the structure level and the breaker; a matching fair value gap must overlap the breaker before the setup qualifies.

The marker appears when the sequence confirms, not back at the earlier swing. Long and short patterns mirror one another.

### Features

- Three-swing sequence with wick- or body-based breaker range.
- Structure-close and overlapping-gap confirmation.
- Entry, stop, target and position-size display with optional pending context.
- Controls for swing sensitivity, lookback and visible setup history.

### How to use

Let the pivots confirm and read the stages in order. Check that the breaker and gap overlap on the chart before treating a label as a completed setup.

### Important details

The detector uses chart-timeframe data and does not add a higher-timeframe narrative or external target unless the settings explicitly show one. A mark identifies a rule sequence, not a forecast.
