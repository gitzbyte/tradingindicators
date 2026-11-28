#include "sierrachart.h"
SCDLLName("SSMT+ z1.0")

/*
  SSMT+  -  Sierra Chart ACSIL port, version z1.0

  Original: "SSMT+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/ssmt/ssmt.pine in this repository.
  License:  No license notice in the original; credit to arleay (@arleaynt).

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - Five cycles (Micro 22.5m, 90m, Daily 6h quarters, Weekly, Monthly) are keyed
      exactly like the Pine script (New York clock, trading day, 18:00 open, the
      17:00-18:00 pause). Each cycle keeps its own and the pair's high / low and
      those of the previous cycle (Pine rollCycle / updateCycle).
    - checkSSMT: when only one of the two symbols has taken the previous cycle's
      high (low), a line from the previous extreme to the current one plus a label
      is drawn; the mark follows the new extreme, and is removed (side dead for the
      cycle) when the divergence disappears. New marks only on closed bars.
    - Closed bars are processed once and committed. The forming bar is evaluated
      on a copy of the state on every update (Pine evaluates the realtime bar and
      rolls it back), so marks can move or disappear on the forming bar.
    - Labels at the same bar and price are merged into one "SSMT [..]" text,
      ordered Micro, 90m, D, W, M (Pine mergeLabels).

  Differences from the Pine version
    - Sierra cannot request another symbol from a study. The pair comes from
      another chart in the same chartbook ("Comparison chart number"), with the
      same bar period, aligned by time (containing bar, so a missing pair bar
      repeats the previous one, like gaps_off). The Pine "Auto" pairing is
      replaced by the choice of chart; 0 = no pair (no SSMT, boxes still drawn,
      like Pine without a pair). Recalculate after the comparison chart loaded.
    - time_tradingday is Sierra's trading-day date (chart session settings);
      TradingView uses the exchange session. Weekly / monthly keys follow it.
    - Tooltips (the SSMT detail text) do not exist in Sierra and are not drawn.
    - The cycle boxes are rectangle drawings with a fully transparent fill and a
      dotted outline (Pine box with a transparent background).
    - Alerts: sc.SetAlert on the closed bar where Pine's alertcondition would be
      true (not on history), when "Enable alerts" is on.
    - The chart must be time based (Sierra SecondsPerBar > 0) or a historical
      daily-data chart.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace ssmt_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

struct Side
{
	bool on = false;
	bool dead = false;
	int id = 0;
	bool hasLn = false;   // Pine: not na(s.ln)
};

struct Cycle
{
	int rank = 0;
	bool keyNa = true;
	int64_t key = 0;
	double hi = NA_D, lo = NA_D;
	int hiBar = -1, loBar = -1;
	double prevHi = NA_D, prevLo = NA_D;
	int prevHiBar = -1, prevLoBar = -1;
	double pairHi = NA_D, pairLo = NA_D, prevPairHi = NA_D, prevPairLo = NA_D;
	Side up, dn;
	int bx = -1;          // box id, -1 = na
	int firedBar = -1;
	int firedDir = 0;
};

struct Mark { int id; int x1; double y1; int x2; double y2; int rank; std::string tag; int dir; };
struct Box { int id; int left; int right; double top; double bot; };

struct State
{
	Cycle micro, min90, daily, weekly, monthly;
	int seq = 0;
	int boxSeq = 0;
	std::deque<Mark> marks;
	std::deque<Box> boxes;

	void Reset()
	{
		micro = Cycle(); micro.rank = 0;
		min90 = Cycle(); min90.rank = 1;
		daily = Cycle(); daily.rank = 2;
		weekly = Cycle(); weekly.rank = 3;
		monthly = Cycle(); monthly.rank = 4;
		seq = 0; boxSeq = 0;
		marks.clear(); boxes.clear();
	}
};

struct BarInfo { int64_t ms; int nyMin; int tday; };

struct Cache
{
	std::vector<BarInfo> info;
	std::vector<double> pairH, pairL;
	int lastDone = -1;
	int lastAlertBar = -1;
	void Reset() { info.clear(); pairH.clear(); pairL.clear(); lastDone = -1; lastAlertBar = -1; }
};

struct Ctx
{
	bool hasPair;
	bool intraday;
	bool canMicro, can90, canDaily, canWeek;
	bool showMicro, show90, showDaily, showQ[4], showWeek, showMonth;
	bool boxDaily, box90m;
	int maxShown;
	int64_t lookbackMs;   // <= 0 means Max
	int64_t lastBarMs;
};

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}

struct Bar
{
	int i;
	double high, low, pairHigh, pairLow;
	bool inView;
	bool confirmed;
};

// Pine rollCycle()
static void RollCycle(State& S, Cycle& c, int64_t key, bool drawBox, const Bar& b)
{
	if (c.keyNa || key != c.key)
	{
		c.prevHi = c.hi; c.prevLo = c.lo;
		c.prevHiBar = c.hiBar; c.prevLoBar = c.loBar;
		c.prevPairHi = c.pairHi; c.prevPairLo = c.pairLo;
		c.hi = b.high; c.lo = b.low;
		c.hiBar = b.i; c.loBar = b.i;
		c.pairHi = b.pairHigh; c.pairLo = b.pairLow;
		c.key = key; c.keyNa = false;
		c.up.on = false; c.up.dead = false;
		c.dn.on = false; c.dn.dead = false;
		// Quirk kept: when the box is not created (out of view) c.bx keeps the old box.
		if (drawBox && b.inView)
		{
			S.boxSeq += 1;
			c.bx = S.boxSeq;
			S.boxes.push_back(Box{ c.bx, b.i, b.i, b.high, b.low });
			if (S.boxes.size() > 150)
				S.boxes.pop_front();
		}
	}
}

// Pine updateCycle()
static void UpdateCycle(State& S, Cycle& c, const Bar& b)
{
	if (b.high > c.hi) { c.hi = b.high; c.hiBar = b.i; }
	if (b.low < c.lo) { c.lo = b.low; c.loBar = b.i; }
	c.pairHi = naD(c.pairHi) ? b.pairHigh : (std::max)(c.pairHi, naD(b.pairHigh) ? c.pairHi : b.pairHigh);
	c.pairLo = naD(c.pairLo) ? b.pairLow : (std::min)(c.pairLo, naD(b.pairLow) ? c.pairLo : b.pairLow);
	if (c.bx >= 0)
	{
		for (Box& x : S.boxes)
			if (x.id == c.bx) { x.right = b.i; x.top = c.hi; x.bot = c.lo; }
	}
}

static int FindMark(const State& S, int id)
{
	for (int k = 0; k < (int)S.marks.size(); ++k)
		if (S.marks[k].id == id) return k;
	return -1;
}

// Pine checkSSMT()
static void CheckSSMT(State& S, Cycle& c, int dir, const char* tag, bool enabled, const Bar& b, const Ctx& x)
{
	const bool atHigh = dir == -1;
	Side& s = atHigh ? c.up : c.dn;
	const double prev = atHigh ? c.prevHi : c.prevLo;
	const double prevPair = atHigh ? c.prevPairHi : c.prevPairLo;
	if (enabled && x.hasPair && !naD(prev) && !naD(prevPair) && !s.dead)
	{
		const double ext = atHigh ? c.hi : c.lo;
		const int extBar = atHigh ? c.hiBar : c.loBar;
		const double pairExt = atHigh ? c.pairHi : c.pairLo;
		const bool chartTook = atHigh ? ext > prev : ext < prev;
		const bool pairTook = atHigh ? pairExt > prevPair : pairExt < prevPair;
		const bool diverged = chartTook != pairTook;
		if (s.on && !diverged)
		{
			// Pine removeMark()
			const int k = FindMark(S, s.id);
			if (k >= 0) S.marks.erase(S.marks.begin() + k);
			s.on = false;
			s.dead = true;
		}
		if (s.on && diverged && s.hasLn)
		{
			const int k = FindMark(S, s.id);   // line / label already deleted by the cap: no effect
			if (k >= 0) { S.marks[k].x2 = extBar; S.marks[k].y2 = ext; }
		}
		if (!s.on && diverged && b.confirmed)
		{
			S.seq += 1;
			s.id = S.seq;
			s.hasLn = false;
			if (b.inView)
			{
				const int prevBar = atHigh ? c.prevHiBar : c.prevLoBar;
				S.marks.push_back(Mark{ s.id, prevBar, prev, extBar, ext, c.rank, tag, dir });
				s.hasLn = true;
				if ((int)S.marks.size() > x.maxShown)
					S.marks.pop_front();
			}
			s.on = true;
			c.firedBar = b.i;
			c.firedDir = dir;
		}
	}
}

// One Pine bar of the script.
static void Step(State& S, const Cache& K, int i, bool confirmed, double high, double low, const Ctx& x)
{
	const BarInfo& bi = K.info[i];
	Bar b;
	b.i = i; b.high = high; b.low = low;
	b.pairHigh = K.pairH[i]; b.pairLow = K.pairL[i];
	b.inView = x.lookbackMs <= 0 || bi.ms >= x.lastBarMs - x.lookbackMs;
	b.confirmed = confirmed;

	const int minuteOfDay = bi.nyMin;
	const int sinceOpen = (minuteOfDay - 1080 + 1440) % 1440;
	const int quarter = sinceOpen / 360;
	const bool paused = x.intraday && minuteOfDay >= 1020 && minuteOfDay < 1080;
	const int64_t td = bi.tday;   // trading day number (Pine time_tradingday, only compared)
	const int64_t microKey = td * 64 + (sinceOpen * 2) / 45;
	const int64_t key90 = td * 16 + sinceOpen / 90;
	const int64_t dailyKey = td * 4 + quarter;
	const int64_t epochDay = td - 25569;
	const int64_t weekKey = (epochDay + 3) / 7;
	const SCDateTime tdDate((double)bi.tday);
	const int64_t monthKey = (int64_t)tdDate.GetYear() * 12 + tdDate.GetMonth();

	const bool dailyQuarterOn = x.showQ[quarter < 0 ? 0 : quarter > 3 ? 3 : quarter];

	if (!paused)
	{
		if (x.canMicro)
		{
			RollCycle(S, S.micro, microKey, false, b);
			UpdateCycle(S, S.micro, b);
			CheckSSMT(S, S.micro, -1, "Micro", x.showMicro, b, x);
			CheckSSMT(S, S.micro, 1, "Micro", x.showMicro, b, x);
		}
		if (x.can90)
		{
			RollCycle(S, S.min90, key90, x.box90m, b);
			UpdateCycle(S, S.min90, b);
			CheckSSMT(S, S.min90, -1, "90m", x.show90, b, x);
			CheckSSMT(S, S.min90, 1, "90m", x.show90, b, x);
		}
		if (x.canDaily)
		{
			RollCycle(S, S.daily, dailyKey, x.boxDaily, b);
			UpdateCycle(S, S.daily, b);
			CheckSSMT(S, S.daily, -1, "D", x.showDaily && dailyQuarterOn, b, x);
			CheckSSMT(S, S.daily, 1, "D", x.showDaily && dailyQuarterOn, b, x);
		}
		if (x.canWeek)
		{
			RollCycle(S, S.weekly, weekKey, false, b);
			UpdateCycle(S, S.weekly, b);
			RollCycle(S, S.monthly, monthKey, false, b);
			UpdateCycle(S, S.monthly, b);
			CheckSSMT(S, S.weekly, -1, "W", x.showWeek, b, x);
			CheckSSMT(S, S.weekly, 1, "W", x.showWeek, b, x);
			CheckSSMT(S, S.monthly, -1, "M", x.showMonth, b, x);
			CheckSSMT(S, S.monthly, 1, "M", x.showMonth, b, x);
		}
	}
}

} // namespace ssmt_z10

enum InputIndex
{
	IN_PAIR_CHART = 0,
	IN_MICRO, IN_90, IN_DAILY, IN_Q1, IN_Q2, IN_Q3, IN_Q4, IN_WEEK, IN_MONTH,
	IN_COLOR, IN_STYLE, IN_MAX_SHOWN, IN_LOOKBACK, IN_LABEL_SIZE,
	IN_BOX_DAILY, IN_BOX_90,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

const int MAX_MARKS = 100;   // "Max visible" maximum
const int MAX_BOXES = 150;   // Pine keeps 150 boxes
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_MARKS;
const int SLOT_BOXES = SLOT_LABELS + MAX_MARKS;
const int SLOT_TOTAL = SLOT_BOXES + MAX_BOXES;
static_assert(SLOT_TOTAL < 10000, "slots");

SCSFExport scsf_SSMTPlus_z10(SCStudyInterfaceRef sc)
{
	using namespace ssmt_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	void*& r_State = sc.GetPersistentPointer(1);
	void*& r_Cache = sc.GetPersistentPointer(2);

	if (sc.SetDefaults)
	{
		sc.GraphName = "SSMT+ z1.0";
		sc.StudyDescription = "Port of SSMT+ (Pine v6) by arleay (@arleaynt). Sequential SMT of the Micro, 90m, daily quarter, weekly and monthly cycles against a correlated symbol from another chart.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_PAIR_CHART].Name = "01 Comparison chart number (pair, 0 = none)";
		sc.Input[IN_PAIR_CHART].SetInt(0); sc.Input[IN_PAIR_CHART].SetIntLimits(0, 1000);

		sc.Input[IN_MICRO].Name = "02 Micro (22.5m)";
		sc.Input[IN_MICRO].SetYesNo(0);
		sc.Input[IN_90].Name = "02 90-Minute";
		sc.Input[IN_90].SetYesNo(1);
		sc.Input[IN_DAILY].Name = "02 Daily";
		sc.Input[IN_DAILY].SetYesNo(1);
		sc.Input[IN_Q1].Name = "02 Q1";
		sc.Input[IN_Q1].SetYesNo(1);
		sc.Input[IN_Q2].Name = "02 Q2";
		sc.Input[IN_Q2].SetYesNo(1);
		sc.Input[IN_Q3].Name = "02 Q3";
		sc.Input[IN_Q3].SetYesNo(1);
		sc.Input[IN_Q4].Name = "02 Q4";
		sc.Input[IN_Q4].SetYesNo(1);
		sc.Input[IN_WEEK].Name = "02 Weekly";
		sc.Input[IN_WEEK].SetYesNo(1);
		sc.Input[IN_MONTH].Name = "02 Monthly";
		sc.Input[IN_MONTH].SetYesNo(1);

		sc.Input[IN_COLOR].Name = "03 Color";
		sc.Input[IN_COLOR].SetColor(RGB(0, 0, 0));
		sc.Input[IN_STYLE].Name = "03 Line style";
		sc.Input[IN_STYLE].SetCustomInputStrings("Solid;Dashed;Dotted");
		sc.Input[IN_STYLE].SetCustomInputIndex(2);
		sc.Input[IN_MAX_SHOWN].Name = "03 Max visible";
		sc.Input[IN_MAX_SHOWN].SetInt(20); sc.Input[IN_MAX_SHOWN].SetIntLimits(1, MAX_MARKS);
		sc.Input[IN_LOOKBACK].Name = "03 Lookback period";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(1);
		sc.Input[IN_LABEL_SIZE].Name = "03 Label size";
		sc.Input[IN_LABEL_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_LABEL_SIZE].SetCustomInputIndex(1);

		sc.Input[IN_BOX_DAILY].Name = "04 Daily quarter boxes";
		sc.Input[IN_BOX_DAILY].SetYesNo(0);
		sc.Input[IN_BOX_90].Name = "04 90m boxes";
		sc.Input[IN_BOX_90].SetYesNo(0);

		sc.Input[IN_ALERTS].Name = "05 Enable alerts (Sierra only)";
		sc.Input[IN_ALERTS].SetYesNo(0);
		return;
	}

	if (sc.LastCallToFunction)
	{
		if (r_State != nullptr) { delete static_cast<State*>(r_State); r_State = nullptr; }
		if (r_Cache != nullptr) { delete static_cast<Cache*>(r_Cache); r_Cache = nullptr; }
		return;
	}

	// ---- inputs ----
	const int pairChart = sc.Input[IN_PAIR_CHART].GetInt();
	const COLORREF lineCol = sc.Input[IN_COLOR].GetColor();
	const int styleIdx = (int)sc.Input[IN_STYLE].GetIndex();
	const int lineStyle = styleIdx == 0 ? LINESTYLE_SOLID : styleIdx == 1 ? LINESTYLE_DASH : LINESTYLE_DOT;
	const int lookIdx = (int)sc.Input[IN_LOOKBACK].GetIndex();
	static const int FONT_SIZES[] = { 7, 9, 11, 14 };
	const int fontSize = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_LABEL_SIZE].GetIndex()))];
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	// Pine timeframe.in_seconds(). Historical daily data charts: days per bar, or a
	// week or longer for weekly / monthly bars (so only the weekly and monthly cycles
	// run on a daily chart, and none on longer bars, as in Pine).
	int tfSec = sc.SecondsPerBar > 0 ? sc.SecondsPerBar : 60;
	if (sc.ChartDataType == DAILY_DATA)
	{
		n_ACSIL::s_BarPeriod bp;
		sc.GetBarPeriodParameters(bp);
		tfSec = bp.HistoricalChartBarPeriodType == HISTORICAL_CHART_PERIOD_DAYS ? 86400 * (std::max)(1, bp.HistoricalChartDaysPerBar) : 7 * 86400;
	}

	SCGraphData pairData;
	SCDateTimeArray pairDT;
	int pairSize = 0;
	if (pairChart > 0)
	{
		sc.GetChartBaseData(pairChart, pairData);
		sc.GetChartDateTimeArray(pairChart, pairDT);
		pairSize = (std::min)(pairData[SC_HIGH].GetArraySize(), pairDT.GetArraySize());
	}

	Ctx x;
	x.hasPair = pairChart > 0 && pairSize > 0;
	x.intraday = tfSec < 86400;
	x.canMicro = x.intraday && tfSec <= 300;
	x.can90 = x.intraday && tfSec <= 900 && 5400 % tfSec == 0;
	x.canDaily = x.intraday && tfSec <= 3600 && 21600 % tfSec == 0;
	x.canWeek = tfSec <= 86400;
	x.showMicro = sc.Input[IN_MICRO].GetYesNo() != 0;
	x.show90 = sc.Input[IN_90].GetYesNo() != 0;
	x.showDaily = sc.Input[IN_DAILY].GetYesNo() != 0;
	x.showQ[0] = sc.Input[IN_Q1].GetYesNo() != 0;
	x.showQ[1] = sc.Input[IN_Q2].GetYesNo() != 0;
	x.showQ[2] = sc.Input[IN_Q3].GetYesNo() != 0;
	x.showQ[3] = sc.Input[IN_Q4].GetYesNo() != 0;
	x.showWeek = sc.Input[IN_WEEK].GetYesNo() != 0;
	x.showMonth = sc.Input[IN_MONTH].GetYesNo() != 0;
	x.boxDaily = sc.Input[IN_BOX_DAILY].GetYesNo() != 0;
	x.box90m = sc.Input[IN_BOX_90].GetYesNo() != 0;
	x.maxShown = sc.Input[IN_MAX_SHOWN].GetInt();
	x.lookbackMs = lookIdx == 0 ? 86400000LL : lookIdx == 1 ? 7LL * 86400000 : lookIdx == 2 ? 31LL * 86400000 : 0;

	if (r_State == nullptr) r_State = new State();
	if (r_Cache == nullptr) r_Cache = new Cache();
	State& S = *static_cast<State*>(r_State);
	Cache& K = *static_cast<Cache*>(r_Cache);

	if (sc.UpdateStartIndex == 0)
	{
		S.Reset();
		K.Reset();
	}

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	// ---- per-bar caches ----
	if ((int)K.info.size() > sc.ArraySize) { K.info.resize(sc.ArraySize); K.pairH.resize(sc.ArraySize); K.pairL.resize(sc.ArraySize); }
	auto pairAt = [&](int i, double& h, double& l) {
		h = NA_D; l = NA_D;
		if (!x.hasPair) return;
		const int j = sc.GetContainingIndexForDateTimeIndex(pairChart, i);
		if (j < 0 || j >= pairSize) return;
		if (pairDT[j] > sc.BaseDateTimeIn[i]) return;
		h = pairData[SC_HIGH][j];
		l = pairData[SC_LOW][j];
	};
	const int cachedBefore = (int)K.info.size();
	for (int i = cachedBefore; i <= last; ++i)
	{
		const SCDateTime dt = sc.BaseDateTimeIn[i];
		BarInfo bi;
		bi.ms = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));
		const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_NEW_YORK);
		bi.nyMin = ny.GetHour() * 60 + ny.GetMinute();
		bi.tday = sc.GetTradingDayDate(dt);
		K.info.push_back(bi);
		double h, l; pairAt(i, h, l);
		K.pairH.push_back(h); K.pairL.push_back(l);
	}
	{
		double h, l; pairAt(last, h, l);
		K.pairH[last] = h; K.pairL[last] = l;
	}
	x.lastBarMs = K.info[last].ms;

	// ---- closed bars, committed once ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = K.lastDone + 1; i <= lastClosed; ++i)
	{
		K.lastDone = i;
		// a bar cached on an earlier call was the forming bar then: take its final pair high / low
		if (i < cachedBefore)
			pairAt(i, K.pairH[i], K.pairL[i]);
		Step(S, K, i, true, sc.High[i], sc.Low[i], x);
		if (alertsOn && i == lastClosed && !sc.IsFullRecalculation && i != K.lastAlertBar)
		{
			K.lastAlertBar = i;
			const Cycle* cyc[5] = { &S.micro, &S.min90, &S.daily, &S.weekly, &S.monthly };
			const char* nm[5] = { "Micro", "90m", "Daily", "Weekly", "Monthly" };
			for (int q = 0; q < 5; ++q)
			{
				if (cyc[q]->firedBar == i)
				{
					char msg[96];
					snprintf(msg, sizeof(msg), "SSMT+: %s %s SSMT", cyc[q]->firedDir == -1 ? "bearish" : "bullish", nm[q]);
					sc.SetAlert(1, i, msg);
				}
			}
		}
	}

	// ---- forming bar on a copy (no new marks: Pine needs barstate.isconfirmed) ----
	State T = S;
	if (last > lastClosed)
		Step(T, K, last, false, sc.High[last], sc.Low[last], x);

	// ---- HideStudy ----
	const int lineBase = 75000000 + 31 * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedLabels = r_UsedBoxes = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	auto barDT = [&](int idx) -> SCDateTime { return sc.BaseDateTimeIn[(std::max)(0, (std::min)(last, idx))]; };

	int usedLines = 0, usedLabels = 0, usedBoxes = 0;
	const int n = (int)T.marks.size();
	for (int k = 0; k < n && k < MAX_MARKS; ++k)
	{
		const Mark& m = T.marks[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_LINE;
		t.LineNumber = lineBase + SLOT_LINES + usedLines;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = barDT(m.x1);
		t.EndDateTime = barDT(m.x2);
		t.BeginValue = m.y1;
		t.EndValue = m.y2;
		t.Color = lineCol;
		t.LineWidth = 1;
		t.LineStyle = (SubgraphLineStyles)(lineStyle);
		sc.UseTool(t);
		++usedLines;

		// Pine mergeLabels(): first label at the same bar and price carries all tags
		bool first = true;
		for (int j = 0; j < k; ++j)
			if (T.marks[j].x2 == m.x2 && T.marks[j].y2 == m.y2) first = false;
		if (!first)
			continue;
		std::string names;
		for (int r = 0; r <= 4; ++r)
			for (int q = 0; q < n; ++q)
				if (T.marks[q].rank == r && T.marks[q].x2 == m.x2 && T.marks[q].y2 == m.y2)
					names += (names.empty() ? "" : " | ") + T.marks[q].tag;
		const std::string text = "SSMT [" + names + "]";
		s_UseTool g;
		g.Clear();
		g.ChartNumber = sc.ChartNumber;
		g.DrawingType = DRAWING_TEXT;
		g.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		g.AddMethod = UTAM_ADD_OR_ADJUST;
		g.AddAsUserDrawnDrawing = 0;
		g.Region = sc.GraphRegion;
		g.BeginDateTime = barDT(m.x2);
		g.BeginValue = m.y2;
		g.Text = text.c_str();
		g.Color = lineCol;
		g.FontSize = fontSize;
		g.FontFace = "Consolas";
		g.TransparentLabelBackground = 1;
		g.TextAlignment = m.dir == -1 ? (DT_CENTER | DT_BOTTOM) : (DT_CENTER | DT_TOP);
		sc.UseTool(g);
		++usedLabels;
	}

	for (int k = 0; k < (int)T.boxes.size() && k < MAX_BOXES; ++k)
	{
		const Box& b = T.boxes[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = barDT(b.left);
		t.EndDateTime = barDT(b.right);
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = lineCol;
		t.SecondaryColor = lineCol;
		t.TransparencyLevel = 100;   // Pine bgcolor fully transparent
		t.LineWidth = 1;
		t.LineStyle = LINESTYLE_DOT;
		sc.UseTool(t);
		++usedBoxes;
	}

	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		const int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_MARKS);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_MARKS);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
}
