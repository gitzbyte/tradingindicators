# AMD Range+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/amd-range/](https://stopgettingscammed.vercel.app/indicators/amd-range/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/tr7I2KZL-AMD-Range/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Marks an accumulation range, a sweep outside it, and the return before a possible reversal setup.

## How it works

AMD Range+ follows accumulation, manipulation and distribution on the chart timeframe. Price first forms a bounded range, sweeps one side, and closes back inside with the required reversal strength before an entry trigger can qualify.

Inversion and retest are separate entry choices. Targets can be set from the stop distance, the nearest untaken swing, or a projection of the manipulation leg. The stage boxes and optional PO3 open keep the sequence visible.

### Features

- Range, sweep and return stages with configurable time and size limits.
- Inversion, retest or either entry trigger.
- 2R, prior-liquidity and standard-deviation projection target modes.
- Optional PO3 open filter, pending setup view, status panel and alerts.

### How to use

Wait for a range to form, then read the sweep and return before looking for the selected trigger. Try one target mode at a time so the chart shows which plan is active.

### Important details

Range detection is rule-based and may differ from a discretionary range. Signals are confirmed from chart bars; limit fills and intrabar order are not simulated.
