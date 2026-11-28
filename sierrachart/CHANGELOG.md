# Changelog: Sierra Chart ports

One entry per study and version. Every version is a separate file
(`<slug>_z1.0.cpp`, `<slug>_z1.1.cpp`, ...) and earlier files are never edited.
The same changelog is kept in the header comment of each file.

## Summary of z1.1 (2026-11-28)

The z1.0 files were written without Sierra's real headers and several failed
on Sierra's remote build server. For z1.1 every port was compiled to a DLL
with MinGW GCC 13 against Sierra's current ACSIL headers (C++17, also checked
with C++20) until it built with no errors and no warnings, and every port was
reviewed again against its Pine source and the ACSIL API. The common build
fixes were:

- `far` used as a variable name: `sierrachart.h` includes `windows.h`, which defines `far` as an empty macro.
- `sc.Input[].GetIndex()` returns an unsigned value; it is now cast to `int` before `std::max` / `std::min`.
- `sc.TransparencyLevel` does not exist; the study transparency is set with `sc.SetChartStudyTransparencyLevel`.
- `HMS_TIME()` and `sc.ChartBackgroundColor` are not in the current headers; replaced with seconds arithmetic and `sc.GetGraphicsSetting`.
- Drawing line styles are cast to `SubgraphLineStyles`.

The review also made alerts pass the bar index to `sc.SetAlert` (the studies loop
over bars themselves, so the short form used the wrong bar) and made session
based candles start at the evening session start on charts that use Sierra's
evening session.

Studies first published on 2026-11-28 after this review (z1.0, built and
checked the same way) have no z1.1.

## 2022 Model Pro+ (`2022-model-pro`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- sc.TransparencyLevel does not exist: the shading transparency (85, as in Pine) is now set with sc.SetChartStudyTransparencyLevel when the study loads or the chartbook opens.
- Alerts now pass the bar index to sc.SetAlert, so they fire on the bar that triggered them (the study loops over bars itself, and the short form uses sc.Index).
- New York date and minute are now computed from whole seconds, so a bar at exactly 00:00 New York no longer lands on the previous day (new day and Asia end were one bar late).
- Contract sizing no longer divides by a zero point value; the entry tag shows "NaN contracts" as Pine shows na.

### z1.0 (2026-11-28)

First port.

## AMD Range Model+ (`amd-range`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Renamed the variable far to farV: sierrachart.h includes windows.h, which defines far as an empty macro.
- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## Auction Balance Model+ (`auction-balance-model-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Replaced HMS_TIME(), which the current headers do not have, with plain seconds arithmetic.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- sc.TransparencyLevel does not exist: the "Value zone transparency" input is now applied with sc.SetChartStudyTransparencyLevel whenever it differs from the study's Transparency Level.

### z1.0 (2026-11-28)

First port.

## CRT Turtle Soup+ (`crt-turtle-soup`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Replaced HMS_TIME(), which the current headers do not have, with plain seconds arithmetic.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## CVD Divergence+ (`cvd-divergence-plus`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## Delivered iFVG+ (`delivered-ifvg-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- sc.TransparencyLevel does not exist: the shading transparency (93, as in Pine) is now set with sc.SetChartStudyTransparencyLevel when the study loads or the chartbook opens.
- Alerts now pass the bar index to sc.SetAlert, so they fire on the bar that triggered them (the study loops over bars itself, and the short form uses sc.Index).
- Position sizing falls back to a point value of 1 when Sierra reports no currency value per tick or no tick size, instead of dividing by zero; the contract count is capped.

### z1.0 (2026-11-28)

First port.

## Developed Volume Profile Plus (`developed-volume-profile-plus`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## DOL Map+ (`dol-map-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## EQHL+ (`eqhl`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## Forever Model+ (`forever-model-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- Alerts now pass the bar index to sc.SetAlert, so they fire on the bar that triggered them (the study loops over bars itself, and the short form uses sc.Index).
- On charts that use Sierra's evening session, the intraday gap-timeframe candles (and the FVGs and ERL swings built from them) now start at the evening session start, where Sierra begins the trading day. Charts without an evening session are unchanged.

### z1.0 (2026-11-28)

First port.

## FVGC Signals R+ (`fvgc-signals`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- Micro Russell (M2K) is now recognised as an index future (the symbol parser read it as "M"), so the Auto stop uses the structure stop as intended.
- On charts that use Sierra's evening session, the session boundaries now start at the evening session start, where Sierra begins the trading day. Charts without an evening session are unchanged.

### z1.0 (2026-11-28)

First port.

## Hidden OB+ (`hidden-ob`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## HTC Model+ (`htc-model-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Replaced HMS_TIME(), which the current headers do not have, with plain seconds arithmetic.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## HTF Power of Three (`htf-power-of-three`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- On charts that use Sierra's evening session, the higher-timeframe candles now start at the evening session start, where Sierra begins the trading day. Charts without an evening session are unchanged.

### z1.0 (2026-11-28)

