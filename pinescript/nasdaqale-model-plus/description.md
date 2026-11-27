# NasdaqAle Model+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/nasdaqale-model-plus/](https://stopgettingscammed.vercel.app/indicators/nasdaqale-model-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/nasdaqale-model-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Price action

Tracks a fib retrace, supporting gap, internal sweep, and CISD close as one sequence.

## How it works

NasdaqAle Model+ follows a sequence from a range and retracement area into a gap tap, an internal liquidity sweep and a CISD close. The sequence is directional: the sweep and confirming close need to agree with the side being tracked.

Core uses the selected setup-zone and entry rules. Filtered adds trend agreement and a minimum distance to the nearest target area. The entry can be marked at the confirming close or left as a retrace level.

### Features

- Fib and gap zones can be required together, used separately, or reduced to gap-only mode.
- Range and internal swings can be set on their own timeframes.
- Close entry or retrace-to-CISD entry, with expiry and direction controls.
- A status panel shows which step is active or what blocked the setup.

### How to use

Start by checking the range direction and selected zone. Then follow the gap tap, sweep and CISD sequence in order; use the panel to see what is still pending.

### Important details

The range and swing definitions are mechanical settings, so they may not match a discretionary chart read. Retrace mode is a pending plan until price returns to the level.
