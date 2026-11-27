# Wyckoff+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/wyckoff/](https://stopgettingscammed.vercel.app/indicators/wyckoff/).
> Download link: https://stopgettingscammed.vercel.app/scripts/wyckoff-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Maps a range, spring or sweep, and potential recovery setup with configurable volume and risk conditions.

## How it works

Wyckoff+ maps an accumulation or distribution range, then follows a false break or sweep and a possible recovery. The chart labels each stage and can draw a trade plan with an entry, stop and targets.

Spring enters after price breaks support and closes back above it. Sweep waits for a break through the selected range level and then a pullback to the entry zone. Volume uses a wide break candle and a directional response. Shorts mirror the long-side logic.

### Features

- Spring, Sweep and Volume versions, each with adjustable direction.
- Core and Filtered rules; volume, range depth, recovery and retest conditions can be tuned.
- Minimal, Full and Entries only chart views with a status panel.
- Entry, stop and targets are drawn as a plan; pending stages remain distinguishable from confirmed entries.

### How to use

Start with Spring and Core. Use Full view when you want to see why a range was dropped; Entries only is quieter. Hover an entry label for the plan and checklist.

### Important details

One range can be active per side. Swings appear only after confirmation, and a pending limit is not a filled trade. The range and climax rules are mechanical estimates rather than a hand-drawn Wyckoff analysis.
