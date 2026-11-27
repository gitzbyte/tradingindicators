# Forever Model+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/forever-model-plus/](https://stopgettingscammed.vercel.app/indicators/forever-model-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/forever-model-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Looks for a higher-timeframe gap tap, SMT divergence on a sweep, then a CISD close.

## How it works

Forever Model+ follows a higher-timeframe gap tap, a sweep with SMT divergence, and a later CISD close. The sequence ties the gap, correlated-market comparison and delivery change together instead of displaying each as an unrelated mark.

Timeframe alignment can be automatic or selected as a chart/gap pair. Bias and optional session blocks narrow which setups are tracked; the higher-timeframe gap and sweep remain the main context.

### Features

- Automatic or fixed chart-to-gap timeframe pairs, plus a custom pair.
- Bullish, bearish or both-side bias, with automatic or manual SMT symbols.
- Optional time blocks, a second SMT pair and higher-timeframe context.
- Gap, divergence and confirmation stages with a plan and status read.

### How to use

Choose a timeframe pairing that the chart can read, then follow the gap tap, divergence and CISD in that order. Turn on session filtering only when you want to restrict which setups can form.

### Important details

SMT depends on available, aligned data for the selected comparison symbol. The indicator uses mechanical swing and candle definitions, and its signals do not establish that a setup will continue.
