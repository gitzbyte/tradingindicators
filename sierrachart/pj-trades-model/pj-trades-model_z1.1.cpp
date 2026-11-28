#include "sierrachart.h"
SCDLLName("PJ Trades Model+ z1.1")

/*
  PJ Trades Model+ (PJT+)  -  Sierra Chart ACSIL port, version z1.1

  Original: "PJT+" (PJTrades Continuation Model+) Pine Script v6 indicator by
            arleay (X: @arleaynt).
  Source:   pinescript/pj-trades-model/pj-trades-model.pine in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.
    z1.1 (2026-11-28)  Fixes the z1.0 build errors on Sierra's remote build
                       server, plus fixes from a full review against the Pine
                       source and the ACSIL headers:
                       - Cast sc.Input[].GetIndex() to int: it returns an
                         unsigned value, so std::max / std::min with an int
                         did not build.
                       - Cast drawing line styles to SubgraphLineStyles,
                         which the current headers require.

  How the port maps the Pine script
    - The `barstate.isconfirmed and chartOk` block runs once per closed bar, in
      order, with persistent state (zones, liquidity pools, liquidity-timeframe
      gaps, sessions, four setups, trades); a full recalculation rebuilds it.
    - Every request.security call (gap timeframes A and B, liquidity timeframe,
      15m / 1h / 4h structure, daily) is rebuilt from the chart's own bars. All
      Pine feeds use [1] or older offsets with lookahead_on, so a higher bar's
      values appear on the first chart bar of the next higher bar; the port
      completes a higher bar exactly there.
    - Pine objects shared by reference (gaps held by setups and trades, trades
      held by the board) are shared pointers here.
    - Trade drawings that Pine creates and edits over time are kept as state on
      each trade and redrawn every update; zone / gap context is redrawn on
      every update like the Pine `barstate.islast` block.

  Differences from the Pine version
    - Higher timeframes: buckets are aligned to UTC multiples of the period
      (TradingView aligns 4H on some symbols to the session start). The first
      higher bars on the chart have no history. The daily feed uses Sierra's
      trading day (chart session times); the first day has no prior day level.
    - SMT: Sierra studies cannot request another symbol. Load the correlated
      index in another chart of the same chartbook and enter its number in
      "SMT comparison chart number" (0 = none, SMT reads "none"). Its bars are
      aggregated to 15m the same way. The Pine "SMT symbol" / Auto pairing is
      replaced by this input. Recalculate the study after reloading that chart.
    - Sessions (input.session) are start / end inputs in hhmm New York time;
      a bar is inside when its start time is in [start, end), all days.
    - Colours with transparency: line and text colours (pending limit at 60%,
      faded gap text) are drawn at full colour; Sierra line and text drawings
      have no alpha. Box fills keep their transparency (gap fill transparency
      input; the derived 90% / 92% fills are fixed like in Pine).
    - Box text (Pine box text) is a separate text drawing at the right edge of
      the box, vertically centred.
    - Tooltips (trade notes, result times) are dropped.
    - The table is one fixed-position monospace text drawing with one text
      colour input (Pine used chart.fg_color and a tinted value column).
    - Pine's black `ink` is a Sierra-only input (default black).
    - Alerts: Pine alertcondition() and alert(fillMsg) become one sc.SetAlert
      with the fill message on the closed bar where a trade fills, only for new
      bars (never on history), when "Enable alerts" is on. If both sides fill
      on one bar only the last message is sent, as Pine's single fillMsg.
    - Contracts use point value = CurrencyValuePerTick / TickSize (Pine
      syminfo.pointvalue); with no tick value set the size is 0.
    - ta.pivothigh / ta.pivotlow (1, 1) on the higher timeframes: the centre bar
      must be strictly higher (lower) than both neighbours. Pine's exact tie
      handling is not documented; owner may want to check equal highs / lows.
    - Requires a time-based chart of 5 minutes or less, below the gap timeframe.
*/

#include <deque>
#include <vector>
#include <string>
#include <memory>
#include <cmath>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <limits>

namespace pjt_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t HOUR = 3600000;
const int64_t MIN_MS = 60000;

