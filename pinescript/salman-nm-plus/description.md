# SalmanNM+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/salman-nm-plus/](https://stopgettingscammed.vercel.app/indicators/salman-nm-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/salman-nm-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Combines inverse sweep-and-gap setups with continuation pullbacks into displacement areas.

## How it works

SalmanNM+ has two separate reads. Inverse waits for a sweep, a gap left by the move, and a close back through that gap. Continuation follows the selected narrative direction: price displaces away, pulls into a chosen price area, then displaces back out. In Both mode, the two models keep their own setups.

The chart keeps the active stage and its plan together, so a waiting setup is easy to distinguish from a completed trigger. Direction, rule filters, gap type, timing and entry style can be adjusted.

### Features

- Inverse, Continuation or Both, with long and short direction controls.
- Optional Turtle Soup sweep rule, macro-time filter and Core or Filtered rules.
- Entry on the inversion close or a retrace to the gap; continuation uses displacement confirmation.
- Chart context, pending setup levels, stop and targets, with a compact status panel.

### How to use

Pick one model first and set its narrative and chart timeframes to fit the chart. Follow the stages in order and wait for the selected close or retrace trigger; the earlier sweep or gap alone is not an entry.

### Important details

The script draws a plan and does not place orders. A setup can expire or be limited by the active-setup cap, and a selected filter can prevent an otherwise visible sequence from arming.
