# Hidden OB+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/hidden-ob/](https://stopgettingscammed.vercel.app/indicators/hidden-ob/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/0Pd8SrFz-Hidden-OB/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Marks potential higher-timeframe order-block zones from completed candles with overlapping opposing wicks.

## How it works

Hidden OB+ marks a potential higher-timeframe reference zone from two adjacent completed candles moving in the same direction with overlapping opposing wicks. A bullish zone spans the older candle's high to the newer candle's low; a bearish zone uses the opposite pair of boundaries.

Because both candles must finish first, the zone appears at the start of the next pattern-timeframe period.

### Features

- Selectable pattern timeframe and history window.
- Boundary-line or filled-box display, with monochrome or directional colors.
- Optional midpoint/Consequent Encroachment line and box labels.
- Separate visibility and style controls for bullish and bearish zones.

### How to use

Set a pattern timeframe equal to or above the chart timeframe. Use boundary lines for a lighter chart, or filled boxes when you want the entire zone to stand out.

### Important details

This is a reference-zone tool, not an entry system. A zone only marks the defined candle pattern; it does not say whether price will respect it.