inline int64_t FloorDiv(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// One rebuilt higher timeframe (Pine request.security with lookahead_on and [1] offsets)
struct Htf
{
	int64_t ms = 60000;
	int64_t bucket = INT64_MIN;
	int64_t lastClosed = INT64_MIN;
	bool open = false;
	double h = 0, l = 0, c = 0;
	int64_t t = 0;
	std::deque<double> H, L, C;
	std::deque<int64_t> T;
	int count = 0;   // completed bars since start (Pine bar_index on that timeframe + 1)
	// structFeed state (var hA, hB, lA, lB)
	double hA = NA_D, hB = NA_D, lA = NA_D, lB = NA_D;

	void Reset(int64_t m)
	{
		ms = m > 0 ? m : 60000;
		bucket = INT64_MIN; lastClosed = INT64_MIN; open = false;
		h = l = c = 0; t = 0;
		H.clear(); L.clear(); C.clear(); T.clear();
		count = 0;
		hA = hB = lA = lB = NA_D;
	}
	void Complete()
	{
		H.push_back(h); L.push_back(l); C.push_back(c); T.push_back(t);
		if (T.size() > 32) { H.pop_front(); L.pop_front(); C.pop_front(); T.pop_front(); }
		count += 1;
		open = false;
		lastClosed = bucket;
		const int n = (int)T.size();
		if (n >= 3)
		{
			// ta.pivothigh / pivotlow(1, 1) on the bar just completed
			if (H[n - 2] > H[n - 3] && H[n - 2] > H[n - 1]) { hB = hA; hA = H[n - 2]; }
			if (L[n - 2] < L[n - 3] && L[n - 2] < L[n - 1]) { lB = lA; lA = L[n - 2]; }
		}
	}
	// returns true when a higher bar completed on this call
	bool Feed(int64_t time, double BH, double BL, double BC)
	{
		const int64_t b = FloorDiv(time, ms);
		if (b <= lastClosed)
			return false;
		bool done = false;
		if (open && b != bucket) { Complete(); done = true; }
		if (!open)
		{
			bucket = b; open = true; h = BH; l = BL; c = BC; t = b * ms;
		}
		else
		{
			if (BH > h) h = BH;
			if (BL < l) l = BL;
			c = BC;
		}
		return done;
	}
	bool CloseBefore(int64_t b)
	{
		if (open && bucket < b) { Complete(); return true; }
		return false;
	}
	double Hi(int back) const { int n = (int)H.size(); return back < n ? H[n - 1 - back] : NA_D; }
	double Lo(int back) const { int n = (int)L.size(); return back < n ? L[n - 1 - back] : NA_D; }
	double Cl(int back) const { int n = (int)C.size(); return back < n ? C[n - 1 - back] : NA_D; }
	int64_t Tm(int back) const { int n = (int)T.size(); return back < n ? T[n - 1 - back] : NA_T; }
};

// Pine gapFeed(10) read on the chart bar where a higher bar just completed.
// Offsets [1], [2], [3] of the higher series are completed bars 0, 1, 2 back.
struct GapFeed
{
	bool bGap = false, sGap = false, bBrk = false, sBrk = false;
	double bTop = NA_D, bBot = NA_D, sTop = NA_D, sBot = NA_D, hc = NA_D;
	int64_t tm = NA_T, ht = NA_T;
};
static GapFeed ReadGap(const Htf& a)
{
	GapFeed g;
	const double l1 = a.Lo(0), h1 = a.Hi(0), h3 = a.Hi(2), l3 = a.Lo(2), h2 = a.Hi(1), l2 = a.Lo(1);
	g.bGap = !naD(l1) && !naD(h3) && l1 > h3;
	g.bTop = l1; g.bBot = h3;
	g.sGap = !naD(h1) && !naD(l3) && h1 < l3;
	g.sTop = l3; g.sBot = h1;
	// hi[3] / lo[3] = ta.highest / ta.lowest(10) on the bar 3 back (needs 10 bars there)
	double hi3 = NA_D, lo3 = NA_D;
	const int n = (int)a.H.size();
	if (a.count >= 12 && n >= 12)
	{
		hi3 = a.H[n - 3]; lo3 = a.L[n - 3];
		for (int k = n - 12; k <= n - 3; ++k)
		{
			if (a.H[k] > hi3) hi3 = a.H[k];
			if (a.L[k] < lo3) lo3 = a.L[k];
		}
	}
	g.bBrk = !naD(h2) && !naD(hi3) && h2 > hi3;
	g.sBrk = !naD(l2) && !naD(lo3) && l2 < lo3;
	g.hc = a.Cl(0);
	g.tm = a.Tm(1);
	g.ht = a.Tm(0);
	return g;
}

static int StructRead(double h1, double h2, double l1, double l2)
{
	if (naD(h1) || naD(h2) || naD(l1) || naD(l2)) return 0;
	return h1 < h2 && l1 < l2 ? -1 : h1 > h2 && l1 > l2 ? 1 : 0;
}

struct Zn
{
	int ver = 0, dir = 0;
	double top = NA_D, bot = NA_D, mid = NA_D;
	int64_t t = NA_T, armT = NA_T;
	bool brk = false, afterInv = false, dead = false, used = false;
};
typedef std::shared_ptr<Zn> ZnP;

struct Ltf { double top = NA_D, bot = NA_D, mid = NA_D; int64_t t = NA_T; bool done = false; };
typedef std::shared_ptr<Ltf> LtfP;

struct Pool { std::string name; double p; int side; int64_t t; bool swept; };
struct Dg { int dir; double top; double bot; bool dead; };
struct Sess { std::string name; bool on = false; double hi = NA_D, lo = NA_D; int64_t born = NA_T; };

struct Stp
{
	int ver = 0, dir = 0;
	ZnP zone;
	int stage = 0;
	double ext = NA_D, legP = NA_D;
	int64_t legT = NA_T, tapT = NA_T;
	bool rej = false;
	int entries = 0;
	int64_t stopT = NA_T;
	std::deque<LtfP> gaps;
	std::string note = "-";
};

struct Trade
{
	int dir = 0;
	int state = 2;
	double entry = NA_D, stop = NA_D, stop0 = NA_D, tp = NA_D;
	std::string tpName;
	bool beDone = false;
	int64_t t0 = NA_T, t1 = NA_T, endT = NA_T, eodAt = NA_T;
	int qty = 0;
	double riskUsd = 0;
	std::string result;
	int setup = 0;   // index into the four setups
	ZnP zone;
	LtfP gap;
	bool hidden = false;
	// drawing state (Pine Bag and its edits)
	bool bagClean = false;     // bag.clean() was called
	bool entryDashed = false;  // pending limit look, until filled
	bool entryGrey = false;    // stopped (not deleted)
	bool sideTags = true;      // SL / TP labels still exist
};
typedef std::shared_ptr<Trade> TradeP;

struct Zs { int64_t lastHT = NA_T, invBull = NA_T, invBear = NA_T; };

struct Board
{
	std::string blocked = "-";
	TradeP last;
	int replaced = 0;
	bool lf = false, sf = false;
	std::string msg;
};

struct State
{
	std::deque<ZnP> zones;
	std::deque<Pool> pools;
	std::deque<Dg> dgaps;
	std::vector<TradeP> trades;
	Sess sessions[3];
	Stp allS[4];
	Zs zsA, zsB;
	Board st;
	int64_t lastDT = NA_T, lastPvT = NA_T, lastDay = NA_T;
	int lastDone = -1;
	Htf gA, gB, gLiq, s15, s60, s240, c15;
	// daily feed
	int curDay = INT_MIN; double dH = NA_D, dL = NA_D;
	double dayH = NA_D, dayL = NA_D; int64_t dayT = NA_T;
	// comparison chart reading position
	int cmpIdx = 0;

	void Reset(int64_t msA, int64_t msB, int64_t msLiq)
	{
		zones.clear(); pools.clear(); dgaps.clear(); trades.clear();
		sessions[0] = Sess(); sessions[0].name = "ASIA";
		sessions[1] = Sess(); sessions[1].name = "LDN";
		sessions[2] = Sess(); sessions[2].name = "NY AM";
		// barstate.isfirst: AS, AL, BS, BL
		const int vers[4] = { 0, 0, 1, 1 };
		const int dirs[4] = { -1, 1, -1, 1 };
		for (int k = 0; k < 4; ++k) { allS[k] = Stp(); allS[k].ver = vers[k]; allS[k].dir = dirs[k]; }
		zsA = Zs(); zsB = Zs();
		st = Board();
		lastDT = lastPvT = lastDay = NA_T;
		lastDone = -1;
		gA.Reset(msA); gB.Reset(msB); gLiq.Reset(msLiq);
		s15.Reset(15 * MIN_MS); s60.Reset(60 * MIN_MS); s240.Reset(240 * MIN_MS); c15.Reset(15 * MIN_MS);
		curDay = INT_MIN; dH = dL = dayH = dayL = NA_D; dayT = NA_T;
		cmpIdx = 0;
	}
};

struct Inputs
{
	bool runA, runB, both, filtered;
	int dirMode, biasMode, smtMode;
	std::string tfA, tfB;
	int64_t gapMsA, gapMsB, zoneMs;
	bool chartOkA, chartOkB;
	bool inversionClose; int bufTicks; double minR, fallR; bool useBE; double beAtR; bool reEntry; int maxEntries;
	bool eodExit; int pendMin; double riskPerTrade; bool showSizing;
	std::string liqName; bool useDay, useSess;
	int pastSetups; bool delStopped;
	double tick, pv;
	int64_t barMs;
};

// "#.##" style (Pine str.tostring with optional decimals)
static std::string FmtTrim(double v, int dec)
{
	char buf[48];
	snprintf(buf, sizeof(buf), "%.*f", dec, v);
	std::string s = buf;
	if (s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s;
}
// "#,##0"
static std::string FmtThousands(double v)
{
	long long n = std::llround(v);
	bool neg = n < 0;
	unsigned long long u = neg ? (unsigned long long)(-n) : (unsigned long long)n;
	std::string d = std::to_string(u);
	std::string out;
	int cnt = 0;
	for (int k = (int)d.size() - 1; k >= 0; --k)
	{
		out.insert(out.begin(), d[k]);
		if (++cnt % 3 == 0 && k > 0) out.insert(out.begin(), ',');
	}
	return neg ? "-" + out : out;
}

static const char* Word(int d) { return d == 1 ? "bullish" : d == -1 ? "bearish" : "none"; }
static const char* SideTag(int d) { return d == 1 ? "PJ+" : "PJ-"; }

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

// Pine eodTs(at): 16:00 New York of the day of `at`, or the next day if already past
static int64_t EodTs(SCStudyInterfaceRef sc, int64_t at)
{
	SCDateTime chartDT = sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(at), TIMEZONE_UTC);
	SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(chartDT, TIMEZONE_NEW_YORK);
	SCDateTime ny16((double)ny.GetDate() + 16.0 / 24.0);
	SCDateTime chart16 = sc.ConvertDateTimeToChartTimeZone(ny16, TIMEZONE_NEW_YORK);
	int64_t ts = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(chart16, TIMEZONE_UTC));
	return ts <= at ? ts + 24 * HOUR : ts;
}

// ---------- model functions (mirror the Pine functions) ----------

struct Ctx
{
	State& S;
	const Inputs& in;
	int bias;
	int smtDir;
	// current chart bar
	int i; int64_t time, timeClose; double O, H, L, C;
	double H2, L2; int64_t time2; bool has2;
	SCStudyInterfaceRef sc;
};

static std::string GapNameOf(const Inputs& in, int v) { return (v == 0 ? in.tfA : in.tfB) + "m"; }
static bool NeedCE(const Inputs& in, int v) { return v == 1 || in.filtered; }
static bool NeedBreak(const Inputs& in, int v) { return v == 1 || in.filtered; }
static bool NeedInv(const Inputs& in, int v) { return v == 0 && in.filtered; }
static std::string TagOf(const State& S, const Inputs& in, const Trade& t)
{
	return std::string(SideTag(t.dir)) + (in.both ? " " + GapNameOf(in, S.allS[t.setup].ver) : "");
}

static bool DirAllowed(const Ctx& x, int d)
{
	bool dm = x.in.dirMode == 0 || (x.in.dirMode == 1 && d == 1) || (x.in.dirMode == 2 && d == -1);
	bool bm = x.bias == d;
	bool sm = x.in.smtMode != 2 || x.smtDir == d;
	return dm && bm && sm;
}

