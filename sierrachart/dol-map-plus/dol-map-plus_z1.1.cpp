#include "sierrachart.h"
SCDLLName("DOL Map+ z1.1")

/*
  DOL Map+  -  Sierra Chart ACSIL port, version z1.1

  Original: "DOL Map+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/dol-map-plus/dol-map-plus.pine in this repository.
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
    - Pools, equal levels, swing lists, measured levels (Trk) and the stats
      table live in one persistent State. They change only on closed bars, like
      the Pine `barstate.isconfirmed` block; each closed bar is processed once.
    - Times are UTC milliseconds like Pine `time`; session, data-candle and
      clock logic use New York time.
    - The `barstate.islast` drawing pass runs on every update of the last bar,
      using that bar's close and its forming ATR, like Pine on the realtime bar.
    - Ended-pool marks are kept in a list capped at "Ended pools kept", like the
      Pine eLn / eLb arrays.

  Differences from the Pine version
    - Previous day / week (request.security "D"/"W") are built from the chart's
      own bars, with Sierra's trading-day date and Monday-based weeks. The first
      day (week) loaded has no PD (PW) pool.
    - Sessions are two hhmm inputs (New York time) each; a bar is in session when
      its open time is inside [start, end), wrapping past midnight. No weekday
      filter (the Pine defaults use every day).
    - ta.pivothigh / ta.pivotlow: assumed "centre strictly higher (lower) than
      every other bar of the window"; Pine does not document ties.
    - "Lookback" compares with the last chart bar's close time instead of Pine
      `timenow` (wall clock), so on a closed market the window ends at the last
      bar rather than now.
    - Line transparency (tier fade 25 / 50 %, ended marks 40 %, label connectors
      45 %) cannot be drawn: Sierra line drawings have no alpha. Lines are drawn
      at full colour; S/A pools keep their width 2.
    - Label spacing uses the bars visible at the latest update
      (sc.IndexOfFirstVisibleBar / IndexOfLastVisibleBar) instead of Pine's
      chart.left/right_visible_bar_time; Sierra does not recalculate on scroll.
    - Tooltips do not exist in Sierra and are not drawn. The zero-width
      watermark characters are omitted; the credit row is kept.
    - The panel (Pine table) is one fixed-position monospace text drawing with
      one colour (input "Panel text color"). Cell backgrounds are not drawn, and
      stats rows below "Min events" (grey in Pine) end with "(low n)".
    - "#.#" / "#" number formats use printf rounding.
    - "Hide above timeframe" is an input in minutes. The chart must be
      time-based. The last bar is always treated as forming; Pine also runs
      the confirmed block on the final bar of a closed market.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace dolmap_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

struct Pool
{
	int id; std::string nm; int kind; int grp; double p; bool isHigh;
	int64_t t1; int bi; int apart; int touches; int tier; bool perfect;
};

struct Trk
{
	double p; bool isHigh; int kind; int tier; bool ctrl; int64_t t0; int bi0;
	int ss; int64_t tT; int tb; double atrT;
};

struct EndMark { int64_t x1, x2; double p; std::string text; };

// Pine f_sess(): one per session, `var` state
struct Sess
{
	double sH = NA_D, sL = NA_D;
	int64_t sHt = NA_T, sLt = NA_T;
	bool was = false, started = false, ended = false;
	void Update(bool inS, double H, double L, int64_t t)
	{
		started = inS && !was;
		ended = !inS && was;
		if (started) { sH = H; sL = L; sHt = t; sLt = t; }
		else if (inS)
		{
			if (H > sH) { sH = H; sHt = t; }
			if (L < sL) { sL = L; sLt = t; }
		}
		was = inS;
	}
};

struct State
{
	std::deque<Pool> pools;
	std::deque<Trk> trks;
	int st[110];
	int ctr[2];
	int evn[2];
	std::string msg;
	std::deque<EndMark> ends;
	std::deque<int> shB, slB;
	std::deque<double> shP, slP;
	Sess ses[4];
	int lastDone = -1;
	// ATR(14)
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trCount = 0;
	// previous day / week from chart bars
	int curDay = INT_MIN, curWeek = INT_MIN;
	double dH = NA_D, dL = NA_D, wH = NA_D, wL = NA_D;
	int64_t dT = NA_T, wT = NA_T;
	double pdh = NA_D, pdl = NA_D, pwh = NA_D, pwl = NA_D;
	int64_t pdt = NA_T, pwt = NA_T;

	void Reset()
	{
		pools.clear(); trks.clear(); ends.clear();
		for (int k = 0; k < 110; ++k) st[k] = 0;
		ctr[0] = ctr[1] = 0; evn[0] = evn[1] = 0;
		msg = "none yet";
		shB.clear(); slB.clear(); shP.clear(); slP.clear();
		for (int k = 0; k < 4; ++k) ses[k] = Sess();
		lastDone = -1;
		prevClose = NA_D; atr = NA_D; trSum = 0; trCount = 0;
		curDay = INT_MIN; curWeek = INT_MIN;
		dH = dL = wH = wL = NA_D; dT = wT = NA_T;
		pdh = pdl = pwh = pwl = NA_D; pdt = pwt = NA_T;
	}
};

struct Inputs
{
	bool lvSess[4]; int sStart[4], sEnd[4];
	bool lvPd, lvPw, lvSwing, lvEq; int eqMin; double eqTol; int perfTicks;
	int dataSet; double dataAtr; int poolLife, maxPools;
	int tSess, tPd, tPw, tSwing, tEqRel, tEqPerf, tEqFar, tData;
	bool stackOn; double stackTol; int fuelTier; double reachAtr, wDist;
	int minShow, topN; bool deleteMitigated; int endN; bool showLabels, showPrices; int extBars;
	bool statsOn; bool byKind; int hMin, wMin; double rxAtr, minDistAtr, ctrlOff; int minN, maxTrk;
	int swN, lookBars; double tick;
};

struct Bar { int i; int64_t time; double H, L, C; double atr; };

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms) { return SCDateTime(25569.0 + (double)ms / 86400000.0); }
static int64_t BarTimeMs(SCStudyInterfaceRef sc, int idx)
{
	return UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[idx], TIMEZONE_UTC));
}

// hhmm input -> minutes of day
inline int HhmmToMin(int v) { int h = v / 100, m = v % 100; if (h > 23) h = 23; if (m > 59) m = 59; return h * 60 + m; }

// Pine time(timeframe.period, "hhmm-hhmm", NY) is not na
inline bool InSession(int nyMin, int s, int e)
{
	if (s == e) return true;   // Pine: equal start and end = whole day
	return s < e ? (nyMin >= s && nyMin < e) : (nyMin >= s || nyMin < e);
}

inline const char* TierTxt(int t) { return t >= 5 ? "S" : t == 4 ? "A" : t == 3 ? "B" : t == 2 ? "B-" : "C"; }

inline int TierOf(const Inputs& in, int kind, bool perfect, int apart)
{
	return kind == 0 ? in.tSess : kind == 1 ? in.tPd : kind == 2 ? in.tPw : kind == 3 ? in.tSwing
		: kind == 4 ? (perfect ? (apart > 3 ? in.tEqFar : in.tEqPerf) : in.tEqRel) : in.tData;
}

static std::string Fmt(double v, int dec)   // Pine "#" / "#.#"
{
	char buf[64];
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

inline std::string Pct(int a, int b) { return b > 0 ? Fmt(100.0 * a / b, 0) + "%" : "-"; }

inline int StatAt(const State& S, int g, int c, int m) { return S.st[(g * 2 + c) * 5 + m]; }

static void Stat(State& S, const Trk& k, int m)
{
	int g2 = 6 + k.tier - 1;
	int c = k.ctrl ? 1 : 0;
	S.st[(k.kind * 2 + c) * 5 + m] += 1;
	S.st[(g2 * 2 + c) * 5 + m] += 1;
}

static void Track(State& S, const Inputs& in, const Pool& o, const Bar& b)
{
	if (in.statsOn && !naD(b.atr))
	{
		bool ahead = o.isHigh ? o.p > b.C : o.p < b.C;
		if (ahead && std::fabs(o.p - b.C) >= in.minDistAtr * b.atr)
		{
			S.trks.push_back(Trk{ o.p, o.isHigh, o.kind, o.tier, false, b.time, b.i, 0, NA_T, 0, NA_D });
			int c = S.ctr[0];
			S.ctr[0] = c + 1;
			double away = c % 2 == 0 ? 1.0 : -1.0;
			double cp = o.isHigh ? o.p + away * in.ctrlOff * b.atr : o.p - away * in.ctrlOff * b.atr;
			bool okc = o.isHigh ? cp > b.C : cp < b.C;
			if (okc)
				S.trks.push_back(Trk{ cp, o.isHigh, o.kind, o.tier, true, b.time, b.i, 0, NA_T, 0, NA_D });
			while ((int)S.trks.size() > in.maxTrk)
				S.trks.pop_front();
		}
	}
}

static void DropOld(State& S)
{
	int idx = -1;
	for (int i = 0; i < (int)S.pools.size(); ++i)
		if (S.pools[i].kind == 3 && idx < 0) idx = i;
	if (idx < 0) idx = 0;
	if (!S.pools.empty())
		S.pools.erase(S.pools.begin() + idx);
}

// Pine f_pool(); returns the new pool id, or -1 (na)
static int AddPool(State& S, const Inputs& in, const Bar& b, const char* nm, int kind, int grp, double p, bool hi, int64_t t1, int apart, bool perfect)
{
	bool beyond = hi ? b.C > p : b.C < p;
	if (beyond)
		return -1;
	int pid = S.ctr[1] + 1;
	S.ctr[1] = pid;
	Pool o{ pid, nm, kind, grp, p, hi, t1, b.i, apart, 1, 1, perfect };
	o.tier = TierOf(in, kind, perfect, apart);
	S.pools.push_back(o);
	Track(S, in, o, b);
	if ((int)S.pools.size() > in.maxPools)
		DropOld(S);
	return pid;
}

static void DropGrp(State& S, int grp)
{
	for (int i = (int)S.pools.size() - 1; i >= 0; --i)
		if (S.pools[i].grp == grp)
			S.pools.erase(S.pools.begin() + i);
}

// Pine f_eq()
static bool Eq(SCStudyInterfaceRef sc, State& S, const Inputs& in, const Bar& b, bool hi)
{
	bool inEq = false;
	std::deque<int>& B = hi ? S.shB : S.slB;
	std::deque<double>& P = hi ? S.shP : S.slP;
	int n = (int)B.size();
	if (in.lvEq && n >= in.eqMin && !naD(b.atr))
	{
		double tolPx = (std::max)(in.eqTol * b.atr, in.tick * 2);
		double pn = P[n - 1];
		int first = B[n - 1];
		int lastB = first;
		double ex = pn, oth = pn;
		int c = 1, offset = 0;
		double tradedExtreme = hi ? b.H : b.L;
		for (int k = n - 2; k >= 0; --k)
		{
			double pk = P[k];
			int bk = B[k];
			if (std::fabs(pk - pn) <= tolPx && b.i - bk <= in.lookBars)
			{
				while (offset < b.i - bk)
				{
					offset += 1;
					int j = b.i - offset;
					if (j < 0) break;
					double hv = sc.High[j], lv = sc.Low[j];
					if (hi) { if (hv > tradedExtreme) tradedExtreme = hv; }
					else { if (lv < tradedExtreme) tradedExtreme = lv; }
				}
				double candidateExtreme = hi ? (std::max)(ex, pk) : (std::min)(ex, pk);
				if (hi ? tradedExtreme <= candidateExtreme : tradedExtreme >= candidateExtreme)
				{
					c += 1;
					ex = candidateExtreme;
					oth = hi ? (std::min)(oth, pk) : (std::max)(oth, pk);
					first = bk;
				}
			}
		}
		bool side = hi ? ex > b.C : ex < b.C;
		if (c >= in.eqMin && side)
		{
			inEq = true;
			bool perfect = std::fabs(ex - oth) <= in.perfTicks * in.tick;
			int apart = lastB - first;
			Pool* found = nullptr;
			for (Pool& q : S.pools)
				if (q.kind == 4 && q.isHigh == hi && std::fabs(q.p - ex) <= tolPx && (hi ? b.H <= q.p : b.L >= q.p))
					found = &q;
			std::string nm = std::string(hi ? "eq high x" : "eq low x") + std::to_string(c);
			if (found == nullptr)
			{
				int np = AddPool(S, in, b, nm.c_str(), 4, 7, ex, hi, BarTimeMs(sc, first), apart, perfect);
				if (np >= 0)
					for (Pool& q : S.pools)
						if (q.id == np) q.touches = c;
			}
			else
			{
				found->p = ex;
				found->touches = c;
				found->perfect = perfect;
				found->apart = apart;
				found->nm = nm;
				found->tier = TierOf(in, 4, perfect, apart);
			}
			for (int i = (int)S.pools.size() - 1; i >= 0; --i)
			{
				const Pool& w = S.pools[i];
				if (w.kind == 3 && w.isHigh == hi && std::fabs(w.p - ex) <= tolPx)
					S.pools.erase(S.pools.begin() + i);
			}
		}
	}
	return inEq;
}

// Pine f_eff(): tier after stacking
static int Eff(const State& S, const Inputs& in, const Pool& o, double atr)
{
	int t = o.tier;
	if (in.stackOn && !naD(atr))
	{
		bool stk = false;
		for (const Pool& q : S.pools)
			if (q.id != o.id && q.isHigh == o.isHigh && std::fabs(q.p - o.p) <= in.stackTol * atr)
				stk = true;
		t = stk ? (std::min)(5, t + 1) : t;
	}
	return t;
}

static void AddEndMark(State& S, const Inputs& in, const Bar& b, const Pool& o, int endType, bool inLook)
{
	if (!in.deleteMitigated && inLook && in.endN > 0 && Eff(S, in, o, b.atr) >= in.minShow)
	{
		std::string txt = in.showLabels ? std::string(endType == 1 ? "$$$ " : "run ") + o.nm : std::string();
		S.ends.push_back(EndMark{ o.t1, b.time, o.p, txt });
		while ((int)S.ends.size() > in.endN)
			S.ends.pop_front();
	}
}

static void TrkUpdate(State& S, const Inputs& in, const Bar& b)
{
	for (int i = (int)S.trks.size() - 1; i >= 0; --i)
	{
		Trk& k = S.trks[i];
		bool rm = false;
		if (b.i > k.bi0)
		{
			if (k.ss == 0)
			{
				bool hit = k.isHigh ? b.H >= k.p : b.L <= k.p;
				if (hit)
				{
					k.ss = 1;
					k.tT = b.time;
					k.tb = b.i;
					k.atrT = naD(b.atr) ? in.tick : b.atr;
					Stat(S, k, 0);
					Stat(S, k, 1);
					double rx0 = in.rxAtr * k.atrT;
					bool run0 = k.isHigh ? b.H >= k.p + rx0 : b.L <= k.p - rx0;
					if (run0) { Stat(S, k, 3); rm = true; }
				}
				else if (b.time - k.t0 > (int64_t)in.hMin * 60000)
				{
					Stat(S, k, 0);
					rm = true;
				}
			}
			else if (b.i > k.tb)
			{
				double rx = in.rxAtr * k.atrT;
				bool runH = k.isHigh ? b.H >= k.p + rx : b.L <= k.p - rx;
				bool rxH = k.isHigh ? b.L <= k.p - rx : b.H >= k.p + rx;
				if (runH && rxH) { Stat(S, k, 4); rm = true; }
				else if (runH) { Stat(S, k, 3); rm = true; }
				else if (rxH) { Stat(S, k, 2); rm = true; }
				else if (b.time - k.tT > (int64_t)in.wMin * 60000) { Stat(S, k, 4); rm = true; }
			}
		}
		if (rm)
			S.trks.erase(S.trks.begin() + i);
	}
}

// Pine f_pick(): indexes of the topN pools on one side by score
static std::vector<int> Pick(const State& S, const Inputs& in, bool above, double close, double atr)
{
	std::vector<int> out, ix;
	std::vector<double> scv;
	if (!naD(atr) && atr > 0 && !S.pools.empty())
	{
		for (int i = 0; i < (int)S.pools.size(); ++i)
		{
			const Pool& o = S.pools[i];
			if (o.isHigh == above)
			{
				int eff = Eff(S, in, o, atr);
				if (eff >= in.minShow)
				{
					ix.push_back(i);
					scv.push_back(eff * 10.0 - in.wDist * std::fabs(o.p - close) / atr);
				}
			}
		}
	}
	int tn = (std::min)(in.topN, (int)ix.size());
	for (int r = 0; r < tn; ++r)
	{
		int at = 0;
		for (int q = 1; q < (int)scv.size(); ++q)
			if (scv[q] > scv[at]) at = q;   // first index of the maximum (array.indexof)
		out.push_back(ix[at]);
		scv[at] = -1000000000.0;
	}
	return out;
}

struct DLine { int64_t x1, x2; double y1, y2; int width; int style; };   // style 0 solid, 1 dashed, 2 dotted
struct DLabel { int64_t x; double y; std::string text; };

} // namespace dolmap_z11

enum InputIndex
{
	IN_ASIA_ON = 0, IN_ASIA_START, IN_ASIA_END, IN_LON_ON, IN_LON_START, IN_LON_END,
	IN_AM_ON, IN_AM_START, IN_AM_END, IN_PM_ON, IN_PM_START, IN_PM_END,
	IN_PD, IN_PW, IN_SWING, IN_EQ, IN_EQ_MIN, IN_EQ_TOL, IN_PERF_TICKS, IN_SWING_MIN, IN_LOOK_MIN,
	IN_DATA_SET, IN_DATA_ATR, IN_POOL_LIFE, IN_MAX_POOLS,
	IN_T_SESS, IN_T_PD, IN_T_PW, IN_T_SWING, IN_T_EQREL, IN_T_EQPERF, IN_T_EQFAR, IN_T_DATA,
	IN_STACK_ON, IN_STACK_TOL, IN_FUEL_TIER, IN_REACH_ATR, IN_W_DIST,
	IN_SHOW_TIER, IN_TOP_N, IN_DEL_MIT, IN_END_N, IN_TF_LIMIT, IN_LOOKBACK, IN_LABELS, IN_PRICES, IN_LABEL_SIZE, IN_EXT_BARS,
	IN_STATS_ON, IN_STATS_VIEW, IN_H_MIN, IN_W_MIN, IN_RX_ATR, IN_MIN_DIST, IN_CTRL_OFF, IN_MIN_N, IN_MAX_TRK,
	IN_FG,
	IN_TABLE, IN_TABLE_POS, IN_COMPACT, IN_STATS_TBL, IN_PANEL_SIZE, IN_PANEL_COLOR,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500 (never reached:
// at most 30 ended marks + 2 x 8 pools + 16 connectors)
const int MAX_END = 30;
const int MAX_POOL_LINES = 32;
const int MAX_POOL_LABELS = 16;
const int SLOT_END_LINES = 0;
const int SLOT_END_LABELS = SLOT_END_LINES + MAX_END;
const int SLOT_POOL_LINES = SLOT_END_LABELS + MAX_END;
const int SLOT_POOL_LABELS = SLOT_POOL_LINES + MAX_POOL_LINES;
const int SLOT_PANEL = SLOT_POOL_LABELS + MAX_POOL_LABELS;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 10;

SCSFExport scsf_DOLMapPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace dolmap_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedEndLines = sc.GetPersistentInt(2);
	int& r_UsedEndLabels = sc.GetPersistentInt(3);
	int& r_UsedPoolLines = sc.GetPersistentInt(4);
	int& r_UsedPoolLabels = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "DOL Map+ z1.1";
		sc.StudyDescription = "Port of DOL Map+ (Pine v6) by arleay (@arleaynt). Liquidity pools ranked by tier and distance, with reach / reaction stats.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_ASIA_ON].Name = "01 Asia"; sc.Input[IN_ASIA_ON].SetYesNo(1);
		sc.Input[IN_ASIA_START].Name = "01 Asia start (hhmm NY)"; sc.Input[IN_ASIA_START].SetInt(2000); sc.Input[IN_ASIA_START].SetIntLimits(0, 2359);
		sc.Input[IN_ASIA_END].Name = "01 Asia end (hhmm NY)"; sc.Input[IN_ASIA_END].SetInt(0); sc.Input[IN_ASIA_END].SetIntLimits(0, 2359);
		sc.Input[IN_LON_ON].Name = "01 London"; sc.Input[IN_LON_ON].SetYesNo(1);
		sc.Input[IN_LON_START].Name = "01 London start (hhmm NY)"; sc.Input[IN_LON_START].SetInt(200); sc.Input[IN_LON_START].SetIntLimits(0, 2359);
		sc.Input[IN_LON_END].Name = "01 London end (hhmm NY)"; sc.Input[IN_LON_END].SetInt(500); sc.Input[IN_LON_END].SetIntLimits(0, 2359);
		sc.Input[IN_AM_ON].Name = "01 NY AM"; sc.Input[IN_AM_ON].SetYesNo(1);
		sc.Input[IN_AM_START].Name = "01 NY AM start (hhmm NY)"; sc.Input[IN_AM_START].SetInt(930); sc.Input[IN_AM_START].SetIntLimits(0, 2359);
		sc.Input[IN_AM_END].Name = "01 NY AM end (hhmm NY)"; sc.Input[IN_AM_END].SetInt(1100); sc.Input[IN_AM_END].SetIntLimits(0, 2359);
		sc.Input[IN_PM_ON].Name = "01 NY PM"; sc.Input[IN_PM_ON].SetYesNo(1);
		sc.Input[IN_PM_START].Name = "01 NY PM start (hhmm NY)"; sc.Input[IN_PM_START].SetInt(1330); sc.Input[IN_PM_START].SetIntLimits(0, 2359);
		sc.Input[IN_PM_END].Name = "01 NY PM end (hhmm NY)"; sc.Input[IN_PM_END].SetInt(1600); sc.Input[IN_PM_END].SetIntLimits(0, 2359);
		sc.Input[IN_PD].Name = "01 Previous day"; sc.Input[IN_PD].SetYesNo(1);
		sc.Input[IN_PW].Name = "01 Previous week"; sc.Input[IN_PW].SetYesNo(1);
		sc.Input[IN_SWING].Name = "01 Swing highs / lows"; sc.Input[IN_SWING].SetYesNo(1);
		sc.Input[IN_EQ].Name = "01 Equal highs / lows"; sc.Input[IN_EQ].SetYesNo(1);
		sc.Input[IN_EQ_MIN].Name = "01 Equal touches"; sc.Input[IN_EQ_MIN].SetInt(2); sc.Input[IN_EQ_MIN].SetIntLimits(2, 5);
		sc.Input[IN_EQ_TOL].Name = "01 Equal tolerance (x ATR)"; sc.Input[IN_EQ_TOL].SetFloat(0.1); sc.Input[IN_EQ_TOL].SetFloatLimits(0.0, 1.0);
		sc.Input[IN_PERF_TICKS].Name = "01 Perfect equal (ticks)"; sc.Input[IN_PERF_TICKS].SetInt(1); sc.Input[IN_PERF_TICKS].SetIntLimits(0, 10);
		sc.Input[IN_SWING_MIN].Name = "01 Swing size (min)"; sc.Input[IN_SWING_MIN].SetInt(5); sc.Input[IN_SWING_MIN].SetIntLimits(1, 30);
		sc.Input[IN_LOOK_MIN].Name = "01 Swing lookback (min)"; sc.Input[IN_LOOK_MIN].SetInt(240); sc.Input[IN_LOOK_MIN].SetIntLimits(30, 1440);
		sc.Input[IN_DATA_SET].Name = "01 Data candle (NY time)";
		sc.Input[IN_DATA_SET].SetCustomInputStrings("Off;08:30;08:30 + 10:00;08:30 + 10:00 + 14:00");
		sc.Input[IN_DATA_SET].SetCustomInputIndex(1);
		sc.Input[IN_DATA_ATR].Name = "01 Data candle range (x ATR)"; sc.Input[IN_DATA_ATR].SetFloat(2.5); sc.Input[IN_DATA_ATR].SetFloatLimits(1.0, 1000.0);
		sc.Input[IN_POOL_LIFE].Name = "01 Swing / data pool life (hours)"; sc.Input[IN_POOL_LIFE].SetInt(24); sc.Input[IN_POOL_LIFE].SetIntLimits(1, 168);
		sc.Input[IN_MAX_POOLS].Name = "01 Max tracked pools"; sc.Input[IN_MAX_POOLS].SetInt(60); sc.Input[IN_MAX_POOLS].SetIntLimits(20, 200);

		sc.Input[IN_T_SESS].Name = "02 Tier: Session"; sc.Input[IN_T_SESS].SetInt(2); sc.Input[IN_T_SESS].SetIntLimits(1, 5);
		sc.Input[IN_T_PD].Name = "02 Tier: Prev day"; sc.Input[IN_T_PD].SetInt(3); sc.Input[IN_T_PD].SetIntLimits(1, 5);
		sc.Input[IN_T_PW].Name = "02 Tier: Prev week"; sc.Input[IN_T_PW].SetInt(3); sc.Input[IN_T_PW].SetIntLimits(1, 5);
		sc.Input[IN_T_SWING].Name = "02 Tier: Swing"; sc.Input[IN_T_SWING].SetInt(1); sc.Input[IN_T_SWING].SetIntLimits(1, 5);
		sc.Input[IN_T_EQREL].Name = "02 Tier: Equal"; sc.Input[IN_T_EQREL].SetInt(3); sc.Input[IN_T_EQREL].SetIntLimits(1, 5);
		sc.Input[IN_T_EQPERF].Name = "02 Tier: Perfect equal"; sc.Input[IN_T_EQPERF].SetInt(4); sc.Input[IN_T_EQPERF].SetIntLimits(1, 5);
		sc.Input[IN_T_EQFAR].Name = "02 Tier: Perfect, 3+ candles apart"; sc.Input[IN_T_EQFAR].SetInt(5); sc.Input[IN_T_EQFAR].SetIntLimits(1, 5);
		sc.Input[IN_T_DATA].Name = "02 Tier: Data candle"; sc.Input[IN_T_DATA].SetInt(5); sc.Input[IN_T_DATA].SetIntLimits(1, 5);
		sc.Input[IN_STACK_ON].Name = "02 Stacked pools add a tier"; sc.Input[IN_STACK_ON].SetYesNo(1);
		sc.Input[IN_STACK_TOL].Name = "02 Stack tolerance (x ATR)"; sc.Input[IN_STACK_TOL].SetFloat(0.1); sc.Input[IN_STACK_TOL].SetFloatLimits(0.0, 1.0);
		sc.Input[IN_FUEL_TIER].Name = "02 Fuel tier"; sc.Input[IN_FUEL_TIER].SetInt(3); sc.Input[IN_FUEL_TIER].SetIntLimits(1, 5);
		sc.Input[IN_REACH_ATR].Name = "02 Fuel reach (x ATR)"; sc.Input[IN_REACH_ATR].SetFloat(6.0); sc.Input[IN_REACH_ATR].SetFloatLimits(1.0, 1000.0);
		sc.Input[IN_W_DIST].Name = "02 Distance weight"; sc.Input[IN_W_DIST].SetFloat(2.0); sc.Input[IN_W_DIST].SetFloatLimits(0.0, 1000.0);

		sc.Input[IN_SHOW_TIER].Name = "03 Show tiers";
		sc.Input[IN_SHOW_TIER].SetCustomInputStrings("All;B- and up;B and up;A and up;S only");
		sc.Input[IN_SHOW_TIER].SetCustomInputIndex(0);
		sc.Input[IN_TOP_N].Name = "03 Pools shown per side"; sc.Input[IN_TOP_N].SetInt(3); sc.Input[IN_TOP_N].SetIntLimits(1, 8);
		sc.Input[IN_DEL_MIT].Name = "03 Delete mitigated levels"; sc.Input[IN_DEL_MIT].SetYesNo(0);
		sc.Input[IN_END_N].Name = "03 Ended pools kept"; sc.Input[IN_END_N].SetInt(6); sc.Input[IN_END_N].SetIntLimits(0, MAX_END);
		sc.Input[IN_TF_LIMIT].Name = "03 Hide above timeframe (min)"; sc.Input[IN_TF_LIMIT].SetInt(15); sc.Input[IN_TF_LIMIT].SetIntLimits(1, 10080);
		sc.Input[IN_LOOKBACK].Name = "03 Lookback";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(1);
		sc.Input[IN_LABELS].Name = "03 Labels"; sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_PRICES].Name = "03 Prices"; sc.Input[IN_PRICES].SetYesNo(0);
		sc.Input[IN_LABEL_SIZE].Name = "03 Label size";
		sc.Input[IN_LABEL_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_LABEL_SIZE].SetCustomInputIndex(0);
		sc.Input[IN_EXT_BARS].Name = "03 Line extension (bars)"; sc.Input[IN_EXT_BARS].SetInt(10); sc.Input[IN_EXT_BARS].SetIntLimits(2, 100);

		sc.Input[IN_STATS_ON].Name = "04 Measure pools"; sc.Input[IN_STATS_ON].SetYesNo(1);
		sc.Input[IN_STATS_VIEW].Name = "04 Stats view";
		sc.Input[IN_STATS_VIEW].SetCustomInputStrings("By kind;By tier");
		sc.Input[IN_STATS_VIEW].SetCustomInputIndex(0);
		sc.Input[IN_H_MIN].Name = "04 Reach horizon (min)"; sc.Input[IN_H_MIN].SetInt(120); sc.Input[IN_H_MIN].SetIntLimits(10, 720);
		sc.Input[IN_W_MIN].Name = "04 Reaction window (min)"; sc.Input[IN_W_MIN].SetInt(30); sc.Input[IN_W_MIN].SetIntLimits(5, 240);
		sc.Input[IN_RX_ATR].Name = "04 Reaction distance (x ATR)"; sc.Input[IN_RX_ATR].SetFloat(1.0); sc.Input[IN_RX_ATR].SetFloatLimits(0.25, 1000.0);
		sc.Input[IN_MIN_DIST].Name = "04 Min distance at birth (x ATR)"; sc.Input[IN_MIN_DIST].SetFloat(0.5); sc.Input[IN_MIN_DIST].SetFloatLimits(0.0, 1000.0);
		sc.Input[IN_CTRL_OFF].Name = "04 Control offset (x ATR)"; sc.Input[IN_CTRL_OFF].SetFloat(0.5); sc.Input[IN_CTRL_OFF].SetFloatLimits(0.1, 1000.0);
		sc.Input[IN_MIN_N].Name = "04 Min events (grey below)"; sc.Input[IN_MIN_N].SetInt(30); sc.Input[IN_MIN_N].SetIntLimits(1, 500);
		sc.Input[IN_MAX_TRK].Name = "04 Max measured at once"; sc.Input[IN_MAX_TRK].SetInt(600); sc.Input[IN_MAX_TRK].SetIntLimits(100, 2000);

		sc.Input[IN_FG].Name = "05 Lines and text"; sc.Input[IN_FG].SetColor(RGB(0, 0, 0));

		sc.Input[IN_TABLE].Name = "06 Panel"; sc.Input[IN_TABLE].SetYesNo(0);
		sc.Input[IN_TABLE_POS].Name = "06 Panel position";
		sc.Input[IN_TABLE_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_TABLE_POS].SetCustomInputIndex(0);
		sc.Input[IN_COMPACT].Name = "06 Compact panel"; sc.Input[IN_COMPACT].SetYesNo(1);
		sc.Input[IN_STATS_TBL].Name = "06 Stats rows in the panel"; sc.Input[IN_STATS_TBL].SetYesNo(1);
		sc.Input[IN_PANEL_SIZE].Name = "06 Panel text size";
		sc.Input[IN_PANEL_SIZE].SetCustomInputStrings("Tiny;Small;Normal");
		sc.Input[IN_PANEL_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_PANEL_COLOR].Name = "06 Panel text color (Sierra only)"; sc.Input[IN_PANEL_COLOR].SetColor(RGB(0, 0, 0));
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
	in.lvSess[0] = sc.Input[IN_ASIA_ON].GetYesNo() != 0;
	in.lvSess[1] = sc.Input[IN_LON_ON].GetYesNo() != 0;
	in.lvSess[2] = sc.Input[IN_AM_ON].GetYesNo() != 0;
	in.lvSess[3] = sc.Input[IN_PM_ON].GetYesNo() != 0;
	in.sStart[0] = HhmmToMin(sc.Input[IN_ASIA_START].GetInt()); in.sEnd[0] = HhmmToMin(sc.Input[IN_ASIA_END].GetInt());
	in.sStart[1] = HhmmToMin(sc.Input[IN_LON_START].GetInt()); in.sEnd[1] = HhmmToMin(sc.Input[IN_LON_END].GetInt());
	in.sStart[2] = HhmmToMin(sc.Input[IN_AM_START].GetInt()); in.sEnd[2] = HhmmToMin(sc.Input[IN_AM_END].GetInt());
	in.sStart[3] = HhmmToMin(sc.Input[IN_PM_START].GetInt()); in.sEnd[3] = HhmmToMin(sc.Input[IN_PM_END].GetInt());
	in.lvPd = sc.Input[IN_PD].GetYesNo() != 0;
	in.lvPw = sc.Input[IN_PW].GetYesNo() != 0;
	in.lvSwing = sc.Input[IN_SWING].GetYesNo() != 0;
	in.lvEq = sc.Input[IN_EQ].GetYesNo() != 0;
	in.eqMin = sc.Input[IN_EQ_MIN].GetInt();
	in.eqTol = sc.Input[IN_EQ_TOL].GetFloat();
	in.perfTicks = sc.Input[IN_PERF_TICKS].GetInt();
	const int swingMin = sc.Input[IN_SWING_MIN].GetInt();
	const int lookMin = sc.Input[IN_LOOK_MIN].GetInt();
	in.dataSet = (int)sc.Input[IN_DATA_SET].GetIndex();
	in.dataAtr = sc.Input[IN_DATA_ATR].GetFloat();
	in.poolLife = sc.Input[IN_POOL_LIFE].GetInt();
	in.maxPools = sc.Input[IN_MAX_POOLS].GetInt();
	in.tSess = sc.Input[IN_T_SESS].GetInt();
	in.tPd = sc.Input[IN_T_PD].GetInt();
	in.tPw = sc.Input[IN_T_PW].GetInt();
	in.tSwing = sc.Input[IN_T_SWING].GetInt();
	in.tEqRel = sc.Input[IN_T_EQREL].GetInt();
	in.tEqPerf = sc.Input[IN_T_EQPERF].GetInt();
	in.tEqFar = sc.Input[IN_T_EQFAR].GetInt();
	in.tData = sc.Input[IN_T_DATA].GetInt();
	in.stackOn = sc.Input[IN_STACK_ON].GetYesNo() != 0;
	in.stackTol = sc.Input[IN_STACK_TOL].GetFloat();
	in.fuelTier = sc.Input[IN_FUEL_TIER].GetInt();
	in.reachAtr = sc.Input[IN_REACH_ATR].GetFloat();
	in.wDist = sc.Input[IN_W_DIST].GetFloat();
	in.minShow = (std::min)(4, (std::max)(0, (int)sc.Input[IN_SHOW_TIER].GetIndex())) + 1;
	in.topN = sc.Input[IN_TOP_N].GetInt();
	in.deleteMitigated = sc.Input[IN_DEL_MIT].GetYesNo() != 0;
	in.endN = (std::min)(MAX_END, sc.Input[IN_END_N].GetInt());
	const int tfLimit = sc.Input[IN_TF_LIMIT].GetInt();
	const int lookIdx = (int)sc.Input[IN_LOOKBACK].GetIndex();
	in.showLabels = sc.Input[IN_LABELS].GetYesNo() != 0;
	in.showPrices = sc.Input[IN_PRICES].GetYesNo() != 0;
	const int labelSizeIdx = (std::min)(4, (std::max)(0, (int)sc.Input[IN_LABEL_SIZE].GetIndex()));
	in.extBars = sc.Input[IN_EXT_BARS].GetInt();
	in.statsOn = sc.Input[IN_STATS_ON].GetYesNo() != 0;
	in.byKind = (int)sc.Input[IN_STATS_VIEW].GetIndex() == 0;
	in.hMin = sc.Input[IN_H_MIN].GetInt();
	in.wMin = sc.Input[IN_W_MIN].GetInt();
	in.rxAtr = sc.Input[IN_RX_ATR].GetFloat();
	in.minDistAtr = sc.Input[IN_MIN_DIST].GetFloat();
	in.ctrlOff = sc.Input[IN_CTRL_OFF].GetFloat();
	in.minN = sc.Input[IN_MIN_N].GetInt();
	in.maxTrk = sc.Input[IN_MAX_TRK].GetInt();
	const COLORREF fgCol = sc.Input[IN_FG].GetColor();
	const bool showTable = sc.Input[IN_TABLE].GetYesNo() != 0;
	const int tablePos = (int)sc.Input[IN_TABLE_POS].GetIndex();
	const bool compact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	const bool showStatsTbl = sc.Input[IN_STATS_TBL].GetYesNo() != 0;
	const int panelSizeIdx = (std::min)(2, (std::max)(0, (int)sc.Input[IN_PANEL_SIZE].GetIndex()));
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	const int labelFont = FONT_SIZES[labelSizeIdx];
	const int panelFont = FONT_SIZES[panelSizeIdx];

	const int chartSecs = sc.SecondsPerBar;
	const int64_t chartMs = (int64_t)chartSecs * 1000;
	const bool active = chartSecs > 0 && chartSecs <= tfLimit * 60;
	const bool intraday = chartSecs > 0 && chartSecs < 86400;
	const int64_t lookMs = lookIdx == 0 ? 86400000LL : lookIdx == 1 ? 604800000LL : lookIdx == 2 ? 2592000000LL : 0;
	const double cs = chartSecs > 0 ? (double)chartSecs : 60.0;
	in.lookBars = (int)(std::min)(1000.0, (std::max)(30.0, std::floor(lookMin * 60.0 / cs + 0.5)));
	in.swN = (int)(std::max)(1.0, (std::min)(20.0, std::floor(swingMin * 60.0 / cs + 0.5)));
	in.tick = sc.TickSize;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	// Pine timenow proxy: close time of the last chart bar
	const int64_t nowMs = sc.ArraySize > 0 ? BarTimeMs(sc, sc.ArraySize - 1) + chartMs : 0;

	// ---- closed-bar processing (Pine: if barstate.isconfirmed and active) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const int64_t time = BarTimeMs(sc, i);
		const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK);
		const int nyMin = ny.GetHour() * 60 + ny.GetMinute();

		// ta.atr(14)
		{
			double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
			S.prevClose = C;
			if (naD(S.atr))
			{
				S.trSum += tr; S.trCount += 1;
				if (S.trCount == 14) S.atr = S.trSum / 14.0;
			}
			else
				S.atr = (S.atr * 13.0 + tr) / 14.0;
		}

		// previous day / week from chart bars (Pine request.security D / W, [1], lookahead on)
		bool nwD = false, nwW = false;
		{
			const int day = sc.GetTradingDayDate(sc.BaseDateTimeIn[i]);
			const int dow = SCDateTime((double)day).GetDayOfWeek();
			const int week = day - ((dow + 6) % 7);
			if (day != S.curDay)
			{
				if (S.curDay != INT_MIN) { S.pdh = S.dH; S.pdl = S.dL; S.pdt = S.dT; nwD = true; }
				S.curDay = day; S.dH = H; S.dL = L; S.dT = time;
			}
			else { if (H > S.dH) S.dH = H; if (L < S.dL) S.dL = L; }
			if (week != S.curWeek)
			{
				if (S.curWeek != INT_MIN) { S.pwh = S.wH; S.pwl = S.wL; S.pwt = S.wT; nwW = true; }
				S.curWeek = week; S.wH = H; S.wL = L; S.wT = time;
			}
			else { if (H > S.wH) S.wH = H; if (L < S.wL) S.wL = L; }
		}

		// ta.pivothigh / ta.pivotlow(swN, swN) (strict centre, see header)
		double ph = NA_D, pl = NA_D;
		if (i >= 2 * in.swN)
		{
			const int m = i - in.swN;
			bool okH = true, okL = true;
			for (int j = i - 2 * in.swN; j <= i; ++j)
			{
				if (j == m) continue;
				if (!(sc.High[m] > sc.High[j])) okH = false;
				if (!(sc.Low[m] < sc.Low[j])) okL = false;
			}
			if (okH) ph = sc.High[m];
			if (okL) pl = sc.Low[m];
		}

		for (int k = 0; k < 4; ++k)
			S.ses[k].Update(InSession(nyMin, in.sStart[k], in.sEnd[k]), H, L, time);

		if (!active)
			continue;

		Bar b{ i, time, H, L, C, S.atr };
		const bool inLook = lookMs == 0 || time >= nowMs - lookMs;

		if (intraday)
		{
			for (int k = 0; k < 4; ++k)
				if (S.ses[k].started) DropGrp(S, k);
			static const char* SH[4] = { "asia high", "london high", "ny am high", "ny pm high" };
			static const char* SL[4] = { "asia low", "london low", "ny am low", "ny pm low" };
			for (int k = 0; k < 4; ++k)
			{
				const Sess& s = S.ses[k];
				if (s.ended && in.lvSess[k] && !naD(s.sH))
				{
					AddPool(S, in, b, SH[k], 0, k, s.sH, true, s.sHt, 0, false);
					AddPool(S, in, b, SL[k], 0, k, s.sL, false, s.sLt, 0, false);
				}
			}
		}
		if (nwD && in.lvPd && !naD(S.pdh))
		{
			DropGrp(S, 4);
			AddPool(S, in, b, "pd high", 1, 4, S.pdh, true, S.pdt, 0, false);
			AddPool(S, in, b, "pd low", 1, 4, S.pdl, false, S.pdt, 0, false);
		}
		if (nwW && in.lvPw && !naD(S.pwh))
		{
			DropGrp(S, 5);
			AddPool(S, in, b, "pw high", 2, 5, S.pwh, true, S.pwt, 0, false);
			AddPool(S, in, b, "pw low", 2, 5, S.pwl, false, S.pwt, 0, false);
		}

		if (!naD(ph))
		{
			S.shB.push_back(i - in.swN); S.shP.push_back(ph);
			if (S.shB.size() > 30) { S.shB.pop_front(); S.shP.pop_front(); }
			bool inEqH = Eq(sc, S, in, b, true);
			if (in.lvSwing && !inEqH)
				AddPool(S, in, b, "swing high", 3, 6, ph, true, BarTimeMs(sc, i - in.swN), 0, false);
		}
		if (!naD(pl))
		{
			S.slB.push_back(i - in.swN); S.slP.push_back(pl);
			if (S.slB.size() > 30) { S.slB.pop_front(); S.slP.pop_front(); }
			bool inEqL = Eq(sc, S, in, b, false);
			if (in.lvSwing && !inEqL)
				AddPool(S, in, b, "swing low", 3, 6, pl, false, BarTimeMs(sc, i - in.swN), 0, false);
		}

		const bool dataBar = in.dataSet != 0 && (nyMin == 510 || (in.dataSet != 1 && nyMin == 600) || (in.dataSet == 3 && nyMin == 840));
		if (dataBar && !naD(S.atr) && H - L >= in.dataAtr * S.atr)
		{
			AddPool(S, in, b, "data high", 5, 8, H, true, time, 0, false);
			AddPool(S, in, b, "data low", 5, 8, L, false, time, 0, false);
		}

		for (int pi = (int)S.pools.size() - 1; pi >= 0; --pi)
		{
			const Pool& o = S.pools[pi];
			bool gone = false;
			if (i > o.bi && (o.isHigh ? H > o.p : L < o.p))
			{
				bool sweep = o.isHigh ? C < o.p : C > o.p;
				if (o.kind != 4)
					AddEndMark(S, in, b, o, sweep ? 1 : 2, inLook);
				S.evn[sweep ? 0 : 1] += 1;
				char hm[8];
				snprintf(hm, sizeof(hm), "%02d:%02d", ny.GetHour(), ny.GetMinute());
				S.msg = o.nm + (sweep ? " swept " : " run ") + hm;
				gone = true;
			}
			else if (o.kind >= 3 && time - o.t1 > (int64_t)in.poolLife * 3600000)
				gone = true;
			if (gone)
				S.pools.erase(S.pools.begin() + pi);
		}

		TrkUpdate(S, in, b);
	}

	// ---- HideStudy: calculation keeps running, drawings removed once ----
	const int lineBase = 75000000 + SITE_INDEX * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		r_PreviousHideState = 1;
		r_UsedEndLines = r_UsedEndLabels = r_UsedPoolLines = r_UsedPoolLabels = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	auto emitLine = [&](int slot, const DLine& l) {
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_LINE;
		t.LineNumber = lineBase + slot;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(l.x1);
		t.EndDateTime = toChart(l.x2);
		t.BeginValue = l.y1;
		t.EndValue = l.y2;
		t.Color = fgCol;
		t.LineWidth = l.width;
		t.LineStyle = (SubgraphLineStyles)(l.style == 0 ? LINESTYLE_SOLID : l.style == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
	};
	auto emitLabel = [&](int slot, const DLabel& g) {
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + slot;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(g.x);
		t.BeginValue = g.y;
		t.Text = g.text.c_str();
		t.Color = fgCol;
		t.FontSize = labelFont;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;          // Pine label colour is 100% transparent
		t.TextAlignment = DT_LEFT | DT_VCENTER;    // label_style_label_left
		sc.UseTool(t);
	};

	int usedEndLines = 0, usedEndLabels = 0, usedPoolLines = 0, usedPoolLabels = 0, usedPanel = 0;
	const int last = sc.ArraySize - 1;

	// ended-pool marks (persistent in Pine; color.new(fgCol, 40) drawn at full colour)
	for (const EndMark& e : S.ends)
	{
		if (usedEndLines >= MAX_END) break;
		emitLine(SLOT_END_LINES + usedEndLines, DLine{ e.x1, e.x2, e.p, e.p, 1, 1 });
		++usedEndLines;
		if (!e.text.empty())
		{
			emitLabel(SLOT_END_LABELS + usedEndLabels, DLabel{ e.x2, e.p, e.text });
			++usedEndLabels;
		}
	}

	// ---- Pine: if barstate.islast and active ----
	if (active && last >= 0)
	{
		const double close = sc.Close[last];
		const double lastLow = sc.Low[last], lastHigh = sc.High[last];
		const int64_t lastTime = BarTimeMs(sc, last);
		// ATR of the forming bar (not committed)
		double atr = S.atr;
		if (last > S.lastDone || S.lastDone < 0)
		{
			double tr = naD(S.prevClose) ? lastHigh - lastLow : (std::max)(lastHigh - lastLow, (std::max)(std::fabs(lastHigh - S.prevClose), std::fabs(lastLow - S.prevClose)));
			if (naD(S.atr))
				atr = S.trCount + 1 == 14 ? (S.trSum + tr) / 14.0 : NA_D;
			else
				atr = (S.atr * 13.0 + tr) / 14.0;
		}

		std::vector<DLine> lines;
		std::vector<DLabel> labels;
		std::vector<int> upIx = Pick(S, in, true, close, atr);
		std::vector<int> dnIx = Pick(S, in, false, close, atr);
		auto drawPool = [&](const Pool& o, int rank) {
			int et = Eff(S, in, o, atr);
			int64_t x2 = lastTime + chartMs * in.extBars;
			// Pine fades tiers below A with 25 / 50 % transparency: drawn at full colour
			lines.push_back(DLine{ o.t1, x2, o.p, o.p, et >= 4 ? 2 : 1, 0 });
			std::string txt = std::to_string(rank) + " " + o.nm + " (" + TierTxt(et) + ")" + (in.showPrices ? " " + price(o.p) : "");
			labels.push_back(DLabel{ x2, o.p, in.showLabels ? txt : std::string() });
		};
		for (int r = 0; r < (int)upIx.size(); ++r) drawPool(S.pools[upIx[r]], r + 1);
		for (int r = 0; r < (int)dnIx.size(); ++r) drawPool(S.pools[dnIx[r]], r + 1);

		// Pine f_spacePoolLabels
		if (in.showLabels && labels.size() > 1)
		{
			double visLow = NA_D, visHigh = NA_D;
			int v0 = (std::max)(0, sc.IndexOfFirstVisibleBar);
			int v1 = (std::min)(last, sc.IndexOfLastVisibleBar);
			for (int j = v0; j <= v1; ++j)
			{
				if (naD(visLow) || sc.Low[j] < visLow) visLow = sc.Low[j];
				if (naD(visHigh) || sc.High[j] > visHigh) visHigh = sc.High[j];
			}
			if (naD(visLow)) visLow = lastLow;
			if (naD(visHigh)) visHigh = lastHigh;
			double pMax = labels[0].y, pMin = labels[0].y;
			for (const DLabel& g : labels) { if (g.y > pMax) pMax = g.y; if (g.y < pMin) pMin = g.y; }
			double span = (std::max)(visHigh, pMax) - (std::min)(visLow, pMin);
			static const double SPACING_PCT[] = { 0.02, 0.025, 0.03, 0.04, 0.05 };
			double spacing = (std::max)(2 * in.tick, span * SPACING_PCT[labelSizeIdx]);
			std::vector<int> sorted(labels.size());
			for (size_t q = 0; q < sorted.size(); ++q) sorted[q] = (int)q;
			std::stable_sort(sorted.begin(), sorted.end(), [&](int a, int c) { return labels[a].y < labels[c].y; });
			double previous = NA_D;
			for (int idx : sorted)
			{
				DLabel& g = labels[idx];
				double pr = g.y;
				double textPrice = naD(previous) ? pr : (std::max)(pr, previous + spacing);
				if (textPrice > pr)
				{
					int64_t anchor = g.x;
					int64_t textX = anchor + chartMs * 3;
					g.x = textX; g.y = textPrice;
					// Pine color.new(fgCol, 45): full colour
					lines.push_back(DLine{ anchor, textX, pr, textPrice, 1, 2 });
				}
				previous = textPrice;
			}
		}

		for (const DLine& l : lines)
		{
			if (usedPoolLines >= MAX_POOL_LINES) break;
			emitLine(SLOT_POOL_LINES + usedPoolLines, l);
			++usedPoolLines;
		}
		for (const DLabel& g : labels)
		{
			if (g.text.empty() || usedPoolLabels >= MAX_POOL_LABELS) continue;
			emitLabel(SLOT_POOL_LABELS + usedPoolLabels, g);
			++usedPoolLabels;
		}

		bool fUp = false, fDn = false;
		if (!naD(atr))
			for (const Pool& o : S.pools)
				if (Eff(S, in, o, atr) >= in.fuelTier && std::fabs(o.p - close) <= in.reachAtr * atr)
				{
					if (o.isHigh) fUp = true; else fDn = true;
				}
		const char* fuelTxt = fUp && fDn ? "Both sides" : fUp ? "Up" : fDn ? "Down" : "None";

		if (showTable)
		{
			const std::string DOT = " \xC2\xB7 ";
			auto row = [](const std::string& k, const std::string& v) -> std::string {
				std::string key = k;
				while (key.size() < 12) key += ' ';
				return key + v + "\n";
			};
			auto nearTxt = [&](const std::vector<int>& ix) -> std::string {
				std::string t = "-";
				if (!ix.empty() && !naD(atr))
				{
					const Pool& o = S.pools[ix[0]];
					double d = std::fabs(o.p - close);
					t = o.nm + " (" + TierTxt(Eff(S, in, o, atr)) + ")" + DOT + Fmt(d, 1) + " pts" + DOT + Fmt(d / atr, 1) + " atr";
				}
				return t;
			};
			std::string txt = "DOL Map+\n";
			txt += row("Fuel", fuelTxt);
			txt += row("Above", nearTxt(upIx));
			txt += row("Below", nearTxt(dnIx));
			txt += row("Last event", S.msg);
			if (!compact)
			{
				txt += row("Live pools", std::to_string(S.pools.size()) + DOT + "measuring " + std::to_string(S.trks.size()));
				txt += row("Ended", "swept " + std::to_string(S.evn[0]) + DOT + "run " + std::to_string(S.evn[1]));
			}
			if (showStatsTbl && in.statsOn)
			{
				static const char* KN[6] = { "Session", "Prev day", "Prev week", "Swing", "Equal", "Data" };
				int rowsN = in.byKind ? 6 : 5;
				txt += row("Stats", "real v control");
				for (int k = 0; k < rowsN; ++k)
				{
					int g = in.byKind ? k : 6 + (5 - k) - 1;
					std::string gname = in.byKind ? std::string(KN[k]) : std::string(TierTxt(5 - k)) + " tier";
					int rN = StatAt(S, g, 0, 0), rT = StatAt(S, g, 0, 1);
					int xN = StatAt(S, g, 1, 0), xT = StatAt(S, g, 1, 1);
					int rRx = StatAt(S, g, 0, 2), rRn = StatAt(S, g, 0, 3);
					int cRx = StatAt(S, g, 1, 2), cRn = StatAt(S, g, 1, 3);
					std::string v = "reach " + Pct(rT, rN) + " v " + Pct(xT, xN) + DOT + "react " + Pct(rRx, rRx + rRn) + " v " + Pct(cRx, cRx + cRn)
						+ DOT + "n " + std::to_string(rN) + "/" + std::to_string(rRx + rRn);
					// Pine greys the cell below Min events: one text colour here, so mark it
					if (!(rN >= in.minN && rRx + rRn >= in.minN)) v += " (low n)";
					txt += row(gname, v);
				}
			}
			txt += "free" + DOT + "@arleaynt on X\n";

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
			t.BeginDateTime = right ? 98.0 : 2.0;
			t.BeginValue = top ? 98.0 : 2.0;
			t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
			t.Text = txt.c_str();
			t.Color = panelColor;
			t.FontSize = panelFont;
			t.FontFace = "Consolas";
			t.TransparentLabelBackground = 1;
			sc.UseTool(t);
			usedPanel = 1;
		}
	}

	// ---- incremental deletion of slots no longer used ----
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_END_LINES, usedEndLines, r_UsedEndLines, MAX_END);
	sweep(SLOT_END_LABELS, usedEndLabels, r_UsedEndLabels, MAX_END);
	sweep(SLOT_POOL_LINES, usedPoolLines, r_UsedPoolLines, MAX_POOL_LINES);
	sweep(SLOT_POOL_LABELS, usedPoolLabels, r_UsedPoolLabels, MAX_POOL_LABELS);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedEndLines = usedEndLines;
	r_UsedEndLabels = usedEndLabels;
	r_UsedPoolLines = usedPoolLines;
	r_UsedPoolLabels = usedPoolLabels;
	r_UsedPanel = usedPanel;
}
