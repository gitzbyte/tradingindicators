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
- [CHANGELOG.md](CHANGELOG.md) lists what changed in every version of every study.

| Folder | Study | Latest |
|---|---|---|
| [lit-framework](lit-framework) | LIT Framework | z1.1 |
| [ict-setup-builder](ict-setup-builder) | ICT Setup Builder | z1.1 |
| [nasdaqale-model-plus](nasdaqale-model-plus) | NasdaqAle Model+ | z1.1 |
| [delivered-ifvg-plus](delivered-ifvg-plus) | Delivered iFVG+ | z1.1 |
| [2022-model-pro](2022-model-pro) | 2022 Model Pro+ | z1.1 |
| [ohlc-stat-map](ohlc-stat-map) | OHLC Stat Map | z1.1 |
| [po3-plus](po3-plus) | PO3+ | z1.1 |
| [forever-model-plus](forever-model-plus) | Forever Model+ | z1.1 |
| [yellow-box-range](yellow-box-range) | Yellow Box Range | z1.1 |
| [wyckoff-plus](wyckoff-plus) | Wyckoff+ | z1.1 |
| [htc-model-plus](htc-model-plus) | HTC Model+ | z1.1 |
| [auction-balance-model-plus](auction-balance-model-plus) | Auction Balance Model+ | z1.1 |
| [sdrange-plus](sdrange-plus) | SDRange+ | z1.1 |
| [dol-map-plus](dol-map-plus) | DOL Map+ | z1.1 |
| [amd-range](amd-range) | AMD Range Model+ | z1.1 |
| [tracked-po3](tracked-po3) | Tracked PO3 | z1.1 |
| [quarter-sequence-stacks-plus](quarter-sequence-stacks-plus) | Quarter Sequence Stacks+ | z1.1 |
| [crt-turtle-soup](crt-turtle-soup) | CRT Turtle Soup+ | z1.1 |
| [patty-swing-plus](patty-swing-plus) | PattySwing+ | z1.1 |
| [orb-ultimate](orb-ultimate) | ORB Ultimate+ | z1.1 |
| [salman-nm-plus](salman-nm-plus) | SalmanNM+ | z1.1 |
| [pj-trades-model](pj-trades-model) | PJ Trades Model | z1.1 |
| [htf-power-of-three](htf-power-of-three) | HTF Power of Three | z1.1 |
| [obx](obx) | OBX | z1.1 |
| [true-fvg-plus](true-fvg-plus) | True FVG+ | z1.1 |
| [tzonein-plus](tzonein-plus) | TZoneIN+ | z1.1 |
| [session-manipulation-map](session-manipulation-map) | Session Manipulation Map+ | z1.1 |
| [fvgc-signals](fvgc-signals) | FVGC Signals R+ | z1.1 |
| [vshapes-plus](vshapes-plus) | VShapeS+ | z1.0 |
| [iv-walls-plus](iv-walls-plus) | IV Walls+ | z1.0 |
| [cvd-divergence-plus](cvd-divergence-plus) | CVD Divergence+ | z1.0 |
| [lrlr-plus](lrlr-plus) | LRLR+ | z1.0 |
| [ict-unicorn-model](ict-unicorn-model) | ICT Unicorn Model+ | z1.0 |
| [eqhl](eqhl) | EQHL+ | z1.0 |
| [developed-volume-profile-plus](developed-volume-profile-plus) | Developed Volume Profile Plus | z1.0 |
| [ssmt](ssmt) | SSMT+ | z1.0 |
| [hidden-ob](hidden-ob) | Hidden OB+ | z1.0 |
| [swift-algo-x](swift-algo-x) | Swift Algo X | z1.0 |
| [smt](smt) | SMT+ | z1.0 |