First port.

## ICT Setup Builder (`ict-setup-builder`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- sc.TransparencyLevel does not exist: the shading transparency (90, as in Pine) is now set with sc.SetChartStudyTransparencyLevel when the study loads or the chartbook opens.
- Alerts now pass the bar index to sc.SetAlert, so they fire on the bar that triggered them (the study loops over bars itself, and the short form uses sc.Index).
- Position sizing falls back to a point value of 1 when Sierra reports no currency value per tick, instead of dividing by zero; contract counts are capped.
- On charts that use Sierra's evening session, session-relative times (the 4H anchor and the time since session start) now start at the evening session start, where Sierra begins the trading day. Charts without an evening session are unchanged.

### z1.0 (2026-11-28)

First port.

## ICT Unicorn Model+ (`ict-unicorn-model`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## IV Walls+ (`iv-walls-plus`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## LIT Framework (`lit-framework`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Renamed the variable far to farV: sierrachart.h includes windows.h, which defines far as an empty macro.
- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- Removed the unused SideName helper (it only built tooltip text, and Sierra labels have no tooltips).

### z1.0 (2026-11-28)

First port.

## LRLR+ (`lrlr-plus`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## NasdaqAle Model+ (`nasdaqale-model-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- Alerts now pass the bar index to sc.SetAlert, so they fire on the bar that triggered them (the study loops over bars itself, and the short form uses sc.Index).
- On charts that use Sierra's evening session, session-relative times (time since session start) now start at the evening session start, where Sierra begins the trading day. Charts without an evening session are unchanged.

### z1.0 (2026-11-28)

First port.

## OBX (`obx`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- On charts that use Sierra's evening session, the higher-timeframe candles now start at the evening session start, where Sierra begins the trading day. Charts without an evening session are unchanged.

### z1.0 (2026-11-28)

First port.

## OHLC Stat Map (`ohlc-stat-map`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- Alerts now pass the bar index to sc.SetAlert, so they fire on the bar that triggered them (the study loops over bars itself, and the short form uses sc.Index).
- On charts that use Sierra's evening session, the timeframe candles (intraday, daily, weekly, monthly) now start at the evening session start, where Sierra begins the trading day. Charts without an evening session are unchanged.

### z1.0 (2026-11-28)

First port.

## ORB Ultimate+ (`orb-ultimate`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Replaced HMS_TIME(), which the current headers do not have, with plain seconds arithmetic.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## PattySwing+ (`patty-swing-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Replaced HMS_TIME(), which the current headers do not have, with plain seconds arithmetic.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## PJ Trades Model (`pj-trades-model`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## PO3+ (`po3-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Renamed the variable far to farV: sierrachart.h includes windows.h, which defines far as an empty macro.
- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- Alerts now pass the bar index to sc.SetAlert, so they fire on the bar that triggered them (the study loops over bars itself, and the short form uses sc.Index).

### z1.0 (2026-11-28)

First port.

## Quarter Sequence Stacks+ (`quarter-sequence-stacks-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Store the study interface pointer as s_sc*; SCStudyInterface is not a type.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## SalmanNM+ (`salman-nm-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## SDRange+ (`sdrange-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Replaced HMS_TIME(), which the current headers do not have, with plain seconds arithmetic.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## Session Manipulation Map+ (`session-manipulation-map`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Renamed the variable far to farV: sierrachart.h includes windows.h, which defines far as an empty macro.
- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- Read the chart background colour with sc.GetGraphicsSetting; sc.ChartBackgroundColor does not exist.

### z1.0 (2026-11-28)

First port.

## SMT+ (`smt`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## SSMT+ (`ssmt`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## Swift Algo X (`swift-algo-x`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## Tracked PO3 (`tracked-po3`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Renamed the variable far to farV: sierrachart.h includes windows.h, which defines far as an empty macro.
- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## True FVG+ (`true-fvg-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.
- On charts that use Sierra's evening session, the session boundaries now start at the evening session start, where Sierra begins the trading day. Charts without an evening session are unchanged.

### z1.0 (2026-11-28)

First port.

## TZoneIN+ (`tzonein-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Renamed the variable far to farV: sierrachart.h includes windows.h, which defines far as an empty macro.
- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.

### z1.0 (2026-11-28)

First port.

## VShapeS+ (`vshapes-plus`)

### z1.0 (2026-11-28)

First port. Compiled against Sierra's ACSIL headers and reviewed against the Pine source before publication.

## Wyckoff+ (`wyckoff-plus`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.

## Yellow Box Range (`yellow-box-range`)

### z1.1 (2026-11-28)

Fixes the z1.0 build errors on Sierra's remote build server, plus fixes from a full review against the Pine source and the ACSIL headers.

- Cast sc.Input[].GetIndex() to int: it returns an unsigned value, so std::max / std::min with an int did not build.
- Cast drawing line styles to SubgraphLineStyles, which the current headers require.

### z1.0 (2026-11-28)

First port.
