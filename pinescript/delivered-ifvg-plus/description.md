# Delivered iFVG+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/delivered-ifvg-plus/](https://stopgettingscammed.vercel.app/indicators/delivered-ifvg-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/delivered-ifvg-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Price action

Maps 5-minute low-resistance liquidity and marks fast multi-timeframe iFVG setups toward it.

## How it works

Delivered iFVG+ maps a 5-minute low-resistance liquidity target, then looks for a fast multi-timeframe inverse fair value gap setup in that direction. A liquidity line sets the expected side; an iFVG close can mark the entry, stop and target as a plan.

The script reads gaps across selected short timeframes. It can require a quicker V-shaped inversion, use the highest waiting gap, and apply a distance-to-liquidity check.

### Features

- 5-minute low-resistance liquidity context and selectable gap timeframes.
- New York and optional Asia windows, with per-window trade limits.
- Core or Filtered rules, V-shape inversion, gap-age and distance controls.
- Entry, stop and target drawings with a compact stage panel.

### How to use

Start on a standard NQ 1-minute chart. Let the active liquidity line set the direction, then wait for the qualifying iFVG close within the chosen window.

### Important details

A signal is a chart-based setup, not a placed order. The script uses available chart data for its short-timeframe gaps and does not account for fills, costs or account rules.
