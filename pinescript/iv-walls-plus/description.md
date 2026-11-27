# IV Walls+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/iv-walls-plus/](https://stopgettingscammed.vercel.app/indicators/iv-walls-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/iv-walls-plus.pine
> TradingView: https://www.tradingview.com/script/WTkVyB4Y-IV-Walls/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Expected-move walls for the session, drawn from the matching implied volatility index. It is a context tool: no entries, stops, targets or alerts.

## Overview

IV Walls+ draws expected-move walls for the session from the matching implied volatility index. It is a context tool with no entries, stops, targets or alerts.

Walls forecast range, not direction. They mark how far price is typically expected to travel in a session. They do not say that price will stop, reverse or continue at a wall.

## How it works

- Each session gets an anchor, either the session open or the prior close. It stays fixed for the whole session.
- Expected move = anchor × IV × √(days / 365) × a realised-move scalar. The scalar is 0.70 by default, because raw implied volatility runs wide and the scalar scales it down to what price has actually done. Set it to 1.00 for the raw implied move.
- Walls sit at 0.5, 1.0, 1.5 and 2.0 times the expected move above and below the anchor.
- Auto IV uses VXN for NQ, MNQ and QQQ, VIX for ES, MES, SPY and SPX, GVZ for gold and OVX for crude. Any other symbol needs an index picked or a manual IV. The index is read from its previous daily close, so walls never move after the session starts.

## What you see

- One line per wall with a short label and price, and a toggle for each multiple.
- The anchor line, labelled open or close.
- Optional faint shading between the anchor and the walls.
- A small panel with the IV index and level, the expected move in points and percent, and the anchor.
- Recent days stay on the chart (1 to 10 days, 3 by default) and older ones are removed.

## Settings

- IV index, manual IV, horizon in days, anchor, scalar and wall multiples.
- Labels, prices, labels on past days, extend right and text size.
- Wall style and width, colors for upper walls, lower walls and the anchor, and shade transparency.
- Panel position and size.

## Notes

- Intraday charts only.
- It works on every TradingView plan, including Essential.
- If the IV index is unavailable, no walls are drawn and the panel says why.
- This is a free script and nothing here is financial advice. No backtest or hold rate is claimed.