static void PickTarget(const Ctx& x, int d, double entry, double risk, double& best, std::string& nm)
{
	best = NA_D;
	nm = "Fallback " + FmtTrim(x.in.fallR, 1) + "R";
	double bestDist = NA_D;
	for (int k = (int)x.S.pools.size() - 1; k >= 0; --k)
	{
		const Pool& pl = x.S.pools[k];
		if (!pl.swept && pl.side == d && !naD(pl.p) && (pl.p - entry) * d > 0)
		{
			double dist = (pl.p - entry) * d;
			if (dist >= x.in.minR * risk && (naD(bestDist) || dist < bestDist)) { bestDist = dist; best = pl.p; nm = pl.name; }
		}
	}
	for (int k = (int)x.S.dgaps.size() - 1; k >= 0; --k)
	{
		const Dg& g = x.S.dgaps[k];
		if (!g.dead && g.dir == -d)
		{
			double gp = d == 1 ? g.bot : g.top;
			double dist2 = (gp - entry) * d;
			if (dist2 >= x.in.minR * risk && (naD(bestDist) || dist2 < bestDist)) { bestDist = dist2; best = gp; nm = x.in.liqName + " FVG"; }
		}
	}
	if (naD(best))
		best = entry + d * x.in.fallR * risk;
}

static void ProcGap(Ctx& x, int v, Zs& zs, const GapFeed& g)
{
	if (naT(g.ht) || (!naT(zs.lastHT) && g.ht == zs.lastHT))
		return;
	zs.lastHT = g.ht;
	for (ZnP& z : x.S.zones)
	{
		if (z->ver == v && !z->dead)
		{
			if (z->dir == 1 ? g.hc < z->bot : g.hc > z->top)
			{
				z->dead = true;
				if (z->dir == 1) zs.invBull = g.ht; else zs.invBear = g.ht;
			}
		}
	}
	const int64_t gms = v == 0 ? x.in.gapMsA : x.in.gapMsB;
	auto mk = [&](int dir, double top, double bot, bool brk, bool afterInv) {
		ZnP z = std::make_shared<Zn>();
		z->ver = v; z->dir = dir; z->top = top; z->bot = bot; z->mid = (top + bot) / 2;
		z->t = g.tm; z->armT = x.time; z->brk = brk; z->afterInv = afterInv;
		x.S.zones.push_back(z);
	};
	if (g.bGap) mk(1, g.bTop, g.bBot, g.bBrk, !naT(zs.invBear) && g.ht - zs.invBear <= 3 * gms);
	if (g.sGap) mk(-1, g.sTop, g.sBot, g.sBrk, !naT(zs.invBull) && g.ht - zs.invBull <= 3 * gms);
	while (x.S.zones.size() > 60) x.S.zones.pop_front();
}

static bool ZoneActive(const State& S, const Zn& z)
{
	bool a = false;
	for (const Stp& q : S.allS)
		if (q.stage >= 1 && q.zone && q.zone->t == z.t && q.zone->dir == z.dir && q.zone->ver == z.ver)
			a = true;
	return a;
}

static void Prune(State& S, const Inputs& in)
{
	int kept = 0;
	for (int k = (int)S.trades.size() - 1; k >= 0; --k)
	{
		Trade& t = *S.trades[k];
		if (t.state == 3)
		{
			if (t.hidden || t.result == "cancelled" || kept >= in.pastSetups)
			{
				t.bagClean = true;
				S.trades.erase(S.trades.begin() + k);
			}
			else
				kept += 1;
		}
	}
}

static void Finish(Ctx& x, Trade& t, const std::string& how, double exitPx)
{
	bool dropIt = how == "SL" && x.in.delStopped;
	t.state = 3;
	t.endT = x.timeClose;
	double pts = std::fabs(t.entry - t.stop0);
	double r = pts > 0 ? (exitPx - t.entry) * t.dir / pts : 0.0;
	t.result = how + " " + (r >= 0 ? "+" : "") + FmtTrim(r, 2) + "R";
	if (dropIt)
	{
		t.hidden = true;
		t.bagClean = true;
	}
	else
	{
		t.sideTags = false;   // label.delete(slTag / tpTag)
		if (how == "SL")
			t.entryGrey = true;
	}
	Stp& s = x.S.allS[t.setup];
	if (how == "SL" && x.in.reEntry && s.entries < x.in.maxEntries && !s.zone->dead)
	{
		s.stage = 2;
		s.stopT = x.timeClose;
		s.ext = t.dir == -1 ? x.H : x.L;
		s.rej = true;
		s.gaps.clear();
		s.note = "re-armed after a stop";
	}
	else
	{
		s.stage = 0;
		s.gaps.clear();
		s.note = "-";
	}
}

static bool OpenTrade(Ctx& x, int si, const LtfP& g)
{
	Stp& s = x.S.allS[si];
	const int d = s.dir;
	double entry = x.in.inversionClose ? x.C : g->mid;
	double stopP = d == -1 ? s.ext + x.in.bufTicks * x.in.tick : s.ext - x.in.bufTicks * x.in.tick;
	double risk = std::fabs(entry - stopP);
	bool okSide = (stopP - entry) * d < 0;
	if (risk <= 0 || !okSide)
	{
		x.S.st.blocked = std::string(SideTag(d)) + " flip, stop on the wrong side of entry";
		g->done = true;
		return false;
	}
	double tp; std::string tpName;
	PickTarget(x, d, entry, risk, tp, tpName);
	TradeP tp_ = std::make_shared<Trade>();
	Trade& t = *tp_;
	t.dir = d;
	t.state = x.in.inversionClose ? 2 : 1;
	t.entry = entry; t.stop = stopP; t.stop0 = stopP;
	t.tp = tp; t.tpName = tpName;
	t.t0 = x.timeClose; t.t1 = x.timeClose;
	t.eodAt = EodTs(x.sc, x.timeClose);
	const double perContract = risk * x.in.pv;
	t.qty = perContract > 0 ? (int)std::floor(x.in.riskPerTrade / perContract) : 0;
	t.riskUsd = t.qty * risk * x.in.pv;
	t.setup = si;
	t.zone = s.zone;
	t.gap = g;
	t.entryDashed = t.state == 1;   // drawTrade: pending look
	x.S.trades.push_back(tp_);
	x.S.st.last = tp_;
	x.S.st.blocked = "-";
	s.stage = 3;
	s.entries = s.entries + (t.state == 2 ? 1 : 0);
	g->done = true;
	if (t.state == 2)
	{
		if (d == 1) x.S.st.lf = true; else x.S.st.sf = true;
		x.S.st.msg = std::string("PJT+ ") + (d == 1 ? "long " : "short ") + x.sc.Symbol.GetChars() + " @ "
			+ x.sc.FormatGraphValue(entry, x.sc.BaseGraphValueFormat).GetChars() + " SL "
			+ x.sc.FormatGraphValue(stopP, x.sc.BaseGraphValueFormat).GetChars() + " TP "
			+ x.sc.FormatGraphValue(tp, x.sc.BaseGraphValueFormat).GetChars();
	}
	Prune(x.S, x.in);
	return true;
}

