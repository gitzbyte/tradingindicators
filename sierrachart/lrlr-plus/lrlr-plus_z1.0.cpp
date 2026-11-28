#include "sierrachart.h"
SCDLLName("LRLR+ z1.0")

/*
  LRLR+  -  Sierra Chart ACSIL port, version z1.0

  Original: "LRLR" (listed as LRLR+) Pine Script v6 indicator by arleay
            (X: @arleaynt).
  Source:   pinescript/lrlr-plus/lrlr-plus.pine in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - Everything runs once per closed bar, in order, like the Pine
      barstate.isconfirmed block: swing push, f_lrStep (run / expiry),
      f_detect for highs and lows, removal of finished lines, f_trimLines and
      f_vis. Times are UTC milliseconds like Pine `time`, so the time-based
      line equation f_val() and the day limit behave the same.
    - Each line keeps the geometry Pine gave it at line.new() (including the
      ATR float offset of that bar) and the visibility f_vis() last gave it;
      the drawings are rebuilt from that on every update.

  Differences from the Pine version (Sierra has no direct equivalent)
    - ta.pivothigh / ta.pivotlow: the centre bar must be strictly higher
      (lower) than every other bar of the window. Pine does not document its
      tie handling; this is an assumption the owner may want to check.
    - Lines hidden by "Show only" (Pine colour 100% transparent) are not
      drawn. Quirk kept: a line that is run while hidden stays hidden when
      "Show lines already broken" is on, as in Pine.
    - The bar length (Pine timeframe.in_seconds) is sc.SecondsPerBar, so the
      chart must be time-based.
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

namespace lrlr_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

struct Lr
{
	int dir = 0;
	int64_t tA = 0;
	double pA = 0;
	int64_t tB = 0;
	double pB = 0;
	int64_t tL = 0;
	int touches = 0;
	int state = 0;
	int64_t ranT = 0;
	// the Pine line object
	int64_t x1 = 0, x2 = 0;
	double y1 = 0, y2 = 0;
	bool vis = true;
};

struct State
{
	std::deque<Lr> lrs;
	std::deque<double> hiP, loP;
	std::deque<int64_t> hiT, loT;
	int dropped = 0, ran = 0;
	int lastDone = -1;
	double prevClose = NA_D, atr = NA_D, trSum = 0;
	int trCount = 0;
	void Reset()
	{
		lrs.clear(); hiP.clear(); loP.clear(); hiT.clear(); loT.clear();
		dropped = ran = 0;
		lastDone = -1;
		prevClose = NA_D; atr = NA_D; trSum = 0; trCount = 0;
	}
};

struct Inputs
{
	int piv, minTouch; double touch, maxSlope; int lines, days, side, ext, maxVis;
	double flt; bool showRun; int showN;
};

inline double FVal(double pA, int64_t tA, double pB, int64_t tB, int64_t t)
{
	return pA + (pB - pA) * (double)(t - tA) / (double)(tB - tA);
}

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

static void Push(std::deque<double>& pr, std::deque<int64_t>& tm, double p, int64_t t)
{
	pr.push_back(p);
	tm.push_back(t);
	if (pr.size() > 24)
	{
		pr.pop_front();
		tm.pop_front();
	}
}

// Pine f_mk(): the line object of a level
static void MakeLine(Lr& L, const Inputs& in, int chartSec, double atrV)
{
	const int64_t tEnd = L.tL + (int64_t)in.ext * chartSec * 1000;
	const double pEnd = FVal(L.pA, L.tA, L.pB, L.tB, tEnd);
	const double off = (L.dir > 0 ? 1 : -1) * in.flt * (naD(atrV) ? 0.0 : atrV);
	L.x1 = L.tA; L.y1 = L.pA + off;
	L.x2 = tEnd; L.y2 = pEnd + off;
	L.vis = true;   // line.new(color = iLineC)
}

// Pine f_detect()
static int Detect(State& S, int dir, const std::deque<double>& pr, const std::deque<int64_t>& tm, const Inputs& in, int chartSec, double atrV)
{
	const int n = (int)pr.size();
	const double tolT = in.touch * atrV;
	int bestA = -1, bestB = -1, bestC = 0;
	int64_t bestL = 0;
	for (int a = 0; a < n - 1; ++a)
	{
		for (int b = a + 1; b < n; ++b)
		{
			const double bars = (double)(tm[b] - tm[a]) / (chartSec * 1000.0);
			const double ang = std::fabs(pr[b] - pr[a]) / bars / atrV * 10;
			if (ang <= in.maxSlope)
			{
				int c = 0;
				int64_t last = 0;
				bool bad = false;
				for (int k = a; k < n; ++k)
				{
					const double v = FVal(pr[a], tm[a], pr[b], tm[b], tm[k]);
					const double dv = pr[k] - v;
					if (dir > 0 ? dv > tolT : dv < -tolT)
					{
						bad = true;
						break;
					}
					if (std::fabs(dv) <= tolT)
					{
						c += 1;
						last = tm[k];
					}
				}
				if (!bad && (c > bestC || (c == bestC && last > bestL)))
				{
					bestC = c; bestA = a; bestB = b; bestL = last;
				}
			}
		}
	}
	if (bestA >= 0 && bestC >= in.minTouch)
	{
		int idx = -1;
		for (int i = 0; i < (int)S.lrs.size(); ++i)
		{
			const Lr& e = S.lrs[i];
			if (e.dir == dir && e.tA == tm[bestA] && e.state == 0)
				idx = i;
		}
		if (idx >= 0)
		{
			Lr& e2 = S.lrs[idx];
			e2.tB = tm[bestB];
			e2.pB = pr[bestB];
			e2.tL = bestL;
			e2.touches = bestC;
			MakeLine(e2, in, chartSec, atrV);
		}
		else
		{
			Lr L;
			L.dir = dir; L.tA = tm[bestA]; L.pA = pr[bestA]; L.tB = tm[bestB]; L.pB = pr[bestB];
			L.tL = bestL; L.touches = bestC;
			MakeLine(L, in, chartSec, atrV);
			S.lrs.push_back(L);
			int cnt = 0, first = -1;
			for (int j = 0; j < (int)S.lrs.size(); ++j)
			{
				const Lr& q = S.lrs[j];
				if (q.dir == dir && q.state == 0)
				{
					cnt += 1;
					if (first < 0) first = j;
				}
			}
			if (cnt > in.lines && first >= 0)
			{
				S.lrs.erase(S.lrs.begin() + first);
				S.dropped += 1;
			}
		}
	}
	return bestC;
}

} // namespace lrlr_z10

enum InputIndex
{
	IN_PIV = 0, IN_MIN_TOUCH, IN_TOUCH, IN_MAX_SLOPE, IN_LINES, IN_DAYS, IN_SIDE, IN_EXT, IN_MAX_VIS,
	IN_LINE_COL, IN_WIDTH, IN_STYLE, IN_FLOAT, IN_SHOW_RUN, IN_SHOW_N,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine max_lines_count = 500; at most 2 x 6 live lines + 40 run lines exist
const int MAX_LINES = 100;
const int SLOT_LINES = 0;
const int SLOT_TOTAL = SLOT_LINES + MAX_LINES;
static_assert(SLOT_TOTAL < 10000, "slot range");

SCSFExport scsf_LRLRPlus_z10(SCStudyInterfaceRef sc)
{
	using namespace lrlr_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "LRLR+ z1.0";
		sc.StudyDescription = "Port of LRLR (Pine v6) by arleay (@arleaynt). Lines through three or more swing highs or lows, removed once price closes through them.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_PIV].Name = "01 Swing strength (bars)";
		sc.Input[IN_PIV].SetInt(3); sc.Input[IN_PIV].SetIntLimits(2, 15);
		sc.Input[IN_MIN_TOUCH].Name = "01 Min touches";
		sc.Input[IN_MIN_TOUCH].SetInt(3); sc.Input[IN_MIN_TOUCH].SetIntLimits(3, 9);
		sc.Input[IN_TOUCH].Name = "01 Touch distance (ATR)";
		sc.Input[IN_TOUCH].SetFloat(0.15); sc.Input[IN_TOUCH].SetFloatLimits(0.02, 1000.0);
		sc.Input[IN_MAX_SLOPE].Name = "01 Max slope (ATR per 10 bars)";
		sc.Input[IN_MAX_SLOPE].SetFloat(1.5); sc.Input[IN_MAX_SLOPE].SetFloatLimits(0.1, 1000.0);
		sc.Input[IN_LINES].Name = "01 Max live lines per side";
		sc.Input[IN_LINES].SetInt(2); sc.Input[IN_LINES].SetIntLimits(1, 6);
		sc.Input[IN_DAYS].Name = "01 Line lasts (days)";
		sc.Input[IN_DAYS].SetInt(5); sc.Input[IN_DAYS].SetIntLimits(1, 30);
		sc.Input[IN_SIDE].Name = "01 Show";
		sc.Input[IN_SIDE].SetCustomInputStrings("Both;Highs;Lows");
		sc.Input[IN_SIDE].SetCustomInputIndex(0);
		sc.Input[IN_EXT].Name = "01 Extend past last touch (bars)";
		sc.Input[IN_EXT].SetInt(8); sc.Input[IN_EXT].SetIntLimits(0, 30);
		sc.Input[IN_MAX_VIS].Name = "01 Max run lines kept";
		sc.Input[IN_MAX_VIS].SetInt(8); sc.Input[IN_MAX_VIS].SetIntLimits(1, 40);
		sc.Input[IN_LINE_COL].Name = "01 Line color";
		sc.Input[IN_LINE_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_WIDTH].Name = "01 Line width";
		sc.Input[IN_WIDTH].SetInt(1); sc.Input[IN_WIDTH].SetIntLimits(1, 4);
		sc.Input[IN_STYLE].Name = "01 Line style";
		sc.Input[IN_STYLE].SetCustomInputStrings("Solid;Dashed;Dotted");
		sc.Input[IN_STYLE].SetCustomInputIndex(0);
		sc.Input[IN_FLOAT].Name = "01 Float off the wicks (ATR)";
		sc.Input[IN_FLOAT].SetFloat(0.3); sc.Input[IN_FLOAT].SetFloatLimits(0.0, 1000.0);
		sc.Input[IN_SHOW_RUN].Name = "01 Show lines already broken";
		sc.Input[IN_SHOW_RUN].SetYesNo(0);
		sc.Input[IN_SHOW_N].Name = "01 Show only";
		sc.Input[IN_SHOW_N].SetCustomInputStrings("1;2;3;4;All");
		sc.Input[IN_SHOW_N].SetCustomInputIndex(4);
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
	in.piv = sc.Input[IN_PIV].GetInt();
	in.minTouch = sc.Input[IN_MIN_TOUCH].GetInt();
	in.touch = sc.Input[IN_TOUCH].GetFloat();
	in.maxSlope = sc.Input[IN_MAX_SLOPE].GetFloat();
	in.lines = sc.Input[IN_LINES].GetInt();
	in.days = sc.Input[IN_DAYS].GetInt();
	in.side = (int)sc.Input[IN_SIDE].GetIndex();   // 0 both, 1 highs, 2 lows
	in.ext = sc.Input[IN_EXT].GetInt();
	in.maxVis = sc.Input[IN_MAX_VIS].GetInt();
	in.flt = sc.Input[IN_FLOAT].GetFloat();
	in.showRun = sc.Input[IN_SHOW_RUN].GetYesNo() != 0;
	const int showIdx = (int)sc.Input[IN_SHOW_N].GetIndex();
	in.showN = showIdx >= 4 ? 1000 : (std::max)(0, showIdx) + 1;
	const COLORREF lineC = sc.Input[IN_LINE_COL].GetColor();
	const int width = sc.Input[IN_WIDTH].GetInt();
	const int styleIdx = (int)sc.Input[IN_STYLE].GetIndex();
	const int lineStyle = styleIdx == 1 ? LINESTYLE_DASH : styleIdx == 2 ? LINESTYLE_DOT : LINESTYLE_SOLID;
	const int chartSec = sc.SecondsPerBar;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	// strict pivot over [c - n, c + n]
	auto pivot = [&](int c, int n, bool hi) -> bool {
		if (c - n < 0) return false;
		const double v = hi ? sc.High[c] : sc.Low[c];
		for (int j = c - n; j <= c + n; ++j)
		{
			if (j == c) continue;
			const double w = hi ? sc.High[j] : sc.Low[j];
			if (hi ? !(w < v) : !(w > v)) return false;
		}
		return true;
	};

	// ---- closed-bar processing (Pine: if barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double H = sc.High[i], L = sc.Low[i], C = sc.Close[i];

		// ta.atr(14): RMA of true range, seeded with an SMA, computed on every bar
		{
			const double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
			S.prevClose = C;
			if (naD(S.atr))
			{
				S.trSum += tr;
				S.trCount += 1;
				if (S.trCount == 14) S.atr = S.trSum / 14.0;
			}
			else
				S.atr = (S.atr * 13.0 + tr) / 14.0;
		}
		const double atrV = S.atr;

		if (chartSec <= 0)
			continue;
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));
		const int c = i - in.piv;
		const bool isPH = c >= 0 && pivot(c, in.piv, true);
		const bool isPL = c >= 0 && pivot(c, in.piv, false);
		int64_t tPiv = 0;
		if (isPH || isPL)
			tPiv = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[c], TIMEZONE_UTC));

		if (isPH) Push(S.hiP, S.hiT, sc.High[c], tPiv);
		if (isPL) Push(S.loP, S.loT, sc.Low[c], tPiv);

		// Pine f_lrStep()
		for (Lr& Lv : S.lrs)
		{
			if (Lv.state != 0) continue;
			const double v = FVal(Lv.pA, Lv.tA, Lv.pB, Lv.tB, time);
			const bool ran = Lv.dir > 0 ? C > v : C < v;
			if (ran)
			{
				Lv.state = 1;
				Lv.ranT = time;
				S.ran += 1;
				if (!in.showRun) Lv.state = 2;
			}
			else if (time - Lv.tA > (int64_t)in.days * 86400000)
				Lv.state = 2;
		}

		if (isPH && in.side != 2) Detect(S, 1, S.hiP, S.hiT, in, chartSec, atrV);
		if (isPL && in.side != 1) Detect(S, -1, S.loP, S.loT, in, chartSec, atrV);

		for (int d2 = (int)S.lrs.size() - 1; d2 >= 0; --d2)
			if (S.lrs[d2].state == 2)
				S.lrs.erase(S.lrs.begin() + d2);

		// Pine f_trimLines(): oldest run line first
		int fin = 0;
		for (const Lr& q : S.lrs)
			if (q.state == 1) fin += 1;
		while (fin > in.maxVis)
		{
			int idx = -1;
			for (int j = 0; j < (int)S.lrs.size(); ++j)
				if (S.lrs[j].state == 1) { idx = j; break; }
			if (idx < 0) break;
			S.lrs.erase(S.lrs.begin() + idx);
			fin -= 1;
		}

		// Pine f_vis(): newest last touch first among live lines
		const int n = (int)S.lrs.size();
		std::vector<bool> picked(n, false);
		int shown = 0;
		while (shown < in.showN)
		{
			int best = -1;
			int64_t bt = 0;
			for (int k = 0; k < n; ++k)
			{
				const Lr& q = S.lrs[k];
				if (q.state == 0 && !picked[k] && (best < 0 || q.tL > bt))
				{
					best = k;
					bt = q.tL;
				}
			}
			if (best < 0) break;
			picked[best] = true;
			shown += 1;
		}
		for (int k = 0; k < n; ++k)
			if (S.lrs[k].state == 0)
				S.lrs[k].vis = picked[k];
	}

	// ---- HideStudy: calculation above keeps running, drawings removed once ----
	const int lineBase = 75000000 + 6 * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
		{
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		}
		r_PreviousHideState = 1;
		r_UsedLines = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	// ---- emit drawings ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	int usedLines = 0;
	for (const Lr& q : S.lrs)
	{
		if (!q.vis || usedLines >= MAX_LINES)
			continue;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_LINE;
		t.LineNumber = lineBase + SLOT_LINES + usedLines;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(q.x1);
		t.EndDateTime = toChart(q.x2);
		t.BeginValue = q.y1;
		t.EndValue = q.y2;
		t.Color = lineC;
		t.LineWidth = width;
		t.LineStyle = (SubgraphLineStyles)(lineStyle);
		sc.UseTool(t);
		++usedLines;
	}

	// ---- incremental deletion of slots no longer used ----
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	const int to = fullSweep ? MAX_LINES : (std::min)(r_UsedLines, MAX_LINES);
	for (int k = usedLines; k < to; ++k)
		sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + SLOT_LINES + k);
	r_UsedLines = usedLines;
}
