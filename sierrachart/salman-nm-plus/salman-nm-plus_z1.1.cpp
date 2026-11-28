#include "sierrachart.h"
SCDLLName("SalmanNM+ z1.1")

/*
  SalmanNM+  -  Sierra Chart ACSIL port, version z1.1

  Original: "SalmanNM+" (short title "SNM+") Pine Script v6 indicator by arleay
            (X: @arleaynt).
  Source:   pinescript/salman-nm-plus/salman-nm-plus.pine in this repository.
  License:  No license notice in the original; credit to arleay (@arleaynt).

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
    - The whole `chartOk and barstate.isconfirmed` block (swings, narrative
      pivots, gaps, pd arrays, sweeps, setup state machine) runs once per closed
      bar, in order, with persistent state; a full recalculation rebuilds it.
    - Times are UTC milliseconds like Pine `time`.
    - The narrative timeframe (Pine request.security with lookahead_on and [1])
      is rebuilt from the chart's own bars: when the first chart bar of a new
      narrative bar closes, the previous narrative bar is complete and its
      pivot / ATR(14) values become visible, exactly like the Pine [1] offset.
    - Prev day high / low come from the chart's own bars by Sierra trading day.
    - The drawing pass (Pine `barstate.islast`) runs on every update from the
      committed state; when a pass makes more than the Pine limits (500 lines,
      500 labels, 500 boxes) only the newest ones are kept, like Pine's GC.

  Differences from the Pine version
    - Narrative timeframe is an input in minutes (Pine input.timeframe). Values
      below 1440 make buckets aligned to UTC multiples of the period (TradingView
      aligns some periods, e.g. 4H on futures, to the session start instead);
      1440 means the Sierra trading day. The first narrative bars on the chart
      have no history, like the start of a TradingView chart.
    - Prev day levels follow the chart's session settings, not the exchange
      session; the first day loaded has no PDH / PDL.
    - "Hide above timeframe" is an input in minutes.
    - ta.pivothigh / ta.pivotlow (chart and narrative): the centre bar must be
      strictly higher (lower) than every other bar of the window. Pine's exact
      tie handling is not documented; owner may want to check equal highs/lows.
    - Line colours with transparency (pending limit at "Pending limit
      transparency", the faint pending SL / TP at 45%) are drawn at full colour:
      Sierra line drawings have no alpha. Box fills keep their transparency.
    - Label tooltips do not exist in Sierra and are dropped (the sizing numbers
      therefore only show with "Sizing on entry label").
    - The panel (Pine table) is one fixed-position monospace text drawing with
      one text colour (input) and an optional solid background colour (input);
      Pine used per-cell colours and a 90% transparent card.
    - Alerts: Pine alertcondition() becomes sc.SetAlert on the closed bar where
      the entry signal happens, only for new bars (never on history), when
      "Enable alerts" is on. Alert number 1 is used for both sides.
    - Contracts / dollar risk use point value = CurrencyValuePerTick / TickSize
      (Pine syminfo.pointvalue); set the tick value in the chart settings.
    - Drawings to the right of the last bar (line extension) need some right
      side fill space in the chart to be visible.
    - Requires a time-based intraday chart (Pine: timeframe.isintraday and
      chart.is_standard); otherwise the panel reports it, as in Pine.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <limits>

namespace snm_z11 {

const int64_t NA_T = INT64_MIN;
const int NA_I = INT_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t DAY_MS = 86400000;
const int PIV_CAP = 40;
const int ZONE_CAP = 60;
const int GAP_CAP = 30;

enum { ZK_50 = 0, ZK_FVG, ZK_OB, ZK_GAP };
static const char* ZK_NAME[] = { "50%", "FVG", "OB", "GAP" };

// label styles
enum { ST_LEFT = 0, ST_UP, ST_DOWN };
// line styles
enum { LS_SOLID = 0, LS_DASHED, LS_DOTTED };

struct Zone
{
	int dir; double hi; double lo; double kill; int64_t t; int bar; int kind; bool alive; bool used; int64_t tEnd;
};

struct Setup
{
	bool inv = true;
	int dir = 0;
	int st = 0;
	double extP = NA_D;
	int64_t extT = NA_T;
	int extBar = NA_I;
	double swP = NA_D;
	int64_t swT = NA_T;
	bool manip = false;
	double zHi = NA_D, zLo = NA_D, zKill = NA_D;
	int64_t zT = NA_T;
	int zBar = NA_I;
	int zKind = -1;
	double entry = NA_D, stop = NA_D, tp1 = NA_D, tp2 = NA_D;
	std::string n1, n2;
	double risk = NA_D;
	int64_t tArm = NA_T;
	int barArm = NA_I;
	int64_t tPlan = NA_T, tFill = NA_T;
	int barFill = 0;
	int64_t tEnd = NA_T;
	int res = 0;
	bool tp1Hit = false;
	bool be = false;
};

// RMA-based ATR(14) like Pine ta.atr
struct Atr
{
	double prevClose = NA_D, atr = NA_D, sum = 0; int count = 0;
	void Reset() { prevClose = NA_D; atr = NA_D; sum = 0; count = 0; }
	void Add(double H, double L, double C)
	{
		double tr = naD(prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - prevClose), std::fabs(L - prevClose)));
		prevClose = C;
		if (naD(atr))
		{
			sum += tr; count += 1;
			if (count == 14) atr = sum / 14.0;
		}
		else
			atr = (atr * 13.0 + tr) / 14.0;
	}
};

struct State
{
	std::deque<Zone> pdas, cgs;
	std::deque<Setup> setups;
	std::deque<double> plP, phP;
	std::deque<int64_t> plT, phT;
	double rvP[2] = { NA_D, NA_D };
	int64_t rvT[2] = { NA_T, NA_T };
	double rhH[2] = { NA_D, NA_D };
	double rlH[2] = { NA_D, NA_D };
	// lqv: hit L, price L, time L, hit S, price S, time S
	bool lqHit[2] = { false, false };
	double lqP[2] = { NA_D, NA_D };
	int64_t lqT[2] = { NA_T, NA_T };
	std::string msg0 = "-", msg1 = "-";
	int lastDone = -1;
	Atr atrC;
	// narrative timeframe rebuilt from chart bars
	int64_t nBucket = INT64_MIN;
	double nH = NA_D, nL = NA_D, nC = NA_D; int64_t nT = NA_T;
	std::deque<double> hH, hL; std::deque<int64_t> hT;
	Atr atrN;
	double rPh = NA_D, rPl = NA_D, rAtr = NA_D; int64_t rPt = NA_T;
	// prev day
	int curDay = INT_MIN; double dH = NA_D, dL = NA_D; double pdh = NA_D, pdl = NA_D;

	void Reset()
	{
		pdas.clear(); cgs.clear(); setups.clear();
		plP.clear(); phP.clear(); plT.clear(); phT.clear();
		rvP[0] = rvP[1] = NA_D; rvT[0] = rvT[1] = NA_T;
		rhH[0] = rhH[1] = NA_D; rlH[0] = rlH[1] = NA_D;
		lqHit[0] = lqHit[1] = false; lqP[0] = lqP[1] = NA_D; lqT[0] = lqT[1] = NA_T;
		msg0 = "-"; msg1 = "-";
		lastDone = -1;
		atrC.Reset();
		nBucket = INT64_MIN; nH = nL = nC = NA_D; nT = NA_T;
		hH.clear(); hL.clear(); hT.clear();
		atrN.Reset();
		rPh = rPl = rAtr = NA_D; rPt = NA_T;
		curDay = INT_MIN; dH = dL = pdh = pdl = NA_D;
	}
};

struct Inputs
{
	bool runInv, runCont; int dirMode; bool filtered, turtle, retrace, macro;
	int sw, liqWin, setWin, pendMin, tradeH, maxSetups;
	int narSw; double minLeg;
	bool gStrict; double gapAtr, disp, conf; bool pdaFvg, pdaOb, pdaEq; int pdaMin;
	bool tSwing, tRng, tPd; double minR;
	int stopBuf; double maxStop; bool beOn;
};

static const char* ResTxt(int r)
{
	return r == 1 ? "STOP" : r == 2 ? "TP1" : r == 3 ? "TP2" : r == 4 ? "BE" : r == 5 ? "TIME" : r == 6 ? "TP1>SL" : "-";
}

// Pine f_nar
static bool Nar(const State& S, int d)
{
	double h0 = S.rhH[0], h1 = S.rhH[1], l0 = S.rlH[0], l1 = S.rlH[1];
	bool ok = false;
	if (!naD(h0) && !naD(h1) && !naD(l0) && !naD(l1))
		ok = d == 1 ? (h0 > h1 && l0 > l1) : (h0 < h1 && l0 < l1);
	return ok;
}

// Pine f_rPivot
static void RPivot(State& S, const Inputs& in, int kind, double p, int64_t t, double atr, int64_t time, int bar)
{
	if (kind == 1)
	{
		double bp = S.rvP[1];
		int64_t bt = S.rvT[1];
		S.rvP[0] = p; S.rvT[0] = t;
		S.rhH[1] = S.rhH[0]; S.rhH[0] = p;
		if (in.pdaEq && !naD(bp) && !naT(bt) && bt < t && !naD(atr) && p - bp >= in.minLeg * atr)
		{
			for (Zone& z : S.pdas)
				if (z.alive && z.kind == ZK_50 && z.dir == 1) { z.alive = false; z.tEnd = time; }
			S.pdas.push_back(Zone{ 1, (p + bp) / 2, (p + bp) / 2, bp, bt, bar, ZK_50, true, false, NA_T });
		}
	}
	else
	{
		double bp = S.rvP[0];
		int64_t bt = S.rvT[0];
		S.rvP[1] = p; S.rvT[1] = t;
		S.rlH[1] = S.rlH[0]; S.rlH[0] = p;
		if (in.pdaEq && !naD(bp) && !naT(bt) && bt < t && !naD(atr) && bp - p >= in.minLeg * atr)
		{
			for (Zone& z : S.pdas)
				if (z.alive && z.kind == ZK_50 && z.dir == -1) { z.alive = false; z.tEnd = time; }
			S.pdas.push_back(Zone{ -1, (p + bp) / 2, (p + bp) / 2, bp, bt, bar, ZK_50, true, false, NA_T });
		}
	}
	if ((int)S.pdas.size() > ZONE_CAP)
		S.pdas.pop_front();
}

// Pine f_liq(d): idx 0 = long side (pivot lows), 1 = short side (pivot highs)
static void Liq(State& S, const Inputs& in, int d, double H, double L, double C, int64_t time,
	bool& hit, double& top, int64_t& tt, bool& hitT, double& topT, int64_t& ttT)
{
	std::deque<double>& ap = d == 1 ? S.plP : S.phP;
	std::deque<int64_t>& at = d == 1 ? S.plT : S.phT;
	hit = false; top = NA_D; tt = NA_T;
	hitT = false; topT = NA_D; ttT = NA_T;
	for (size_t k = 0; k < ap.size(); ++k)
	{
		double p = ap[k];
		if (!naD(p) && (d == 1 ? L < p : H > p))
		{
			bool tsOk = d == 1 ? C > p : C < p;
			if (time - at[k] <= (int64_t)in.liqWin * 60000)
			{
				if (!hit || (d == 1 ? p > top : p < top)) { top = p; tt = at[k]; }
				hit = true;
				if (tsOk)
				{
					if (!hitT || (d == 1 ? p > topT : p < topT)) { topT = p; ttT = at[k]; }
					hitT = true;
				}
			}
			ap[k] = NA_D;
		}
	}
}

// Pine f_targets
static void Targets(const State& S, const Inputs& in, int d, double entry, double risk, double tick,
	double& t1, std::string& n1, double& t2, std::string& n2)
{
	std::vector<double> cp;
	std::vector<std::string> cn;
	if (in.tSwing)
	{
		const std::deque<double>& ap = d == 1 ? S.phP : S.plP;
		for (double p : ap)
			if (!naD(p)) { cp.push_back(p); cn.push_back(d == 1 ? "HIGH" : "LOW"); }
	}
	if (in.tRng)
	{
		double v = S.rvP[d == 1 ? 0 : 1];
		if (!naD(v)) { cp.push_back(v); cn.push_back(d == 1 ? "N HIGH" : "N LOW"); }
	}
	if (in.tPd)
	{
		double v = d == 1 ? S.pdh : S.pdl;
		if (!naD(v)) { cp.push_back(v); cn.push_back(d == 1 ? "PDH" : "PDL"); }
	}
	double minD = in.minR * risk;
	double d1 = 1e10, d2 = 1e10;
	t1 = NA_D; n1 = "-"; t2 = NA_D; n2 = "-";
	int m = (int)cp.size();
	for (int k = 0; k < m; ++k)
	{
		double dist = d == 1 ? cp[k] - entry : entry - cp[k];
		if (dist >= minD && dist < d1) { d1 = dist; t1 = cp[k]; n1 = cn[k]; }
	}
	if (!naD(t1))
	{
		for (int k = 0; k < m; ++k)
		{
			double dist = d == 1 ? cp[k] - entry : entry - cp[k];
			if (dist > d1 + tick && dist < d2) { d2 = dist; t2 = cp[k]; n2 = cn[k]; }
		}
	}
}

static void Kill(State& S, Setup& s, const char* why) { s.st = 0; S.msg0 = why; }

static void Close(State& S, Setup& s, int code, int64_t time)
{
	s.st = 5; s.res = code; s.tEnd = time;
	S.msg1 = std::string(ResTxt(code)) + (s.dir == 1 ? " L" : " S");
}

static void PickGap(const State& S, Setup& s)
{
	for (int k = (int)S.cgs.size() - 1; k >= 0; --k)
	{
		const Zone& z = S.cgs[k];
		if (z.dir == -s.dir && z.bar >= s.extBar - 2 && z.bar <= s.extBar + 1)
		{
			s.zHi = z.hi; s.zLo = z.lo; s.zT = z.t; s.zBar = z.bar; s.zKind = ZK_GAP;
			break;
		}
	}
}

// Bar context passed to the step functions
struct Bar
{
	int i; int64_t time; double O, H, L, C, H1, L1, body0; double atrC; bool macroOk; double tick;
};

static void Plan(State& S, Setup& s, const Inputs& in, const Bar& b)
{
	int d = s.dir;
	bool inv = s.inv;
	double ep = inv && in.retrace ? (d == 1 ? s.zHi : s.zLo) : b.C;
	double base = inv ? s.extP : (d == 1 ? (std::min)(s.zLo, s.extP) : (std::max)(s.zHi, s.extP));
	double sp = d == 1 ? base - in.stopBuf * b.tick : base + in.stopBuf * b.tick;
	bool valid = d == 1 ? (sp < ep && ep <= b.C) : (sp > ep && ep >= b.C);
	double risk = std::fabs(ep - sp);
	double t1, t2; std::string n1, n2;
	Targets(S, in, d, ep, risk, b.tick, t1, n1, t2, n2);
	const char* bad = "";
	if (!valid) bad = "BAD PLAN";
	else if (risk <= b.tick) bad = "BAD RISK";
	else if (in.maxStop > 0 && risk > in.maxStop) bad = "STOP TOO WIDE";
	else if (naD(t1)) bad = "NO DRAW";
	if (bad[0] != 0)
		Kill(S, s, bad);
	else
	{
		s.entry = ep; s.stop = sp; s.risk = risk;
		s.tp1 = t1; s.n1 = n1; s.tp2 = t2; s.n2 = n2;
		s.tPlan = b.time;
		s.barFill = b.i;
		s.st = 3;
		S.msg0 = "-";
		if (!inv || !in.retrace)
		{
			s.st = 4;
			s.tFill = b.time;
		}
	}
}

// Pine f_step; returns the signal direction (0 = none)
static int Step(State& S, Setup& s, const Inputs& in, const Bar& b)
{
	int sig = 0;
	int d = s.dir;
	bool inv = s.inv;
	const bool atrOk = !naD(b.atrC);
	if (s.st == 2)
	{
		const char* why = "";
		if (b.time - (inv ? s.extT : s.tArm) > (int64_t)in.setWin * 60000)
			why = inv ? "NO INVERSE" : "NO CONFIRM";
		else if (!inv && (d == 1 ? b.C < s.zKill : b.C > s.zKill))
			why = "PDA BROKE";
		else if (!inv && !Nar(S, d))
			why = "NARRATIVE";
		if (why[0] != 0)
			Kill(S, s, why);
		else
		{
			if (d == 1 ? b.L < s.extP : b.H > s.extP)
			{
				s.extP = d == 1 ? b.L : b.H;
				s.extBar = b.i;
				s.extT = b.time;
			}
			if (!inv)
			{
				int side = d == 1 ? 0 : 1;
				if (S.lqHit[side])
				{
					s.manip = true;
					s.swP = S.lqP[side];
					s.swT = S.lqT[side];
				}
			}
			if (inv && naD(s.zHi))
				PickGap(S, s);
			bool brk = false;
			if (inv)
				brk = !naD(s.zHi) && b.i > s.zBar && (d == 1 ? b.C > s.zHi : b.C < s.zLo) && (!in.filtered || Nar(S, d));
			else
			{
				bool disp = d == 1 ? (b.C > b.O && b.C > b.H1) : (b.C < b.O && b.C < b.L1);
				brk = b.i > s.barArm && disp && atrOk && b.body0 >= in.conf * b.atrC && (!in.filtered || s.manip);
			}
			if (brk)
			{
				if (in.macro && !b.macroOk)
					Kill(S, s, "OFF MACRO");
				else
				{
					Plan(S, s, in, b);
					if (s.st == 4)
						sig = d;
				}
			}
		}
	}
	else if (s.st == 3)
	{
		bool fill = d == 1 ? b.L <= s.entry : b.H >= s.entry;
		bool hitStop = d == 1 ? b.L <= s.stop : b.H >= s.stop;
		bool taken = d == 1 ? b.H >= s.tp1 : b.L <= s.tp1;
		if (b.i > s.barFill)
		{
			if (fill)
			{
				s.st = 4;
				s.tFill = b.time;
				s.barFill = b.i;
				sig = d;
				if (hitStop)
					Close(S, s, 1, b.time);
			}
			else if (taken)
				Kill(S, s, "DRAW TAKEN");
			else if (b.time - s.tPlan > (int64_t)in.pendMin * 60000)
				Kill(S, s, "LIMIT EXPIRED");
			else if (hitStop)
				Kill(S, s, "STOP FIRST");
		}
	}
	else if (s.st == 4)
	{
		if (b.i > s.barFill)
		{
			double lvl = s.be ? s.entry : s.stop;
			bool hitS = d == 1 ? b.L <= lvl : b.H >= lvl;
			bool hit2 = !naD(s.tp2) && (d == 1 ? b.H >= s.tp2 : b.L <= s.tp2);
			bool hit1 = d == 1 ? b.H >= s.tp1 : b.L <= s.tp1;
			if (hitS)
				Close(S, s, s.be ? 4 : (s.tp1Hit ? 6 : 1), b.time);
			else if (hit2)
				Close(S, s, 3, b.time);
			else if (hit1)
			{
				if (naD(s.tp2))
					Close(S, s, 2, b.time);
				else if (!s.tp1Hit)
				{
					s.tp1Hit = true;
					if (in.beOn)
						s.be = true;
				}
			}
			if (s.st == 4 && b.time - s.tFill > (int64_t)in.tradeH * 3600000)
				Close(S, s, 5, b.time);
		}
	}
	return sig;
}

// Pine f_room
static void Room(const State& S, int d, bool inv, int& act, bool& busy)
{
	act = 0; busy = false;
	for (const Setup& q : S.setups)
	{
		if (q.st >= 2 && q.st <= 4) act += 1;
		if (q.dir == d && q.inv == inv && (q.st == 2 || q.st == 3)) busy = true;
	}
}

static bool DirOk(const Inputs& in, int d)
{
	return in.dirMode == 0 || (in.dirMode == 1 && d == 1) || (in.dirMode == 2 && d == -1);
}

static void SeedInv(State& S, const Inputs& in, int d, double swP, int64_t swT, const Bar& b)
{
	if (!DirOk(in, d)) return;
	int act; bool busy;
	Room(S, d, true, act, busy);
	if (busy) S.msg0 = "BUSY";
	else if (act >= in.maxSetups) S.msg0 = "SETUP CAP";
	else
	{
		Setup s;
		s.inv = true; s.dir = d; s.st = 2;
		s.extP = d == 1 ? b.L : b.H; s.extT = b.time; s.extBar = b.i;
		s.swP = swP; s.swT = swT; s.manip = true;
		s.tArm = b.time; s.barArm = b.i; s.barFill = 0;
		S.setups.push_back(s);
	}
}

static void SeedCont(State& S, const Inputs& in, const Bar& b)
{
	for (size_t k = 0; k < S.pdas.size(); ++k)
	{
		Zone& z = S.pdas[k];
		int d = z.dir;
		bool tap = d == 1 ? b.L <= z.hi : b.H >= z.lo;
		if (z.alive && !z.used && b.i > z.bar && tap && DirOk(in, d) && Nar(S, d))
		{
			z.used = true;
			int act; bool busy;
			Room(S, d, false, act, busy);
			if (busy) S.msg0 = "BUSY";
			else if (act >= in.maxSetups) S.msg0 = "SETUP CAP";
			else
			{
				int side = d == 1 ? 0 : 1;
				bool hf = S.lqHit[side];
				Setup s;
				s.inv = false; s.dir = d; s.st = 2;
				s.extP = d == 1 ? b.L : b.H; s.extT = b.time; s.extBar = b.i;
				s.swP = hf ? S.lqP[side] : NA_D;
				s.swT = hf ? S.lqT[side] : NA_T;
				s.manip = hf;
				s.zHi = z.hi; s.zLo = z.lo; s.zKill = z.kill; s.zT = z.t; s.zBar = z.bar; s.zKind = z.kind;
				s.tArm = b.time; s.barArm = b.i; s.barFill = 0;
				S.setups.push_back(s);
			}
		}
	}
}

// strict pivot on chart arrays: centre i - n, window [i - 2n, i]
static double PivotHigh(SCFloatArrayRef A, int i, int n)
{
	if (i < 2 * n) return NA_D;
	const int c = i - n;
	const double v = A[c];
	for (int k = i - 2 * n; k <= i; ++k)
		if (k != c && !(A[k] < v)) return NA_D;
	return v;
}
static double PivotLow(SCFloatArrayRef A, int i, int n)
{
	if (i < 2 * n) return NA_D;
	const int c = i - n;
	const double v = A[c];
	for (int k = i - 2 * n; k <= i; ++k)
		if (k != c && !(A[k] > v)) return NA_D;
	return v;
}

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

// "#.#" format of Pine str.tostring
static std::string Fmt1(double v)
{
	char buf[32];
	double r = std::round(v * 10.0) / 10.0;
	if (std::fabs(r - std::round(r)) < 1e-9) snprintf(buf, sizeof(buf), "%.0f", r);
	else snprintf(buf, sizeof(buf), "%.1f", r);
	return buf;
}

// ---------- drawing collection ----------
struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string txt; int style; COLORREF c; int size; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; };

struct Drawer
{
	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	void Ln(int64_t x1, double y1, int64_t x2, double y2, COLORREF c, int st, int w) { lines.push_back(DLine{ x1, x2, y1, y2, c, st, w }); }
	void Lb(int64_t x, double y, const std::string& t, int style, COLORREF c, int size) { labels.push_back(DLabel{ x, y, t, style, c, size }); }
	void Bx(int64_t x1, double t, int64_t x2, double b, COLORREF fill, int transp) { boxes.push_back(DBox{ x1, x2, t, b, fill, transp }); }
};

} // namespace snm_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_MODEL = 0, IN_DIR, IN_RULES, IN_MANIP, IN_ENTRY, IN_MACRO, IN_SW, IN_LIQ_WIN, IN_SET_WIN, IN_PEND_MIN, IN_TRADE_H, IN_MAX_SETUPS,
	IN_NAR_TF, IN_NAR_SW, IN_MIN_LEG,
	IN_GAP_MODE, IN_GAP_ATR, IN_DISP, IN_CONF, IN_PDA_FVG, IN_PDA_OB, IN_PDA_EQ, IN_PDA_MIN,
	IN_T_SWING, IN_T_RNG, IN_T_PD, IN_MIN_R,
	IN_STOP_BUF, IN_MAX_STOP, IN_BE, IN_SIZE, IN_RISK,
	IN_MODE, IN_TF_LIMIT, IN_LOOK, IN_MAX_PDA_VIS, IN_MAX_TRADE_VIS, IN_HIDE_DONE, IN_ZONES, IN_SWEEP, IN_TRIG, IN_STAGE,
	IN_PEND, IN_PLAN, IN_LABELS, IN_XTEXT, IN_PRICES, IN_RES_TXT, IN_EXT, IN_TAIL,
	IN_PRESET, IN_C_LONG, IN_C_SHORT, IN_C_ZONE, IN_ZONE_TR, IN_C_INV, IN_INV_ST, IN_C_PEND, IN_PEND_ST, IN_PEND_T,
	IN_C_RISK, IN_RISK_ST, IN_RISK_W, IN_E_W, IN_L_SZ, IN_X_SZ, IN_E_SZ,
	IN_PANEL, IN_PANEL_BG, IN_PANEL_POS, IN_PANEL_SZ, IN_COMPACT, IN_PANEL_COLOR, IN_PANEL_BG_COLOR,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500, max_boxes_count = 500
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 500;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_BOXES + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 15;

SCSFExport scsf_SalmanNMPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace snm_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "SalmanNM+ z1.1";
		sc.StudyDescription = "Port of SalmanNM+ (Pine v6) by arleay (@arleaynt). Inverse and continuation models: sweeps, gaps, pd arrays, narrative, entries with stop and targets.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		const char* LS = "Solid;Dashed;Dotted";
		const char* SZ = "Tiny;Small;Normal;Large;Huge";

		sc.Input[IN_MODEL].Name = "01 Model";
		sc.Input[IN_MODEL].SetCustomInputStrings("Inverse;Continuation;Both");
		sc.Input[IN_MODEL].SetCustomInputIndex(0);
		sc.Input[IN_DIR].Name = "01 Trade direction";
		sc.Input[IN_DIR].SetCustomInputStrings("Both;Long only;Short only");
		sc.Input[IN_DIR].SetCustomInputIndex(0);
		sc.Input[IN_RULES].Name = "01 Rules";
		sc.Input[IN_RULES].SetCustomInputStrings("Core;Filtered");
		sc.Input[IN_RULES].SetCustomInputIndex(0);
		sc.Input[IN_MANIP].Name = "01 Manipulation";
		sc.Input[IN_MANIP].SetCustomInputStrings("Any sweep;Turtle soup");
		sc.Input[IN_MANIP].SetCustomInputIndex(0);
		sc.Input[IN_ENTRY].Name = "01 Entry";
		sc.Input[IN_ENTRY].SetCustomInputStrings("On inversion close;Retrace to gap");
		sc.Input[IN_ENTRY].SetCustomInputIndex(0);
		sc.Input[IN_MACRO].Name = "01 Macro times only";
		sc.Input[IN_MACRO].SetYesNo(0);
		sc.Input[IN_SW].Name = "01 Swing size (bars)";
		sc.Input[IN_SW].SetInt(2); sc.Input[IN_SW].SetIntLimits(1, 5);
		sc.Input[IN_LIQ_WIN].Name = "01 Internal liquidity window (min)";
		sc.Input[IN_LIQ_WIN].SetInt(120); sc.Input[IN_LIQ_WIN].SetIntLimits(15, 720);
		sc.Input[IN_SET_WIN].Name = "01 Wait for trigger (min)";
		sc.Input[IN_SET_WIN].SetInt(60); sc.Input[IN_SET_WIN].SetIntLimits(5, 720);
		sc.Input[IN_PEND_MIN].Name = "01 Cancel limit after (min)";
		sc.Input[IN_PEND_MIN].SetInt(30); sc.Input[IN_PEND_MIN].SetIntLimits(5, 720);
		sc.Input[IN_TRADE_H].Name = "01 Close trade after (hours)";
		sc.Input[IN_TRADE_H].SetInt(4); sc.Input[IN_TRADE_H].SetIntLimits(1, 48);
		sc.Input[IN_MAX_SETUPS].Name = "01 Max setups at once";
		sc.Input[IN_MAX_SETUPS].SetInt(6); sc.Input[IN_MAX_SETUPS].SetIntLimits(1, 20);

		sc.Input[IN_NAR_TF].Name = "02 Narrative timeframe (min, 1440 = day)";
		sc.Input[IN_NAR_TF].SetInt(5); sc.Input[IN_NAR_TF].SetIntLimits(1, 1440);
		sc.Input[IN_NAR_SW].Name = "02 Narrative swing size (bars)";
		sc.Input[IN_NAR_SW].SetInt(3); sc.Input[IN_NAR_SW].SetIntLimits(1, 10);
		sc.Input[IN_MIN_LEG].Name = "02 Min leg size (x ATR)";
		sc.Input[IN_MIN_LEG].SetFloat(1.5); sc.Input[IN_MIN_LEG].SetFloatLimits(0, 1000);

		sc.Input[IN_GAP_MODE].Name = "03 Gap type";
		sc.Input[IN_GAP_MODE].SetCustomInputStrings("Fair value gap;Loose gap");
		sc.Input[IN_GAP_MODE].SetCustomInputIndex(0);
		sc.Input[IN_GAP_ATR].Name = "03 Min gap size (x ATR)";
		sc.Input[IN_GAP_ATR].SetFloat(0.1); sc.Input[IN_GAP_ATR].SetFloatLimits(0, 1000);
		sc.Input[IN_DISP].Name = "03 Displacement (x ATR)";
		sc.Input[IN_DISP].SetFloat(1.0); sc.Input[IN_DISP].SetFloatLimits(0.25, 1000);
		sc.Input[IN_CONF].Name = "03 Confirm candle (x ATR)";
		sc.Input[IN_CONF].SetFloat(0.5); sc.Input[IN_CONF].SetFloatLimits(0, 1000);
		sc.Input[IN_PDA_FVG].Name = "03 PD array: Fair value gap";
		sc.Input[IN_PDA_FVG].SetYesNo(1);
		sc.Input[IN_PDA_OB].Name = "03 PD array: Order block";
		sc.Input[IN_PDA_OB].SetYesNo(1);
		sc.Input[IN_PDA_EQ].Name = "03 PD array: Range 50%";
		sc.Input[IN_PDA_EQ].SetYesNo(1);
		sc.Input[IN_PDA_MIN].Name = "03 PD array life (min)";
		sc.Input[IN_PDA_MIN].SetInt(240); sc.Input[IN_PDA_MIN].SetIntLimits(15, 1440);

		sc.Input[IN_T_SWING].Name = "04 Target: Internal high / low";
		sc.Input[IN_T_SWING].SetYesNo(1);
		sc.Input[IN_T_RNG].Name = "04 Target: Narrative swing";
		sc.Input[IN_T_RNG].SetYesNo(1);
		sc.Input[IN_T_PD].Name = "04 Target: Prev day high / low";
		sc.Input[IN_T_PD].SetYesNo(1);
		sc.Input[IN_MIN_R].Name = "04 Min draw distance (R)";
		sc.Input[IN_MIN_R].SetFloat(1.0); sc.Input[IN_MIN_R].SetFloatLimits(0.25, 1000);

		sc.Input[IN_STOP_BUF].Name = "05 Stop buffer (ticks)";
		sc.Input[IN_STOP_BUF].SetInt(2); sc.Input[IN_STOP_BUF].SetIntLimits(0, 50);
		sc.Input[IN_MAX_STOP].Name = "05 Max stop (points, 0 = off)";
		sc.Input[IN_MAX_STOP].SetFloat(0); sc.Input[IN_MAX_STOP].SetFloatLimits(0, 1000000);
		sc.Input[IN_BE].Name = "05 Move stop to entry after TP1";
		sc.Input[IN_BE].SetYesNo(0);
		sc.Input[IN_SIZE].Name = "05 Sizing on entry label";
		sc.Input[IN_SIZE].SetYesNo(0);
		sc.Input[IN_RISK].Name = "05 Risk per trade ($)";
		sc.Input[IN_RISK].SetFloat(300); sc.Input[IN_RISK].SetFloatLimits(0, 100000000);

		sc.Input[IN_MODE].Name = "06 Detail level";
		sc.Input[IN_MODE].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_TF_LIMIT].Name = "06 Hide above timeframe (min)";
		sc.Input[IN_TF_LIMIT].SetInt(15); sc.Input[IN_TF_LIMIT].SetIntLimits(1, 1440);
		sc.Input[IN_LOOK].Name = "06 How far back";
		sc.Input[IN_LOOK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOK].SetCustomInputIndex(1);
		sc.Input[IN_MAX_PDA_VIS].Name = "06 PD arrays shown";
		sc.Input[IN_MAX_PDA_VIS].SetInt(4); sc.Input[IN_MAX_PDA_VIS].SetIntLimits(1, 20);
		sc.Input[IN_MAX_TRADE_VIS].Name = "06 Closed trades shown";
		sc.Input[IN_MAX_TRADE_VIS].SetInt(8); sc.Input[IN_MAX_TRADE_VIS].SetIntLimits(1, 40);
		sc.Input[IN_HIDE_DONE].Name = "06 Hide stopped-out trades";
		sc.Input[IN_HIDE_DONE].SetYesNo(1);
		sc.Input[IN_ZONES].Name = "06 Show gaps and pd arrays";
		sc.Input[IN_ZONES].SetYesNo(1);
		sc.Input[IN_SWEEP].Name = "06 Show sweep and protected level";
		sc.Input[IN_SWEEP].SetYesNo(1);
		sc.Input[IN_TRIG].Name = "06 Show inversion line";
		sc.Input[IN_TRIG].SetYesNo(1);
		sc.Input[IN_STAGE].Name = "06 Show stage tags";
		sc.Input[IN_STAGE].SetYesNo(1);
		sc.Input[IN_PEND].Name = "06 Show pending setups";
		sc.Input[IN_PEND].SetYesNo(1);
		sc.Input[IN_PLAN].Name = "06 Show SL / TP lines";
		sc.Input[IN_PLAN].SetYesNo(1);
		sc.Input[IN_LABELS].Name = "06 Show labels";
		sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_XTEXT].Name = "06 Show SL / TP text";
		sc.Input[IN_XTEXT].SetYesNo(0);
		sc.Input[IN_PRICES].Name = "06 Show prices on labels";
		sc.Input[IN_PRICES].SetYesNo(1);
		sc.Input[IN_RES_TXT].Name = "06 Show result on closed trades";
		sc.Input[IN_RES_TXT].SetYesNo(0);
		sc.Input[IN_EXT].Name = "06 Line extension (bars)";
		sc.Input[IN_EXT].SetInt(12); sc.Input[IN_EXT].SetIntLimits(2, 100);
		sc.Input[IN_TAIL].Name = "06 Entry line tail (bars)";
		sc.Input[IN_TAIL].SetInt(6); sc.Input[IN_TAIL].SetIntLimits(1, 60);

		sc.Input[IN_PRESET].Name = "07 Style preset";
		sc.Input[IN_PRESET].SetCustomInputStrings("Default;Clean");
		sc.Input[IN_PRESET].SetCustomInputIndex(0);
		sc.Input[IN_C_LONG].Name = "07 Long";
		sc.Input[IN_C_LONG].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_C_SHORT].Name = "07 Short";
		sc.Input[IN_C_SHORT].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_C_ZONE].Name = "07 Gap / PD array";
		sc.Input[IN_C_ZONE].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_ZONE_TR].Name = "07 Gap / PD array transparency";
		sc.Input[IN_ZONE_TR].SetInt(88); sc.Input[IN_ZONE_TR].SetIntLimits(50, 98);
		sc.Input[IN_C_INV].Name = "07 Inversion";
		sc.Input[IN_C_INV].SetColor(RGB(0, 0, 0));
		sc.Input[IN_INV_ST].Name = "07 Inversion style";
		sc.Input[IN_INV_ST].SetCustomInputStrings(LS);
		sc.Input[IN_INV_ST].SetCustomInputIndex(0);
		sc.Input[IN_C_PEND].Name = "07 Pending";
		sc.Input[IN_C_PEND].SetColor(RGB(0x55, 0x5A, 0x63));
		sc.Input[IN_PEND_ST].Name = "07 Pending style";
		sc.Input[IN_PEND_ST].SetCustomInputStrings(LS);
		sc.Input[IN_PEND_ST].SetCustomInputIndex(1);
		sc.Input[IN_PEND_T].Name = "07 Pending limit transparency (not drawable on lines)";
		sc.Input[IN_PEND_T].SetInt(60); sc.Input[IN_PEND_T].SetIntLimits(0, 100);
		sc.Input[IN_C_RISK].Name = "07 SL / TP";
		sc.Input[IN_C_RISK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_RISK_ST].Name = "07 SL / TP style";
		sc.Input[IN_RISK_ST].SetCustomInputStrings(LS);
		sc.Input[IN_RISK_ST].SetCustomInputIndex(2);
		sc.Input[IN_RISK_W].Name = "07 SL / TP width";
		sc.Input[IN_RISK_W].SetInt(1); sc.Input[IN_RISK_W].SetIntLimits(1, 4);
		sc.Input[IN_E_W].Name = "07 Entry line width";
		sc.Input[IN_E_W].SetInt(2); sc.Input[IN_E_W].SetIntLimits(1, 4);
		sc.Input[IN_L_SZ].Name = "07 Text size: context";
		sc.Input[IN_L_SZ].SetCustomInputStrings(SZ);
		sc.Input[IN_L_SZ].SetCustomInputIndex(0);
		sc.Input[IN_X_SZ].Name = "07 Text size: SL / TP";
		sc.Input[IN_X_SZ].SetCustomInputStrings(SZ);
		sc.Input[IN_X_SZ].SetCustomInputIndex(0);
		sc.Input[IN_E_SZ].Name = "07 Text size: entry";
		sc.Input[IN_E_SZ].SetCustomInputStrings(SZ);
		sc.Input[IN_E_SZ].SetCustomInputIndex(1);

		sc.Input[IN_PANEL].Name = "08 Show panel";
		sc.Input[IN_PANEL].SetYesNo(0);
		sc.Input[IN_PANEL_BG].Name = "08 Card background";
		sc.Input[IN_PANEL_BG].SetYesNo(1);
		sc.Input[IN_PANEL_POS].Name = "08 Position";
		sc.Input[IN_PANEL_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_PANEL_POS].SetCustomInputIndex(0);
		sc.Input[IN_PANEL_SZ].Name = "08 Text size";
		sc.Input[IN_PANEL_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_PANEL_SZ].SetCustomInputIndex(1);
		sc.Input[IN_COMPACT].Name = "08 Compact";
		sc.Input[IN_COMPACT].SetYesNo(0);
		sc.Input[IN_PANEL_COLOR].Name = "08 Panel text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0xB2, 0xB5, 0xBE));
		sc.Input[IN_PANEL_BG_COLOR].Name = "08 Panel background color (Sierra only)";
		sc.Input[IN_PANEL_BG_COLOR].SetColor(RGB(0x1E, 0x22, 0x2D));

		sc.Input[IN_ALERTS].Name = "09 Enable alerts (Sierra only)";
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
	const int model = (int)sc.Input[IN_MODEL].GetIndex();
	in.runInv = model != 1;
	in.runCont = model != 0;
	in.dirMode = (int)sc.Input[IN_DIR].GetIndex();
	in.filtered = (int)sc.Input[IN_RULES].GetIndex() == 1;
	in.turtle = (int)sc.Input[IN_MANIP].GetIndex() == 1;
	in.retrace = (int)sc.Input[IN_ENTRY].GetIndex() == 1;
	in.macro = sc.Input[IN_MACRO].GetYesNo() != 0;
	in.sw = sc.Input[IN_SW].GetInt();
	in.liqWin = sc.Input[IN_LIQ_WIN].GetInt();
	in.setWin = sc.Input[IN_SET_WIN].GetInt();
	in.pendMin = sc.Input[IN_PEND_MIN].GetInt();
	in.tradeH = sc.Input[IN_TRADE_H].GetInt();
	in.maxSetups = sc.Input[IN_MAX_SETUPS].GetInt();
	const int narTf = sc.Input[IN_NAR_TF].GetInt();
	in.narSw = sc.Input[IN_NAR_SW].GetInt();
	in.minLeg = sc.Input[IN_MIN_LEG].GetFloat();
	in.gStrict = (int)sc.Input[IN_GAP_MODE].GetIndex() == 0;
	in.gapAtr = sc.Input[IN_GAP_ATR].GetFloat();
	in.disp = sc.Input[IN_DISP].GetFloat();
	in.conf = sc.Input[IN_CONF].GetFloat();
	in.pdaFvg = sc.Input[IN_PDA_FVG].GetYesNo() != 0;
	in.pdaOb = sc.Input[IN_PDA_OB].GetYesNo() != 0;
	in.pdaEq = sc.Input[IN_PDA_EQ].GetYesNo() != 0;
	in.pdaMin = sc.Input[IN_PDA_MIN].GetInt();
	in.tSwing = sc.Input[IN_T_SWING].GetYesNo() != 0;
	in.tRng = sc.Input[IN_T_RNG].GetYesNo() != 0;
	in.tPd = sc.Input[IN_T_PD].GetYesNo() != 0;
	in.minR = sc.Input[IN_MIN_R].GetFloat();
	in.stopBuf = sc.Input[IN_STOP_BUF].GetInt();
	in.maxStop = sc.Input[IN_MAX_STOP].GetFloat();
	in.beOn = sc.Input[IN_BE].GetYesNo() != 0;
	const bool sizeOn = sc.Input[IN_SIZE].GetYesNo() != 0;
	const double riskUsd = sc.Input[IN_RISK].GetFloat();
	const bool full = (int)sc.Input[IN_MODE].GetIndex() == 1;
	const int tfLimit = sc.Input[IN_TF_LIMIT].GetInt();
	const int look = (int)sc.Input[IN_LOOK].GetIndex();
	const int maxPdaVis = sc.Input[IN_MAX_PDA_VIS].GetInt();
	const int maxTradeVis = sc.Input[IN_MAX_TRADE_VIS].GetInt();
	const bool hideDone = sc.Input[IN_HIDE_DONE].GetYesNo() != 0;
	const bool zonesOn = sc.Input[IN_ZONES].GetYesNo() != 0;
	const bool sweepOn = sc.Input[IN_SWEEP].GetYesNo() != 0;
	const bool trigOn = sc.Input[IN_TRIG].GetYesNo() != 0;
	const bool stageOn = sc.Input[IN_STAGE].GetYesNo() != 0;
	const bool pendOn = sc.Input[IN_PEND].GetYesNo() != 0;
	const bool planOn = sc.Input[IN_PLAN].GetYesNo() != 0;
	const bool labelsOn = sc.Input[IN_LABELS].GetYesNo() != 0;
	const bool xText = sc.Input[IN_XTEXT].GetYesNo() != 0;
	const bool pricesOn = sc.Input[IN_PRICES].GetYesNo() != 0;
	const bool resTxtOn = sc.Input[IN_RES_TXT].GetYesNo() != 0;
	const int extBars = sc.Input[IN_EXT].GetInt();
	const int tailBars = sc.Input[IN_TAIL].GetInt();
	const bool clean = (int)sc.Input[IN_PRESET].GetIndex() == 1;
	const COLORREF BLACK = RGB(0, 0, 0);
	auto fc = [&](COLORREF c) -> COLORREF { return clean ? BLACK : c; };
	const COLORREF cLong = sc.Input[IN_C_LONG].GetColor();
	const COLORREF cShort = sc.Input[IN_C_SHORT].GetColor();
	const COLORREF cZone = sc.Input[IN_C_ZONE].GetColor();
	const int zoneTr = sc.Input[IN_ZONE_TR].GetInt();
	const COLORREF cInv = sc.Input[IN_C_INV].GetColor();
	auto lsIdx = [](int idx) -> int { return idx == 0 ? LS_SOLID : idx == 1 ? LS_DASHED : LS_DOTTED; };
	const int invSt = lsIdx((int)sc.Input[IN_INV_ST].GetIndex());
	const COLORREF cPend = sc.Input[IN_C_PEND].GetColor();
	const int pendSt = lsIdx((int)sc.Input[IN_PEND_ST].GetIndex());
	const COLORREF cRisk = sc.Input[IN_C_RISK].GetColor();
	const int riskSt = lsIdx((int)sc.Input[IN_RISK_ST].GetIndex());
	const int riskW = sc.Input[IN_RISK_W].GetInt();
	const int eW = sc.Input[IN_E_W].GetInt();
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	auto fsz = [&](int idx) -> int { return FONT_SIZES[(std::min)(4, (std::max)(0, idx))]; };
	const int lSz = fsz((int)sc.Input[IN_L_SZ].GetIndex());
	const int xSz = fsz((int)sc.Input[IN_X_SZ].GetIndex());
	const int eSz = fsz((int)sc.Input[IN_E_SZ].GetIndex());
	const bool panelOn = sc.Input[IN_PANEL].GetYesNo() != 0;
	const bool panelBg = sc.Input[IN_PANEL_BG].GetYesNo() != 0;
	const int panelPos = (int)sc.Input[IN_PANEL_POS].GetIndex();
	const int panelSz = fsz((std::min)(3, (int)sc.Input[IN_PANEL_SZ].GetIndex()));
	const bool compact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const COLORREF panelBgColor = sc.Input[IN_PANEL_BG_COLOR].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	const int tfSec = sc.SecondsPerBar;
	const int64_t tfMs = (int64_t)tfSec * 1000;
	const bool isStandard = tfSec > 0;
	const bool chartOk = isStandard && tfSec < 86400 && tfSec <= narTf * 60;
	const bool mkOk = chartOk && tfSec <= tfLimit * 60;
	const int64_t narMs = (int64_t)narTf * 60000;
	const bool narDaily = narTf >= 1440;
	const double tick = sc.TickSize;
	const double pv = sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 0.0;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	// ---- closed-bar processing (Pine: if chartOk and barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));

		// chart ATR(14), every bar like Pine
		S.atrC.Add(H, L, C);
		const double atrC = S.atrC.atr;

		// narrative timeframe (request.security, lookahead_on, values [1])
		bool rEv = false;
		{
			const int64_t bucket = narDaily ? (int64_t)sc.GetTradingDayDate(sc.BaseDateTimeIn[i]) : (time >= 0 ? time / narMs : -((-time + narMs - 1) / narMs));
			if (bucket != S.nBucket)
			{
				if (S.nBucket != INT64_MIN)
				{
					// previous narrative bar is complete
					S.hH.push_back(S.nH); S.hL.push_back(S.nL); S.hT.push_back(S.nT);
					while (S.hT.size() > 64) { S.hH.pop_front(); S.hL.pop_front(); S.hT.pop_front(); }
					S.atrN.Add(S.nH, S.nL, S.nC);
					const int n = in.narSw;
					const int sz = (int)S.hT.size();
					double ph = NA_D, pl = NA_D;
					if (sz >= 2 * n + 1)
					{
						const int c = sz - 1 - n;
						bool okH = true, okL = true;
						for (int k = sz - 1 - 2 * n; k <= sz - 1; ++k)
						{
							if (k == c) continue;
							if (!(S.hH[k] < S.hH[c])) okH = false;
							if (!(S.hL[k] > S.hL[c])) okL = false;
						}
						if (okH) ph = S.hH[c];
						if (okL) pl = S.hL[c];
					}
					const int64_t prevPt = S.rPt;
					S.rPh = ph; S.rPl = pl; S.rAtr = S.atrN.atr;
					S.rPt = sz >= n + 1 ? S.hT[sz - 1 - n] : NA_T;
					rEv = !naT(S.rPt) && !naT(prevPt) && S.rPt != prevPt;
				}
				S.nBucket = bucket;
				S.nH = H; S.nL = L; S.nC = C;
				S.nT = narDaily ? time : bucket * narMs;
			}
			else
			{
				if (H > S.nH) S.nH = H;
				if (L < S.nL) S.nL = L;
				S.nC = C;
			}
		}

		// prev day high / low (request.security "D", [1], lookahead_on)
		{
			const int day = sc.GetTradingDayDate(sc.BaseDateTimeIn[i]);
			if (day != S.curDay)
			{
				if (S.curDay != INT_MIN) { S.pdh = S.dH; S.pdl = S.dL; }
				S.curDay = day; S.dH = H; S.dL = L;
			}
			else
			{
				if (H > S.dH) S.dH = H;
				if (L < S.dL) S.dL = L;
			}
		}

		if (!chartOk)
			continue;

		const double pLo = PivotLow(sc.Low, i, in.sw);
		const double pHi = PivotHigh(sc.High, i, in.sw);
		const bool atrOk = !naD(atrC);
		bool bullGap = false, bearGap = false;
		double bTop = NA_D, bBot = NA_D, sTop = NA_D, sBot = NA_D;
		double body1 = NA_D;
		if (i >= 2)
		{
			bTop = in.gStrict ? L : (std::min)(O, C);
			bBot = in.gStrict ? (double)sc.High[i - 2] : (std::max)((double)sc.Open[i - 2], (double)sc.Close[i - 2]);
			sTop = in.gStrict ? (double)sc.Low[i - 2] : (std::min)((double)sc.Open[i - 2], (double)sc.Close[i - 2]);
			sBot = in.gStrict ? H : (std::max)(O, C);
			bullGap = atrOk && bTop - bBot >= in.gapAtr * atrC && bTop - bBot > 0;
			bearGap = atrOk && sTop - sBot >= in.gapAtr * atrC && sTop - sBot > 0;
		}
		const double O1 = i >= 1 ? (double)sc.Open[i - 1] : NA_D;
		const double C1 = i >= 1 ? (double)sc.Close[i - 1] : NA_D;
		const double H1 = i >= 1 ? (double)sc.High[i - 1] : NA_D;
		const double L1 = i >= 1 ? (double)sc.Low[i - 1] : NA_D;
		const int64_t time1 = i >= 1 ? UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i - 1], TIMEZONE_UTC)) : NA_T;
		if (i >= 1) body1 = std::fabs(C1 - O1);
		const double body0 = std::fabs(C - O);
		// minute(time, NY): New York offsets are whole hours, so the NY minute equals the UTC minute
		const int mn = (int)(((time / 60000) % 60 + 60) % 60);
		const bool macroOk = mn >= 45 || mn < 15;

		// chart swings
		if (!naD(pLo))
		{
			const int64_t tc = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i - in.sw], TIMEZONE_UTC));
			S.plP.push_back(pLo); S.plT.push_back(tc);
			if ((int)S.plP.size() > PIV_CAP) { S.plP.pop_front(); S.plT.pop_front(); }
		}
		if (!naD(pHi))
		{
			const int64_t tc = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i - in.sw], TIMEZONE_UTC));
			S.phP.push_back(pHi); S.phT.push_back(tc);
			if ((int)S.phP.size() > PIV_CAP) { S.phP.pop_front(); S.phT.pop_front(); }
		}
		if (rEv)
		{
			if (!naD(S.rPh)) RPivot(S, in, 1, S.rPh, S.rPt, S.rAtr, time, i);
			if (!naD(S.rPl)) RPivot(S, in, -1, S.rPl, S.rPt, S.rAtr, time, i);
		}
		// f_regGap
		if (in.runInv)
		{
			if (bullGap) S.cgs.push_back(Zone{ 1, bTop, bBot, bBot, time1, i, ZK_GAP, true, false, NA_T });
			if (bearGap) S.cgs.push_back(Zone{ -1, sTop, sBot, sTop, time1, i, ZK_GAP, true, false, NA_T });
			if ((int)S.cgs.size() > GAP_CAP) S.cgs.pop_front();
		}
		// f_regPda
		if (in.runCont)
		{
			const bool dispUp = i >= 1 && C1 > O1 && atrOk && body1 >= in.disp * atrC;
			const bool dispDn = i >= 1 && C1 < O1 && atrOk && body1 >= in.disp * atrC;
			if (in.pdaFvg && bullGap && dispUp)
				S.pdas.push_back(Zone{ 1, bTop, bBot, bBot, time1, i, ZK_FVG, true, false, NA_T });
			if (in.pdaFvg && bearGap && dispDn)
				S.pdas.push_back(Zone{ -1, sTop, sBot, sTop, time1, i, ZK_FVG, true, false, NA_T });
			if (i >= 1 && in.pdaOb && C > O && C > H1 && C1 < O1 && atrOk && body0 >= in.disp * atrC)
				S.pdas.push_back(Zone{ 1, H1, L1, L1, time1, i, ZK_OB, true, false, NA_T });
			if (i >= 1 && in.pdaOb && C < O && C < L1 && C1 > O1 && atrOk && body0 >= in.disp * atrC)
				S.pdas.push_back(Zone{ -1, H1, L1, H1, time1, i, ZK_OB, true, false, NA_T });
			if ((int)S.pdas.size() > ZONE_CAP) S.pdas.pop_front();
		}
		// f_pdaStep
		for (Zone& z : S.pdas)
		{
			if (z.alive)
			{
				if (time - z.t > (int64_t)in.pdaMin * 60000) { z.alive = false; z.tEnd = time; }
				else if (z.dir == 1 ? C < z.kill : C > z.kill) { z.alive = false; z.tEnd = time; }
			}
		}
		// sweeps
		bool hL, hLt, hS, hSt; double pL, pLt, pS, pSt; int64_t tL, tLt, tS, tSt;
		Liq(S, in, 1, H, L, C, time, hL, pL, tL, hLt, pLt, tLt);
		Liq(S, in, -1, H, L, C, time, hS, pS, tS, hSt, pSt, tSt);
		S.lqHit[0] = hL; S.lqP[0] = pL; S.lqT[0] = tL;
		S.lqHit[1] = hS; S.lqP[1] = pS; S.lqT[1] = tS;

		Bar b{ i, time, O, H, L, C, H1, L1, body0, atrC, macroOk, tick };
		bool longSig = false, shortSig = false;
		for (size_t k = 0; k < S.setups.size(); ++k)
		{
			Setup& s = S.setups[k];
			if (s.st >= 2 && s.st <= 4)
			{
				int r = Step(S, s, in, b);
				if (r == 1) longSig = true;
				if (r == -1) shortSig = true;
			}
		}
		if (in.runInv)
		{
			if (in.turtle ? hLt : hL) SeedInv(S, in, 1, in.turtle ? pLt : pL, in.turtle ? tLt : tL, b);
			if (in.turtle ? hSt : hS) SeedInv(S, in, -1, in.turtle ? pSt : pS, in.turtle ? tSt : tS, b);
		}
		if (in.runCont)
			SeedCont(S, in, b);
		int guard = 0;
		while (S.setups.size() > 80 && guard < 100)
		{
			Setup q = S.setups.front();
			S.setups.pop_front();
			if (q.st >= 2 && q.st <= 4)
				S.setups.push_back(q);
			guard += 1;
		}

		// alertcondition(): only on a newly closed bar, never on history
		if (alertsOn && i == lastClosed && !sc.IsFullRecalculation)
		{
			if (longSig) sc.SetAlert(1, i, "SNM+ long entry");
			if (shortSig) sc.SetAlert(1, i, "SNM- short entry");
		}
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
		r_UsedLines = r_UsedLabels = r_UsedBoxes = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	auto price = [&](double p) -> std::string {
		if (naD(p)) return "-";
		return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars());
	};

	// ---- drawing pass (Pine: if barstate.islast) ----
	Drawer D;
	const int64_t lastBarTime = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
	const int lbDays = look == 0 ? 1 : look == 1 ? 7 : look == 2 ? 31 : 36500;
	const int64_t cutT = lastBarTime - (int64_t)lbDays * DAY_MS;
	const COLORREF GRAY = RGB(0x78, 0x7B, 0x86);   // Pine color.gray

	auto zoneDraw = [&](int64_t x1, double hi, double lo, int64_t x2, const std::string& txt, bool alive) {
		if (x2 > x1)
		{
			if (hi - lo > tick)
			{
				D.Bx(x1, hi, x2, lo, fc(cZone), alive ? zoneTr : (std::min)(zoneTr + 6, 100));
				D.Ln(x1, (hi + lo) / 2, x2, (hi + lo) / 2, fc(cRisk), LS_DOTTED, 1);
			}
			else
				D.Ln(x1, hi, x2, hi, fc(cRisk), LS_DOTTED, 1);
			if (labelsOn)
				D.Lb(x1, (hi + lo) / 2, txt, ST_LEFT, fc(cRisk), lSz);
		}
	};

	if (mkOk)
	{
		const int64_t xr = lastBarTime + extBars * tfMs;

		// f_drawPdas
		if (zonesOn)
		{
			int shown = 0;
			for (int k = (int)S.pdas.size() - 1; k >= 0; --k)
			{
				const Zone& z = S.pdas[k];
				bool vis = shown < maxPdaVis && !z.used && z.t >= cutT && (z.alive || (full && !naT(z.tEnd) && z.tEnd >= cutT));
				if (vis)
				{
					shown += 1;
					zoneDraw(z.t, z.hi, z.lo, z.alive ? xr : z.tEnd, std::string(ZK_NAME[z.kind]) + (z.dir == 1 ? " BULL" : " BEAR"), z.alive);
				}
			}
		}

		// f_drawSetups
		int closedShown = 0;
		for (int k = (int)S.setups.size() - 1; k >= 0; --k)
		{
			const Setup& s = S.setups[k];
			bool act = s.st >= 2 && s.st <= 4;
			bool cl = s.st == 5 && closedShown < maxTradeVis && !(hideDone && (s.res == 1 || s.res == 5 || s.res == 6));
			if (!((act || cl) && s.tArm >= cutT))
				continue;
			if (cl) closedShown += 1;

			// f_drawSetup
			const int d = s.dir;
			const bool inv = s.inv;
			const COLORREF dc = fc(d == 1 ? cLong : cShort);
			const bool done = s.st == 5;
			const bool bad = done && (s.res == 1 || s.res == 5 || s.res == 6);
			const COLORREF ec = bad ? GRAY : dc;
			const int64_t xe = (s.st == 4 || s.st == 5) ? s.tFill + tailBars * tfMs : xr;
			const int sty = d == 1 ? ST_UP : ST_DOWN;
			const char* nm = inv ? "INV" : "CONT";
			const double rpc = std::fabs(s.entry - s.stop) * pv;
			const int nc = rpc > 0 ? (int)std::floor(riskUsd / rpc) : 0;
			const double usd = nc * rpc;
			if (sweepOn)
			{
				if (s.manip && !naT(s.swT) && !naD(s.swP))
				{
					D.Ln(s.swT, s.swP, s.extT, s.swP, fc(cRisk), LS_DOTTED, 1);
					if (labelsOn)
						D.Lb(s.swT, s.swP, "$$$", d == 1 ? ST_DOWN : ST_UP, fc(cRisk), lSz);
				}
				D.Ln(s.extT, s.extP, s.st == 2 ? xr : xe, s.extP, fc(cRisk), LS_DOTTED, 1);
				if (labelsOn)
					D.Lb(s.st == 2 ? xr : xe, s.extP, "PROT " + price(s.extP), ST_LEFT, fc(cRisk), lSz);
			}
			if (zonesOn && !naT(s.zT) && !naD(s.zHi))
				zoneDraw(s.zT, s.zHi, s.zLo, s.st <= 3 ? xr : xe, inv ? std::string("GAP") : std::string(s.zKind >= 0 ? ZK_NAME[s.zKind] : ""), true);
			if (s.st == 2)
			{
				if (pendOn)
				{
					if (inv && !naD(s.zHi))
					{
						double lv = d == 1 ? s.zHi : s.zLo;
						D.Ln(s.zT, lv, xr, lv, fc(cPend), pendSt, 1);
						if (labelsOn)
							D.Lb(xr, lv, "INV? " + price(lv), ST_LEFT, fc(cPend), lSz);
					}
					if (stageOn && labelsOn)
						D.Lb(s.extT, s.extP, inv ? "SWEEP" : "REBAL", sty, fc(cPend), lSz);
				}
			}
			else
			{
				if (inv && trigOn && !naD(s.zHi))
				{
					double lv = d == 1 ? s.zHi : s.zLo;
					D.Ln(s.zT, lv, s.tPlan, lv, fc(cInv), invSt, 1);
					if (labelsOn)
						D.Lb(s.tPlan, lv, "INV", ST_LEFT, fc(cInv), lSz);
				}
				if (s.st == 3 && pendOn)
				{
					// Pine color.new(dc, pendT) / color.new(cRisk, 45): full colour in Sierra
					const COLORREF pk = dc;
					D.Ln(s.tPlan, s.entry, xr, s.entry, pk, pendSt, eW);
					if (labelsOn)
						D.Lb(xr, s.entry, "LIMIT " + price(s.entry), ST_LEFT, pk, eSz);
					if (planOn)
					{
						const COLORREF pc = fc(cRisk);
						D.Ln(s.tPlan, s.stop, xr, s.stop, pc, riskSt, riskW);
						D.Ln(s.tPlan, s.tp1, xr, s.tp1, pc, riskSt, riskW);
						if (!naD(s.tp2))
							D.Ln(s.tPlan, s.tp2, xr, s.tp2, pc, riskSt, riskW);
						if (labelsOn && xText)
						{
							D.Lb(xr, s.stop, pricesOn ? "SL " + price(s.stop) : std::string("SL"), ST_LEFT, pc, xSz);
							D.Lb(xr, s.tp1, pricesOn ? "TP1 " + s.n1 + " " + price(s.tp1) : "TP1 " + s.n1, ST_LEFT, pc, xSz);
							if (!naD(s.tp2))
								D.Lb(xr, s.tp2, pricesOn ? "TP2 " + s.n2 + " " + price(s.tp2) : "TP2 " + s.n2, ST_LEFT, pc, xSz);
						}
					}
				}
				if (s.st == 4 || s.st == 5)
				{
					D.Ln(s.tPlan, s.entry, xe, s.entry, ec, LS_SOLID, eW);
					if (labelsOn)
					{
						std::string tag = std::string(nm) + (d == 1 ? "+" : "-");
						if (sizeOn)
						{
							char buf[64];
							snprintf(buf, sizeof(buf), " %d contracts = $%lld", nc, (long long)std::llround(usd));
							tag += buf;
						}
						if (done && resTxtOn)
							tag += std::string(" ") + ResTxt(s.res);
						D.Lb(xe, s.entry, tag, ST_LEFT, ec, eSz);
					}
					if (planOn)
					{
						const COLORREF rc = fc(cRisk);
						const COLORREF beC = clean ? BLACK : RGB(0xFF, 0x98, 0x00);
						D.Ln(s.tFill, s.stop, xe, s.stop, rc, riskSt, riskW);
						D.Ln(s.tFill, s.tp1, xe, s.tp1, rc, riskSt, riskW);
						if (!naD(s.tp2))
							D.Ln(s.tFill, s.tp2, xe, s.tp2, rc, riskSt, riskW);
						if (s.tp1Hit && in.beOn)
							D.Ln(s.tFill, s.entry, xe, s.entry, beC, riskSt, riskW);
						if (labelsOn && xText)
						{
							D.Lb(xe, s.stop, pricesOn ? "SL " + price(s.stop) : std::string("SL"), ST_LEFT, rc, xSz);
							D.Lb(xe, s.tp1, pricesOn ? "TP1 " + s.n1 + " " + price(s.tp1) : "TP1 " + s.n1, ST_LEFT, rc, xSz);
							if (!naD(s.tp2))
								D.Lb(xe, s.tp2, pricesOn ? "TP2 " + s.n2 + " " + price(s.tp2) : "TP2 " + s.n2, ST_LEFT, rc, xSz);
							if (s.tp1Hit && in.beOn)
								D.Lb(xe, s.entry, "BE", ST_LEFT, beC, xSz);
						}
					}
				}
			}
		}
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

	const int lineFirst = (std::max)(0, (int)D.lines.size() - MAX_LINES);
	int usedLines = 0;
	for (int k = lineFirst; k < (int)D.lines.size(); ++k)
	{
		const DLine& l = D.lines[k];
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
		t.LineStyle = (SubgraphLineStyles)(l.st == LS_SOLID ? LINESTYLE_SOLID : l.st == LS_DASHED ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
		++usedLines;
	}

	const int boxFirst = (std::max)(0, (int)D.boxes.size() - MAX_BOXES);
	int usedBoxes = 0;
	for (int k = boxFirst; k < (int)D.boxes.size(); ++k)
	{
		const DBox& bx = D.boxes[k];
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
		// Pine border is 100% transparent: no outline
		t.Color = bx.fill;
		t.SecondaryColor = bx.fill;
		t.TransparencyLevel = bx.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	}

	const int labelFirst = (std::max)(0, (int)D.labels.size() - MAX_LABELS);
	int usedLabels = 0;
	for (int k = labelFirst; k < (int)D.labels.size(); ++k)
	{
		const DLabel& g = D.labels[k];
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
		t.TextAlignment = g.style == ST_LEFT ? (DT_LEFT | DT_VCENTER) : g.style == ST_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (panelOn)
	{
		const Setup* ps = nullptr;
		int best = 0;
		for (const Setup& q : S.setups)
		{
			int rank = q.st >= 2 && q.st <= 4 ? q.st : q.st == 5 ? 1 : 0;
			if (rank > 0 && rank >= best) { best = rank; ps = &q; }
		}
		int pdaN = 0;
		for (const Zone& z : S.pdas)
			if (z.alive) pdaN += 1;
		std::string stage = "WAIT";
		if (ps != nullptr)
		{
			stage = ps->st == 2 ? "ARMED" : ps->st == 3 ? "LIMIT" : ps->st == 4 ? "IN TRADE" : ResTxt(ps->res);
			stage += ps->dir == 1 ? " L" : " S";
		}
		if (!isStandard) stage = "STANDARD CHART";
		else if (!chartOk) stage = "CHART TOO HIGH";
		const std::string narTxt = Nar(S, 1) ? "BULL" : Nar(S, -1) ? "BEAR" : "-";
		const std::string setTxt = ps == nullptr ? "-" : std::string(ps->inv ? "inverse " : "cont ") + (ps->dir == 1 ? "long" : "short");
		const std::string trgTxt = ps == nullptr ? "-" : ps->inv ? price(ps->dir == 1 ? ps->zHi : ps->zLo) : std::string(ps->zKind >= 0 ? ZK_NAME[ps->zKind] : "-");
		const std::string entTxt = ps == nullptr || naD(ps->entry) ? "-" : price(ps->entry);
		const std::string stpTxt = ps == nullptr || naD(ps->stop) ? "-" : price(ps->stop);
		const std::string drwTxt = ps == nullptr || naD(ps->tp1) ? "-" : ps->n1 + " " + Fmt1(std::fabs(ps->tp1 - ps->entry) / ps->risk) + "R";
		const std::string title = model == 2 ? "SALMAN BOTH+" : in.runInv ? "SALMAN INVERSE+" : "SALMAN CONT+";

		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 16) key += ' ';
			return key + v + "\n";
		};
		std::string txt = row(title, stage);
		txt += row("NARRATIVE", narTxt);
		if (compact)
		{
			txt += row("LAST", S.msg1);
			txt += row("BLOCK", S.msg0);
		}
		else
		{
			txt += row("PD ARRAYS", in.runCont ? std::to_string(pdaN) + " live" : std::string("n/a"));
			txt += row("SETUP", setTxt);
			txt += row("TRIGGER", trgTxt);
			txt += row("ENTRY", entTxt);
			txt += row("STOP", stpTxt);
			txt += row("DRAW", drwTxt);
			txt += row("LAST", S.msg1);
			txt += row("BLOCK", S.msg0);
		}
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
		const bool right = panelPos == 0 || panelPos == 1;
		const bool top = panelPos == 0 || panelPos == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = panelSz;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = panelBg ? 0 : 1;
		t.FontBackColor = panelBgColor;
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
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedPanel = usedPanel;
}