static void RunSetup(Ctx& x, int si)
{
	Stp& s = x.S.allS[si];
	const int d = s.dir;
	if (s.stage == 0 || s.stage == 1)
	{
		bool found = false;
		for (int k = (int)x.S.zones.size() - 1; k >= 0 && !found; --k)
		{
			ZnP z = x.S.zones[k];
			if (z->ver == s.ver && z->dir == d && !z->dead && !z->used && (s.stage == 0 || z->armT > s.zone->armT)
				&& x.time - z->armT <= x.in.zoneMs && (!NeedBreak(x.in, s.ver) || z->brk) && (!NeedInv(x.in, s.ver) || z->afterInv) && DirAllowed(x, d))
			{
				if (s.stage == 1)
					x.S.st.replaced += 1;
				s.zone = z;
				z->used = true;
				s.stage = 1;
				s.legP = d == -1 ? x.L : x.H;
				s.legT = x.time;
				s.rej = false;
				s.entries = 0;
				s.stopT = NA_T;
				s.gaps.clear();
				s.note = "waiting for a tap";
				found = true;
			}
		}
	}
	if (s.stage >= 1 && s.stage <= 2)
	{
		Zn& z2 = *s.zone;
		if (d == -1 ? x.L < s.legP : x.H > s.legP)
		{
			s.legP = d == -1 ? x.L : x.H;
			s.legT = x.time;
		}
		bool gone = (d == -1 ? x.C > z2.top : x.C < z2.bot) || x.time - z2.armT > x.in.zoneMs || !DirAllowed(x, d);
		if (gone)
		{
			z2.dead = true;
			s.stage = 0;
			s.gaps.clear();
			s.note = "-";
		}
		else if (s.stage == 1)
		{
			double tapLvl = NeedCE(x.in, s.ver) ? z2.mid : (d == -1 ? z2.bot : z2.top);
			if (d == -1 ? x.H >= tapLvl : x.L <= tapLvl)
			{
				s.stage = 2;
				s.tapT = x.time;
				s.ext = d == -1 ? x.H : x.L;
				s.rej = !NeedCE(x.in, s.ver);
				s.note = NeedCE(x.in, s.ver) ? "tapped the midpoint, waiting for a rejection" : "tapped the gap";
			}
		}
		else
		{
			s.ext = d == -1 ? (std::max)(s.ext, x.H) : (std::min)(s.ext, x.L);
			if (!s.rej && (d == -1 ? x.C < z2.mid : x.C > z2.mid))
			{
				s.rej = true;
				s.note = "rejected, waiting for a gap to flip";
			}
			bool newGap = x.has2 && (d == -1 ? x.L > x.H2 : x.H < x.L2);
			if (newGap && x.time2 >= s.legT)
			{
				LtfP g = std::make_shared<Ltf>();
				g->top = d == -1 ? x.L : x.L2;
				g->bot = d == -1 ? x.H2 : x.H;
				g->mid = (g->top + g->bot) / 2;
				g->t = x.time2;
				s.gaps.push_back(g);
				while (s.gaps.size() > 6) s.gaps.pop_front();
			}
			if (s.rej && s.stage == 2)
			{
				bool fired = false;
				for (int k = (int)s.gaps.size() - 1; k >= 0 && !fired; --k)
				{
					LtfP g2 = s.gaps[k];
					if (!g2->done && (d == -1 ? x.C < g2->bot : x.C > g2->top) && g2->t >= s.legT && g2->t >= (naT(s.stopT) ? 0 : s.stopT))
						fired = OpenTrade(x, si, g2);
				}
			}
		}
	}
}

static void Manage(Ctx& x, Trade& t)
{
	const int d = t.dir;
	if (t.state == 1)
	{
		bool stopHit = d == -1 ? x.H >= t.stop : x.L <= t.stop;
		if ((d == -1 ? x.H >= t.entry : x.L <= t.entry) && x.time >= t.t0)
		{
			t.state = 2;
			t.t1 = x.time;
			x.S.allS[t.setup].entries += 1;
			t.entryDashed = false;   // line.set_style solid, set_text without LIMIT, side colour
			if (d == 1) x.S.st.lf = true; else x.S.st.sf = true;
			x.S.st.msg = std::string("PJT+ ") + (d == 1 ? "long " : "short ") + x.sc.Symbol.GetChars() + " @ "
				+ x.sc.FormatGraphValue(t.entry, x.sc.BaseGraphValueFormat).GetChars() + " SL "
				+ x.sc.FormatGraphValue(t.stop0, x.sc.BaseGraphValueFormat).GetChars() + " TP "
				+ x.sc.FormatGraphValue(t.tp, x.sc.BaseGraphValueFormat).GetChars();
		}
		else if (stopHit || x.timeClose - t.t0 >= (int64_t)x.in.pendMin * MIN_MS)
		{
			t.state = 3;
			t.result = "cancelled";
			t.bagClean = true;
			Stp& s = x.S.allS[t.setup];
			s.stage = 2;
			s.gaps.clear();
			s.note = "limit cancelled";
		}
	}
	else if (t.state == 2 && x.time >= t.t1)
	{
		bool slHit = d == -1 ? x.H >= t.stop : x.L <= t.stop;
		bool tpHit = d == -1 ? x.L <= t.tp : x.H >= t.tp;
		double risk = std::fabs(t.entry - t.stop0);
		if (slHit)
			Finish(x, t, t.beDone ? "BE" : "SL", t.stop);
		else if (tpHit)
			Finish(x, t, "TP", t.tp);
		else if (x.in.eodExit && x.timeClose >= t.eodAt)
			Finish(x, t, "EOD", x.C);
		else if (x.in.useBE && !t.beDone && (d == -1 ? x.L <= t.entry - x.in.beAtR * risk : x.H >= t.entry + x.in.beAtR * risk))
		{
			t.beDone = true;
			t.stop = t.entry;
		}
	}
}

// feed the comparison chart's bars that belong to 15m buckets before `curBucket`
static void AdvanceCmp(SCStudyInterfaceRef sc, Htf& A, int& idx, SCGraphData& G, SCDateTimeArray& DT, int size, int64_t curBucket)
{
	if (idx > size || idx < 0) idx = 0;
	while (idx < size)
	{
		const int64_t t = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(DT[idx], TIMEZONE_UTC));
		if (FloorDiv(t, A.ms) >= curBucket) break;
		A.Feed(t, G[SC_HIGH][idx], G[SC_LOW][idx], G[SC_LAST][idx]);
		++idx;
	}
	A.CloseBefore(curBucket);
}

// ---------- drawing collection ----------
struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string txt; COLORREF c; int size; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; std::string txt; COLORREF txtC; int txtSize; };

} // namespace pjt_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_MODE = 0, IN_PRESET, IN_DIR, IN_BIAS, IN_GAP_TF, IN_SMT, IN_SMT_CHART, IN_ZONE_HOURS,
	IN_ENTRY, IN_BUF, IN_MIN_R, IN_FALL_R, IN_USE_BE, IN_BE_AT_R, IN_RE_ENTRY, IN_MAX_ENTRIES, IN_EOD, IN_PEND_MIN, IN_RISK, IN_SIZING,
	IN_LIQ_TF, IN_USE_DAY, IN_USE_SESS, IN_ASIA_S, IN_ASIA_E, IN_LDN_S, IN_LDN_E, IN_AM_S, IN_AM_E,
	IN_VIEW, IN_SHOW_PENDING, IN_SHOW_PRICES, IN_SHOW_LABELS, IN_SHORT_TAG, IN_IFVG_TEXT, IN_PAST, IN_DEL_STOPPED, IN_TEXT_SIZE, IN_TABLE, IN_TABLE_POS,
	IN_LONG_COL, IN_SHORT_COL, IN_BE_COL, IN_ZONE_FILL, IN_ZONE_TRANSP, IN_ZONE_TEXT, IN_INK, IN_PANEL_COLOR,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 300, max_labels_count = 300, max_boxes_count = 120
const int MAX_LINES = 300;
const int MAX_LABELS = 300;
const int MAX_BOXES = 120;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_BOXTEXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_BOXTEXT + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 23;

