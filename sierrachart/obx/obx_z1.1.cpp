#include "sierrachart.h"
SCDLLName("OBX z1.1")

/*
  OBX  -  Sierra Chart ACSIL port, version z1.1

  Original: "OBX | arleay" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/obx/obx.pine in this repository.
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
                       - On charts that use Sierra's evening session, the
                         higher-timeframe candles now start at the evening
                         session start, where Sierra begins the trading day.
                         Charts without an evening session are unchanged.

  How the port maps the Pine script
    - detect() is one Detector object per series (chart + each HTF slot), with
      its own `var` fields and the high/low history its pivots and FVG test need.
    - Closed bars are processed once, in order, into a persistent state. The
      forming bar is processed on a copy of that state on every update (Pine
      rolls `var` state back on each realtime tick), and drawings come from it.
    - request.security(tf, htfPack(), lookahead_on): HTF candles are built from
      the chart's own bars. When the first chart bar of a new HTF candle
      arrives, the previous candle is closed, run through that slot's Detector,
      and its result is fed exactly where Pine sees the [1] values change.
    - Order blocks and breakers are kept as records; boxes, lines and box texts
      are re-emitted from the records on every update.

  Differences from the Pine version
    - HTF candles: intraday HTF candles start at the chart's session start
      (sc.StartTime1, trading day from sc.GetTradingDayDate) and step by the HTF
      length; the first, partial HTF candle on the chart is used as is. HTF
      timeframes are inputs in minutes (1440 = one trading day). Weekly or
      monthly HTFs are not available.
    - ta.pivothigh / ta.pivotlow: assumption that the centre bar must be
      strictly higher (lower) than every other bar in the window. TradingView's
      tie handling is not documented; the owner may want to check it.
    - Box text is drawn as a separate text drawing at the box edge (right and
      vertically centred for chart blocks, left/bottom or left/top for HTF).
    - Lines cannot be transparent: mean-threshold lines (Pine 40% transparent)
      are drawn at full colour. Box fills keep transparency through the
      transparency inputs next to each colour that had alpha in Pine.
    - The watermark (Pine table) is a fixed text drawing; its colour is an input
      (Pine #787b86 at 60% transparency).
    - Alerts: each alertcondition is a Sierra alert (sc.SetAlert) fired when the
      bar closes, only on live updates (never while history is recalculated).
      The combined "Any order block event" condition is covered by the six
      individual alerts. "Custom session" is two hhmm inputs.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <climits>
#include <algorithm>
#include <limits>

namespace obx_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

inline int64_t UtcMs(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime FromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

// Pine session test on a minute of day: [start, end), wraps past midnight.
inline bool InSess(int m, int s, int e)
{
	if (s == e) return true;
	return s < e ? (m >= s && m < e) : (m >= s || m < e);
}
inline int HhmmToMin(int v)
{
	int h = (std::min)(23, (std::max)(0, v / 100));
	int m = (std::min)(59, (std::max)(0, v % 100));
	return h * 60 + m;
}

struct DetParams { int pivLen; bool useRun; int confWin; int disp; int zone; };

struct DetRes
{
	bool bu = false; double bTp = NA_D, bBt = NA_D, bMt = NA_D; int64_t bL = NA_T;
	bool be = false; double sTp = NA_D, sBt = NA_D, sMt = NA_D; int64_t sL = NA_T;
};

// Pine detect(): one instance per call site (chart, HTF 1..4)
struct Detector
{
	double dHi = NA_D, dLo = NA_D, dBT = NA_D, dBB = NA_D; int64_t dT = NA_T; int dE = INT_MIN;
	bool dOn = false, dF = false, dB = false; double dSw = NA_D;
	double uHi = NA_D, uLo = NA_D, uBT = NA_D, uBB = NA_D; int64_t uT = NA_T; int uE = INT_MIN;
	bool uOn = false, uF = false, uB = false; double uSw = NA_D;
	double lastPH = NA_D, lastPL = NA_D;
	int bar = -1;
	std::deque<double> hh, ll;

	DetRes Step(const DetParams& p, double O, double H, double L, double C, int64_t T)
	{
		bar += 1;
		hh.push_back(H); ll.push_back(L);
		const size_t keep = (size_t)(std::max)(2 * p.pivLen + 1, 3);
		while (hh.size() > keep) { hh.pop_front(); ll.pop_front(); }
		const int n = (int)hh.size();

		// ta.pivothigh / ta.pivotlow (pivLen, pivLen): centre strictly beyond the rest
		double ph = NA_D, pl = NA_D;
		if (n >= 2 * p.pivLen + 1)
		{
			const int m = n - 1 - p.pivLen;
			bool okH = true, okL = true;
			for (int k = n - 1 - 2 * p.pivLen; k < n; ++k)
			{
				if (k == m) continue;
				if (!(hh[m] > hh[k])) okH = false;
				if (!(ll[m] < ll[k])) okL = false;
			}
			if (okH) ph = hh[m];
			if (okL) pl = ll[m];
		}
		if (!naD(ph)) lastPH = ph;
		if (!naD(pl)) lastPL = pl;
		const bool fU = n >= 3 && L > hh[n - 3];
		const bool fD = n >= 3 && H < ll[n - 3];

		if (C < O)
		{
			if (p.useRun && dOn && dE == bar - 1)
			{
				dHi = (std::max)(dHi, H); dLo = (std::min)(dLo, L);
				dBT = (std::max)(dBT, O); dBB = (std::min)(dBB, C);
				dE = bar;
			}
			else
			{
				dHi = H; dLo = L; dBT = O; dBB = C; dT = T; dE = bar;
				dOn = true; dF = false; dB = false; dSw = lastPH;
			}
		}
		if (C > O)
		{
			if (p.useRun && uOn && uE == bar - 1)
			{
				uHi = (std::max)(uHi, H); uLo = (std::min)(uLo, L);
				uBT = (std::max)(uBT, C); uBB = (std::min)(uBB, O);
				uE = bar;
			}
			else
			{
				uHi = H; uLo = L; uBT = C; uBB = O; uT = T; uE = bar;
				uOn = true; uF = false; uB = false; uSw = lastPL;
			}
		}

		DetRes r;
		if (dOn && bar > dE)
		{
			if (bar - dE > p.confWin)
				dOn = false;
			else
			{
				dF = dF || (fU && bar - 2 >= dE);
				dB = dB || (!naD(dSw) && C > dSw);
				const bool disp = p.disp == 3 || (p.disp == 0 && dF) || (p.disp == 1 && dB) || (p.disp == 2 && dF && dB);
				if (C > dHi && disp)
				{
					r.bu = true;
					r.bTp = p.zone == 0 ? dHi : dBT;
					r.bBt = p.zone == 2 ? dBB : dLo;
					r.bMt = (dBT + dBB) / 2;
					r.bL = dT;
					dOn = false;
				}
			}
		}
		if (uOn && bar > uE)
		{
			if (bar - uE > p.confWin)
				uOn = false;
			else
			{
				uF = uF || (fD && bar - 2 >= uE);
				uB = uB || (!naD(uSw) && C < uSw);
				const bool disp = p.disp == 3 || (p.disp == 0 && uF) || (p.disp == 1 && uB) || (p.disp == 2 && uF && uB);
				if (C < uLo && disp)
				{
					r.be = true;
					r.sTp = p.zone == 2 ? uBT : uHi;
					r.sBt = p.zone == 0 ? uLo : uBB;
					r.sMt = (uBT + uBB) / 2;
					r.sL = uT;
					uOn = false;
				}
			}
		}
		return r;
	}
};

// HTF candle built from chart bars (session-aligned buckets)
struct HtfSlot
{
	bool have = false;
	int64_t key = INT64_MIN;
	int64_t t = 0;
	double o = 0, h = 0, l = 0, c = 0;
	Detector det;
};

struct HOB { int dir; double top, bot, mt; int tfMin; int sec; int64_t t; int64_t tc; int64_t lastT; int64_t r; bool hasMl; };

struct OB { int dir; double top, bot, mt; int64_t left; int64_t t0; int b0; int st; int64_t lastT; int op; int64_t right; bool painted; };

struct State
{
	int lastDone = -1;
	Detector chart;
	HtfSlot slot[4];
	std::deque<HOB> hobs;
	std::deque<OB> obs;
	void Reset() { *this = State(); }
};

struct Inputs
{
	bool allowBu, allowBe;
	DetParams dp;
	bool showOb, showMT, extTouch;
	bool showHtf; bool useH[4]; int tfH[4];
	bool htfNest, htfMT, htfTouch, htfExt; int htfRem; int htfMax;
	bool trackBrk; int brkWin; bool brkTouch;
	int mitThr; bool delMit; int mitOp; bool delInv; int invOp;
	int maxObs;
	int chartSec;
};

struct Events { bool newBu = false, newBe = false, htfBu = false, htfBe = false, tapBu = false, tapBe = false, brkBu = false, brkBe = false; };

inline int64_t FloorDiv(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) --q; return q; }

// Start (UTC ms) of the session-aligned HTF bucket that holds chart bar i.
static int64_t BucketStart(SCStudyInterfaceRef sc, int i, int64_t barMs, int periodSec)
{
	const SCDateTime dt = sc.BaseDateTimeIn[i];
	const int day = sc.GetTradingDayDate(dt);
	double start = (double)day + (sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1) / 86400.0;
	if ((sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1) > sc.EndTime1) start -= 1.0;   // session spans midnight
	const int64_t secs = (int64_t)std::llround((dt.GetAsDouble() - start) * 86400.0);
	const int64_t k = FloorDiv(secs, periodSec);
	return barMs - (secs - k * periodSec) * 1000;
}

// Pine feed(): adds the HTF blocks that confirmed on the closed HTF candle
static void Feed(State& S, const Inputs& in, int tfMin, const DetRes& r, int64_t tc, bool& u, bool& d)
{
	u = false; d = false;
	const int s = tfMin * 60;
	for (int k = 0; k <= 1; ++k)
	{
		const bool isBu = k == 0;
		const bool ok = isBu ? (in.allowBu && r.bu && !naD(r.bTp)) : (in.allowBe && r.be && !naD(r.sTp));
		if (!ok) continue;
		const int dr = isBu ? 1 : -1;
		const double top = isBu ? r.bTp : r.sTp;
		const double bot = isBu ? r.bBt : r.sBt;
		bool skip = false;
		if (in.htfNest && !S.hobs.empty())
		{
			for (int j = (int)S.hobs.size() - 1; j >= 0; --j)
			{
				const HOB& h = S.hobs[j];
				if (h.dir == dr && h.top > bot && h.bot < top)
				{
					if (h.sec > s) skip = true;
					else if (h.sec < s) S.hobs.erase(S.hobs.begin() + j);
				}
			}
		}
		if (!skip)
		{
			HOB h;
			h.dir = dr; h.top = top; h.bot = bot; h.mt = isBu ? r.bMt : r.sMt;
			h.tfMin = tfMin; h.sec = s; h.t = isBu ? r.bL : r.sL; h.tc = tc; h.lastT = tc; h.r = tc;
			h.hasMl = in.htfMT;
			S.hobs.push_back(h);
			if (isBu) u = true; else d = true;
		}
	}
	int n = 0;
	for (const HOB& h : S.hobs) if (h.tfMin == tfMin) ++n;
	while (n > in.htfMax)
	{
		for (size_t j = 0; j < S.hobs.size(); ++j)
			if (S.hobs[j].tfMin == tfMin) { S.hobs.erase(S.hobs.begin() + j); break; }
		--n;
	}
}

static void ProcessBar(SCStudyInterfaceRef sc, State& S, const Inputs& in, int i, Events& ev)
{
	const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
	const int64_t time = UtcMs(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));

	// ---- 4. Higher-timeframe order blocks (highest timeframe first) ----
	for (int q = 3; q >= 0; --q)
	{
		const int tfMin = in.tfH[q];
		const bool okTf = in.showHtf && in.useH[q] && tfMin * 60 > in.chartSec;
		if (!okTf) continue;
		HtfSlot& hs = S.slot[q];
		const int64_t key = BucketStart(sc, i, time, tfMin * 60);
		if (hs.have && key != hs.key)
		{
			// the previous HTF candle just closed: Pine htfPack()[1] changes now
			DetRes r = hs.det.Step(in.dp, hs.o, hs.h, hs.l, hs.c, hs.t);
			const int64_t tc = hs.t + (int64_t)tfMin * 60000;
			bool u, d;
			Feed(S, in, tfMin, r, tc, u, d);
			ev.htfBu = ev.htfBu || u;
			ev.htfBe = ev.htfBe || d;
			hs.have = false;
		}
		if (!hs.have)
		{
			hs.have = true; hs.key = key; hs.t = key;
			hs.o = O; hs.h = H; hs.l = L; hs.c = C;
		}
		else
		{
			if (H > hs.h) hs.h = H;
			if (L < hs.l) hs.l = L;
			hs.c = C;
		}
	}

	for (int j = (int)S.hobs.size() - 1; j >= 0; --j)
	{
		HOB& h = S.hobs[j];
		const bool bu = h.dir == 1;
		const bool gone = in.htfRem == 0 ? (bu ? C < h.bot : C > h.top) : in.htfRem == 1 ? (bu ? L <= h.mt : H >= h.mt) : false;
		if (time >= h.tc && gone)
			S.hobs.erase(S.hobs.begin() + j);
		else
		{
			if (time >= h.tc && (bu ? L <= h.top : H >= h.bot))
				h.lastT = time;
			h.r = in.htfExt ? time : in.htfTouch ? (std::max)(h.tc, h.lastT) : h.tc;
		}
	}

	// ---- 5. Chart order blocks ----
	const DetRes c = S.chart.Step(in.dp, O, H, L, C, time);
	const bool newBu = in.allowBu && c.bu && !naD(c.bTp);
	const bool newBe = in.allowBe && c.be && !naD(c.sTp);
	if (newBu)
		S.obs.push_back(OB{ 1, c.bTp, c.bBt, c.bMt, c.bL, time, i, 0, time, -1, time, in.showOb });
	if (newBe)
		S.obs.push_back(OB{ -1, c.sTp, c.sBt, c.sMt, c.sL, time, i, 0, time, -1, time, in.showOb });
	while ((int)S.obs.size() > in.maxObs)
		S.obs.pop_front();
	ev.newBu = newBu;
	ev.newBe = newBe;

	// ---- 6. Tracking: tap, mitigation, invalidation, breaker ----
	for (int k = (int)S.obs.size() - 1; k >= 0; --k)
	{
		OB& o = S.obs[k];
		if (i <= o.b0)
			continue;
		const bool bu = o.dir == 1;
		bool remove = false;
		if (o.st <= 1)
		{
			const bool touched = bu ? L <= o.top : H >= o.bot;
			const bool mitNow = in.mitThr == 0 ? touched : (bu ? L <= o.mt : H >= o.mt);
			const bool thru = bu ? C < o.bot : C > o.top;
			if (touched) o.lastT = time;
			if (thru)
			{
				if (in.trackBrk && (in.brkWin == 0 || i - o.b0 <= in.brkWin))
				{
					o.st = 3; o.b0 = i; o.lastT = time; o.op = -1;
					ev.brkBu = ev.brkBu || !bu;
					ev.brkBe = ev.brkBe || bu;
				}
				else if (in.delInv)
					remove = true;
				else
				{
					o.st = 2; o.op = in.invOp;
				}
			}
			else if (mitNow && o.st == 0)
			{
				ev.tapBu = ev.tapBu || bu;
				ev.tapBe = ev.tapBe || !bu;
				if (in.delMit) remove = true;
				else { o.st = 1; o.op = in.mitOp; }
			}
			if (!remove && o.st <= 1)
				o.right = in.extTouch ? o.lastT : time;
		}
		else if (o.st >= 3)
		{
			const bool nb = !bu;
			const bool touched = nb ? L <= o.top : H >= o.bot;
			const bool thru = nb ? C < o.bot : C > o.top;
			if (touched) o.lastT = time;
			if (thru)
			{
				if (in.delInv) remove = true;
				else { o.st = 2; o.op = in.invOp; }
			}
			else if (touched && o.st == 3)
			{
				ev.tapBu = ev.tapBu || nb;
				ev.tapBe = ev.tapBe || !nb;
				if (in.delMit) remove = true;
				else { o.st = 4; o.op = in.mitOp; }
			}
			if (!remove && o.st >= 3)
				o.right = in.brkTouch ? o.lastT : time;
		}
		if (remove)
			S.obs.erase(S.obs.begin() + k);
	}
}

struct DLine { int64_t x1, x2; double y; COLORREF c; int style; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; };
struct DText { int64_t x; double y; std::string s; COLORREF c; int size; int align; };

} // namespace obx_z11

enum InputIndex
{
	IN_BIAS = 0, IN_LBL_SIZE, IN_MARK,
	IN_DISP, IN_CONF_WIN, IN_USE_RUN, IN_ZONE, IN_PIV_LEN,
	IN_SHOW_OB, IN_OB_LBL, IN_C_OB_BU, IN_T_OB_BU, IN_C_OB_BE, IN_T_OB_BE, IN_SHOW_MT, IN_EXT_TOUCH,
	IN_SHOW_HTF, IN_USE_H1, IN_TF_H1, IN_USE_H2, IN_TF_H2, IN_USE_H3, IN_TF_H3, IN_USE_H4, IN_TF_H4,
	IN_C_HTF_BU, IN_C_HTF_BE, IN_HTF_TRANSP, IN_HTF_NEST, IN_HTF_MT, IN_HTF_TOUCH, IN_HTF_EXT, IN_HTF_REM, IN_HTF_MAX,
	IN_TRACK_BRK, IN_BRK_WIN, IN_C_BRK_BU, IN_T_BRK_BU, IN_C_BRK_BE, IN_T_BRK_BE, IN_BRK_LBL, IN_BRK_TOUCH,
	IN_MIT_THR, IN_DEL_MIT, IN_MIT_OP, IN_DEL_INV, IN_INV_OP,
	IN_AL_ON, IN_AL_DIR, IN_AL_NEW, IN_AL_HTF, IN_AL_TAP, IN_AL_BRK, IN_AL_SESS, IN_AL_PRESET, IN_AL_CUST_START, IN_AL_CUST_END,
	IN_MAX_OBS,
	IN_MARK_COLOR,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_boxes_count = max_lines_count = max_labels_count = 500
const int MAX_LINES = 500;
const int MAX_BOXES = 500;
const int MAX_TEXTS = 500;   // box texts (separate drawings in Sierra)
const int SLOT_LINES = 0;
const int SLOT_BOXES = SLOT_LINES + MAX_LINES;
const int SLOT_TEXTS = SLOT_BOXES + MAX_BOXES;
const int SLOT_MARK = SLOT_TEXTS + MAX_TEXTS;
const int SLOT_TOTAL = SLOT_MARK + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 36;

SCSFExport scsf_OBX_z11(SCStudyInterfaceRef sc)
{
	using namespace obx_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedBoxes = sc.GetPersistentInt(3);
	int& r_UsedTexts = sc.GetPersistentInt(4);
	int& r_UsedMark = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "OBX z1.1";
		sc.StudyDescription = "Port of OBX (Pine v6) by arleay (@arleaynt). Chart and higher-timeframe order blocks, mean threshold, mitigation and breakers.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_BIAS].Name = "01 Direction bias";
		sc.Input[IN_BIAS].SetCustomInputStrings("Auto;Bullish only;Bearish only");
		sc.Input[IN_BIAS].SetCustomInputIndex(0);
		sc.Input[IN_LBL_SIZE].Name = "01 Label size";
		sc.Input[IN_LBL_SIZE].SetCustomInputStrings("Tiny;Small;Normal");
		sc.Input[IN_LBL_SIZE].SetCustomInputIndex(0);
		sc.Input[IN_MARK].Name = "01 Watermark";
		sc.Input[IN_MARK].SetYesNo(1);

		sc.Input[IN_DISP].Name = "02 Displacement required";
		sc.Input[IN_DISP].SetCustomInputStrings("FVG;Structure break;FVG and structure;None");
		sc.Input[IN_DISP].SetCustomInputIndex(0);
		sc.Input[IN_CONF_WIN].Name = "02 Confirm within (bars)";
		sc.Input[IN_CONF_WIN].SetInt(10); sc.Input[IN_CONF_WIN].SetIntLimits(1, 100);
		sc.Input[IN_USE_RUN].Name = "02 Treat a run of opposite candles as one block";
		sc.Input[IN_USE_RUN].SetYesNo(0);
		sc.Input[IN_ZONE].Name = "02 Zone";
		sc.Input[IN_ZONE].SetCustomInputStrings("Wick to wick;Body to wick;Body only");
		sc.Input[IN_ZONE].SetCustomInputIndex(1);
		sc.Input[IN_PIV_LEN].Name = "02 Swing strength (bars)";
		sc.Input[IN_PIV_LEN].SetInt(3); sc.Input[IN_PIV_LEN].SetIntLimits(1, 20);

		sc.Input[IN_SHOW_OB].Name = "03 Show chart order blocks";
		sc.Input[IN_SHOW_OB].SetYesNo(1);
		sc.Input[IN_OB_LBL].Name = "03 Labels";
		sc.Input[IN_OB_LBL].SetYesNo(0);
		sc.Input[IN_C_OB_BU].Name = "03 Bullish";
		sc.Input[IN_C_OB_BU].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_T_OB_BU].Name = "03 Bullish transparency (0-100)";
		sc.Input[IN_T_OB_BU].SetInt(93); sc.Input[IN_T_OB_BU].SetIntLimits(0, 100);
		sc.Input[IN_C_OB_BE].Name = "03 Bearish";
		sc.Input[IN_C_OB_BE].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_T_OB_BE].Name = "03 Bearish transparency (0-100)";
		sc.Input[IN_T_OB_BE].SetInt(92); sc.Input[IN_T_OB_BE].SetIntLimits(0, 100);
		sc.Input[IN_SHOW_MT].Name = "03 Mean threshold";
		sc.Input[IN_SHOW_MT].SetYesNo(1);
		sc.Input[IN_EXT_TOUCH].Name = "03 Extend to last touch";
		sc.Input[IN_EXT_TOUCH].SetYesNo(1);

		sc.Input[IN_SHOW_HTF].Name = "04 Show higher-timeframe order blocks";
		sc.Input[IN_SHOW_HTF].SetYesNo(1);
		const int tfDef[4] = { 15, 30, 60, 240 };
		for (int q = 0; q < 4; ++q)
		{
			char nm[64];
			snprintf(nm, sizeof(nm), "04 HTF %d", q + 1);
			sc.Input[IN_USE_H1 + 2 * q].Name = nm;
			sc.Input[IN_USE_H1 + 2 * q].SetYesNo(1);
			snprintf(nm, sizeof(nm), "04 HTF %d timeframe (min)", q + 1);
			sc.Input[IN_TF_H1 + 2 * q].Name = nm;
			sc.Input[IN_TF_H1 + 2 * q].SetInt(tfDef[q]); sc.Input[IN_TF_H1 + 2 * q].SetIntLimits(1, 1440);
		}
		sc.Input[IN_C_HTF_BU].Name = "04 Bullish";
		sc.Input[IN_C_HTF_BU].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_C_HTF_BE].Name = "04 Bearish";
		sc.Input[IN_C_HTF_BE].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_HTF_TRANSP].Name = "04 Fill transparency";
		sc.Input[IN_HTF_TRANSP].SetInt(93); sc.Input[IN_HTF_TRANSP].SetIntLimits(0, 100);
		sc.Input[IN_HTF_NEST].Name = "04 Higher timeframe absorbs lower";
		sc.Input[IN_HTF_NEST].SetYesNo(1);
		sc.Input[IN_HTF_MT].Name = "04 Mean threshold";
		sc.Input[IN_HTF_MT].SetYesNo(0);
		sc.Input[IN_HTF_TOUCH].Name = "04 Extend to last touch";
		sc.Input[IN_HTF_TOUCH].SetYesNo(1);
		sc.Input[IN_HTF_EXT].Name = "04 Extend to the current bar";
		sc.Input[IN_HTF_EXT].SetYesNo(0);
		sc.Input[IN_HTF_REM].Name = "04 Remove at";
		sc.Input[IN_HTF_REM].SetCustomInputStrings("Invalidated (close through);Mean threshold;Never");
		sc.Input[IN_HTF_REM].SetCustomInputIndex(0);
		sc.Input[IN_HTF_MAX].Name = "04 Max per timeframe";
		sc.Input[IN_HTF_MAX].SetInt(3); sc.Input[IN_HTF_MAX].SetIntLimits(1, 30);

		sc.Input[IN_TRACK_BRK].Name = "05 Track breakers";
		sc.Input[IN_TRACK_BRK].SetYesNo(1);
		sc.Input[IN_BRK_WIN].Name = "05 Breaker window (bars, 0 = any)";
		sc.Input[IN_BRK_WIN].SetInt(0); sc.Input[IN_BRK_WIN].SetIntLimits(0, 1000);
		sc.Input[IN_C_BRK_BU].Name = "05 Bullish breaker";
		sc.Input[IN_C_BRK_BU].SetColor(RGB(0x08, 0x99, 0x81));
		sc.Input[IN_T_BRK_BU].Name = "05 Bullish breaker transparency (0-100)";
		sc.Input[IN_T_BRK_BU].SetInt(80); sc.Input[IN_T_BRK_BU].SetIntLimits(0, 100);
		sc.Input[IN_C_BRK_BE].Name = "05 Bearish breaker";
		sc.Input[IN_C_BRK_BE].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_T_BRK_BE].Name = "05 Bearish breaker transparency (0-100)";
		sc.Input[IN_T_BRK_BE].SetInt(80); sc.Input[IN_T_BRK_BE].SetIntLimits(0, 100);
		sc.Input[IN_BRK_LBL].Name = "05 Labels";
		sc.Input[IN_BRK_LBL].SetYesNo(0);
		sc.Input[IN_BRK_TOUCH].Name = "05 Extend to last touch";
		sc.Input[IN_BRK_TOUCH].SetYesNo(1);

		sc.Input[IN_MIT_THR].Name = "06 Mitigated at";
		sc.Input[IN_MIT_THR].SetCustomInputStrings("Touch;Mean threshold");
		sc.Input[IN_MIT_THR].SetCustomInputIndex(0);
		sc.Input[IN_DEL_MIT].Name = "06 Delete mitigated";
		sc.Input[IN_DEL_MIT].SetYesNo(0);
		sc.Input[IN_MIT_OP].Name = "06 Mitigated opacity";
		sc.Input[IN_MIT_OP].SetInt(96); sc.Input[IN_MIT_OP].SetIntLimits(0, 100);
		sc.Input[IN_DEL_INV].Name = "06 Delete invalidated";
		sc.Input[IN_DEL_INV].SetYesNo(1);
		sc.Input[IN_INV_OP].Name = "06 Invalidated opacity";
		sc.Input[IN_INV_OP].SetInt(98); sc.Input[IN_INV_OP].SetIntLimits(0, 100);

		sc.Input[IN_AL_ON].Name = "07 Enable alerts";
		sc.Input[IN_AL_ON].SetYesNo(1);
		sc.Input[IN_AL_DIR].Name = "07 Direction";
		sc.Input[IN_AL_DIR].SetCustomInputStrings("Both;Bullish;Bearish");
		sc.Input[IN_AL_DIR].SetCustomInputIndex(0);
		sc.Input[IN_AL_NEW].Name = "07 New order blocks";
		sc.Input[IN_AL_NEW].SetYesNo(1);
		sc.Input[IN_AL_HTF].Name = "07 New higher-timeframe order blocks";
		sc.Input[IN_AL_HTF].SetYesNo(0);
		sc.Input[IN_AL_TAP].Name = "07 First tap of a block";
		sc.Input[IN_AL_TAP].SetYesNo(1);
		sc.Input[IN_AL_BRK].Name = "07 Breakers";
		sc.Input[IN_AL_BRK].SetYesNo(1);
		sc.Input[IN_AL_SESS].Name = "07 Session filter";
		sc.Input[IN_AL_SESS].SetYesNo(0);
		sc.Input[IN_AL_PRESET].Name = "07 Session";
		sc.Input[IN_AL_PRESET].SetCustomInputStrings("Asia;London;NY AM;NY PM;London + NY;Custom");
		sc.Input[IN_AL_PRESET].SetCustomInputIndex(2);
		sc.Input[IN_AL_CUST_START].Name = "07 Custom session start (hhmm, New York)";
		sc.Input[IN_AL_CUST_START].SetInt(830); sc.Input[IN_AL_CUST_START].SetIntLimits(0, 2359);
		sc.Input[IN_AL_CUST_END].Name = "07 Custom session end (hhmm, New York)";
		sc.Input[IN_AL_CUST_END].SetInt(1200); sc.Input[IN_AL_CUST_END].SetIntLimits(0, 2359);

		sc.Input[IN_MAX_OBS].Name = "08 Max chart blocks tracked";
		sc.Input[IN_MAX_OBS].SetInt(40); sc.Input[IN_MAX_OBS].SetIntLimits(5, 200);

		sc.Input[IN_MARK_COLOR].Name = "09 Watermark color (Sierra only)";
		sc.Input[IN_MARK_COLOR].SetColor(RGB(0x78, 0x7B, 0x86));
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
	const int bias = (int)sc.Input[IN_BIAS].GetIndex();
	in.allowBu = bias != 2;
	in.allowBe = bias != 1;
	static const int LBL_SIZES[] = { 7, 9, 11 };
	const int lblSize = LBL_SIZES[(std::min)(2, (std::max)(0, (int)sc.Input[IN_LBL_SIZE].GetIndex()))];
	const bool showMark = sc.Input[IN_MARK].GetYesNo() != 0;
	in.dp.disp = (int)sc.Input[IN_DISP].GetIndex();
	in.dp.confWin = sc.Input[IN_CONF_WIN].GetInt();
	in.dp.useRun = sc.Input[IN_USE_RUN].GetYesNo() != 0;
	in.dp.zone = (int)sc.Input[IN_ZONE].GetIndex();
	in.dp.pivLen = sc.Input[IN_PIV_LEN].GetInt();
	in.showOb = sc.Input[IN_SHOW_OB].GetYesNo() != 0;
	const bool obLbl = sc.Input[IN_OB_LBL].GetYesNo() != 0;
	const COLORREF cObBu = sc.Input[IN_C_OB_BU].GetColor();
	const int tObBu = sc.Input[IN_T_OB_BU].GetInt();
	const COLORREF cObBe = sc.Input[IN_C_OB_BE].GetColor();
	const int tObBe = sc.Input[IN_T_OB_BE].GetInt();
	in.showMT = sc.Input[IN_SHOW_MT].GetYesNo() != 0;
	in.extTouch = sc.Input[IN_EXT_TOUCH].GetYesNo() != 0;
	in.showHtf = sc.Input[IN_SHOW_HTF].GetYesNo() != 0;
	for (int q = 0; q < 4; ++q)
	{
		in.useH[q] = sc.Input[IN_USE_H1 + 2 * q].GetYesNo() != 0;
		in.tfH[q] = sc.Input[IN_TF_H1 + 2 * q].GetInt();
	}
	const COLORREF cHtfBu = sc.Input[IN_C_HTF_BU].GetColor();
	const COLORREF cHtfBe = sc.Input[IN_C_HTF_BE].GetColor();
	const int htfTransp = sc.Input[IN_HTF_TRANSP].GetInt();
	in.htfNest = sc.Input[IN_HTF_NEST].GetYesNo() != 0;
	in.htfMT = sc.Input[IN_HTF_MT].GetYesNo() != 0;
	in.htfTouch = sc.Input[IN_HTF_TOUCH].GetYesNo() != 0;
	in.htfExt = sc.Input[IN_HTF_EXT].GetYesNo() != 0;
	in.htfRem = (int)sc.Input[IN_HTF_REM].GetIndex();
	in.htfMax = sc.Input[IN_HTF_MAX].GetInt();
	in.trackBrk = sc.Input[IN_TRACK_BRK].GetYesNo() != 0;
	in.brkWin = sc.Input[IN_BRK_WIN].GetInt();
	const COLORREF cBrkBu = sc.Input[IN_C_BRK_BU].GetColor();
	const int tBrkBu = sc.Input[IN_T_BRK_BU].GetInt();
	const COLORREF cBrkBe = sc.Input[IN_C_BRK_BE].GetColor();
	const int tBrkBe = sc.Input[IN_T_BRK_BE].GetInt();
	const bool brkLbl = sc.Input[IN_BRK_LBL].GetYesNo() != 0;
	in.brkTouch = sc.Input[IN_BRK_TOUCH].GetYesNo() != 0;
	in.mitThr = (int)sc.Input[IN_MIT_THR].GetIndex();
	in.delMit = sc.Input[IN_DEL_MIT].GetYesNo() != 0;
	in.mitOp = sc.Input[IN_MIT_OP].GetInt();
	in.delInv = sc.Input[IN_DEL_INV].GetYesNo() != 0;
	in.invOp = sc.Input[IN_INV_OP].GetInt();
	const bool alOn = sc.Input[IN_AL_ON].GetYesNo() != 0;
	const int alDir = (int)sc.Input[IN_AL_DIR].GetIndex();
	const bool alNew = sc.Input[IN_AL_NEW].GetYesNo() != 0;
	const bool alHtf = sc.Input[IN_AL_HTF].GetYesNo() != 0;
	const bool alTap = sc.Input[IN_AL_TAP].GetYesNo() != 0;
	const bool alBrk = sc.Input[IN_AL_BRK].GetYesNo() != 0;
	const bool alSess = sc.Input[IN_AL_SESS].GetYesNo() != 0;
	const int alPreset = (int)sc.Input[IN_AL_PRESET].GetIndex();
	const int alCs = HhmmToMin(sc.Input[IN_AL_CUST_START].GetInt());
	const int alCe = HhmmToMin(sc.Input[IN_AL_CUST_END].GetInt());
	in.maxObs = sc.Input[IN_MAX_OBS].GetInt();
	const COLORREF markColor = sc.Input[IN_MARK_COLOR].GetColor();
	in.chartSec = sc.SecondsPerBar;

	static const int PRESET_S[] = { 18 * 60, 2 * 60, 8 * 60 + 30, 13 * 60 + 30, 2 * 60 };
	static const int PRESET_E[] = { 23 * 60 + 59, 5 * 60, 12 * 60, 16 * 60, 16 * 60 };
	const int sessS = alPreset >= 0 && alPreset < 5 ? PRESET_S[alPreset] : alCs;
	const int sessE = alPreset >= 0 && alPreset < 5 ? PRESET_E[alPreset] : alCe;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	// ---- closed bars: processed once ----
	const bool liveUpdate = !sc.IsFullRecalculation;
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		Events ev;
		ProcessBar(sc, S, in, i, ev);

		// ---- 8. Alerts (fired on bar close, live updates only) ----
		if (alOn && liveUpdate)
		{
			bool okSess = true;
			if (alSess)
			{
				const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK);
				okSess = InSess(ny.GetHour() * 60 + ny.GetMinute(), sessS, sessE);
			}
			if (okSess)
			{
				const bool dirBu = alDir != 2;
				const bool dirBe = alDir != 1;
				const std::string tail = std::string(" on ") + sc.Symbol.GetChars();
				if (dirBu && ((alNew && ev.newBu) || (alHtf && ev.htfBu))) sc.SetAlert(1, i, SCString(("OBX: new bullish order block" + tail).c_str()));
				if (dirBe && ((alNew && ev.newBe) || (alHtf && ev.htfBe))) sc.SetAlert(2, i, SCString(("OBX: new bearish order block" + tail).c_str()));
				if (alTap && dirBu && ev.tapBu) sc.SetAlert(3, i, SCString(("OBX: bullish order block tapped" + tail).c_str()));
				if (alTap && dirBe && ev.tapBe) sc.SetAlert(4, i, SCString(("OBX: bearish order block tapped" + tail).c_str()));
				if (alBrk && dirBu && ev.brkBu) sc.SetAlert(5, i, SCString(("OBX: bullish breaker" + tail).c_str()));
				if (alBrk && dirBe && ev.brkBe) sc.SetAlert(6, i, SCString(("OBX: bearish breaker" + tail).c_str()));
			}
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
		r_UsedLines = r_UsedBoxes = r_UsedTexts = r_UsedMark = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	// ---- forming bar: processed on a copy (Pine rolls var state back per tick) ----
	State T = S;
	if (last > S.lastDone)
	{
		Events ev;
		ProcessBar(sc, T, in, last, ev);
	}

	// ---- collect drawings ----
	std::vector<DLine> lines;
	std::vector<DBox> boxes;
	std::vector<DText> texts;

	for (const HOB& h : T.hobs)
	{
		const COLORREF c = h.dir == 1 ? cHtfBu : cHtfBe;
		boxes.push_back(DBox{ h.t, h.r, h.top, h.bot, c, htfTransp });
		const int m = h.tfMin;
		std::string tfn = m == 1440 ? std::string("D") : m >= 60 ? std::to_string(m / 60) + "H" : std::to_string(m) + "m";
		if (h.dir == 1)
			texts.push_back(DText{ h.t, h.bot, tfn + " OB", c, 7, DT_LEFT | DT_BOTTOM });
		else
			texts.push_back(DText{ h.t, h.top, tfn + " OB", c, 7, DT_LEFT | DT_TOP });
		lines.push_back(DLine{ h.t, h.r, h.dir == 1 ? h.top : h.bot, c, 0 });
		if (h.hasMl)
			lines.push_back(DLine{ h.t, h.r, h.mt, c, 2 });   // Pine 40% transparent: full colour
	}

	for (const OB& o : T.obs)
	{
		if (!o.painted)
			continue;
		const bool brk = o.st >= 3;
		const COLORREF c = brk ? (o.dir == 1 ? cBrkBe : cBrkBu) : (o.dir == 1 ? cObBu : cObBe);
		const int baseT = brk ? (o.dir == 1 ? tBrkBe : tBrkBu) : (o.dir == 1 ? tObBu : tObBe);
		boxes.push_back(DBox{ o.left, o.right, o.top, o.bot, c, o.op < 0 ? baseT : o.op });
		const int d = brk ? -o.dir : o.dir;
		if (brk ? brkLbl : obLbl)
		{
			std::string tag = std::string(d == 1 ? "+" : "-") + (brk ? "BRK" : "OB");
			texts.push_back(DText{ o.right, (o.top + o.bot) / 2, tag, c, lblSize, DT_RIGHT | DT_VCENTER });
		}
		if (in.showMT)
			lines.push_back(DLine{ o.left, o.right, o.mt, c, 2 });   // Pine 40% transparent: full colour
	}

	// ---- emit drawings ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(FromUtcMs(ms), TIMEZONE_UTC); };

	int usedLines = 0;
	for (int k = (std::max)(0, (int)lines.size() - MAX_LINES); k < (int)lines.size(); ++k)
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
		t.BeginValue = l.y;
		t.EndValue = l.y;
		t.Color = l.c;
		t.LineWidth = 1;
		t.LineStyle = (SubgraphLineStyles)(l.style == 0 ? LINESTYLE_SOLID : l.style == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
		++usedLines;
	}

	int usedBoxes = 0;
	for (int k = (std::max)(0, (int)boxes.size() - MAX_BOXES); k < (int)boxes.size(); ++k)
	{
		const DBox& b = boxes[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(b.x1);
		t.EndDateTime = toChart(b.x2);
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.fill;            // Pine border_color = NONE: no visible border
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	}

	int usedTexts = 0;
	for (int k = (std::max)(0, (int)texts.size() - MAX_TEXTS); k < (int)texts.size(); ++k)
	{
		const DText& g = texts[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_TEXTS + usedTexts;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(g.x);
		t.BeginValue = g.y;
		t.Text = g.s.c_str();
		t.Color = g.c;
		t.FontSize = g.size;
		t.TransparentLabelBackground = 1;
		t.TextAlignment = g.align;
		sc.UseTool(t);
		++usedTexts;
	}

	// ---- 7. Watermark (Pine table at bottom centre) ----
	int usedMark = 0;
	if (showMark)
	{
		const int secs = sc.SecondsPerBar;
		std::string period = secs <= 0 ? std::string("?") : secs % 86400 == 0 ? (secs == 86400 ? std::string("D") : std::to_string(secs / 86400) + "D") : secs % 60 == 0 ? std::to_string(secs / 60) : std::to_string(secs) + "S";
		std::string txt = std::string("OBX | arleay  \xC2\xB7  ") + sc.Symbol.GetChars() + "  \xC2\xB7  " + period;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_MARK;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		t.BeginDateTime = 50.0;   // horizontal position in % of the chart width
		t.BeginValue = 2.0;       // vertical position in % of the region height
		t.TextAlignment = DT_CENTER | DT_BOTTOM;
		t.Text = txt.c_str();
		t.Color = markColor;
		t.FontSize = 9;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedMark = 1;
	}

	// ---- incremental deletion of slots no longer used ----
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_LINES);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_TEXTS, usedTexts, r_UsedTexts, MAX_TEXTS);
	sweep(SLOT_MARK, usedMark, r_UsedMark, 1);
	r_UsedLines = usedLines;
	r_UsedBoxes = usedBoxes;
	r_UsedTexts = usedTexts;
	r_UsedMark = usedMark;
}
