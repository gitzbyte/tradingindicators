# Sierra Chart ACSIL ports

Each folder holds standalone Sierra Chart ACSIL studies ported from the matching
indicator in [`/pinescript`](../pinescript). Every `.cpp` file is self-contained
(its own `SCDLLName`, no shared headers) so it can go to the remote build server
on its own.

- `z1.0` is the first port and stays as published.
- Later improvements are added as new files (`_z1.1.cpp`, `_z1.2.cpp`, ...);
  earlier versions are never edited.
- The header comment of each file credits the original author, records the
  changelog and lists every place where the port differs from the Pine version.

| Folder | Study | Latest |
|---|---|---|
| [lit-framework](lit-framework) | LIT Framework | z1.0 |
| [ict-setup-builder](ict-setup-builder) | ICT Setup Builder | z1.0 |
| [nasdaqale-model-plus](nasdaqale-model-plus) | NasdaqAle Model+ | z1.0 |
| [delivered-ifvg-plus](delivered-ifvg-plus) | Delivered iFVG+ | z1.1 |
| [2022-model-pro](2022-model-pro) | 2022 Model Pro+ | z1.1 |
| [ohlc-stat-map](ohlc-stat-map) | OHLC Stat Map | z1.0 |
| [po3-plus](po3-plus) | PO3+ | z1.0 |
| [forever-model-plus](forever-model-plus) | Forever Model+ | z1.1 |
| [yellow-box-range](yellow-box-range) | Yellow Box Range | z1.0 |
| [wyckoff-plus](wyckoff-plus) | Wyckoff+ | z1.0 |
| [htc-model-plus](htc-model-plus) | HTC Model+ | z1.1 |
| [auction-balance-model-plus](auction-balance-model-plus) | Auction Balance Model+ | z1.1 |
| [sdrange-plus](sdrange-plus) | SDRange+ | z1.0 |
| [dol-map-plus](dol-map-plus) | DOL Map+ | z1.1 |
| [amd-range](amd-range) | AMD Range Model+ | z1.1 |
| [tracked-po3](tracked-po3) | Tracked PO3 | z1.0 |
| [quarter-sequence-stacks-plus](quarter-sequence-stacks-plus) | Quarter Sequence Stacks+ | z1.0 |
| [crt-turtle-soup](crt-turtle-soup) | CRT Turtle Soup+ | z1.1 |
| [patty-swing-plus](patty-swing-plus) | PattySwing+ | z1.0 |
| [orb-ultimate](orb-ultimate) | ORB Ultimate+ | z1.0 |
| [salman-nm-plus](salman-nm-plus) | SalmanNM+ | z1.0 |
| [pj-trades-model](pj-trades-model) | PJ Trades Model | z1.0 |
| [htf-power-of-three](htf-power-of-three) | HTF Power of Three | z1.0 |
| [obx](obx) | OBX | z1.0 |
| [true-fvg-plus](true-fvg-plus) | True FVG+ | z1.0 |
| [tzonein-plus](tzonein-plus) | TZoneIN+ | z1.0 |
| [session-manipulation-map](session-manipulation-map) | Session Manipulation Map+ | z1.0 |
| [fvgc-signals](fvgc-signals) | FVGC Signals R+ | z1.1 |