SCSFExport scsf_PJTradesModelPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace pjt_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxText = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "PJ Trades Model+ z1.1";
		sc.StudyDescription = "Port of PJT+ / PJTrades Continuation Model+ (Pine v6) by arleay (@arleaynt). Higher-timeframe gap, tap, lower-timeframe gap flip entry with stop and liquidity target.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_MODE].Name = "01 Version";
		sc.Input[IN_MODE].SetCustomInputStrings("Internal to external;Breakout continuation;Both");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_PRESET].Name = "01 Rules";
		sc.Input[IN_PRESET].SetCustomInputStrings("Core;Filtered");
		sc.Input[IN_PRESET].SetCustomInputIndex(0);
		sc.Input[IN_DIR].Name = "01 Direction";
		sc.Input[IN_DIR].SetCustomInputStrings("Both;Long;Short");
		sc.Input[IN_DIR].SetCustomInputIndex(0);
		sc.Input[IN_BIAS].Name = "01 Bias";
		sc.Input[IN_BIAS].SetCustomInputStrings("Auto;Long;Short");
		sc.Input[IN_BIAS].SetCustomInputIndex(0);
		sc.Input[IN_GAP_TF].Name = "01 Gap timeframe";
		sc.Input[IN_GAP_TF].SetCustomInputStrings("Auto;3;5;15");
		sc.Input[IN_GAP_TF].SetCustomInputIndex(0);
		sc.Input[IN_SMT].Name = "01 SMT";
		sc.Input[IN_SMT].SetCustomInputStrings("Off;Prefer;Require");
		sc.Input[IN_SMT].SetCustomInputIndex(0);
		sc.Input[IN_SMT_CHART].Name = "01 SMT comparison chart number (0 = none, Sierra)";
		sc.Input[IN_SMT_CHART].SetInt(0); sc.Input[IN_SMT_CHART].SetIntLimits(0, 10000);
		sc.Input[IN_ZONE_HOURS].Name = "01 Gap expires (hours)";
		sc.Input[IN_ZONE_HOURS].SetFloat(8); sc.Input[IN_ZONE_HOURS].SetFloatLimits(1, 10000);

		sc.Input[IN_ENTRY].Name = "02 Entry";
		sc.Input[IN_ENTRY].SetCustomInputStrings("Inversion close;Gap retest");
		sc.Input[IN_ENTRY].SetCustomInputIndex(0);
		sc.Input[IN_BUF].Name = "02 Stop buffer (ticks)";
		sc.Input[IN_BUF].SetInt(2); sc.Input[IN_BUF].SetIntLimits(0, 50);
		sc.Input[IN_MIN_R].Name = "02 Min target (R)";
		sc.Input[IN_MIN_R].SetFloat(1.5); sc.Input[IN_MIN_R].SetFloatLimits(0.5, 1000);
		sc.Input[IN_FALL_R].Name = "02 Fallback target (R)";
		sc.Input[IN_FALL_R].SetFloat(2.5); sc.Input[IN_FALL_R].SetFloatLimits(1, 1000);
		sc.Input[IN_USE_BE].Name = "02 Stop to entry";
		sc.Input[IN_USE_BE].SetYesNo(1);
		sc.Input[IN_BE_AT_R].Name = "02 Stop to entry at (R)";
		sc.Input[IN_BE_AT_R].SetFloat(0.7); sc.Input[IN_BE_AT_R].SetFloatLimits(0.1, 1000);
		sc.Input[IN_RE_ENTRY].Name = "02 Re-enter after a stop";
		sc.Input[IN_RE_ENTRY].SetYesNo(1);
		sc.Input[IN_MAX_ENTRIES].Name = "02 Entries per gap";
		sc.Input[IN_MAX_ENTRIES].SetInt(2); sc.Input[IN_MAX_ENTRIES].SetIntLimits(1, 4);
		sc.Input[IN_EOD].Name = "02 Exit at 16:00";
		sc.Input[IN_EOD].SetYesNo(1);
		sc.Input[IN_PEND_MIN].Name = "02 Limit expires (minutes)";
		sc.Input[IN_PEND_MIN].SetInt(60); sc.Input[IN_PEND_MIN].SetIntLimits(5, 240);
		sc.Input[IN_RISK].Name = "02 Risk per trade $";
		sc.Input[IN_RISK].SetFloat(300); sc.Input[IN_RISK].SetFloatLimits(1, 100000000);
		sc.Input[IN_SIZING].Name = "02 Sizing on entry label";
		sc.Input[IN_SIZING].SetYesNo(0);

		sc.Input[IN_LIQ_TF].Name = "03 Liquidity timeframe (min)";
		sc.Input[IN_LIQ_TF].SetCustomInputStrings("15;60;240");
		sc.Input[IN_LIQ_TF].SetCustomInputIndex(1);
		sc.Input[IN_USE_DAY].Name = "03 Prior day high and low";
		sc.Input[IN_USE_DAY].SetYesNo(1);
		sc.Input[IN_USE_SESS].Name = "03 Asia, London and NY AM";
		sc.Input[IN_USE_SESS].SetYesNo(1);
		sc.Input[IN_ASIA_S].Name = "03 Asia start (hhmm NY)";
		sc.Input[IN_ASIA_S].SetInt(2000); sc.Input[IN_ASIA_S].SetIntLimits(0, 2359);
		sc.Input[IN_ASIA_E].Name = "03 Asia end (hhmm NY)";
		sc.Input[IN_ASIA_E].SetInt(0); sc.Input[IN_ASIA_E].SetIntLimits(0, 2359);
		sc.Input[IN_LDN_S].Name = "03 London start (hhmm NY)";
		sc.Input[IN_LDN_S].SetInt(200); sc.Input[IN_LDN_S].SetIntLimits(0, 2359);
		sc.Input[IN_LDN_E].Name = "03 London end (hhmm NY)";
		sc.Input[IN_LDN_E].SetInt(500); sc.Input[IN_LDN_E].SetIntLimits(0, 2359);
		sc.Input[IN_AM_S].Name = "03 NY AM start (hhmm NY)";
		sc.Input[IN_AM_S].SetInt(930); sc.Input[IN_AM_S].SetIntLimits(0, 2359);
		sc.Input[IN_AM_E].Name = "03 NY AM end (hhmm NY)";
		sc.Input[IN_AM_E].SetInt(1100); sc.Input[IN_AM_E].SetIntLimits(0, 2359);

		sc.Input[IN_VIEW].Name = "04 View";
		sc.Input[IN_VIEW].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_VIEW].SetCustomInputIndex(0);
		sc.Input[IN_SHOW_PENDING].Name = "04 Pending preview";
		sc.Input[IN_SHOW_PENDING].SetYesNo(0);
		sc.Input[IN_SHOW_PRICES].Name = "04 Prices";
		sc.Input[IN_SHOW_PRICES].SetYesNo(1);
		sc.Input[IN_SHOW_LABELS].Name = "04 Labels";
		sc.Input[IN_SHOW_LABELS].SetYesNo(1);
		sc.Input[IN_SHORT_TAG].Name = "04 Short gap tag";
		sc.Input[IN_SHORT_TAG].SetYesNo(1);
		sc.Input[IN_IFVG_TEXT].Name = "04 Text on the IFVG box";
		sc.Input[IN_IFVG_TEXT].SetYesNo(0);
		sc.Input[IN_PAST].Name = "04 Past setups shown";
		sc.Input[IN_PAST].SetInt(3); sc.Input[IN_PAST].SetIntLimits(0, 20);
		sc.Input[IN_DEL_STOPPED].Name = "04 Delete stopped setups";
		sc.Input[IN_DEL_STOPPED].SetYesNo(1);
		sc.Input[IN_TEXT_SIZE].Name = "04 Text";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_TABLE].Name = "04 Table";
		sc.Input[IN_TABLE].SetYesNo(0);
		sc.Input[IN_TABLE_POS].Name = "04 Table position";
		sc.Input[IN_TABLE_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_TABLE_POS].SetCustomInputIndex(0);

		sc.Input[IN_LONG_COL].Name = "05 Long";
		sc.Input[IN_LONG_COL].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_SHORT_COL].Name = "05 Short";
		sc.Input[IN_SHORT_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_BE_COL].Name = "05 BE";
		sc.Input[IN_BE_COL].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_ZONE_FILL].Name = "05 Gap";
		sc.Input[IN_ZONE_FILL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_ZONE_TRANSP].Name = "05 Gap transparency (0-100)";
		sc.Input[IN_ZONE_TRANSP].SetInt(86); sc.Input[IN_ZONE_TRANSP].SetIntLimits(0, 100);
		sc.Input[IN_ZONE_TEXT].Name = "05 Gap text";
		sc.Input[IN_ZONE_TEXT].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_INK].Name = "05 Ink (Pine constant black, Sierra only)";
		sc.Input[IN_INK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_PANEL_COLOR].Name = "05 Table text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0xB2, 0xB5, 0xBE));

		sc.Input[IN_ALERTS].Name = "06 Enable alerts (Sierra only)";
		sc.Input[IN_ALERTS].SetYesNo(0);
		return;
	}

	if (sc.LastCallToFunction)
	{
		if (r_State != nullptr)
		{
			delete static_cast<State*>(r_State);
			r_State = nullptr;
		}
		return;
	}

	// ---- inputs read once ----
	Inputs in;
	const int mode = (int)sc.Input[IN_MODE].GetIndex();
	in.runA = mode != 1;
	in.runB = mode != 0;
	in.both = in.runA && in.runB;
	in.filtered = (int)sc.Input[IN_PRESET].GetIndex() == 1;
	in.dirMode = (int)sc.Input[IN_DIR].GetIndex();
	in.biasMode = (int)sc.Input[IN_BIAS].GetIndex();
	const int gapTfIdx = (int)sc.Input[IN_GAP_TF].GetIndex();
	static const char* GAP_TF_TXT[] = { "Auto", "3", "5", "15" };
	const std::string gapTfIn = GAP_TF_TXT[(std::min)(3, (std::max)(0, gapTfIdx))];
	in.smtMode = (int)sc.Input[IN_SMT].GetIndex();
	const int smtChart = sc.Input[IN_SMT_CHART].GetInt();
	const double zoneHours = sc.Input[IN_ZONE_HOURS].GetFloat();
	in.inversionClose = (int)sc.Input[IN_ENTRY].GetIndex() == 0;
	in.bufTicks = sc.Input[IN_BUF].GetInt();
	in.minR = sc.Input[IN_MIN_R].GetFloat();
	in.fallR = sc.Input[IN_FALL_R].GetFloat();
	in.useBE = sc.Input[IN_USE_BE].GetYesNo() != 0;
	in.beAtR = sc.Input[IN_BE_AT_R].GetFloat();
	in.reEntry = sc.Input[IN_RE_ENTRY].GetYesNo() != 0;
	in.maxEntries = sc.Input[IN_MAX_ENTRIES].GetInt();
	in.eodExit = sc.Input[IN_EOD].GetYesNo() != 0;
	in.pendMin = sc.Input[IN_PEND_MIN].GetInt();
	in.riskPerTrade = sc.Input[IN_RISK].GetFloat();
	in.showSizing = sc.Input[IN_SIZING].GetYesNo() != 0;
	static const int LIQ_TF[] = { 15, 60, 240 };
	const int liqTf = LIQ_TF[(std::min)(2, (std::max)(0, (int)sc.Input[IN_LIQ_TF].GetIndex()))];
	in.useDay = sc.Input[IN_USE_DAY].GetYesNo() != 0;
	in.useSess = sc.Input[IN_USE_SESS].GetYesNo() != 0;
	auto hhmm = [&](int idx) -> int { int v = sc.Input[idx].GetInt(); return (v / 100) * 60 + (v % 100); };
	const int sessS[3] = { hhmm(IN_ASIA_S), hhmm(IN_LDN_S), hhmm(IN_AM_S) };
	const int sessE[3] = { hhmm(IN_ASIA_E), hhmm(IN_LDN_E), hhmm(IN_AM_E) };
	const bool fullView = (int)sc.Input[IN_VIEW].GetIndex() == 1;
	const bool showPending = sc.Input[IN_SHOW_PENDING].GetYesNo() != 0;
	const bool showPrices = sc.Input[IN_SHOW_PRICES].GetYesNo() != 0;
	const bool showLabels = sc.Input[IN_SHOW_LABELS].GetYesNo() != 0;
	const bool shortTag = sc.Input[IN_SHORT_TAG].GetYesNo() != 0;
	const bool ifvgText = sc.Input[IN_IFVG_TEXT].GetYesNo() != 0;
	in.pastSetups = sc.Input[IN_PAST].GetInt();
	in.delStopped = sc.Input[IN_DEL_STOPPED].GetYesNo() != 0;
	static const int FONT_SIZES[] = { 7, 9, 11, 14 };
	const int txtSize = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	const int tinySize = 7;
	const bool showTable = sc.Input[IN_TABLE].GetYesNo() != 0;
	const int tablePos = (int)sc.Input[IN_TABLE_POS].GetIndex();
	const COLORREF longCol = sc.Input[IN_LONG_COL].GetColor();
	const COLORREF shortCol = sc.Input[IN_SHORT_COL].GetColor();
	const COLORREF beCol = sc.Input[IN_BE_COL].GetColor();
	const COLORREF zoneFill = sc.Input[IN_ZONE_FILL].GetColor();
	const int zoneTransp = sc.Input[IN_ZONE_TRANSP].GetInt();
	const COLORREF zoneText = sc.Input[IN_ZONE_TEXT].GetColor();
	const COLORREF ink = sc.Input[IN_INK].GetColor();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;
	const COLORREF grey = RGB(0x78, 0x7B, 0x86);

	in.tfA = mode == 0 && gapTfIn != "Auto" ? gapTfIn : "15";
	in.tfB = mode == 1 && gapTfIn != "Auto" ? gapTfIn : "3";
	const int tfAmin = std::atoi(in.tfA.c_str());
	const int tfBmin = std::atoi(in.tfB.c_str());
	const int chartSec = sc.SecondsPerBar;
	in.gapMsA = (int64_t)tfAmin * MIN_MS;
	in.gapMsB = (int64_t)tfBmin * MIN_MS;
	in.chartOkA = in.runA && chartSec > 0 && chartSec < tfAmin * 60 && chartSec <= 300;
	in.chartOkB = in.runB && chartSec > 0 && chartSec < tfBmin * 60 && chartSec <= 300;
	const bool chartOk = in.chartOkA || in.chartOkB;
	in.zoneMs = (int64_t)(zoneHours * HOUR);
	in.tick = sc.TickSize;
	in.pv = sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 0.0;
	in.barMs = (int64_t)chartSec * 1000;
	in.liqName = liqTf == 60 ? "1H" : liqTf == 240 ? "4H" : "15m";
	const std::string period = chartSec % 60 == 0 ? std::to_string(chartSec / 60) : std::to_string(chartSec) + "S";   // timeframe.period

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset(in.gapMsA, in.gapMsB, (int64_t)liqTf * MIN_MS);

	// comparison chart for SMT (Pine request.security on another symbol)
	SCGraphData cmpData;
	SCDateTimeArray cmpDT;
	int cmpSize = 0;
	if (in.smtMode != 0 && smtChart > 0 && smtChart != sc.ChartNumber)
	{
		sc.GetChartBaseData(smtChart, cmpData);
		sc.GetChartDateTimeArray(smtChart, cmpDT);
		cmpSize = (std::min)(cmpData[SC_HIGH].GetArraySize(), cmpDT.GetArraySize());
	}
	const bool cmpOn = cmpSize > 0;

	auto biasOf = [&](const Htf& a15, const Htf& a60, const Htf& a240, int& b15, int& b60, int& b240) -> int {
		b15 = StructRead(a15.hA, a15.hB, a15.lA, a15.lB);
		b60 = StructRead(a60.hA, a60.hB, a60.lA, a60.lB);
		b240 = StructRead(a240.hA, a240.hB, a240.lA, a240.lB);
		int autoBias = in.filtered ? (b15 == b60 && b60 == b240 ? b15 : 0) : b15;
		return in.biasMode == 1 ? 1 : in.biasMode == 2 ? -1 : autoBias;
	};
	auto smtOf = [&](const Htf& a15, const Htf& c15) -> int {
		if (!cmpOn) return 0;
		if (naD(c15.hA) || naD(c15.hB) || naD(c15.lA) || naD(c15.lB) || naD(a15.hA) || naD(a15.hB) || naD(a15.lA) || naD(a15.lB)) return 0;
		return (c15.hA > c15.hB && a15.hA <= a15.hB) ? -1 : (c15.lA < c15.lB && a15.lA >= a15.lB) ? 1 : 0;
	};
	auto inSess = [&](int m, int k) -> bool {
		int a = sessS[k], b = sessE[k];
		return a < b ? (m >= a && m < b) : (m >= a || m < b);
	};

	// ---- closed-bar processing (Pine: if barstate.isconfirmed and chartOk) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		if (!chartOk)
			continue;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));
		const int64_t timeClose = time + in.barMs;

		// higher timeframe feeds
		const bool fA = S.gA.Feed(time, H, L, C);
		const bool fB = S.gB.Feed(time, H, L, C);
		const bool fLiq = S.gLiq.Feed(time, H, L, C);
		S.s15.Feed(time, H, L, C);
		S.s60.Feed(time, H, L, C);
		S.s240.Feed(time, H, L, C);
		if (cmpOn)
			AdvanceCmp(sc, S.c15, S.cmpIdx, cmpData, cmpDT, cmpSize, FloorDiv(time, S.c15.ms));
		{
			const int day = sc.GetTradingDayDate(sc.BaseDateTimeIn[i]);
			if (day != S.curDay)
			{
				if (S.curDay != INT_MIN) { S.dayH = S.dH; S.dayL = S.dL; }
				S.curDay = day; S.dH = H; S.dL = L; S.dayT = time;
			}
			else
			{
				if (H > S.dH) S.dH = H;
				if (L < S.dL) S.dL = L;
			}
		}
		int b15, b60, b240;
		const int bias = biasOf(S.s15, S.s60, S.s240, b15, b60, b240);
		const int smtDir = smtOf(S.s15, S.c15);
		const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK);
		const int nyMin = ny.GetHour() * 60 + ny.GetMinute();

		Ctx x{ S, in, bias, smtDir, i, time, timeClose, O, H, L, C, NA_D, NA_D, NA_T, false, sc };
		if (i >= 2)
		{
			x.H2 = sc.High[i - 2]; x.L2 = sc.Low[i - 2];
			x.time2 = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i - 2], TIMEZONE_UTC));
			x.has2 = true;
		}

		S.st.lf = false;
		S.st.sf = false;
		S.st.msg = "";
		if (in.chartOkA && fA) ProcGap(x, 0, S.zsA, ReadGap(S.gA));
		if (in.chartOkB && fB) ProcGap(x, 1, S.zsB, ReadGap(S.gB));

		// liquidity-timeframe gaps (dT = time[1] changes)
		if (fLiq)
		{
			const GapFeed dg = ReadGap(S.gLiq);
			if (!naT(dg.ht) && (naT(S.lastDT) || dg.ht != S.lastDT))
			{
				S.lastDT = dg.ht;
				for (Dg& g : S.dgaps)
					if (!g.dead && (g.dir == 1 ? dg.hc < g.bot : dg.hc > g.top))
						g.dead = true;
				if (dg.bGap) S.dgaps.push_back(Dg{ 1, dg.bTop, dg.bBot, false });
				if (dg.sGap) S.dgaps.push_back(Dg{ -1, dg.sTop, dg.sBot, false });
				while (S.dgaps.size() > 30) S.dgaps.pop_front();
			}
			// pivFeed: [ph[1], pl[1], time[2]]
			const int64_t pvT = S.gLiq.Tm(1);
			if (!naT(pvT) && (naT(S.lastPvT) || pvT != S.lastPvT))
			{
				S.lastPvT = pvT;
				const double h1 = S.gLiq.Hi(0), h2 = S.gLiq.Hi(1), h3 = S.gLiq.Hi(2);
				const double l1 = S.gLiq.Lo(0), l2 = S.gLiq.Lo(1), l3 = S.gLiq.Lo(2);
				if (!naD(h3) && h2 > h1 && h2 > h3) S.pools.push_back(Pool{ in.liqName + " H", h2, 1, pvT, false });
				if (!naD(l3) && l2 < l1 && l2 < l3) S.pools.push_back(Pool{ in.liqName + " L", l2, -1, pvT, false });
			}
		}

		if (in.useDay && !naT(S.dayT) && (naT(S.lastDay) || S.dayT != S.lastDay))
		{
			S.lastDay = S.dayT;
			for (Pool& pl : S.pools)
				if (pl.name == "PDH" || pl.name == "PDL")
					pl.swept = true;
			// first day on the chart: no prior day, levels are na like an empty Pine series
			S.pools.push_back(Pool{ "PDH", S.dayH, 1, S.dayT, false });
			S.pools.push_back(Pool{ "PDL", S.dayL, -1, S.dayT, false });
		}

		for (int k = 0; k < 3; ++k)
		{
			Sess& s = S.sessions[k];
			const bool flag = inSess(nyMin, k);
			if (flag)
			{
				if (!s.on) { s.on = true; s.hi = H; s.lo = L; s.born = time; }
				else
				{
					if (H > s.hi) s.hi = H;
					if (L < s.lo) s.lo = L;
				}
			}
			else if (s.on)
			{
				s.on = false;
				if (in.useSess)
				{
					S.pools.push_back(Pool{ s.name + " H", s.hi, 1, s.born, false });
					S.pools.push_back(Pool{ s.name + " L", s.lo, -1, s.born, false });
				}
			}
		}
		while (S.pools.size() > 80) S.pools.pop_front();

		for (Pool& pl : S.pools)
			if (!pl.swept && !naD(pl.p) && (pl.side == 1 ? H > pl.p : L < pl.p))
				pl.swept = true;

		{
			// iterate over a snapshot: Manage never adds trades
			std::vector<TradeP> snap = S.trades;
			for (TradeP& t : snap)
				if (t->state < 3)
					Manage(x, *t);
		}
		Prune(S, in);

		for (int k = 0; k < 4; ++k)
			if (S.allS[k].ver == 0 ? in.chartOkA : in.chartOkB)
				RunSetup(x, k);

		// alertcondition(longEntry / shortEntry) and alert(fillMsg, once per bar close)
		if (alertsOn && i == lastClosed && !sc.IsFullRecalculation && !S.st.msg.empty())
			sc.SetAlert(1, i, S.st.msg.c_str());
	}

	// ---- HideStudy: calculation above keeps running, drawings removed once ----
	const int lineBase = 75000000 + SITE_INDEX * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
		{
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		}
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedLabels = r_UsedBoxes = r_UsedBoxText = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	auto pr = [&](double p) -> std::string { return showPrices ? " " + price(p) : std::string(); };

	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	auto addLabel = [&](int64_t x, double y, const std::string& s, COLORREF c, int size) {
		if (showLabels && !s.empty()) labels.push_back(DLabel{ x, y, s, c, size });
	};
	auto addBox = [&](int64_t x1, double top, int64_t x2, double bot, COLORREF fill, int transp, const std::string& s, COLORREF tc, int ts) {
		boxes.push_back(DBox{ x1, x2, top, bot, fill, transp, showLabels ? s : std::string(), tc, ts });
	};

	if (chartOk)
	{
		const int64_t lastTime = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
		const int64_t timeCloseLast = lastTime + in.barMs;

		// trade bags (created on earlier bars, still alive)
		for (const TradeP& tp_ : S.trades)
		{
			const Trade& t = *tp_;
			if (t.bagClean)
				continue;
			const COLORREF c = t.dir == 1 ? longCol : shortCol;
			// Pine color.new(c, 60) / color.new(ink, 60) for a pending limit: full colour in Sierra
			const COLORREF lc = t.entryGrey ? grey : c;
			const int64_t xe = t.t0 + 6 * in.barMs;
			const int64_t x2 = t.t0 + 12 * in.barMs;
			lines.push_back(DLine{ t.t0, xe, t.entry, t.entry, lc, t.entryDashed ? 1 : 0, 2 });
			std::string tag = TagOf(S, in, t) + (in.showSizing ? " " + std::to_string(t.qty) + " contracts = $" + FmtThousands(t.riskUsd) : std::string()) + (t.entryDashed ? " LIMIT" : "");
			addLabel(x2, t.entry, tag, lc, txtSize);
			if (t.gap)
				addBox(t.gap->t, t.gap->top, t.t0, t.gap->bot, zoneFill, zoneTransp, ifvgText ? period + " IFVG" : std::string(), zoneText, tinySize);
			lines.push_back(DLine{ t.t0, x2, t.stop0, t.stop0, ink, 2, 1 });
			if (t.sideTags) addLabel(x2, t.stop0, "SL" + pr(t.stop0), ink, txtSize);
			lines.push_back(DLine{ t.t0, x2, t.tp, t.tp, ink, 2, 1 });
			if (t.sideTags) addLabel(x2, t.tp, "TP " + t.tpName + pr(t.tp), ink, txtSize);
			if (in.useBE)
				lines.push_back(DLine{ xe, x2, t.entry, t.entry, beCol, 2, 2 });
		}

		// ctxBag
		for (const Stp& s : S.allS)
		{
			if (s.stage >= 1 && s.zone)
			{
				const Zn& z = *s.zone;
				addBox(z.t, z.top, timeCloseLast, z.bot, zoneFill, zoneTransp, GapNameOf(in, s.ver) + " " + (s.dir == -1 ? "SSIB" : "BSIB") + (shortTag ? std::string() : " \xC2\xB7 " + s.note), zoneText, txtSize);
				lines.push_back(DLine{ z.t, timeCloseLast, z.mid, z.mid, zoneText, 2, 1 });
				if (s.stage == 2)
				{
					const COLORREF dcol = s.dir == -1 ? shortCol : longCol;
					for (const LtfP& g : s.gaps)
						if (!g->done)
							addBox(g->t, g->top, timeCloseLast, g->bot, dcol, 92, period + " gap", dcol, tinySize);
					if (showPending && !naD(s.ext))
					{
						const double sp = s.dir == -1 ? s.ext + in.bufTicks * in.tick : s.ext - in.bufTicks * in.tick;
						lines.push_back(DLine{ s.tapT, timeCloseLast, sp, sp, ink, 2, 1 });
						addLabel(timeCloseLast, sp, "SL?" + pr(sp), ink, txtSize);
					}
				}
			}
		}
		std::vector<int64_t> pastDrawn;
		for (int k = (int)S.trades.size() - 1; k >= 0; --k)
		{
			const Trade& pt = *S.trades[k];
			if (pt.state == 3 && !pt.hidden && pt.zone && !ZoneActive(S, *pt.zone)
				&& std::find(pastDrawn.begin(), pastDrawn.end(), pt.zone->t) == pastDrawn.end())
			{
				pastDrawn.push_back(pt.zone->t);
				const Zn& pz = *pt.zone;
				addBox(pz.t, pz.top, pt.endT, pz.bot, zoneFill, 90, GapNameOf(in, pz.ver) + " " + (pz.dir == -1 ? "SSIB" : "BSIB"), zoneText, txtSize);
				lines.push_back(DLine{ pz.t, pt.endT, pz.mid, pz.mid, zoneText, 2, 1 });
			}
		}
		if (fullView)
		{
			int shown = 0;
			for (int k = (int)S.zones.size() - 1; k >= 0 && shown < 4; --k)
			{
				const Zn& fz = *S.zones[k];
				if (!fz.dead && !ZoneActive(S, fz))
				{
					shown += 1;
					addBox(fz.t, fz.top, timeCloseLast, fz.bot, zoneFill, 92, GapNameOf(in, fz.ver) + " gap", zoneText, tinySize);
				}
			}
		}
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

	const int lineFirst = (std::max)(0, (int)lines.size() - MAX_LINES);
	int usedLines = 0;
	for (int k = lineFirst; k < (int)lines.size(); ++k)
	{
		const DLine& l = lines[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_LINE;
		t.LineNumber = lineBase + SLOT_LINES + usedLines;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(l.x1);
		t.EndDateTime = toChart(l.x2);
		t.BeginValue = l.y1;
		t.EndValue = l.y2;
		t.Color = l.c;
		t.LineWidth = l.w;
		t.LineStyle = (SubgraphLineStyles)(l.st == 0 ? LINESTYLE_SOLID : l.st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
		++usedLines;
	}

	const int boxFirst = (std::max)(0, (int)boxes.size() - MAX_BOXES);
	int usedBoxes = 0, usedBoxText = 0;
	for (int k = boxFirst; k < (int)boxes.size(); ++k)
	{
		const DBox& bx = boxes[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(bx.x1);
		t.EndDateTime = toChart(bx.x2);
		t.BeginValue = bx.top;
		t.EndValue = bx.bot;
		// Pine border_color = color(na): no outline
		t.Color = bx.fill;
		t.SecondaryColor = bx.fill;
		t.TransparencyLevel = bx.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
		if (!bx.txt.empty())
		{
			// Pine box text, text_halign right, text_valign center
			s_UseTool tt;
			tt.Clear();
			tt.ChartNumber = sc.ChartNumber;
			tt.DrawingType = DRAWING_TEXT;
			tt.LineNumber = lineBase + SLOT_BOXTEXT + usedBoxText;
			tt.AddMethod = UTAM_ADD_OR_ADJUST;
			tt.AddAsUserDrawnDrawing = 0;
			tt.Region = sc.GraphRegion;
			tt.BeginDateTime = toChart(bx.x2);
			tt.BeginValue = (bx.top + bx.bot) / 2;
			tt.Text = bx.txt.c_str();
			tt.Color = bx.txtC;
			tt.FontSize = bx.txtSize;
			tt.FontFace = "Consolas";
			tt.TransparentLabelBackground = 1;
			tt.TextAlignment = DT_RIGHT | DT_VCENTER;
			sc.UseTool(tt);
			++usedBoxText;
		}
	}

	const int labelFirst = (std::max)(0, (int)labels.size() - MAX_LABELS);
	int usedLabels = 0;
	for (int k = labelFirst; k < (int)labels.size(); ++k)
	{
		const DLabel& g = labels[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(g.x);
		t.BeginValue = g.y;
		t.Text = g.txt.c_str();
		t.Color = g.c;
		t.FontSize = g.size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = DT_LEFT | DT_VCENTER;   // label.style_label_left
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- table ----
	int usedPanel = 0;
	if (showTable)
	{
		// HTF structure as seen by the forming bar (lookahead_on): complete a higher
		// bar on copies when the forming bar opened a new one
		Htf a15 = S.s15, a60 = S.s60, a240 = S.s240, c15 = S.c15;
		if (chartOk)
		{
			const int64_t lt = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
			a15.Feed(lt, sc.High[last], sc.Low[last], sc.Close[last]);
			a60.Feed(lt, sc.High[last], sc.Low[last], sc.Close[last]);
			a240.Feed(lt, sc.High[last], sc.Low[last], sc.Close[last]);
			if (cmpOn)
			{
				int idx = S.cmpIdx;
				AdvanceCmp(sc, c15, idx, cmpData, cmpDT, cmpSize, FloorDiv(lt, c15.ms));
			}
		}
		int b15, b60, b240;
		const int bias = biasOf(a15, a60, a240, b15, b60, b240);
		const int smtDir = smtOf(a15, c15);
		const std::string DOT = " \xC2\xB7 ";
		std::string biasText = chartOk ? std::string(Word(bias)) + (in.filtered ? DOT + "15m " + Word(b15) + " 1h " + Word(b60) + " 4h " + Word(b240) : DOT + "15m")
			: "chart must be 5m or lower and below " + GapNameOf(in, in.runA ? 0 : 1);
		std::string smtText = in.smtMode == 0 ? "off" : smtDir == 0 ? "none" : std::string(Word(smtDir)) + " SMT";
		std::string setupText = in.both ? "waiting for a 15m or 3m gap" : "waiting for a " + GapNameOf(in, in.runA ? 0 : 1) + " gap";
		std::string live;
		for (const Stp& q : S.allS)
			if (q.stage >= 1)
				live += (live.empty() ? "" : " | ") + std::string(SideTag(q.dir)) + (in.both ? " " + GapNameOf(in, q.ver) : std::string()) + " " + q.note + DOT + std::to_string(q.entries) + "/" + std::to_string(in.maxEntries);
		if (!live.empty())
			setupText = live;
		for (const TradeP& t : S.trades)
			if (t->state == 2)
				setupText = TagOf(S, in, *t) + " in at " + price(t->entry) + DOT + "SL " + price(t->stop) + DOT + "TP " + price(t->tp);
		std::string lastText = "-";
		if (S.st.last)
			lastText = std::string(SideTag(S.st.last->dir)) + " " + (!S.st.last->result.empty() ? S.st.last->result : std::string("open")) + DOT + S.st.last->tpName;
		const std::string gapsTxt = in.both ? GapNameOf(in, 0) + " and " + GapNameOf(in, 1) : in.runA ? GapNameOf(in, 0) : GapNameOf(in, 1);
		const std::string blockedTxt = S.st.blocked + (S.st.replaced > 0 ? DOT + std::to_string(S.st.replaced) + " gaps replaced" : std::string());

		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 9) key += ' ';
			return key + v + "\n";
		};
		std::string txt = "PJTrades Continuation Model+\n";
		txt += row("Bias", biasText);
		txt += row("SMT", smtText + DOT + gapsTxt);
		txt += row("Setup", setupText);
		txt += row("Blocked", blockedTxt);
		txt += row("Last", lastText);
		if (!txt.empty() && txt.back() == '\n') txt.pop_back();

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = tablePos == 0 || tablePos == 1;
		const bool top = tablePos == 0 || tablePos == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = txtSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedPanel = 1;
	}

	// ---- incremental deletion of slots no longer used ----
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_LINES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_LABELS);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_BOXTEXT, usedBoxText, r_UsedBoxText, MAX_BOXES);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedBoxText = usedBoxText;
	r_UsedPanel = usedPanel;
}
