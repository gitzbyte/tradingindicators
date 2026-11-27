# ORB Ultimate+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/orb-ultimate/](https://stopgettingscammed.vercel.app/indicators/orb-ultimate/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/9zT3z5wC-ORB-Ultimate/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Session

Combines opening-range levels with liquidity and market structure to mark bias-aligned reclaim setups.

## How it works

ORB Ultimate+ tracks an opening range, then looks for price to break a range level and reclaim it in the direction of the selected higher-timeframe bias. The reclaim can be confirmed by an inverted gap, a strong body or a CISD condition.

The default New York range is 09:30–09:45, with a shorter 5-minute range available. Asia and London ranges can also be enabled. Optional liquidity and structure layers add context around the opening range.

### Features

- New York, Asia and London opening ranges with selectable timing.
- Higher-timeframe bias from enabled structure intervals.
- Reclaim confirmation through iFVG, displacement or CISD conditions.
- Optional session, prior-day/week, swing-liquidity, SMT and gap context.

### How to use

Let the opening range close first. Then watch for a break and reclaim that agrees with the selected bias; the confirmation mark is the end of that sequence, not the initial range break.

### Important details

The model allows one entry per range. Bias is assembled from the selected structure settings and can differ from a discretionary read.
