# Auction Balance Model+

> Original Pine Script v6 indicator by **arleay** (X: [@arleaynt](https://x.com/arleaynt)).
> Archived unmodified from [https://stopgettingscammed.vercel.app/indicators/auction-balance-model-plus/](https://stopgettingscammed.vercel.app/indicators/auction-balance-model-plus/).
> Download link: https://stopgettingscammed.vercel.app/scripts/auction-balance-model-plus.pine
> License and copyright: see the notice at the top of the `.pine` file.
> The text below is the indicator description from the source page, copied as published.

**Category:** Market structure

Classifies session value as balance or price discovery, with fades at value edges and pullbacks to broken value.

## How it works

Auction Balance Model+ builds a session value area from either a volume profile or session VWAP. It distinguishes a market rotating in balance from one accepting prices outside value, then looks for a fade at a value edge or a pullback to a broken edge.

The state changes after a configurable number of closes beyond or back inside value. A compact panel reports the current state and whether a setup is waiting.

### Features

- Session profile or VWAP bands as the value reference.
- Value fade, discovery continuation or both setup types.
- Core and Filtered rule presets, with optional trade window and minimum reward-to-risk check.
- Setup and history limits, configurable session start, and optional position sizing labels.

### How to use

Choose the value source and session start, then let value form before reading the state. In balance, watch the value edges; after price discovery, look for a return to the broken edge.

### Important details

Profile values are approximated from chart bars and update at the selected interval. The setup labels are not a strategy report, and the Filtered preset adds gates beyond the basic value-touch read.
