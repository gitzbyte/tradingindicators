# 2022 Model Pro+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/2022-model-pro/](https://stopgettingscammed.vercel.app/indicators/2022-model-pro/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/NyUYTcpN-2022-Model-Pro/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Maps the sweep, structure shift, and fair value gap sequence, with Unicorn and Silver Bullet modes.

## How it works

2022 Model Pro+ organizes a sweep, market-structure shift and fair value gap into a setup checklist, then plots the selected entry area, stop and targets. Two versions are included: Unicorn, which adds a breaker and overlapping gap, and Silver Bullet, which uses the simpler sequence during its New York time window.

The chart can also show relevant session and higher-timeframe levels so the active setup has context around it.

### Features

- Unicorn and Silver Bullet setup modes.
- Liquidity references, key opens, higher-timeframe gaps and a current-setup checklist.
- Selectable entry area, stop and targets with visible setup limits.
- Chart display controls for context and past setups.

### How to use

Start with one mode and check the liquidity sweep first. Then wait for the structure shift and gap sequence shown in the checklist before treating the planned entry as active.

### Important details

The script draws a setup plan and does not place trades. The Silver Bullet version is time-window dependent; check the chart's New York session alignment before using it.
