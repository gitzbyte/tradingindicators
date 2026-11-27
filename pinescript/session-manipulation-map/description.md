# Session Manipulation Map+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Listed at [https://stopgettingscammed.vercel.app/indicators/session-manipulation-map/](https://stopgettingscammed.vercel.app/indicators/session-manipulation-map/), which links it to TradingView instead of offering a download.
> The `.pine` file was supplied by the repository owner and is archived unmodified.
> TradingView: https://www.tradingview.com/script/0mv3J9Py-Session-Manipulation-Map/
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Session

Projects session levels from the open and shows average manipulation and distribution timing.

## How it works

Session Manipulation Map+ measures past movement for each selected session. It plots average manipulation and distribution distances from the session open, plus vertical guides for the average time those phases reached their extremes.

Each session is calculated separately. The small table identifies the session and the amount of history used for its average.

### Features

- Multiple configurable session windows with New York-time defaults.
- Session open and four open-based manipulation/distribution levels.
- Average phase timing guides with clock labels.
- Controls for history, line extension, label style and session visibility.

### How to use

Enable only the sessions you want to compare and check the sample count before relying on the averages. Use the levels as historical context for the current session.

### Important details

The values describe the available historical sample; they do not predict how far or how quickly the current session will move.
