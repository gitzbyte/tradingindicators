# FVGC Signals R+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/fvgc-signals/](https://stopgettingscammed.vercel.app/indicators/fvgc-signals/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/ewK9puKs-FVGC-Signals-R/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Price action

Looks for a fair value gap retrace followed by an engulfing candle and structure confirmation.

## How it works

FVGC Signals R+ finds a three-candle fair value gap and waits for price to retrace into it. After the tap, it looks for a directionally aligned engulfing candle; the default confirmation also closes beyond the recent bars' high or low.

The signal can be limited to selected trading windows, and a setup can expire if price moves too far or the window ends.

### Features

- Fair value gap retrace with engulfing-candle confirmation.
- Optional market-structure confirmation and opposing-gap filters.
- Configurable session windows, setup expiry and signal distance.
- Long and short signal markers.

### How to use

Choose the trading window and confirmation mode before reviewing signals. Follow the gap tap and candle confirmation in order; the first touch is only a setup stage.

### Important details

The default window is 09:30–11:30 New York time. A signal is a chart condition, not a guarantee of continuation or a substitute for risk controls.
