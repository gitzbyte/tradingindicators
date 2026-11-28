#include "sierrachart.h"
SCDLLName("CVD Divergence+ z1.0")

/*
  CVD Divergence+  -  Sierra Chart ACSIL port, version z1.0

  Original: "CVD Divergence+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/cvd-divergence-plus/cvd-divergence-plus.pine in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - Bar delta, the running CVD and the reset period id are per-bar series
      kept in subgraph arrays, so the forming bar is recomputed on every
      update from the previous closed bar (Pine realtime rollback).
    - Divergence detection (the barstate.isconfirmed block) runs once per
      closed bar, in order, with a persistent list of divergences.
    - Lines and tags are rebuilt from that list on every update: price lines
      and tags in the price region (Pine force_overlay), CVD lines in this
      study's region.

  Differences from the Pine version (Sierra has no direct equivalent)
    - "Estimate delta from 1m bars" (Pine request.security_lower_tf): on a
      chart of 1 minute or less the chart bars are used, as in Pine. On a
      higher timeframe a study cannot read 1 minute bars of its own chart:
      open a 1 minute chart of the same symbol in the chartbook and enter its
      number in "1m chart number". Without it (0) the chart bar is used, like
      Pine where 1m history runs out. 1m bars are matched to a chart bar by
      time (from the bar's start to the next bar's start, at most one chart
      bar period on time-based charts).
    - Extra Sierra-only option "Delta source = Bid/ask volume": delta is
      sc.AskVolume - sc.BidVolume of the chart bar (real traded delta) instead
      of the Pine up/down-bar estimate. Default is the Pine estimate.
    - ta.pivothigh / ta.pivotlow: the centre bar must be strictly higher
      (lower) than every other bar of the window. Pine does not document its
      tie handling; this is an assumption the owner may want to check.
    - Faded lines and tags in "Full" view (Pine color.new(c, 65)) use a
      separate colour input; Sierra lines have no alpha. The bar delta
      column transparency (55) is not available either.
    - The Pine colour inputs "CVD line", "Delta up" and "Delta down" are the
      subgraph colours (CVD primary, Bar delta primary / secondary).
    - Reset "Session" uses Sierra's trading-day date (chart session times);
      "Week" uses Monday-based weeks of that date.
    - alertcondition -> sc.SetAlert (alerts 1 bearish, 2 bullish) on the bar
      that confirms a divergence, only for bars that close while the chart is
      live (not on history), when "Enable alerts" is on.
    - Panel (Pine table) -> one fixed-position monospace text drawing with a
      text colour input; cell backgrounds and tooltips are dropped. Label
      tooltips are dropped. The zero-width watermark is omitted.
    - Pine format.volume text is approximated with K / M / B suffixes and up to
      three decimals.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <limits>
#include <climits>

namespace cvdd_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

struct Div
{
	int b1, b2;
	double p1, c1, p2, c2;
	bool bear;
	bool hid;
	double lvl;
	bool dead;
	bool hasLp, hasLc, hasLb;
	std::string tag;
};

struct State
{
	std::deque<Div> divs;
	int lastDone = -1;
	double hP = NA_D, hC = NA_D; int hB = 0, hId = 0;
	double lP = NA_D, lC = NA_D; int lB = 0, lId = 0;
	std::string lastTag = "none";
	int lastBar = -1;
	void Reset()
	{
		divs.clear();
		lastDone = -1;
		hP = hC = lP = lC = NA_D;
		hB = hId = lB = lId = 0;
		lastTag = "none";
		lastBar = -1;
	}
};

// Pine format.volume (approximation)
static std::string FmtVol(double v)
{
	if (naD(v)) return "NaN";
	double a = std::fabs(v);
	const char* suf = "";
	double x = v;
	if (a >= 1e9) { x = v / 1e9; suf = "B"; }
	else if (a >= 1e6) { x = v / 1e6; suf = "M"; }
	else if (a >= 1e3) { x = v / 1e3; suf = "K"; }
	char buf[64];
	snprintf(buf, sizeof(buf), "%.3f", x);
	std::string s = buf;
	size_t dot = s.find('.');
	if (dot != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s + suf;
}

// Pine f_delta() on one bar
inline double DeltaOf(double o, double c, double v, double pc)
{
	return c > o ? v : c < o ? -v : c > pc ? v : c < pc ? -v : 0.0;
}

} // namespace cvdd_z10

enum SubgraphIndex { SG_DELTA = 0, SG_CVD, SG_ZERO, SG_COUNT };
static_assert(SG_COUNT <= SC_SUBGRAPHS_AVAILABLE, "too many subgraphs");
// spare arrays of SG_DELTA: 0 = raw bar delta, 1 = reset period id, 2 = 1m data used (1/0)
const int ARR_DELTA = 0, ARR_PID = 1, ARR_LTF = 2;

enum InputIndex
{
	IN_USE_LTF = 0, IN_LTF_CHART, IN_SOURCE, IN_RESET,
	IN_REG, IN_HID, IN_L, IN_R, IN_MAX_BARS, IN_MIN_TICKS, IN_MIN_D,
	IN_MODE, IN_MAX, IN_PRICE_LN, IN_PANE_LN, IN_TAGS, IN_NUMS, IN_BARS,
	IN_LINE_COL, IN_STY, IN_STY_H, IN_W, IN_TSZ, IN_FADE_COL,
	IN_INFO, IN_COMPACT, IN_INFO_POS, IN_PANEL_COLOR,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits are 500 lines / 500 labels; "Max visible" is at most 100 divergences
const int MAX_DIVS = 100;
const int MAX_LINES = 2 * MAX_DIVS;
const int MAX_LABELS = MAX_DIVS;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_PANEL = SLOT_LABELS + MAX_LABELS;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");

SCSFExport scsf_CVDDivergencePlus_z10(SCStudyInterfaceRef sc)
{
	using namespace cvdd_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedPanel = sc.GetPersistentInt(4);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "CVD Divergence+ z1.0";
		sc.StudyDescription = "Port of CVD Divergence+ (Pine v6) by arleay (@arleaynt). Cumulative volume delta with regular and hidden divergences.";
		sc.GraphRegion = 1;
		sc.AutoLoop = 0;
		sc.ValueFormat = 0;   // whole numbers (Pine format.volume)
		sc.DrawZeros = 0;

		sc.Subgraph[SG_DELTA].Name = "Bar delta";
		sc.Subgraph[SG_DELTA].DrawStyle = DRAWSTYLE_BAR;
		sc.Subgraph[SG_DELTA].PrimaryColor = RGB(0x78, 0x7B, 0x86);
		sc.Subgraph[SG_DELTA].SecondaryColor = RGB(0x36, 0x3A, 0x45);
		sc.Subgraph[SG_DELTA].SecondaryColorUsed = 1;
		sc.Subgraph[SG_DELTA].LineWidth = 3;
		sc.Subgraph[SG_DELTA].DrawZeros = 0;
		sc.Subgraph[SG_CVD].Name = "CVD";
		sc.Subgraph[SG_CVD].DrawStyle = DRAWSTYLE_LINE;
		sc.Subgraph[SG_CVD].PrimaryColor = RGB(0, 0, 0);
		sc.Subgraph[SG_CVD].LineWidth = 1;
		sc.Subgraph[SG_CVD].DrawZeros = 1;
		sc.Subgraph[SG_ZERO].Name = "Zero";
		sc.Subgraph[SG_ZERO].DrawStyle = DRAWSTYLE_LINE;
		sc.Subgraph[SG_ZERO].PrimaryColor = RGB(0x78, 0x7B, 0x86);
		sc.Subgraph[SG_ZERO].LineStyle = LINESTYLE_DOT;
		sc.Subgraph[SG_ZERO].LineWidth = 1;
		sc.Subgraph[SG_ZERO].DrawZeros = 1;

		sc.Input[IN_USE_LTF].Name = "01 Estimate delta from 1m bars";
		sc.Input[IN_USE_LTF].SetYesNo(1);
		sc.Input[IN_LTF_CHART].Name = "01 1m chart number for the estimate (0 = chart bars, Sierra only)";
		sc.Input[IN_LTF_CHART].SetInt(0); sc.Input[IN_LTF_CHART].SetIntLimits(0, 10000);
		sc.Input[IN_SOURCE].Name = "01 Delta source (Sierra only)";
		sc.Input[IN_SOURCE].SetCustomInputStrings("Pine estimate;Bid/ask volume");
		sc.Input[IN_SOURCE].SetCustomInputIndex(0);
		sc.Input[IN_RESET].Name = "01 Reset";
		sc.Input[IN_RESET].SetCustomInputStrings("Session;Week;None");
		sc.Input[IN_RESET].SetCustomInputIndex(0);

		sc.Input[IN_REG].Name = "02 Regular";
		sc.Input[IN_REG].SetYesNo(1);
		sc.Input[IN_HID].Name = "02 Hidden";
		sc.Input[IN_HID].SetYesNo(0);
		sc.Input[IN_L].Name = "02 Pivot bars left";
		sc.Input[IN_L].SetInt(5); sc.Input[IN_L].SetIntLimits(1, 50);
		sc.Input[IN_R].Name = "02 Pivot bars right";
		sc.Input[IN_R].SetInt(3); sc.Input[IN_R].SetIntLimits(1, 50);
		sc.Input[IN_MAX_BARS].Name = "02 Max bars between pivots";
		sc.Input[IN_MAX_BARS].SetInt(80); sc.Input[IN_MAX_BARS].SetIntLimits(5, 500);
		sc.Input[IN_MIN_TICKS].Name = "02 Min price difference (ticks)";
		sc.Input[IN_MIN_TICKS].SetInt(4); sc.Input[IN_MIN_TICKS].SetIntLimits(0, 1000000);
		sc.Input[IN_MIN_D].Name = "02 Min CVD difference (x average bar delta)";
		sc.Input[IN_MIN_D].SetFloat(1.0); sc.Input[IN_MIN_D].SetFloatLimits(0.0, 1000000.0);

		sc.Input[IN_MODE].Name = "03 View";
		sc.Input[IN_MODE].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_MAX].Name = "03 Max visible";
		sc.Input[IN_MAX].SetInt(12); sc.Input[IN_MAX].SetIntLimits(1, MAX_DIVS);
		sc.Input[IN_PRICE_LN].Name = "03 Lines on price";
		sc.Input[IN_PRICE_LN].SetYesNo(1);
		sc.Input[IN_PANE_LN].Name = "03 Lines on CVD";
		sc.Input[IN_PANE_LN].SetYesNo(1);
		sc.Input[IN_TAGS].Name = "03 Tags";
		sc.Input[IN_TAGS].SetYesNo(1);
		sc.Input[IN_NUMS].Name = "03 CVD change in tag";
		sc.Input[IN_NUMS].SetYesNo(0);
		sc.Input[IN_BARS].Name = "03 Bar delta columns";
		sc.Input[IN_BARS].SetYesNo(0);

		sc.Input[IN_LINE_COL].Name = "04 Lines and tags";
		sc.Input[IN_LINE_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_STY].Name = "04 Regular style";
		sc.Input[IN_STY].SetCustomInputStrings("Solid;Dashed;Dotted");
		sc.Input[IN_STY].SetCustomInputIndex(2);
		sc.Input[IN_STY_H].Name = "04 Hidden style";
		sc.Input[IN_STY_H].SetCustomInputStrings("Solid;Dashed;Dotted");
		sc.Input[IN_STY_H].SetCustomInputIndex(1);
		sc.Input[IN_W].Name = "04 Line width";
		sc.Input[IN_W].SetInt(1); sc.Input[IN_W].SetIntLimits(1, 4);
		sc.Input[IN_TSZ].Name = "04 Tag size";
		sc.Input[IN_TSZ].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_TSZ].SetCustomInputIndex(0);
		sc.Input[IN_FADE_COL].Name = "04 Faded lines and tags, Full view (Sierra only)";
		sc.Input[IN_FADE_COL].SetColor(RGB(0xA6, 0xA6, 0xA6));

		sc.Input[IN_INFO].Name = "05 Show panel";
		sc.Input[IN_INFO].SetYesNo(1);
		sc.Input[IN_COMPACT].Name = "05 Compact";
		sc.Input[IN_COMPACT].SetYesNo(0);
		sc.Input[IN_INFO_POS].Name = "05 Position";
		sc.Input[IN_INFO_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_INFO_POS].SetCustomInputIndex(0);
		sc.Input[IN_PANEL_COLOR].Name = "05 Panel text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0x13, 0x17, 0x22));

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
	const bool iUseLtf = sc.Input[IN_USE_LTF].GetYesNo() != 0;
	const int ltfChart = sc.Input[IN_LTF_CHART].GetInt();
	const bool bidAsk = (int)sc.Input[IN_SOURCE].GetIndex() == 1;
	const int iReset = (int)sc.Input[IN_RESET].GetIndex();   // 0 session, 1 week, 2 none
	const bool iReg = sc.Input[IN_REG].GetYesNo() != 0;
	const bool iHid = sc.Input[IN_HID].GetYesNo() != 0;
	const int iL = sc.Input[IN_L].GetInt();
	const int iR = sc.Input[IN_R].GetInt();
	const int iMaxBars = sc.Input[IN_MAX_BARS].GetInt();
	const int iMinTicks = sc.Input[IN_MIN_TICKS].GetInt();
	const double iMinD = sc.Input[IN_MIN_D].GetFloat();
	const bool full = (int)sc.Input[IN_MODE].GetIndex() == 1;
	const int iMax = sc.Input[IN_MAX].GetInt();
	const bool iPriceLn = sc.Input[IN_PRICE_LN].GetYesNo() != 0;
	const bool iPaneLn = sc.Input[IN_PANE_LN].GetYesNo() != 0;
	const bool iTags = sc.Input[IN_TAGS].GetYesNo() != 0;
	const bool iNums = sc.Input[IN_NUMS].GetYesNo() != 0;
	const bool iBars = sc.Input[IN_BARS].GetYesNo() != 0;
	const COLORREF cLine = sc.Input[IN_LINE_COL].GetColor();
	const int stIdx = (int)sc.Input[IN_STY].GetIndex();
	const int stIdxH = (int)sc.Input[IN_STY_H].GetIndex();
	const int iW = sc.Input[IN_W].GetInt();
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	const int tSz = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TSZ].GetIndex()))];
	const COLORREF cFade = sc.Input[IN_FADE_COL].GetColor();
	const bool iInfo = sc.Input[IN_INFO].GetYesNo() != 0;
	const bool iCompact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	const int iInfoPos = (int)sc.Input[IN_INFO_POS].GetIndex();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	SCSubgraphRef sgDelta = sc.Subgraph[SG_DELTA];
	SCSubgraphRef sgCvd = sc.Subgraph[SG_CVD];
	SCSubgraphRef sgZero = sc.Subgraph[SG_ZERO];
	SCFloatArrayRef aDelta = sgDelta.Arrays[ARR_DELTA];
	SCFloatArrayRef aPid = sgDelta.Arrays[ARR_PID];
	SCFloatArrayRef aLtf = sgDelta.Arrays[ARR_LTF];

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	// Pine: ltf = timeframe.in_seconds() > 60 ? "1" : timeframe.period
	const bool chartIs1m = sc.SecondsPerBar > 0 && sc.SecondsPerBar <= 60;
	SCGraphData mData;
	SCDateTimeArray mDT;
	int mSize = 0;
	if (!bidAsk && iUseLtf && !chartIs1m && ltfChart > 0 && ltfChart != sc.ChartNumber)
	{
		sc.GetChartBaseData(ltfChart, mData);
		sc.GetChartDateTimeArray(ltfChart, mDT);
		mSize = mDT.GetArraySize();
		if (mData[SC_LAST].GetArraySize() < mSize || mData[SC_OPEN].GetArraySize() < mSize || mData[SC_VOLUME].GetArraySize() < mSize)
			mSize = 0;
	}
	auto lowerBound = [&](const SCDateTime& t) -> int {
		int lo = 0, hi = mSize;
		while (lo < hi)
		{
			int mid = (lo + hi) / 2;
			if (mDT[mid] < t) lo = mid + 1; else hi = mid;
		}
		return lo;
	};

	// ---- per-bar series: delta, cvd, period id (forming bar recomputed each call) ----
	const int start = (std::max)(0, (std::min)(sc.UpdateStartIndex, S.lastDone + 1));
	for (int i = start; i <= last; ++i)
	{
		const double v = sc.Volume[i];
		const double pc = i > 0 ? sc.Close[i - 1] : sc.Close[i];
		const double chartD = DeltaOf(sc.Open[i], sc.Close[i], v, pc);
		double delta = chartD;
		bool ltfOk = false;
		if (bidAsk)
			delta = sc.AskVolume[i] - sc.BidVolume[i];
		else if (iUseLtf && chartIs1m)
			ltfOk = true;   // Pine: the lower timeframe is the chart itself
		else if (iUseLtf && mSize > 0)
		{
			const SCDateTime t0 = sc.BaseDateTimeIn[i];
			SCDateTime t1 = i < last ? sc.BaseDateTimeIn[i + 1] : SCDateTime(t0.GetAsDouble() + sc.SecondsPerBar / 86400.0);
			// time-based chart: the bar never covers more than its own period
			// (keeps 1m bars of a session gap out of the bar before the gap)
			if (sc.SecondsPerBar > 0 && i < last)
			{
				const SCDateTime tEnd(t0.GetAsDouble() + sc.SecondsPerBar / 86400.0);
				if (tEnd < t1) t1 = tEnd;
			}
			int j = lowerBound(t0);
			double sum = 0;
			int n = 0;
			for (; j < mSize && mDT[j] < t1; ++j)
			{
				const double mc = mData[SC_LAST][j];
				const double mpc = j > 0 ? mData[SC_LAST][j - 1] : mc;
				sum += DeltaOf(mData[SC_OPEN][j], mc, mData[SC_VOLUME][j], mpc);
				++n;
			}
			if (n > 0) { ltfOk = true; delta = sum; }
		}

		bool rst = false;
		if (i > 0)
		{
			const int td = sc.GetTradingDayDate(sc.BaseDateTimeIn[i]);
			const int tdp = sc.GetTradingDayDate(sc.BaseDateTimeIn[i - 1]);
			if (iReset == 0)
				rst = td != tdp;
			else if (iReset == 1)
			{
				const int w = td - ((SCDateTime((double)td).GetDayOfWeek() + 6) % 7);
				const int wp = tdp - ((SCDateTime((double)tdp).GetDayOfWeek() + 6) % 7);
				rst = w != wp;
			}
		}
		double cvd = i > 0 ? sgCvd[i - 1] : 0.0;
		double pid = i > 0 ? aPid[i - 1] : 0.0;
		if (rst) { cvd = 0.0; pid += 1; }
		cvd += delta;

		aDelta[i] = delta;
		aPid[i] = pid;
		aLtf[i] = ltfOk ? 1.0 : 0.0;
		sgCvd[i] = cvd;
		sgZero[i] = 0.0;
		sgDelta[i] = iBars ? delta : 0.0;
		sgDelta.DataColor[i] = delta >= 0 ? sgDelta.PrimaryColor : sgDelta.SecondaryColor;
	}

	// ---- closed-bar processing (Pine: if barstate.isconfirmed) ----
	auto pivot = [&](int c, bool hi) -> bool {
		if (c - iL < 0 || c + iR > last) return false;
		const double v = hi ? sc.High[c] : sc.Low[c];
		for (int j = c - iL; j <= c + iR; ++j)
		{
			if (j == c) continue;
			const double w = hi ? sc.High[j] : sc.Low[j];
			if (hi ? !(w < v) : !(w > v)) return false;
		}
		return true;
	};
	auto mk = [&](bool bear, bool hid, int b1, double p1, double c1, int b2, double p2, double c2) -> std::string {
		std::string nm = std::string(hid ? "hCVD" : "CVD") + (bear ? "-" : "+");
		std::string chg = FmtVol(c1) + " to " + FmtVol(c2);
		Div dv;
		dv.b1 = b1; dv.b2 = b2; dv.p1 = p1; dv.c1 = c1; dv.p2 = p2; dv.c2 = c2;
		dv.bear = bear; dv.hid = hid; dv.lvl = p2; dv.dead = false;
		dv.hasLp = iPriceLn; dv.hasLc = iPaneLn; dv.hasLb = iTags;
		dv.tag = nm + (iNums ? " " + chg : "");
		S.divs.push_back(dv);
		if ((int)S.divs.size() > iMax)
			S.divs.pop_front();
		return nm;
	};

	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		bool sigBear = false, sigBull = false;
		const double high = sc.High[i], low = sc.Low[i];

		for (int k = (int)S.divs.size() - 1; k >= 0; --k)
		{
			Div& dv = S.divs[k];
			if (!dv.dead && (dv.bear ? high > dv.lvl : low < dv.lvl))
			{
				dv.dead = true;
				if (!full)
					S.divs.erase(S.divs.begin() + k);
			}
		}

		// Pine ta.sma(math.abs(delta), 50), nz() -> 0 before 50 bars
		double avgAbs = 0.0;
		if (i >= 49)
		{
			double s = 0;
			for (int k = i - 49; k <= i; ++k) s += std::fabs(aDelta[k]);
			avgAbs = s / 50.0;
		}
		const int barP = i - iR;
		if (barP < 0)
			continue;
		const bool isPh = pivot(barP, true);
		const bool isPl = pivot(barP, false);
		const double cvdP = sgCvd[barP];
		const int pidP = (int)aPid[barP];

		if (isPh)
		{
			const double ph = sc.High[barP];
			if (!naD(S.hP))
			{
				const double dp = ph - S.hP;
				const double dc = cvdP - S.hC;
				const bool span = barP - S.hB <= iMaxBars && (iReset == 2 || pidP == S.hId);
				const bool big = std::fabs(dp) >= iMinTicks * sc.TickSize && std::fabs(dc) >= iMinD * avgAbs;
				if (span && big)
				{
					if (iReg && dp > 0 && dc < 0)
					{
						S.lastTag = mk(true, false, S.hB, S.hP, S.hC, barP, ph, cvdP);
						S.lastBar = i; sigBear = true;
					}
					else if (iHid && dp < 0 && dc > 0)
					{
						S.lastTag = mk(true, true, S.hB, S.hP, S.hC, barP, ph, cvdP);
						S.lastBar = i; sigBear = true;
					}
				}
			}
			S.hP = ph; S.hC = cvdP; S.hB = barP; S.hId = pidP;
		}
		if (isPl)
		{
			const double pl = sc.Low[barP];
			if (!naD(S.lP))
			{
				const double dp = pl - S.lP;
				const double dc = cvdP - S.lC;
				const bool span = barP - S.lB <= iMaxBars && (iReset == 2 || pidP == S.lId);
				const bool big = std::fabs(dp) >= iMinTicks * sc.TickSize && std::fabs(dc) >= iMinD * avgAbs;
				if (span && big)
				{
					if (iReg && dp < 0 && dc > 0)
					{
						S.lastTag = mk(false, false, S.lB, S.lP, S.lC, barP, pl, cvdP);
						S.lastBar = i; sigBull = true;
					}
					else if (iHid && dp > 0 && dc < 0)
					{
						S.lastTag = mk(false, true, S.lB, S.lP, S.lC, barP, pl, cvdP);
						S.lastBar = i; sigBull = true;
					}
				}
			}
			S.lP = pl; S.lC = cvdP; S.lB = barP; S.lId = pidP;
		}

		// alertcondition -> only for bars closing while live, not on history
		if (alertsOn && !sc.IsFullRecalculation && i == lastClosed)
		{
			if (sigBear) sc.SetAlert(1, i, SCString("Bearish CVD divergence confirmed"));
			if (sigBull) sc.SetAlert(2, i, SCString("Bullish CVD divergence confirmed"));
		}
	}

	// ---- HideStudy: calculation above keeps running, drawings removed once ----
	const int lineBase = 75000000 + 5 * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
		{
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		}
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedLabels = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	auto styleOf = [](int idx) -> int { return idx == 0 ? LINESTYLE_SOLID : idx == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };

	// ---- emit drawings ----
	int usedLines = 0, usedLabels = 0;
	auto addLine = [&](int region, int b1, double y1, int b2, double y2, COLORREF c, int st) {
		if (usedLines >= MAX_LINES) return;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_LINE;
		t.LineNumber = lineBase + SLOT_LINES + usedLines;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = region;
		t.BeginDateTime = sc.BaseDateTimeIn[b1];
		t.EndDateTime = sc.BaseDateTimeIn[b2];
		t.BeginValue = y1;
		t.EndValue = y2;
		t.Color = c;
		t.LineWidth = iW;
		t.LineStyle = (SubgraphLineStyles)(st);
		sc.UseTool(t);
		++usedLines;
	};
	for (const Div& dv : S.divs)
	{
		const COLORREF c = full && dv.dead ? cFade : cLine;
		const int st = styleOf(dv.hid ? stIdxH : stIdx);
		if (dv.hasLp) addLine(0, dv.b1, dv.p1, dv.b2, dv.p2, c, st);   // force_overlay: price region
		if (dv.hasLc) addLine(sc.GraphRegion, dv.b1, dv.c1, dv.b2, dv.c2, c, st);
		if (dv.hasLb && usedLabels < MAX_LABELS)
		{
			s_UseTool t;
			t.Clear();
			t.ChartNumber = sc.ChartNumber;
			t.DrawingType = DRAWING_TEXT;
			t.LineNumber = lineBase + SLOT_LABELS + usedLabels;
			t.AddMethod = UTAM_ADD_OR_ADJUST;
			t.AddAsUserDrawnDrawing = 0;
			t.Region = 0;
			t.BeginDateTime = sc.BaseDateTimeIn[dv.b2];
			t.BeginValue = dv.p2;
			t.Text = dv.tag.c_str();
			t.Color = c;
			t.FontSize = tSz;
			t.FontFace = "Consolas";
			t.TransparentLabelBackground = 1;
			// Pine label_down (bearish): text above the point; label_up: below it
			t.TextAlignment = dv.bear ? (DT_CENTER | DT_BOTTOM) : (DT_CENTER | DT_TOP);
			sc.UseTool(t);
			++usedLabels;
		}
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (iInfo)
	{
		const std::string DOT = " \xC2\xB7 ";   // " · "
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 6) key += ' ';
			return key + v + "\n";
		};
		const double cvdNow = sgCvd[last];
		const double deltaNow = aDelta[last];
		std::string txt = "CVD Divergence+\n";
		txt += row("CVD", FmtVol(cvdNow));
		txt += row("Last", S.lastTag + (S.lastBar < 0 ? std::string("") : DOT + std::to_string(last - S.lastBar) + " bars"));
		if (!iCompact)
		{
			txt += row("Bar", FmtVol(deltaNow));
			std::string data = sc.Volume[last] == 0 && cvdNow == 0 ? "no volume" : bidAsk ? "bid/ask volume" : aLtf[last] != 0 ? "1m bars" : "chart bars";
			txt += row("Data", data);
		}
		txt += "free" + DOT + "@arleaynt on X";

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = iInfoPos == 0 || iInfoPos == 1;
		const bool top = iInfoPos == 0 || iInfoPos == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = tSz;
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
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedPanel = usedPanel;
}
