#include "sierrachart.h"
SCDLLName("NasdaqAle Model+ z1.1")

/*
  NasdaqAle Model+  -  Sierra Chart ACSIL port, version z1.1

  Original: "NasdaqAle Model+" (short title CISDOT+), Pine Script v6 indicator by
            arleay (X: @arleaynt).
  Source:   pinescript/nasdaqale-model-plus/nasdaqale-model-plus.pine in this repository.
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
                       - Alerts now pass the bar index to sc.SetAlert, so
                         they fire on the bar that triggered them (the study
                         loops over bars itself, and the short form uses
                         sc.Index).
                       - On charts that use Sierra's evening session,
                         session-relative times (time since session start)
                         now start at the evening session start, where
                         Sierra begins the trading day. Charts without an
                         evening session are unchanged.

  How the port maps the Pine script
    - The Pine `chartOk and barstate.isconfirmed` block runs once per closed bar,
      in the same order: chart swings, sessions, CISD candles, range pivots, gap
      and wickless registration, range / gap / wickless steps, internal
      liquidity sweeps, setup steps. A full recalculation rebuilds everything.
    - Setups keep a shared reference to their range (Pine UDT reference), so a
      range that later moves or ends is seen by the setup exactly as in Pine.
    - The Pine `barstate.islast` drawing pass is rebuilt on every update of the
      last bar from that state; when one pass would exceed 500 lines / labels /
      boxes, the oldest objects of the pass are dropped, as Pine does.

  Differences from the Pine version
    - request.security data (range timeframe swings and ATR, 5m / 15m / 1H / 4H /
      D gaps and ATR, wickless candles, previous day high / low) is built from
      the chart's own bars. Intraday periods start at the chart session start
      (sc.StartTime1) inside Sierra's trading day, days are Sierra trading days.
      The first, partial period of each timeframe is skipped; the previous day
      starts with the second day loaded. TradingView has HTF history before the
      first chart bar, so the first periods differ. An HTF bar's time is the time
      of its first chart bar. Timeframe inputs are in minutes (max 1440 = 1 day).
    - ta.pivothigh/pivotlow ties: the centre bar must be strictly higher (lower)
      than every other bar of the window (assumption, see report).
    - Pine division by zero gives na; the port mirrors that where a range span
      can be zero (min range size 0).
    - Sierra line and text drawings have no alpha: the pending limit
      ("Pending limit transparency") and the faint pending stop / target lines
      are drawn at full colour. Box fills keep their transparency.
    - Tooltips (setup details, gap / wickless notes) are not available in Sierra
      and are dropped.
    - The panel (Pine table) is one fixed text drawing in one colour ("Panel
      text color"); "Card background" draws an opaque background in "Panel
      background color" (Pine: black at 90% transparency). Pine's
      "STANDARD CHART" state is dropped (Sierra bar type is not checked).
    - alertcondition() becomes sc.SetAlert on the newest closed bar only (never
      on history), enabled with "Enable alerts".
    - Needs a time-based intraday chart.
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

namespace nam_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t DAY_MS = 86400000;
const int PIV_CAP = 40;
const int GAP_CAP = 60;
const int WK_CAP = 40;
const int SCAN_CAP = 900;

// Pine x / y with y == 0 gives na; math.max with an na operand gives na
inline double PDiv(double a, double b) { return b == 0 || naD(a) || naD(b) ? NA_D : a / b; }
inline double PMax(double a, double b) { return naD(a) || naD(b) ? NA_D : (a > b ? a : b); }

enum { ST_LEFT = 0, ST_UP, ST_DOWN };

// ---------- HTF aggregation (request.security replacement) ----------

struct HBar { int64_t t; double o, h, l, c; };

struct Agg
{
	int64_t key = NA_T;
	bool partial = true;
	HBar cur{ 0, 0, 0, 0, 0 };
	std::deque<HBar> hist;
	// ta.atr(14) of this timeframe, as of the last closed period (Pine a[1])
	double prevC = NA_D, atr = NA_D, trSum = 0;
	int trCount = 0;

	bool Feed(int64_t k, int64_t t, double O, double H, double L, double C)
	{
		bool closed = false;
		if (k != key)
		{
			if (key != NA_T)
			{
				if (!partial)
				{
					hist.push_back(cur);
					if (hist.size() > 40) hist.pop_front();
					const double tr = naD(prevC) ? cur.h - cur.l : (std::max)(cur.h - cur.l, (std::max)(std::fabs(cur.h - prevC), std::fabs(cur.l - prevC)));
					prevC = cur.c;
					if (naD(atr))
					{
						trSum += tr;
						trCount += 1;
						if (trCount == 14) atr = trSum / 14.0;
					}
					else
						atr = (atr * 13.0 + tr) / 14.0;
					closed = true;
				}
				partial = false;
			}
			key = k;
			cur = HBar{ t, O, H, L, C };
		}
		else
		{
			if (H > cur.h) cur.h = H;
			if (L < cur.l) cur.l = L;
			cur.c = C;
		}
		return closed;
	}
	const HBar* Back(int k) const
	{
		int n = (int)hist.size();
		return k >= 1 && k <= n ? &hist[n - k] : nullptr;
	}
	double O(int k) const { const HBar* b = Back(k); return b ? b->o : NA_D; }
	double H(int k) const { const HBar* b = Back(k); return b ? b->h : NA_D; }
	double L(int k) const { const HBar* b = Back(k); return b ? b->l : NA_D; }
	double C(int k) const { const HBar* b = Back(k); return b ? b->c : NA_D; }
	int64_t T(int k) const { const HBar* b = Back(k); return b ? b->t : NA_T; }
	// ta.pivothigh/low(src, k, k)[1] on this timeframe
	double Pivot(int k, bool hi) const
	{
		int n = (int)hist.size();
		if (n < 2 * k + 1) return NA_D;
		double v = hi ? H(k + 1) : L(k + 1);
		for (int j = 1; j <= 2 * k + 1; ++j)
		{
			if (j == k + 1) continue;
			double w = hi ? H(j) : L(j);
			if (hi ? !(v > w) : !(v < w)) return NA_D;
		}
		return v;
	}
};

// ---------- Pine types ----------

struct Gap { int dir; double hi, lo; int64_t t; std::string tf; int tfs; bool inv, alive; int64_t tEnd; };
struct Wk { int kind; double p; int64_t t; std::string tf; bool taken; int64_t tTaken; };

struct Rng
{
	int id = 0, dir = 0;
	double ext = NA_D, base = NA_D;
	int64_t tExt = NA_T, tBase = NA_T;
	double pb = NA_D;
	int64_t pbT = NA_T;
	double maxDep = NA_D;
	bool alive = false;
	int64_t tEnd = NA_T;
};
typedef std::shared_ptr<Rng> RngP;

struct Setup
{
	RngP rg;
	int rid = 0, dir = 0, st = 0;
	double extP = NA_D;
	int64_t extT = NA_T;
	int extBar = 0;
	double swP = NA_D;
	int64_t swT = NA_T;
	double cisd = NA_D;
	int64_t cisdT = NA_T;
	double gHi = NA_D, gLo = NA_D;
	int64_t gT = NA_T;
	std::string gTf;
	bool gInv = false, fibOk = false, gapOk = false;
	double dep = NA_D, entry = NA_D, stop = NA_D, tp1 = NA_D, tp2 = NA_D;
	std::string n1, n2;
	double risk = NA_D;
	int64_t tArm = NA_T, tPlan = NA_T, tFill = NA_T;
	int barFill = 0;
	int64_t tEnd = NA_T;
	int res = 0;   // Pine na
	bool tp1Hit = false, be = false, grade = false;
};

struct State
{
	int lastDone = -1;
	std::vector<int64_t> tms;
	std::vector<int> tday, nyMin, since;
	Agg aRng, aWick, a5, a15, a60, a240, aD;
	int curDay = INT_MIN;
	double dH = NA_D, dL = NA_D, pdh = NA_D, pdl = NA_D;
	std::deque<Gap> gaps;
	std::deque<Wk> wks;
	RngP rgs[2];
	std::deque<Setup> setups;
	std::deque<double> plP, phP;
	std::deque<int64_t> plT, phT;
	double rvP[2] = { NA_D, NA_D };
	int64_t rvT[2] = { NA_T, NA_T };
	double rhH[2] = { NA_D, NA_D };
	double rlH[2] = { NA_D, NA_D };
	int ctr = 0;
	std::string msg[2] = { "-", "-" };
	double ssH[4] = { NA_D, NA_D, NA_D, NA_D };
	double ssL[4] = { NA_D, NA_D, NA_D, NA_D };
	double scH[4] = { NA_D, NA_D, NA_D, NA_D };
	double scL[4] = { NA_D, NA_D, NA_D, NA_D };
	bool ssIn[4] = { false, false, false, false };
	double dnTop = NA_D, upBot = NA_D;
	int64_t dnT = NA_T, upT = NA_T;
	bool dnPrev = false, upPrev = false;

	void Reset() { *this = State(); }
};

struct In
{
	int dir, rules, zone, entry, sw, liqWin, setWin, pendMin, tradeH, maxSetups;
	int rngTf, rngSw;
	double minRng, touch, deep;
	bool g5, g15, g60, g240, gD;
	double gapAtr;
	int gapHrs;
	bool inv, wick;
	int wickTf, wickTol;
	double wickR;
	int wickHrs;
	bool tRng, tSwing, tGap, tWick, tSess, tPd;
	double minR;
	int stopBuf;
	double maxStop;
	bool be, size;
	double risk;
	int mode, tfLimit, look, maxGapVis, maxWkVis, maxTradeVis;
	bool hideDone, fib, band, gapsOn, wkShow, sweep, cisdOn, stage, pend, plan, labels, xText, prices, resTxt;
	int ext, tail;
	bool clean;
	int zoneTr, bandTr, cisdSt, pendSt, pendT, riskSt, riskW, eW, lSz, xSz, eSz;
	bool panel, panelBg;
	int panelPos, panelSz;
	bool compact, alerts;
};

// ---------- helpers ----------

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

static std::string FmtNum(double v, int dec = 6)
{
	char b[64];
	snprintf(b, sizeof(b), "%.*f", dec, v);
	std::string s = b;
	if (s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s;
}

static std::string TfLab(int s)
{
	if (s >= 86400) return "D";
	if (s >= 3600) return std::to_string(s / 3600) + "H";
	return std::to_string(s / 60) + "M";
}

static const char* ResTxt(int r)
{
	return r == 1 ? "STOP" : r == 2 ? "TP1" : r == 3 ? "TP2" : r == 4 ? "BE" : r == 5 ? "TIME" : r == 6 ? "TP1>SL" : "-";
}

inline bool InSess(int m, int startMin, int endMin)
{
	if (startMin == endMin) return true;
	return startMin < endMin ? (m >= startMin && m < endMin) : (m >= startMin || m < endMin);
}

struct DLine { SCDateTime x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DBox { SCDateTime x1, x2; double top, bot; COLORREF fill; int transp; };
struct DLabel { SCDateTime x; double y; std::string text; COLORREF c; int style; int size; };

} // namespace nam_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_DIR = 0, IN_RULES, IN_ZONE, IN_ENTRY, IN_SW, IN_LIQ_WIN, IN_SET_WIN, IN_PEND_MIN, IN_TRADE_H, IN_MAX_SETUPS,
	IN_RNG_TF, IN_RNG_SW, IN_MIN_RNG, IN_TOUCH, IN_DEEP,
	IN_G5, IN_G15, IN_G60, IN_G240, IN_GD, IN_GAP_ATR, IN_GAP_HRS, IN_INV,
	IN_WICK, IN_WICK_TF, IN_WICK_TOL, IN_WICK_R, IN_WICK_HRS,
	IN_T_RNG, IN_T_SWING, IN_T_GAP, IN_T_WICK, IN_T_SESS, IN_T_PD, IN_MIN_R,
	IN_STOP_BUF, IN_MAX_STOP, IN_BE, IN_SIZE, IN_RISK,
	IN_MODE, IN_TF_LIMIT, IN_LOOK, IN_MAX_GAP_VIS, IN_MAX_WK_VIS, IN_MAX_TRADE_VIS, IN_HIDE_DONE,
	IN_FIB, IN_BAND, IN_GAPS, IN_WK_SHOW, IN_SWEEP, IN_CISD_ON, IN_STAGE, IN_PEND, IN_PLAN, IN_LABELS,
	IN_X_TEXT, IN_PRICES, IN_RES_TXT, IN_EXT, IN_TAIL,
	IN_PRESET, IN_C_LONG, IN_C_SHORT, IN_C_ZONE, IN_ZONE_TR, IN_C_FIB, IN_BAND_TR, IN_C_CISD, IN_CISD_ST,
	IN_C_PEND, IN_PEND_ST, IN_PEND_T, IN_C_RISK, IN_RISK_ST, IN_RISK_W, IN_E_W, IN_L_SZ, IN_X_SZ, IN_E_SZ,
	IN_PANEL, IN_PANEL_BG, IN_PANEL_POS, IN_PANEL_SZ, IN_COMPACT,
	IN_PANEL_COLOR, IN_PANEL_BG_COLOR, IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = max_labels_count = max_boxes_count = 500
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 500;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_BOXES + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");

SCSFExport scsf_NasdaqAleModelPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace nam_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "NasdaqAle Model+ z1.1";
		sc.StudyDescription = "Port of NasdaqAle Model+ / CISDOT+ (Pine v6) by arleay (@arleaynt). Fib range retrace, gap tap, internal liquidity sweep and CISD entry.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		const char* LINE_ST = "Solid;Dashed;Dotted";
		const char* SIZES = "Tiny;Small;Normal;Large;Huge";

		sc.Input[IN_DIR].Name = "01 Trade direction";
		sc.Input[IN_DIR].SetCustomInputStrings("Both;Long only;Short only");
		sc.Input[IN_DIR].SetCustomInputIndex(0);
		sc.Input[IN_RULES].Name = "01 Rules";
		sc.Input[IN_RULES].SetCustomInputStrings("Core;Filtered");
		sc.Input[IN_RULES].SetCustomInputIndex(0);
		sc.Input[IN_ZONE].Name = "01 Setup zone";
		sc.Input[IN_ZONE].SetCustomInputStrings("Fib + Gap;Fib or Gap;Gap only");
		sc.Input[IN_ZONE].SetCustomInputIndex(0);
		sc.Input[IN_ENTRY].Name = "01 Entry";
		sc.Input[IN_ENTRY].SetCustomInputStrings("On CISD close;Retrace to CISD");
		sc.Input[IN_ENTRY].SetCustomInputIndex(0);
		sc.Input[IN_SW].Name = "01 Swing size (bars)";
		sc.Input[IN_SW].SetInt(2); sc.Input[IN_SW].SetIntLimits(1, 5);
		sc.Input[IN_LIQ_WIN].Name = "01 Internal liquidity window (min)";
		sc.Input[IN_LIQ_WIN].SetInt(120); sc.Input[IN_LIQ_WIN].SetIntLimits(15, 720);
		sc.Input[IN_SET_WIN].Name = "01 Wait for CISD (min)";
		sc.Input[IN_SET_WIN].SetInt(90); sc.Input[IN_SET_WIN].SetIntLimits(5, 720);
		sc.Input[IN_PEND_MIN].Name = "01 Cancel limit after (min)";
		sc.Input[IN_PEND_MIN].SetInt(60); sc.Input[IN_PEND_MIN].SetIntLimits(5, 720);
		sc.Input[IN_TRADE_H].Name = "01 Close trade after (hours)";
		sc.Input[IN_TRADE_H].SetInt(4); sc.Input[IN_TRADE_H].SetIntLimits(1, 48);
		sc.Input[IN_MAX_SETUPS].Name = "01 Max setups at once";
		sc.Input[IN_MAX_SETUPS].SetInt(6); sc.Input[IN_MAX_SETUPS].SetIntLimits(1, 20);

		sc.Input[IN_RNG_TF].Name = "02 Range timeframe (min)";
		sc.Input[IN_RNG_TF].SetInt(5); sc.Input[IN_RNG_TF].SetIntLimits(1, 1440);
		sc.Input[IN_RNG_SW].Name = "02 Range swing size (bars)";
		sc.Input[IN_RNG_SW].SetInt(3); sc.Input[IN_RNG_SW].SetIntLimits(1, 10);
		sc.Input[IN_MIN_RNG].Name = "02 Min range size (x ATR)";
		sc.Input[IN_MIN_RNG].SetFloat(1.5); sc.Input[IN_MIN_RNG].SetFloatLimits(0, 1000);
		sc.Input[IN_TOUCH].Name = "02 Shallowest retrace";
		sc.Input[IN_TOUCH].SetFloat(0.5); sc.Input[IN_TOUCH].SetFloatLimits(0.3, 0.8);
		sc.Input[IN_DEEP].Name = "02 Deepest retrace";
		sc.Input[IN_DEEP].SetFloat(0.79); sc.Input[IN_DEEP].SetFloatLimits(0.6, 1.0);

		sc.Input[IN_G5].Name = "03 Gaps 5m";
		sc.Input[IN_G5].SetYesNo(1);
		sc.Input[IN_G15].Name = "03 Gaps 15m";
		sc.Input[IN_G15].SetYesNo(1);
		sc.Input[IN_G60].Name = "03 Gaps 1H";
		sc.Input[IN_G60].SetYesNo(1);
		sc.Input[IN_G240].Name = "03 Gaps 4H";
		sc.Input[IN_G240].SetYesNo(1);
		sc.Input[IN_GD].Name = "03 Gaps Daily";
		sc.Input[IN_GD].SetYesNo(0);
		sc.Input[IN_GAP_ATR].Name = "03 Min gap size (x ATR)";
		sc.Input[IN_GAP_ATR].SetFloat(0.15); sc.Input[IN_GAP_ATR].SetFloatLimits(0, 1000);
		sc.Input[IN_GAP_HRS].Name = "03 Gap life (hours)";
		sc.Input[IN_GAP_HRS].SetInt(48); sc.Input[IN_GAP_HRS].SetIntLimits(2, 336);
		sc.Input[IN_INV].Name = "03 Track inverse gaps";
		sc.Input[IN_INV].SetYesNo(1);

		sc.Input[IN_WICK].Name = "04 Skip when a wickless extreme is in the way";
		sc.Input[IN_WICK].SetYesNo(1);
		sc.Input[IN_WICK_TF].Name = "04 Wickless timeframe (min)";
		sc.Input[IN_WICK_TF].SetInt(15); sc.Input[IN_WICK_TF].SetIntLimits(1, 1440);
		sc.Input[IN_WICK_TOL].Name = "04 Wick tolerance (ticks)";
		sc.Input[IN_WICK_TOL].SetInt(2); sc.Input[IN_WICK_TOL].SetIntLimits(0, 20);
		sc.Input[IN_WICK_R].Name = "04 Block distance (R)";
		sc.Input[IN_WICK_R].SetFloat(3); sc.Input[IN_WICK_R].SetFloatLimits(0.5, 1000);
		sc.Input[IN_WICK_HRS].Name = "04 Wickless life (hours)";
		sc.Input[IN_WICK_HRS].SetInt(48); sc.Input[IN_WICK_HRS].SetIntLimits(2, 336);

		sc.Input[IN_T_RNG].Name = "05 Target: range extreme";
		sc.Input[IN_T_RNG].SetYesNo(1);
		sc.Input[IN_T_SWING].Name = "05 Target: internal high / low";
		sc.Input[IN_T_SWING].SetYesNo(1);
		sc.Input[IN_T_GAP].Name = "05 Target: unfilled gap";
		sc.Input[IN_T_GAP].SetYesNo(1);
		sc.Input[IN_T_WICK].Name = "05 Target: wickless extreme";
		sc.Input[IN_T_WICK].SetYesNo(1);
		sc.Input[IN_T_SESS].Name = "05 Target: session high / low";
		sc.Input[IN_T_SESS].SetYesNo(1);
		sc.Input[IN_T_PD].Name = "05 Target: prev day high / low";
		sc.Input[IN_T_PD].SetYesNo(1);
		sc.Input[IN_MIN_R].Name = "05 Min draw distance (R)";
		sc.Input[IN_MIN_R].SetFloat(0.5); sc.Input[IN_MIN_R].SetFloatLimits(0.25, 1000);

		sc.Input[IN_STOP_BUF].Name = "06 Stop buffer (ticks)";
		sc.Input[IN_STOP_BUF].SetInt(2); sc.Input[IN_STOP_BUF].SetIntLimits(0, 50);
		sc.Input[IN_MAX_STOP].Name = "06 Max stop (points, 0 = off)";
		sc.Input[IN_MAX_STOP].SetFloat(0); sc.Input[IN_MAX_STOP].SetFloatLimits(0, 1000000);
		sc.Input[IN_BE].Name = "06 Move stop to entry after TP1";
		sc.Input[IN_BE].SetYesNo(0);
		sc.Input[IN_SIZE].Name = "06 Sizing on entry label";
		sc.Input[IN_SIZE].SetYesNo(0);
		sc.Input[IN_RISK].Name = "06 Risk per trade ($)";
		sc.Input[IN_RISK].SetFloat(300); sc.Input[IN_RISK].SetFloatLimits(0, 100000000);

		sc.Input[IN_MODE].Name = "07 Detail level";
		sc.Input[IN_MODE].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_TF_LIMIT].Name = "07 Hide above timeframe (min)";
		sc.Input[IN_TF_LIMIT].SetInt(15); sc.Input[IN_TF_LIMIT].SetIntLimits(1, 1440);
		sc.Input[IN_LOOK].Name = "07 How far back";
		sc.Input[IN_LOOK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOK].SetCustomInputIndex(1);
		sc.Input[IN_MAX_GAP_VIS].Name = "07 Gaps shown";
		sc.Input[IN_MAX_GAP_VIS].SetInt(4); sc.Input[IN_MAX_GAP_VIS].SetIntLimits(1, 20);
		sc.Input[IN_MAX_WK_VIS].Name = "07 Wickless levels shown";
		sc.Input[IN_MAX_WK_VIS].SetInt(3); sc.Input[IN_MAX_WK_VIS].SetIntLimits(1, 10);
		sc.Input[IN_MAX_TRADE_VIS].Name = "07 Closed trades shown";
		sc.Input[IN_MAX_TRADE_VIS].SetInt(8); sc.Input[IN_MAX_TRADE_VIS].SetIntLimits(1, 40);
		sc.Input[IN_HIDE_DONE].Name = "07 Hide stopped-out trades";
		sc.Input[IN_HIDE_DONE].SetYesNo(1);
		sc.Input[IN_FIB].Name = "07 Show fib range";
		sc.Input[IN_FIB].SetYesNo(1);
		sc.Input[IN_BAND].Name = "07 Show retrace zone";
		sc.Input[IN_BAND].SetYesNo(1);
		sc.Input[IN_GAPS].Name = "07 Show gaps";
		sc.Input[IN_GAPS].SetYesNo(1);
		sc.Input[IN_WK_SHOW].Name = "07 Show wickless levels";
		sc.Input[IN_WK_SHOW].SetYesNo(1);
		sc.Input[IN_SWEEP].Name = "07 Show swept liquidity";
		sc.Input[IN_SWEEP].SetYesNo(1);
		sc.Input[IN_CISD_ON].Name = "07 Show CISD line";
		sc.Input[IN_CISD_ON].SetYesNo(1);
		sc.Input[IN_STAGE].Name = "07 Show stage tags";
		sc.Input[IN_STAGE].SetYesNo(1);
		sc.Input[IN_PEND].Name = "07 Show pending setups";
		sc.Input[IN_PEND].SetYesNo(1);
		sc.Input[IN_PLAN].Name = "07 Show SL / TP lines";
		sc.Input[IN_PLAN].SetYesNo(1);
		sc.Input[IN_LABELS].Name = "07 Show labels";
		sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_X_TEXT].Name = "07 Show SL / TP text";
		sc.Input[IN_X_TEXT].SetYesNo(0);
		sc.Input[IN_PRICES].Name = "07 Show prices on labels";
		sc.Input[IN_PRICES].SetYesNo(1);
		sc.Input[IN_RES_TXT].Name = "07 Show result on closed trades";
		sc.Input[IN_RES_TXT].SetYesNo(0);
		sc.Input[IN_EXT].Name = "07 Line extension (bars)";
		sc.Input[IN_EXT].SetInt(12); sc.Input[IN_EXT].SetIntLimits(2, 100);
		sc.Input[IN_TAIL].Name = "07 Entry line tail (bars)";
		sc.Input[IN_TAIL].SetInt(6); sc.Input[IN_TAIL].SetIntLimits(1, 60);

		sc.Input[IN_PRESET].Name = "08 Style preset";
		sc.Input[IN_PRESET].SetCustomInputStrings("Default;Clean");
		sc.Input[IN_PRESET].SetCustomInputIndex(0);
		sc.Input[IN_C_LONG].Name = "08 Long";
		sc.Input[IN_C_LONG].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_C_SHORT].Name = "08 Short";
		sc.Input[IN_C_SHORT].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_C_ZONE].Name = "08 Gap";
		sc.Input[IN_C_ZONE].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_ZONE_TR].Name = "08 Gap transparency";
		sc.Input[IN_ZONE_TR].SetInt(88); sc.Input[IN_ZONE_TR].SetIntLimits(50, 98);
		sc.Input[IN_C_FIB].Name = "08 Fib";
		sc.Input[IN_C_FIB].SetColor(RGB(0, 0, 0));
		sc.Input[IN_BAND_TR].Name = "08 Retrace zone transparency";
		sc.Input[IN_BAND_TR].SetInt(92); sc.Input[IN_BAND_TR].SetIntLimits(50, 98);
		sc.Input[IN_C_CISD].Name = "08 CISD";
		sc.Input[IN_C_CISD].SetColor(RGB(0, 0, 0));
		sc.Input[IN_CISD_ST].Name = "08 CISD line style";
		sc.Input[IN_CISD_ST].SetCustomInputStrings(LINE_ST);
		sc.Input[IN_CISD_ST].SetCustomInputIndex(0);
		sc.Input[IN_C_PEND].Name = "08 Pending";
		sc.Input[IN_C_PEND].SetColor(RGB(0x55, 0x5A, 0x63));
		sc.Input[IN_PEND_ST].Name = "08 Pending line style";
		sc.Input[IN_PEND_ST].SetCustomInputStrings(LINE_ST);
		sc.Input[IN_PEND_ST].SetCustomInputIndex(1);
		sc.Input[IN_PEND_T].Name = "08 Pending limit transparency (no effect: Sierra lines have no alpha)";
		sc.Input[IN_PEND_T].SetInt(60); sc.Input[IN_PEND_T].SetIntLimits(0, 100);
		sc.Input[IN_C_RISK].Name = "08 SL / TP";
		sc.Input[IN_C_RISK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_RISK_ST].Name = "08 SL / TP line style";
		sc.Input[IN_RISK_ST].SetCustomInputStrings(LINE_ST);
		sc.Input[IN_RISK_ST].SetCustomInputIndex(2);
		sc.Input[IN_RISK_W].Name = "08 SL / TP line width";
		sc.Input[IN_RISK_W].SetInt(1); sc.Input[IN_RISK_W].SetIntLimits(1, 4);
		sc.Input[IN_E_W].Name = "08 Entry line width";
		sc.Input[IN_E_W].SetInt(2); sc.Input[IN_E_W].SetIntLimits(1, 4);
		sc.Input[IN_L_SZ].Name = "08 Text size: context";
		sc.Input[IN_L_SZ].SetCustomInputStrings(SIZES);
		sc.Input[IN_L_SZ].SetCustomInputIndex(0);
		sc.Input[IN_X_SZ].Name = "08 Text size: SL / TP";
		sc.Input[IN_X_SZ].SetCustomInputStrings(SIZES);
		sc.Input[IN_X_SZ].SetCustomInputIndex(0);
		sc.Input[IN_E_SZ].Name = "08 Text size: entry";
		sc.Input[IN_E_SZ].SetCustomInputStrings(SIZES);
		sc.Input[IN_E_SZ].SetCustomInputIndex(1);

		sc.Input[IN_PANEL].Name = "09 Show panel";
		sc.Input[IN_PANEL].SetYesNo(0);
		sc.Input[IN_PANEL_BG].Name = "09 Card background";
		sc.Input[IN_PANEL_BG].SetYesNo(1);
		sc.Input[IN_PANEL_POS].Name = "09 Position";
		sc.Input[IN_PANEL_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_PANEL_POS].SetCustomInputIndex(0);
		sc.Input[IN_PANEL_SZ].Name = "09 Text size";
		sc.Input[IN_PANEL_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_PANEL_SZ].SetCustomInputIndex(1);
		sc.Input[IN_COMPACT].Name = "09 Compact";
		sc.Input[IN_COMPACT].SetYesNo(0);
		sc.Input[IN_PANEL_COLOR].Name = "09 Panel text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0xFF, 0xFF, 0xFF));
		sc.Input[IN_PANEL_BG_COLOR].Name = "09 Panel background color (Sierra only)";
		sc.Input[IN_PANEL_BG_COLOR].SetColor(RGB(0x1E, 0x1E, 0x1E));
		sc.Input[IN_ALERTS].Name = "10 Enable alerts (Sierra only)";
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
	In in;
	in.dir = (int)sc.Input[IN_DIR].GetIndex();
	in.rules = (int)sc.Input[IN_RULES].GetIndex();
	in.zone = (int)sc.Input[IN_ZONE].GetIndex();
	in.entry = (int)sc.Input[IN_ENTRY].GetIndex();
	in.sw = sc.Input[IN_SW].GetInt();
	in.liqWin = sc.Input[IN_LIQ_WIN].GetInt();
	in.setWin = sc.Input[IN_SET_WIN].GetInt();
	in.pendMin = sc.Input[IN_PEND_MIN].GetInt();
	in.tradeH = sc.Input[IN_TRADE_H].GetInt();
	in.maxSetups = sc.Input[IN_MAX_SETUPS].GetInt();
	in.rngTf = sc.Input[IN_RNG_TF].GetInt();
	in.rngSw = sc.Input[IN_RNG_SW].GetInt();
	in.minRng = sc.Input[IN_MIN_RNG].GetFloat();
	in.touch = sc.Input[IN_TOUCH].GetFloat();
	in.deep = sc.Input[IN_DEEP].GetFloat();
	in.g5 = sc.Input[IN_G5].GetYesNo() != 0;
	in.g15 = sc.Input[IN_G15].GetYesNo() != 0;
	in.g60 = sc.Input[IN_G60].GetYesNo() != 0;
	in.g240 = sc.Input[IN_G240].GetYesNo() != 0;
	in.gD = sc.Input[IN_GD].GetYesNo() != 0;
	in.gapAtr = sc.Input[IN_GAP_ATR].GetFloat();
	in.gapHrs = sc.Input[IN_GAP_HRS].GetInt();
	in.inv = sc.Input[IN_INV].GetYesNo() != 0;
	in.wick = sc.Input[IN_WICK].GetYesNo() != 0;
	in.wickTf = sc.Input[IN_WICK_TF].GetInt();
	in.wickTol = sc.Input[IN_WICK_TOL].GetInt();
	in.wickR = sc.Input[IN_WICK_R].GetFloat();
	in.wickHrs = sc.Input[IN_WICK_HRS].GetInt();
	in.tRng = sc.Input[IN_T_RNG].GetYesNo() != 0;
	in.tSwing = sc.Input[IN_T_SWING].GetYesNo() != 0;
	in.tGap = sc.Input[IN_T_GAP].GetYesNo() != 0;
	in.tWick = sc.Input[IN_T_WICK].GetYesNo() != 0;
	in.tSess = sc.Input[IN_T_SESS].GetYesNo() != 0;
	in.tPd = sc.Input[IN_T_PD].GetYesNo() != 0;
	in.minR = sc.Input[IN_MIN_R].GetFloat();
	in.stopBuf = sc.Input[IN_STOP_BUF].GetInt();
	in.maxStop = sc.Input[IN_MAX_STOP].GetFloat();
	in.be = sc.Input[IN_BE].GetYesNo() != 0;
	in.size = sc.Input[IN_SIZE].GetYesNo() != 0;
	in.risk = sc.Input[IN_RISK].GetFloat();
	in.mode = (int)sc.Input[IN_MODE].GetIndex();
	in.tfLimit = sc.Input[IN_TF_LIMIT].GetInt();
	in.look = (int)sc.Input[IN_LOOK].GetIndex();
	in.maxGapVis = sc.Input[IN_MAX_GAP_VIS].GetInt();
	in.maxWkVis = sc.Input[IN_MAX_WK_VIS].GetInt();
	in.maxTradeVis = sc.Input[IN_MAX_TRADE_VIS].GetInt();
	in.hideDone = sc.Input[IN_HIDE_DONE].GetYesNo() != 0;
	in.fib = sc.Input[IN_FIB].GetYesNo() != 0;
	in.band = sc.Input[IN_BAND].GetYesNo() != 0;
	in.gapsOn = sc.Input[IN_GAPS].GetYesNo() != 0;
	in.wkShow = sc.Input[IN_WK_SHOW].GetYesNo() != 0;
	in.sweep = sc.Input[IN_SWEEP].GetYesNo() != 0;
	in.cisdOn = sc.Input[IN_CISD_ON].GetYesNo() != 0;
	in.stage = sc.Input[IN_STAGE].GetYesNo() != 0;
	in.pend = sc.Input[IN_PEND].GetYesNo() != 0;
	in.plan = sc.Input[IN_PLAN].GetYesNo() != 0;
	in.labels = sc.Input[IN_LABELS].GetYesNo() != 0;
	in.xText = sc.Input[IN_X_TEXT].GetYesNo() != 0;
	in.prices = sc.Input[IN_PRICES].GetYesNo() != 0;
	in.resTxt = sc.Input[IN_RES_TXT].GetYesNo() != 0;
	in.ext = sc.Input[IN_EXT].GetInt();
	in.tail = sc.Input[IN_TAIL].GetInt();
	in.clean = (int)sc.Input[IN_PRESET].GetIndex() == 1;
	in.zoneTr = sc.Input[IN_ZONE_TR].GetInt();
	in.bandTr = sc.Input[IN_BAND_TR].GetInt();
	in.cisdSt = (int)sc.Input[IN_CISD_ST].GetIndex();
	in.pendSt = (int)sc.Input[IN_PEND_ST].GetIndex();
	in.pendT = sc.Input[IN_PEND_T].GetInt();
	in.riskSt = (int)sc.Input[IN_RISK_ST].GetIndex();
	in.riskW = sc.Input[IN_RISK_W].GetInt();
	in.eW = sc.Input[IN_E_W].GetInt();
	in.lSz = (int)sc.Input[IN_L_SZ].GetIndex();
	in.xSz = (int)sc.Input[IN_X_SZ].GetIndex();
	in.eSz = (int)sc.Input[IN_E_SZ].GetIndex();
	in.panel = sc.Input[IN_PANEL].GetYesNo() != 0;
	in.panelBg = sc.Input[IN_PANEL_BG].GetYesNo() != 0;
	in.panelPos = (int)sc.Input[IN_PANEL_POS].GetIndex();
	in.panelSz = (int)sc.Input[IN_PANEL_SZ].GetIndex();
	in.compact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	in.alerts = sc.Input[IN_ALERTS].GetYesNo() != 0;
	const COLORREF BLACK = RGB(0, 0, 0);
	auto fc = [&](COLORREF c) -> COLORREF { return in.clean ? BLACK : c; };   // Pine f_c
	const COLORREF cLong = sc.Input[IN_C_LONG].GetColor();
	const COLORREF cShort = sc.Input[IN_C_SHORT].GetColor();
	const COLORREF cZone = fc(sc.Input[IN_C_ZONE].GetColor());
	const COLORREF cFib = fc(sc.Input[IN_C_FIB].GetColor());
	const COLORREF cCisd = fc(sc.Input[IN_C_CISD].GetColor());
	const COLORREF cPend = fc(sc.Input[IN_C_PEND].GetColor());
	const COLORREF cRisk = fc(sc.Input[IN_C_RISK].GetColor());
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const COLORREF panelBgColor = sc.Input[IN_PANEL_BG_COLOR].GetColor();
	const COLORREF GRAY = RGB(0x78, 0x7B, 0x86);   // Pine color.gray
	const COLORREF ORANGE = RGB(0xFF, 0x98, 0x00);
	static const int SIZES5[] = { 7, 9, 11, 14, 20 };
	auto sizeOf = [&](int idx) -> int { return SIZES5[(std::min)(4, (std::max)(0, idx))]; };
	const int lSz = sizeOf(in.lSz), xSz = sizeOf(in.xSz), eSz = sizeOf(in.eSz), pSz = sizeOf(in.panelSz);
	(void)in.pendT;   // Pine line / label transparency: not drawable in Sierra

	const double tick = sc.TickSize > 0 ? sc.TickSize : 0.01;
	const double pv = sc.CurrencyValuePerTick / tick;
	const int tfSec = sc.SecondsPerBar;
	const int64_t tfMs = (int64_t)tfSec * 1000;
	const int rngSec = in.rngTf * 60;
	const int wickSec = in.wickTf * 60;
	const bool chartOk = tfSec > 0 && tfSec < 86400 && tfSec <= rngSec;
	const bool mkOk = chartOk && tfSec <= in.tfLimit * 60;
	const bool wkOk = wickSec >= tfSec;
	const int lbDays = in.look == 0 ? 1 : in.look == 1 ? 7 : in.look == 2 ? 31 : 36500;
	const std::string wkTfLab = TfLab(wickSec);

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	if (sc.ArraySize <= 0)
		return;

	// ---- per-bar caches ----
	{
		const int n = sc.ArraySize;
		S.tms.resize(n, 0);
		S.tday.resize(n, 0);
		S.nyMin.resize(n, 0);
		S.since.resize(n, 0);
		const int from = (std::max)(0, (std::min)(S.lastDone + 1, sc.UpdateStartIndex));
		for (int k = from; k < n; ++k)
		{
			const SCDateTime dt = sc.BaseDateTimeIn[k];
			S.tms[k] = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));
			S.tday[k] = sc.GetTradingDayDate(dt);
			const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_NEW_YORK);
			S.nyMin[k] = ny.GetHour() * 60 + ny.GetMinute();
			S.since[k] = ((dt.GetTimeInSeconds() - (sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1)) % 86400 + 86400) % 86400;   // seconds since session start
		}
	}

	// ---- current-bar context used by the Pine-mirroring helpers ----
	int bi = 0;
	double O = 0, H = 0, L = 0, C = 0;
	int64_t tm = 0;
	auto Hi = [&](int j) -> double { return j >= 0 && j < sc.ArraySize ? (double)sc.High[j] : NA_D; };
	auto Lo = [&](int j) -> double { return j >= 0 && j < sc.ArraySize ? (double)sc.Low[j] : NA_D; };
	auto price = [&](double p) -> std::string { return naD(p) ? std::string("-") : std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	auto PivotAt = [&](int i, int k, bool hi) -> double {
		if (i - 2 * k < 0) return NA_D;
		const int m = i - k;
		const double v = hi ? Hi(m) : Lo(m);
		for (int j = i - 2 * k; j <= i; ++j)
		{
			if (j == m) continue;
			const double w = hi ? Hi(j) : Lo(j);
			if (hi ? !(v > w) : !(v < w)) return NA_D;
		}
		return v;
	};

	auto sess = [&](int k, bool inS) {
		const bool was = S.ssIn[k];
		if (inS)
		{
			S.scH[k] = naD(S.scH[k]) ? H : (std::max)(S.scH[k], H);
			S.scL[k] = naD(S.scL[k]) ? L : (std::min)(S.scL[k], L);
		}
		else if (was)
		{
			S.ssH[k] = S.scH[k];
			S.ssL[k] = S.scL[k];
			S.scH[k] = NA_D;
			S.scL[k] = NA_D;
		}
		S.ssIn[k] = inS;
	};

	// Pine f_pb: deepest pullback since t
	auto pullback = [&](int d, int64_t t, double& p, int64_t& pt) {
		p = d == 1 ? L : H;
		pt = tm;
		const int64_t steps = tfMs > 0 ? (tm - t) / tfMs : 0;
		const int n = (int)(std::min)((std::max)(steps, (int64_t)0) + 1, (int64_t)SCAN_CAP);
		for (int k = 0; k <= n; ++k)
		{
			const int j = bi - k;
			const double v = d == 1 ? Lo(j) : Hi(j);
			if (!naD(v) && (d == 1 ? v < p : v > p))
			{
				p = v;
				pt = S.tms[j];
			}
		}
	};

	auto rSeed = [&](int d, double ep, int64_t et, double bp, int64_t bt) {
		S.ctr += 1;
		double pb;
		int64_t pbT;
		pullback(d, et, pb, pbT);
		const double span = std::fabs(ep - bp);
		const double dep = d == 1 ? PDiv(ep - pb, span) : PDiv(pb - ep, span);
		RngP r = std::make_shared<Rng>();
		r->id = S.ctr; r->dir = d; r->ext = ep; r->base = bp; r->tExt = et; r->tBase = bt;
		r->pb = pb; r->pbT = pbT; r->maxDep = dep; r->alive = true;
		S.rgs[d == 1 ? 0 : 1] = r;
	};

	auto rPivot = [&](int kind, double p, int64_t t, double atr) {
		if (kind == 1)
		{
			const double bp = S.rvP[1];
			const int64_t bt = S.rvT[1];
			S.rvP[0] = p;
			S.rvT[0] = t;
			S.rhH[1] = S.rhH[0];   // array.unshift + array.pop
			S.rhH[0] = p;
			const RngP& cur = S.rgs[0];
			const bool free = !cur || !cur->alive;
			if (free && !naD(bp) && bt < t && p - bp >= in.minRng * atr)
				rSeed(1, p, t, bp, bt);
		}
		else
		{
			const double bp = S.rvP[0];
			const int64_t bt = S.rvT[0];
			S.rvP[1] = p;
			S.rvT[1] = t;
			S.rlH[1] = S.rlH[0];
			S.rlH[0] = p;
			const RngP& cur = S.rgs[1];
			const bool free = !cur || !cur->alive;
			if (free && !naD(bp) && bt < t && bp - p >= in.minRng * atr)
				rSeed(-1, p, t, bp, bt);
		}
	};

	auto rngStep = [&](const RngP& rp) {
		Rng& r = *rp;
		const int d = r.dir;
		const double span = std::fabs(r.ext - r.base);
		if (d == 1 ? L < r.pb : H > r.pb)
		{
			r.pb = d == 1 ? L : H;
			r.pbT = tm;
		}
		const double dep = d == 1 ? PDiv(r.ext - L, span) : PDiv(H - r.ext, span);
		r.maxDep = PMax(r.maxDep, dep);
		const double cd = d == 1 ? PDiv(r.ext - C, span) : PDiv(C - r.ext, span);
		const bool brk = d == 1 ? H > r.ext : L < r.ext;
		if (cd > in.deep)
		{
			r.alive = false;
			r.tEnd = tm;
		}
		else if (brk)
		{
			const double ne = d == 1 ? H : L;
			if (r.maxDep >= in.touch)
			{
				const double nb = r.pb;
				const int64_t nbt = r.pbT;
				r.alive = false;
				r.tEnd = tm;
				S.ctr += 1;
				RngP n = std::make_shared<Rng>();
				n->id = S.ctr; n->dir = d; n->ext = ne; n->base = nb; n->tExt = tm; n->tBase = nbt;
				n->pb = ne; n->pbT = tm; n->maxDep = 0.0; n->alive = true;
				S.rgs[d == 1 ? 0 : 1] = n;
			}
			else
			{
				r.ext = ne;
				r.tExt = tm;
				r.pb = ne;
				r.pbT = tm;
				r.maxDep = 0.0;
			}
		}
	};

	auto regGap = [&](int d, double tp, double bt, int64_t t, double atr, int tfs) {
		if (tp - bt >= in.gapAtr * atr)
		{
			S.gaps.push_back(Gap{ d, tp, bt, t, TfLab(tfs), tfs, false, true, NA_T });
			if ((int)S.gaps.size() > GAP_CAP)
				S.gaps.pop_front();
		}
	};

	auto gapStep = [&]() {
		for (Gap& g : S.gaps)
		{
			if (!g.alive) continue;
			if (tm - g.t > (int64_t)in.gapHrs * 3600000)
			{
				g.alive = false;
				g.tEnd = tm;
			}
			else if (!g.inv)
			{
				if (g.dir == 1 ? C < g.lo : C > g.hi)
				{
					if (in.inv) g.inv = true;
					else g.alive = false;
					g.tEnd = tm;
				}
			}
			else
			{
				if (g.dir == 1 ? C > g.hi : C < g.lo)
				{
					g.alive = false;
					g.tEnd = tm;
				}
			}
		}
	};

	struct Tap { bool fnd; double gh, gl; int64_t gt; std::string gtf; bool gi; };
	auto gapTap = [&](int d) -> Tap {
		Tap r{ false, NA_D, NA_D, NA_T, "", false };
		int best = 0;
		for (int k = (int)S.gaps.size() - 1; k >= 0; --k)
		{
			const Gap& g = S.gaps[k];
			const int sup = g.inv ? -g.dir : g.dir;
			const bool tap = g.alive && sup == d && (d == 1 ? (L <= g.hi && C >= g.lo) : (H >= g.lo && C <= g.hi));
			if (tap && g.tfs > best)
			{
				best = g.tfs;
				r = Tap{ true, g.hi, g.lo, g.t, g.tf, g.inv };
			}
		}
		return r;
	};

	auto regWk = [&](double h, double l, int64_t t) {
		if (!naD(h)) S.wks.push_back(Wk{ 1, h, t, wkTfLab, false, NA_T });
		if (!naD(l)) S.wks.push_back(Wk{ -1, l, t, wkTfLab, false, NA_T });
		if ((int)S.wks.size() > WK_CAP)   // Quirk kept: one shift even when two were added
			S.wks.pop_front();
	};

	auto wkStep = [&]() {
		for (Wk& w : S.wks)
		{
			if (w.taken) continue;
			if (w.kind == 1 ? H > w.p : L < w.p)
			{
				w.taken = true;
				w.tTaken = tm;
			}
			else if (tm - w.t > (int64_t)in.wickHrs * 3600000)
			{
				w.taken = true;
				w.tTaken = tm;
			}
		}
	};

	auto wkBlock = [&](int d, double ep, double risk) -> bool {
		bool blocked = false;
		for (const Wk& w : S.wks)
		{
			if (!w.taken && w.kind == -d)
			{
				const double dist = d == 1 ? ep - w.p : w.p - ep;
				if (dist > 0 && dist <= in.wickR * risk)
					blocked = true;
			}
		}
		return blocked;
	};

	auto trendOk = [&](int d) -> bool {
		const double h0 = S.rhH[0], h1 = S.rhH[1], l0 = S.rlH[0], l1 = S.rlH[1];
		bool ok = false;
		if (!naD(h0) && !naD(h1) && !naD(l0) && !naD(l1))
			ok = d == 1 ? (h0 > h1 && l0 > l1) : (h0 < h1 && l0 < l1);
		return ok;
	};

	auto liq = [&](int d, double& top, int64_t& tt) -> bool {
		std::deque<double>& ap = d == 1 ? S.plP : S.phP;
		const std::deque<int64_t>& at = d == 1 ? S.plT : S.phT;
		bool hit = false;
		top = NA_D;
		tt = NA_T;
		for (size_t k = 0; k < ap.size(); ++k)
		{
			const double p = ap[k];
			if (!naD(p) && (d == 1 ? L < p : H > p))
			{
				if (tm - at[k] <= (int64_t)in.liqWin * 60000)
				{
					if (!hit || (d == 1 ? p > top : p < top))
					{
						top = p;
						tt = at[k];
					}
					hit = true;
				}
				ap[k] = NA_D;
			}
		}
		return hit;
	};

	auto targets = [&](int d, double entry, double risk, const RngP& rg, double& t1, std::string& n1, double& t2, std::string& n2) {
		std::vector<double> cp;
		std::vector<std::string> cn;
		if (in.tRng && rg)
		{
			cp.push_back(rg->ext);
			cn.push_back("RNG");
		}
		if (in.tSwing)
		{
			const std::deque<double>& ap = d == 1 ? S.phP : S.plP;
			for (double p : ap)
				if (!naD(p))
				{
					cp.push_back(p);
					cn.push_back(d == 1 ? "HIGH" : "LOW");
				}
		}
		if (in.tGap)
		{
			for (const Gap& g : S.gaps)
			{
				const int sup = g.inv ? -g.dir : g.dir;
				if (g.alive && sup == -d)
				{
					cp.push_back(d == 1 ? g.lo : g.hi);
					cn.push_back(g.tf + (g.inv ? " IFVG" : " FVG"));
				}
			}
		}
		if (in.tWick)
		{
			for (const Wk& w : S.wks)
				if (!w.taken && w.kind == d)
				{
					cp.push_back(w.p);
					cn.push_back("WKL " + w.tf);
				}
		}
		if (in.tSess)
		{
			static const char* SS_NM[4] = { "ASIA", "LDN", "AM", "PM" };
			for (int k = 0; k < 4; ++k)
			{
				const double v = d == 1 ? S.ssH[k] : S.ssL[k];
				if (!naD(v))
				{
					cp.push_back(v);
					cn.push_back(std::string(SS_NM[k]) + (d == 1 ? " H" : " L"));
				}
			}
		}
		if (in.tPd)
		{
			const double v = d == 1 ? S.pdh : S.pdl;
			if (!naD(v))
			{
				cp.push_back(v);
				cn.push_back(d == 1 ? "PDH" : "PDL");
			}
		}
		const double minD = (in.rules == 1 ? (std::max)(in.minR, 1.0) : in.minR) * risk;
		double d1 = 1e10, d2 = 1e10;
		t1 = NA_D; n1 = "-"; t2 = NA_D; n2 = "-";
		const int m = (int)cp.size();
		for (int k = 0; k < m; ++k)
		{
			const double dist = d == 1 ? cp[k] - entry : entry - cp[k];
			if (dist >= minD && dist < d1)
			{
				d1 = dist;
				t1 = cp[k];
				n1 = cn[k];
			}
		}
		if (!naD(t1))
		{
			for (int k = 0; k < m; ++k)
			{
				const double dist = d == 1 ? cp[k] - entry : entry - cp[k];
				if (dist > d1 + tick && dist < d2)
				{
					d2 = dist;
					t2 = cp[k];
					n2 = cn[k];
				}
			}
		}
	};

	auto kill = [&](Setup& s, const char* why) { s.st = 0; S.msg[0] = why; };
	auto closeS = [&](Setup& s, int code) {
		s.st = 5;
		s.res = code;
		s.tEnd = tm;
		S.msg[1] = std::string(ResTxt(code)) + (s.dir == 1 ? " L" : " S");
	};

	auto plan = [&](Setup& s) {
		const int d = s.dir;
		const double ep = in.entry == 1 ? s.cisd : C;
		const double sp = d == 1 ? s.extP - in.stopBuf * tick : s.extP + in.stopBuf * tick;
		const bool valid = d == 1 ? (sp < ep && ep <= C) : (sp > ep && ep >= C);
		const double risk = std::fabs(ep - sp);
		double t1, t2;
		std::string n1, n2;
		targets(d, ep, risk, s.rg, t1, n1, t2, n2);
		const char* bad = "";
		if (!valid) bad = "BAD PLAN";
		else if (risk <= tick) bad = "BAD RISK";
		else if (in.maxStop > 0 && risk > in.maxStop) bad = "STOP TOO WIDE";
		else if (naD(t1)) bad = "NO DRAW";
		else if (in.rules == 1 && !trendOk(d)) bad = "TREND";
		else if (in.wick && wkBlock(d, ep, risk)) bad = "WICKLESS";
		if (bad[0] != 0)
			kill(s, bad);
		else
		{
			s.entry = ep; s.stop = sp; s.risk = risk;
			s.tp1 = t1; s.n1 = n1; s.tp2 = t2; s.n2 = n2;
			s.tPlan = tm;
			s.grade = s.fibOk && s.gapOk && s.dep >= 0.618;
			s.st = 3;
			S.msg[0] = "-";
			s.barFill = bi;
			if (in.entry == 0)
			{
				s.st = 4;
				s.tFill = tm;
			}
		}
	};

	auto step = [&](Setup& s) -> int {
		int sig = 0;
		const int d = s.dir;
		if (s.st == 2)
		{
			const double span = !s.rg ? NA_D : std::fabs(s.rg->ext - s.rg->base);
			const double cd = !s.rg ? NA_D : (d == 1 ? PDiv(s.rg->ext - C, span) : PDiv(C - s.rg->ext, span));
			const bool fibAlive = s.fibOk && !naD(cd) && cd <= in.deep;
			const bool gapAlive = s.gapOk && (d == 1 ? C >= s.gLo : C <= s.gHi);
			// Quirk kept: "Gap only" also keeps a setup alive on the fib side (Pine: fib or gap)
			const bool zoneAlive = in.zone == 0 ? (fibAlive && gapAlive) : (fibAlive || gapAlive);
			if (tm - s.extT > (int64_t)in.setWin * 60000)
				kill(s, "NO CISD");
			else if (!zoneAlive)
				kill(s, s.fibOk && !fibAlive ? "OTE LOST" : "GAP BROKE");
			else
			{
				const bool newExt = d == 1 ? L < s.extP : H > s.extP;
				if (newExt)
				{
					s.extP = d == 1 ? L : H;
					s.extBar = bi;
					s.extT = tm;
					s.cisd = d == 1 ? S.dnTop : S.upBot;
					s.cisdT = d == 1 ? S.dnT : S.upT;
					if (s.rg)
					{
						const double dl = d == 1 ? PDiv(s.rg->ext - L, span) : PDiv(H - s.rg->ext, span);
						s.dep = PMax(s.dep, dl);
					}
				}
				const bool brk = !naD(s.cisd) && (d == 1 ? C > s.cisd : C < s.cisd);
				if (brk)
				{
					plan(s);
					if (s.st == 4)
						sig = d;
				}
			}
		}
		else if (s.st == 3)
		{
			const bool fill = d == 1 ? L <= s.entry : H >= s.entry;
			const bool hitStop = d == 1 ? L <= s.stop : H >= s.stop;
			const bool taken = d == 1 ? H >= s.tp1 : L <= s.tp1;
			if (bi > s.barFill)
			{
				if (fill)
				{
					s.st = 4;
					s.tFill = tm;
					s.barFill = bi;
					sig = d;
					if (hitStop)
						closeS(s, 1);
				}
				else if (taken)
					kill(s, "DRAW TAKEN");
				else if (tm - s.tPlan > (int64_t)in.pendMin * 60000)
					kill(s, "LIMIT EXPIRED");
				else if (hitStop)
					kill(s, "STOP FIRST");
			}
		}
		else if (s.st == 4)
		{
			if (bi > s.barFill)
			{
				const double lvl = s.be ? s.entry : s.stop;
				const bool hitS = d == 1 ? L <= lvl : H >= lvl;
				const bool hit2 = !naD(s.tp2) && (d == 1 ? H >= s.tp2 : L <= s.tp2);
				const bool hit1 = d == 1 ? H >= s.tp1 : L <= s.tp1;
				if (hitS)
					closeS(s, s.be ? 4 : (s.tp1Hit ? 6 : 1));
				else if (hit2)
					closeS(s, 3);
				else if (hit1)
				{
					if (naD(s.tp2))
						closeS(s, 2);
					else if (!s.tp1Hit)
					{
						s.tp1Hit = true;
						if (in.be)
							s.be = true;
					}
				}
				if (s.st == 4 && tm - s.tFill > (int64_t)in.tradeH * 3600000)
					closeS(s, 5);
			}
		}
		return sig;
	};

	auto seed = [&](int d, double swP, int64_t swT) {
		const bool dirOk = in.dir == 0 || (in.dir == 1 && d == 1) || (in.dir == 2 && d == -1);
		const RngP r = S.rgs[d == 1 ? 0 : 1];
		const bool rOk = r && r->alive;
		const double span = rOk ? std::fabs(r->ext - r->base) : NA_D;
		const double dl = rOk ? (d == 1 ? PDiv(r->ext - L, span) : PDiv(H - r->ext, span)) : NA_D;
		const double dc = rOk ? (d == 1 ? PDiv(r->ext - C, span) : PDiv(C - r->ext, span)) : NA_D;
		const bool fibOk = rOk && dl >= in.touch && dc <= in.deep;
		const Tap g = gapTap(d);
		const bool zoneOk = in.zone == 0 ? (fibOk && g.fnd) : in.zone == 1 ? (fibOk || g.fnd) : g.fnd;
		const double cs = d == 1 ? S.dnTop : S.upBot;
		const int64_t cst = d == 1 ? S.dnT : S.upT;
		if (dirOk && zoneOk && !naD(cs))
		{
			int act = 0;
			bool dup = false;
			for (const Setup& q : S.setups)
			{
				if (q.st >= 2 && q.st <= 4) act += 1;
				if (q.dir == d && (q.st == 2 || q.st == 3)) dup = true;
			}
			if (dup)
				S.msg[0] = "MERGED";
			else if (act >= in.maxSetups)
				S.msg[0] = "SETUP CAP";
			else
			{
				Setup s;
				s.rg = rOk ? r : RngP();
				s.rid = rOk ? r->id : 0;
				s.dir = d; s.st = 2;
				s.extP = d == 1 ? L : H; s.extT = tm; s.extBar = bi;
				s.swP = swP; s.swT = swT;
				s.cisd = cs; s.cisdT = cst;
				s.gHi = g.gh; s.gLo = g.gl; s.gT = g.gt; s.gTf = g.gtf; s.gInv = g.gi;
				s.fibOk = fibOk; s.gapOk = g.fnd;
				s.dep = fibOk ? dl : 0.0;
				s.tArm = tm;
				s.barFill = 0;
				S.setups.push_back(s);
			}
		}
	};

	// ---- closed-bar processing (Pine: if chartOk and barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	const bool liveUpdate = sc.UpdateStartIndex != 0 && !sc.IsFullRecalculation;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		bi = i;
		O = sc.Open[i]; H = sc.High[i]; L = sc.Low[i]; C = sc.Close[i];
		tm = S.tms[i];

		// HTF periods from chart bars (request.security replacement), fed on every bar
		const int64_t day = S.tday[i];
		const int64_t since = S.since[i];
		auto keyOf = [&](int sec) -> int64_t { return sec >= 86400 ? day : day * 10000 + since / sec; };
		const bool cRng = S.aRng.Feed(keyOf(rngSec), tm, O, H, L, C);
		const bool cWick = S.aWick.Feed(keyOf(wickSec), tm, O, H, L, C);
		const bool c5 = S.a5.Feed(keyOf(300), tm, O, H, L, C);
		const bool c15 = S.a15.Feed(keyOf(900), tm, O, H, L, C);
		const bool c60 = S.a60.Feed(keyOf(3600), tm, O, H, L, C);
		const bool c240 = S.a240.Feed(keyOf(14400), tm, O, H, L, C);
		const bool cD = S.aD.Feed(day, tm, O, H, L, C);
		if ((int)day != S.curDay)
		{
			if (S.curDay != INT_MIN) { S.pdh = S.dH; S.pdl = S.dL; }
			S.curDay = (int)day; S.dH = H; S.dL = L;
		}
		else
		{
			if (H > S.dH) S.dH = H;
			if (L < S.dL) S.dL = L;
		}
		if (!chartOk)
			continue;

		// events: Pine compares the request.security time with its previous bar value,
		// which changes on the first chart bar after an HTF period closes
		auto gapOf = [](const Agg& a, int& d, double& tp, double& bt, int64_t& t, double& atr) {
			d = a.L(1) > a.H(3) ? 1 : a.H(1) < a.L(3) ? -1 : 0;
			tp = d == 1 ? a.L(1) : d == -1 ? a.L(3) : NA_D;
			bt = d == 1 ? a.H(3) : d == -1 ? a.H(1) : NA_D;
			t = a.T(2);
			atr = a.atr;
		};
		const bool rEv = cRng && !naT(S.aRng.T(in.rngSw + 1));
		const bool wEv = in.wick && wkOk && cWick;

		// chart swings (internal liquidity)
		const double pLo = PivotAt(i, in.sw, false);
		const double pHi = PivotAt(i, in.sw, true);
		if (!naD(pLo))
		{
			S.plP.push_back(pLo);
			S.plT.push_back(S.tms[i - in.sw]);
			if ((int)S.plP.size() > PIV_CAP) { S.plP.pop_front(); S.plT.pop_front(); }
		}
		if (!naD(pHi))
		{
			S.phP.push_back(pHi);
			S.phT.push_back(S.tms[i - in.sw]);
			if ((int)S.phP.size() > PIV_CAP) { S.phP.pop_front(); S.phT.pop_front(); }
		}

		// sessions (New York): asia 20:00-00:00, london 02:00-05:00, ny am 09:30-11:00, ny pm 13:30-16:00
		const int nyM = S.nyMin[i];
		sess(0, InSess(nyM, 20 * 60, 0));
		sess(1, InSess(nyM, 2 * 60, 5 * 60));
		sess(2, InSess(nyM, 9 * 60 + 30, 11 * 60));
		sess(3, InSess(nyM, 13 * 60 + 30, 16 * 60));

		// CISD reference: open of the first candle of each colour run
		const bool bearB = C < O;
		const bool bullB = C > O;
		if (bearB && !S.dnPrev) { S.dnTop = O; S.dnT = tm; }
		if (bullB && !S.upPrev) { S.upBot = O; S.upT = tm; }
		S.dnPrev = bearB;
		S.upPrev = bullB;

		if (rEv)
		{
			const double rPh = S.aRng.Pivot(in.rngSw, true);
			const double rPl = S.aRng.Pivot(in.rngSw, false);
			const int64_t rPt = S.aRng.T(in.rngSw + 1);
			const double rAtr = S.aRng.atr;
			if (!naD(rPh)) rPivot(1, rPh, rPt, rAtr);
			if (!naD(rPl)) rPivot(-1, rPl, rPt, rAtr);
		}
		{
			int d; double tp, bt, atr; int64_t t;
			if (in.g5 && tfSec <= 300 && c5) { gapOf(S.a5, d, tp, bt, t, atr); if (d != 0 && !naT(t)) regGap(d, tp, bt, t, atr, 300); }
			if (in.g15 && tfSec <= 900 && c15) { gapOf(S.a15, d, tp, bt, t, atr); if (d != 0 && !naT(t)) regGap(d, tp, bt, t, atr, 900); }
			if (in.g60 && tfSec <= 3600 && c60) { gapOf(S.a60, d, tp, bt, t, atr); if (d != 0 && !naT(t)) regGap(d, tp, bt, t, atr, 3600); }
			if (in.g240 && tfSec <= 14400 && c240) { gapOf(S.a240, d, tp, bt, t, atr); if (d != 0 && !naT(t)) regGap(d, tp, bt, t, atr, 14400); }
			if (in.gD && cD) { gapOf(S.aD, d, tp, bt, t, atr); if (d != 0 && !naT(t)) regGap(d, tp, bt, t, atr, 86400); }
		}
		if (wEv)
		{
			// Pine f_wk(iWickTol * mintick) on the wickless timeframe
			const Agg& a = S.aWick;
			const double tol = in.wickTol * tick;
			const double bh = (std::max)(a.O(1), a.C(1));
			const double bl = (std::min)(a.O(1), a.C(1));
			const bool real = a.C(1) != a.O(1);
			const bool noUp = real && a.H(1) - bh <= tol;
			const bool noDn = real && bl - a.L(1) <= tol;
			regWk(noUp ? a.H(1) : NA_D, noDn ? a.L(1) : NA_D, a.T(1));
		}
		{
			const RngP bu = S.rgs[0];
			const RngP be = S.rgs[1];
			if (bu && bu->alive) rngStep(bu);
			if (be && be->alive) rngStep(be);
		}
		gapStep();
		wkStep();
		double pL, pS;
		int64_t tL, tS;
		const bool hL = liq(1, pL, tL);
		const bool hS = liq(-1, pS, tS);
		if (hL) seed(1, pL, tL);
		if (hS) seed(-1, pS, tS);
		bool longSig = false, shortSig = false;
		for (Setup& s : S.setups)
		{
			if (s.st >= 2 && s.st <= 4)
			{
				const int r = step(s);
				if (r == 1) longSig = true;
				if (r == -1) shortSig = true;
			}
		}
		int guard = 0;
		while (S.setups.size() > 80 && guard < 100)
		{
			Setup q = S.setups.front();
			S.setups.pop_front();
			if (q.st >= 2 && q.st <= 4)
				S.setups.push_back(q);
			guard += 1;
		}

		// alertcondition(): newest closed bar only, never on history (manual looping:
		// the alert names its bar index)
		if (in.alerts && liveUpdate && i == lastClosed)
		{
			const std::string tf = TfLab(tfSec);
			if (longSig) sc.SetAlert(1, i, ("CISDOT+ long entry on " + std::string(sc.Symbol.GetChars()) + " " + tf).c_str());
			if (shortSig) sc.SetAlert(2, i, ("CISDOT- short entry on " + std::string(sc.Symbol.GetChars()) + " " + tf).c_str());
		}
	}

	// ---- HideStudy: calculation above keeps running, drawings removed once ----
	const int lineBase = 75000000 + 16 * 1000000 + sc.StudyGraphInstanceID * 10000;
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

	// ---- drawing pass (Pine: if barstate.islast, f_clear then redraw) ----
	const int last = sc.ArraySize - 1;
	const int64_t lastBarTime = S.tms[last];
	const double close = sc.Close[last];
	const int64_t cutT = lastBarTime - (int64_t)lbDays * DAY_MS;
	auto XT = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

	std::vector<DLine> lines;
	std::vector<DBox> boxes;
	std::vector<DLabel> labels;
	auto ln = [&](int64_t x1, double y1, int64_t x2, double y2, COLORREF c, int st, int w) {
		lines.push_back(DLine{ XT(x1), XT(x2), y1, y2, c, st, w });
	};
	auto lb = [&](int64_t x, double y, const std::string& txt, int style, COLORREF c, int size) {
		labels.push_back(DLabel{ XT(x), y, txt, c, style, size });
	};
	auto bx = [&](int64_t x1, double t, int64_t x2, double b, COLORREF bg, int transp) {
		boxes.push_back(DBox{ XT(x1), XT(x2), t, b, bg, transp });
	};
	auto hasSetup = [&](int rid) -> bool {
		for (const Setup& q : S.setups)
			if (q.rid == rid && q.st >= 2 && q.st <= 4)
				return true;
		return false;
	};

	if (mkOk)
	{
		const int64_t xr = lastBarTime + (int64_t)in.ext * tfMs;

		// ranges
		auto fibLine = [&](const Rng& r, int64_t x0, int64_t x1, double k, int st, const std::string& txt) {
			const double y = r.ext - k * (r.ext - r.base);
			ln(x0, y, x1, y, cFib, st, 1);
			if (in.labels)
				lb(x1, y, in.prices ? txt + " " + price(y) : txt, ST_LEFT, cFib, lSz);
		};
		for (int k = 0; k < 2; ++k)
		{
			const RngP& rp = S.rgs[k];
			if (!rp || !in.fib) continue;
			const Rng& r = *rp;
			const double span = std::fabs(r.ext - r.base);
			const double cd = r.dir == 1 ? PDiv(r.ext - close, span) : PDiv(close - r.ext, span);
			const bool nearR = r.alive && (cd >= 0.3 || hasSetup(r.id));
			const bool fullR = in.mode == 1 && (r.alive || (!naT(r.tEnd) && r.tEnd >= cutT));
			if (nearR || fullR)
			{
				const int64_t x0 = (std::min)(r.tExt, r.tBase);
				const int64_t x1 = r.alive ? xr : r.tEnd;
				if (x1 > x0)
				{
					if (in.band)
					{
						const double yA = r.ext - in.touch * (r.ext - r.base);
						const double yB = r.ext - in.deep * (r.ext - r.base);
						bx(x0, (std::max)(yA, yB), x1, (std::min)(yA, yB), cFib, in.bandTr);
					}
					fibLine(r, x0, x1, 0.0, 0, "0");
					fibLine(r, x0, x1, 1.0, 0, "1");
					fibLine(r, x0, x1, 0.5, 2, "0.5");
					fibLine(r, x0, x1, 0.618, 2, "0.618");
					fibLine(r, x0, x1, 0.705, 2, "0.705");
					fibLine(r, x0, x1, in.deep, 2, FmtNum(in.deep));
				}
			}
		}

		// gaps
		if (in.gapsOn)
		{
			int shown = 0;
			for (int k = (int)S.gaps.size() - 1; k >= 0; --k)
			{
				const Gap& g = S.gaps[k];
				const bool vis = shown < in.maxGapVis && g.t >= cutT && (g.alive || (in.mode == 1 && !naT(g.tEnd) && g.tEnd >= cutT));
				if (!vis) continue;
				shown += 1;
				const int64_t xe = g.alive ? xr : g.tEnd;
				if (xe > g.t)
				{
					bx(g.t, g.hi, xe, g.lo, cZone, g.alive ? in.zoneTr : (std::min)(in.zoneTr + 6, 100));
					ln(g.t, (g.hi + g.lo) / 2, xe, (g.hi + g.lo) / 2, cFib, 2, 1);
					if (in.labels)
						lb(g.t, (g.hi + g.lo) / 2, g.tf + (g.inv ? " IFVG" : " FVG"), ST_LEFT, cFib, lSz);
				}
			}
		}

		// wickless levels
		if (in.wkShow)
		{
			int nh = 0, nl = 0;
			for (int k = (int)S.wks.size() - 1; k >= 0; --k)
			{
				const Wk& w = S.wks[k];
				const bool side = w.kind == 1;
				const bool room = side ? nh < in.maxWkVis : nl < in.maxWkVis;
				const bool vis = room && w.t >= cutT && (!w.taken || (in.mode == 1 && w.tTaken >= cutT));
				if (!vis) continue;
				if (side) nh += 1;
				else nl += 1;
				const int64_t xe = w.taken ? w.tTaken : xr;
				if (xe > w.t)
				{
					ln(w.t, w.p, xe, w.p, cFib, 2, 1);
					if (in.labels)
						lb(w.t, w.p, "WKL " + w.tf, side ? ST_DOWN : ST_UP, cFib, lSz);
				}
			}
		}

		// setups
		auto drawSetup = [&](const Setup& s) {
			const int d = s.dir;
			const COLORREF dc = fc(d == 1 ? cLong : cShort);
			const bool done = s.st == 5;
			const bool bad = done && (s.res == 1 || s.res == 5 || s.res == 6);
			const COLORREF ec = bad ? GRAY : dc;
			const int64_t xe = s.st == 4 || s.st == 5 ? s.tFill + (int64_t)in.tail * tfMs : xr;
			const double rpc = std::fabs(s.entry - s.stop) * pv;
			const int nc = rpc > 0 ? (int)std::floor(in.risk / rpc) : 0;
			const double usd = nc * rpc;
			const int sty = d == 1 ? ST_UP : ST_DOWN;
			if (in.gapsOn && s.gapOk && !naT(s.gT))
			{
				bool live = false;
				for (const Gap& g : S.gaps)
					if (g.alive && g.t == s.gT && g.hi == s.gHi)
						live = true;
				if (!live && xe > s.gT)
				{
					bx(s.gT, s.gHi, xe, s.gLo, cZone, in.zoneTr);
					if (in.labels)
						lb(s.gT, (s.gHi + s.gLo) / 2, s.gTf + (s.gInv ? " IFVG" : " FVG"), ST_LEFT, cFib, lSz);
				}
			}
			if (in.sweep && !naT(s.swT))
			{
				ln(s.swT, s.swP, s.extT, s.swP, cRisk, 2, 1);
				if (in.labels)
					lb(s.swT, s.swP, "$$$", d == 1 ? ST_DOWN : ST_UP, cRisk, lSz);
			}
			if (s.st == 2)
			{
				if (in.pend)
				{
					if (!naD(s.cisd) && !naT(s.cisdT))
					{
						ln(s.cisdT, s.cisd, xr, s.cisd, cPend, in.pendSt, 1);
						if (in.labels)
							lb(xr, s.cisd, "CISD? " + price(s.cisd), ST_LEFT, cPend, lSz);
					}
					if (in.stage && in.labels)
						lb(s.extT, s.extP, "SWEEP", sty, cPend, lSz);
				}
			}
			else
			{
				if (in.cisdOn && !naD(s.cisd) && !naT(s.cisdT))
				{
					ln(s.cisdT, s.cisd, s.tPlan, s.cisd, cCisd, in.cisdSt, 1);
					if (in.labels)
						lb(s.tPlan, s.cisd, "CISD", ST_LEFT, cCisd, lSz);
				}
				if (s.st == 3 && in.pend)
				{
					const COLORREF pk = dc;   // Pine color.new(dc, pendT): no line alpha in Sierra
					ln(s.tPlan, s.entry, xr, s.entry, pk, in.pendSt, in.eW);
					if (in.labels)
						lb(xr, s.entry, "LIMIT " + price(s.entry), ST_LEFT, pk, eSz);
					if (in.plan)
					{
						const COLORREF pc = cRisk;   // Pine color.new(cRisk, 45)
						ln(s.tPlan, s.stop, xr, s.stop, pc, in.riskSt, in.riskW);
						ln(s.tPlan, s.tp1, xr, s.tp1, pc, in.riskSt, in.riskW);
						if (!naD(s.tp2))
							ln(s.tPlan, s.tp2, xr, s.tp2, pc, in.riskSt, in.riskW);
						if (in.labels && in.xText)
						{
							lb(xr, s.stop, in.prices ? "SL " + price(s.stop) : std::string("SL"), ST_LEFT, pc, xSz);
							lb(xr, s.tp1, in.prices ? "TP1 " + s.n1 + " " + price(s.tp1) : "TP1 " + s.n1, ST_LEFT, pc, xSz);
							if (!naD(s.tp2))
								lb(xr, s.tp2, in.prices ? "TP2 " + s.n2 + " " + price(s.tp2) : "TP2 " + s.n2, ST_LEFT, pc, xSz);
						}
					}
				}
				if (s.st == 4 || s.st == 5)
				{
					ln(s.tPlan, s.entry, xe, s.entry, ec, 0, in.eW);
					if (in.labels)
					{
						const std::string tag = std::string(d == 1 ? "CISDOT+" : "CISDOT-") + (s.grade ? " \xE2\x97\x8F" : "")
							+ (in.size ? " " + std::to_string(nc) + " contracts = $" + FmtNum(std::round(usd), 0) : std::string())
							+ (done && in.resTxt ? " " + std::string(ResTxt(s.res)) : std::string());
						lb(xe, s.entry, tag, ST_LEFT, ec, eSz);
					}
					if (in.plan)
					{
						const COLORREF rc = cRisk;
						ln(s.tFill, s.stop, xe, s.stop, rc, in.riskSt, in.riskW);
						ln(s.tFill, s.tp1, xe, s.tp1, rc, in.riskSt, in.riskW);
						if (!naD(s.tp2))
							ln(s.tFill, s.tp2, xe, s.tp2, rc, in.riskSt, in.riskW);
						const COLORREF beC = in.clean ? BLACK : ORANGE;
						if (s.tp1Hit && in.be)
							ln(s.tFill, s.entry, xe, s.entry, beC, in.riskSt, in.riskW);
						if (in.labels && in.xText)
						{
							lb(xe, s.stop, in.prices ? "SL " + price(s.stop) : std::string("SL"), ST_LEFT, rc, xSz);
							lb(xe, s.tp1, in.prices ? "TP1 " + s.n1 + " " + price(s.tp1) : "TP1 " + s.n1, ST_LEFT, rc, xSz);
							if (!naD(s.tp2))
								lb(xe, s.tp2, in.prices ? "TP2 " + s.n2 + " " + price(s.tp2) : "TP2 " + s.n2, ST_LEFT, rc, xSz);
							if (s.tp1Hit && in.be)
								lb(xe, s.entry, "BE", ST_LEFT, beC, xSz);
						}
					}
				}
			}
		};
		int closed = 0;
		for (int k = (int)S.setups.size() - 1; k >= 0; --k)
		{
			const Setup& s = S.setups[k];
			const bool act = s.st >= 2 && s.st <= 4;
			const bool cl = s.st == 5 && closed < in.maxTradeVis && !(in.hideDone && (s.res == 1 || s.res == 5 || s.res == 6));
			if ((act || cl) && s.tArm >= cutT)
			{
				if (cl) closed += 1;
				drawSetup(s);
			}
		}
	}

	// ---- emit drawings (a pass over the Pine limit keeps its newest objects) ----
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
		t.BeginDateTime = l.x1;
		t.EndDateTime = l.x2;
		t.BeginValue = l.y1;
		t.EndValue = l.y2;
		t.Color = l.c;
		t.LineWidth = l.w;
		t.LineStyle = (SubgraphLineStyles)(l.st == 0 ? LINESTYLE_SOLID : l.st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
		++usedLines;
	}

	const int boxFirst = (std::max)(0, (int)boxes.size() - MAX_BOXES);
	int usedBoxes = 0;
	for (int k = boxFirst; k < (int)boxes.size(); ++k)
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
		t.BeginDateTime = b.x1;
		t.EndDateTime = b.x2;
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		// Pine border is fully transparent: no outline, the border takes the fill colour
		t.Color = b.fill;
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	}

	const int labFirst = (std::max)(0, (int)labels.size() - MAX_LABELS);
	int usedLabels = 0;
	for (int k = labFirst; k < (int)labels.size(); ++k)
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
		t.BeginDateTime = g.x;
		t.BeginValue = g.y;
		t.Text = g.text.c_str();
		t.Color = g.c;
		t.FontSize = g.size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		// Pine label_left: text right of the point; label_up: below it; label_down: above it.
		t.TextAlignment = g.style == ST_LEFT ? (DT_LEFT | DT_VCENTER) : g.style == ST_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (in.panel)
	{
		const Setup* ps = nullptr;
		int best = 0;
		for (const Setup& q : S.setups)
		{
			const int rank = q.st >= 2 && q.st <= 4 ? q.st : q.st == 5 ? 1 : 0;
			if (rank > 0 && rank >= best)
			{
				best = rank;
				ps = &q;
			}
		}
		int gapN = 0;
		for (const Gap& g : S.gaps)
			if (g.alive) gapN += 1;
		std::string stage = "WAIT";
		if (ps != nullptr)
		{
			stage = ps->st == 2 ? "ARMED" : ps->st == 3 ? "LIMIT" : ps->st == 4 ? "IN TRADE" : ResTxt(ps->res);
			stage += ps->dir == 1 ? " L" : " S";
		}
		if (!chartOk)
			stage = "CHART TOO HIGH";
		const std::string setTxt = ps == nullptr ? "-" : std::string(ps->dir == 1 ? "long " : "short ") + (ps->fibOk ? "fib " : "") + (ps->gapOk ? ps->gTf + (ps->gInv ? " IFVG" : " FVG") : std::string());
		const std::string cisdTxt = ps == nullptr ? "-" : price(ps->cisd);
		const std::string entTxt = ps == nullptr || naD(ps->entry) ? "-" : price(ps->entry);
		const std::string stpTxt = ps == nullptr || naD(ps->stop) ? "-" : price(ps->stop);
		const std::string drwTxt = ps == nullptr || naD(ps->tp1) ? "-" : ps->n1 + " " + FmtNum(std::fabs(ps->tp1 - ps->entry) / ps->risk, 1) + "R";
		auto rngTxt = [&](int k) -> std::string {
			const RngP& r = S.rgs[k];
			if (!r || !r->alive) return "-";
			const double span = std::fabs(r->ext - r->base);
			const double cd = r->dir == 1 ? PDiv(r->ext - close, span) : PDiv(close - r->ext, span);
			if (naD(cd)) return "NaN";
			char b[32];
			snprintf(b, sizeof(b), "%.2f", (std::max)(cd, 0.0));
			return b;
		};
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 11) key += ' ';
			return key + v + "\n";
		};
		std::string txt = row("NASDAQALE+", stage);
		txt += row("RANGE L/S", rngTxt(0) + " / " + rngTxt(1));
		if (in.compact)
		{
			txt += row("LAST", S.msg[1]);
			txt += row("BLOCK", S.msg[0]);
		}
		else
		{
			txt += row("GAPS", std::to_string(gapN) + " live");
			txt += row("SETUP", setTxt);
			txt += row("CISD", cisdTxt);
			txt += row("ENTRY", entTxt);
			txt += row("STOP", stpTxt);
			txt += row("DRAW", drwTxt);
			txt += row("LAST", S.msg[1]);
			txt += row("BLOCK", S.msg[0]);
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
		const bool right = in.panelPos == 0 || in.panelPos == 1;
		const bool top = in.panelPos == 0 || in.panelPos == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = pSz;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = in.panelBg ? 0 : 1;
		t.FontBackColor = panelBgColor;
		sc.UseTool(t);
		usedPanel = 1;
	}

	// ---- incremental deletion of slots no longer used ----
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		const int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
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
