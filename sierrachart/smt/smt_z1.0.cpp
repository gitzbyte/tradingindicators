#include "sierrachart.h"
SCDLLName("SMT+ z1.0")

/*
  SMT+  -  Sierra Chart ACSIL port, version z1.0

  Original: "SMT" (listed as SMT+) Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/smt/smt.pine in this repository.
  License:  No license notice in the original; credit to arleay (@arleaynt).

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - Swings: ta.pivothigh / ta.pivotlow on the chart, then the pair's extreme in
      a +-1 bar window around the swing (Pine pairExtreme). A new swing is compared
      with the previous one of the same side (Pine newSwing): if only one of the
      two symbols broke the previous swing, an SMT line + label is added.
    - HTF layer: the chart bars are aggregated into higher-timeframe candles for
      the chart symbol and for the pair. On the first chart bar of a new HTF
      candle the pivot of the completed HTF candles is tested (Pine
      request.security with [1] and lookahead_on, gated by timeframe.change).
    - Closed bars are processed once and committed. The forming bar is evaluated
      on a copy of the state on every update (Pine evaluates the realtime bar and
      rolls it back), so a swing ending on the forming bar shows up tentatively.
    - Labels at the same price are merged into one "SMT [chart | HTF]" text, like
      Pine mergeLabels. At most "Max visible" SMTs are kept (oldest dropped).

  Differences from the Pine version
    - Sierra cannot request another symbol from a study. The pair comes from
      another chart in the same chartbook ("Comparison chart number"), with the
      same bar period as this chart; its bars are aligned by time (containing
      bar, so a missing pair bar repeats the previous one, like gaps_off). The
      Pine "Auto" pairing (NQ-ES, MNQ-MES, YM-ES, MYM-MES) is therefore replaced by
      the choice of chart. 0 = no pair (the study draws nothing, like Pine with no
      pair). Recalculate the study after the comparison chart has loaded.
    - The pair's HTF candles are built from the pair values aligned to this
      chart's bars, not from the pair's own HTF bars.
    - HTF candles: intraday periods (minutes) are anchored at the chart session
      start time (TradingView anchors at the exchange session open); 1440 = one
      trading day (Sierra trading-day date), 10080 = Monday-based week. The first
      HTF candle on the chart is incomplete.
    - Pivot tie handling (assumption, owner may check): the center bar must be
      strictly higher (lower) than every other bar of the window.
    - Tooltips (the SMT detail text) do not exist in Sierra and are not drawn.
    - Alerts: sc.SetAlert on the closed bar where Pine's alertcondition would be
      true (not on the forming bar, not on history), when "Enable alerts" is on.
    - HTF timeframe is an input in minutes (Pine input.timeframe).
    - The chart must be time based (Sierra SecondsPerBar > 0).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace smt_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

struct Swing
{
	bool valid = false;   // false = Pine na
	double price = NA_D;
	double pairPrice = NA_D;
	int64_t time = 0;
	bool used = false;
};

struct Layer
{
	std::string tag;
	int rank = 0;
	int64_t maxGapMs = 0;
	Swing lastHigh, lastLow;
};

struct Mark { int64_t x1; double y1; int64_t x2; double y2; int dir; int rank; std::string tag; };

struct HtfBar { double h, l, ph, pl; int64_t t; int first, last; };

struct State
{
	Layer chart, htf;
	std::deque<Mark> marks;
	bool htfLive = false;
	int64_t htfKey = 0;
	HtfBar cur{};
	std::deque<HtfBar> bars;
	int64_t prevKey = 0;
	bool havePrevKey = false;

	void Reset(const std::string& chartTag, int64_t chartGap, const std::string& htfTag, int64_t htfGap)
	{
		chart = Layer(); chart.tag = chartTag; chart.rank = 0; chart.maxGapMs = chartGap;
		htf = Layer(); htf.tag = htfTag; htf.rank = 1; htf.maxGapMs = htfGap;
		marks.clear();
		htfLive = false; htfKey = 0; cur = HtfBar{}; bars.clear();
		prevKey = 0; havePrevKey = false;
	}
};

struct Cache
{
	std::vector<int64_t> tms;   // bar open time, UTC ms
	std::vector<double> pairH, pairL;
	int lastDone = -1;
	int lastAlertBar = -1;
	void Reset() { tms.clear(); pairH.clear(); pairL.clear(); lastDone = -1; lastAlertBar = -1; }
};

struct Ctx
{
	int swingLen;
	bool hasPair;
	bool htfActive;
	int htfMin;
	int htfLen;
	int searchBack;
	int maxShown;
	int64_t lookbackMs;   // <= 0 means Max
	int64_t lastBarMs;
};

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}
inline int64_t FloorDiv(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) --q; return q; }

// Higher-timeframe period id of chart bar i (see header: anchoring).
static int64_t PeriodKey(SCStudyInterfaceRef sc, int i, int tfMin)
{
	const SCDateTime dt = sc.BaseDateTimeIn[i];
	if (tfMin >= 1440 && tfMin % 1440 == 0)
	{
		const int day = sc.GetTradingDayDate(dt);
		if (tfMin % 10080 == 0)
		{
			const int dow = SCDateTime((double)day).GetDayOfWeek();   // 0 = Sunday
			const int monday = day - ((dow + 6) % 7);
			return FloorDiv(FloorDiv(monday - 2, 7), tfMin / 10080);
		}
		return FloorDiv(day, tfMin / 1440);
	}
	const int64_t secs = (int64_t)dt.GetDate() * 86400 + dt.GetTimeInSeconds() - (sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1);
	return FloorDiv(secs, (int64_t)tfMin * 60);
}

static std::string ChartTfName(int sec)
{
	if (sec < 3600) return std::to_string(sec / 60) + "m";
	if (sec < 86400) return std::to_string(sec / 3600) + "H";
	if (sec % 604800 == 0) return std::to_string(sec / 604800) + "W";
	return std::to_string(sec / 86400) + "D";
}

static std::string HtfName(int mins)
{
	const int sec = mins * 60;
	if (sec < 3600) return std::to_string(sec / 60) + "m";
	if (sec < 86400) return std::to_string(sec / 3600) + "H";
	if (mins == 1440) return "D";
	if (mins == 10080) return "W";
	if (mins % 10080 == 0) return std::to_string(mins / 10080) + "W";
	return std::to_string(mins / 1440) + "D";
}

// Pine newSwing()
static bool NewSwing(State& S, Layer& l, int dir, double price, double pairPrice, int64_t t, const Ctx& c)
{
	const bool atHigh = dir == -1;
	bool found = false;
	Swing current;
	current.valid = true; current.price = price; current.pairPrice = pairPrice; current.time = t; current.used = false;
	const Swing& previous = atHigh ? l.lastHigh : l.lastLow;
	if (previous.valid && !naD(pairPrice) && !naD(previous.pairPrice) && t - previous.time <= l.maxGapMs && !previous.used)
	{
		const bool chartBroke = atHigh ? price > previous.price : price < previous.price;
		const bool pairBroke = atHigh ? pairPrice > previous.pairPrice : pairPrice < previous.pairPrice;
		if (chartBroke != pairBroke)
		{
			found = true;
			current.used = true;
			if (c.lookbackMs <= 0 || t >= c.lastBarMs - c.lookbackMs)
			{
				// Pine drawSMT()
				S.marks.push_back(Mark{ previous.time, previous.price, current.time, current.price, dir, l.rank, l.tag });
				if ((int)S.marks.size() > c.maxShown)
					S.marks.pop_front();
			}
		}
	}
	if (atHigh) l.lastHigh = current;
	else l.lastLow = current;
	return found;
}

enum { F_BEAR = 1, F_BULL = 2, F_HTF_BEAR = 4, F_HTF_BULL = 8 };

// One Pine bar of the script.
static int Step(SCStudyInterfaceRef sc, State& S, const Cache& K, int i, const Ctx& c)
{
	int flags = 0;
	const int L = c.swingLen;

	// ---- HTF aggregation (chart symbol and aligned pair values) ----
	bool htfNewBar = false;
	if (c.htfActive)
	{
		const int64_t key = PeriodKey(sc, i, c.htfMin);
		htfNewBar = S.havePrevKey && key != S.prevKey;   // timeframe.change(htfFrame)
		S.prevKey = key; S.havePrevKey = true;
		const double H = sc.High[i], Lo = sc.Low[i];
		if (!S.htfLive || key != S.htfKey)
		{
			if (S.htfLive)
			{
				S.bars.push_back(S.cur);
				if (S.bars.size() > 60) S.bars.pop_front();
			}
			S.cur = HtfBar{ H, Lo, K.pairH[i], K.pairL[i], K.tms[i], i, i };
			S.htfKey = key; S.htfLive = true;
		}
		else
		{
			if (H > S.cur.h) S.cur.h = H;
			if (Lo < S.cur.l) S.cur.l = Lo;
			const double ph = K.pairH[i], pl = K.pairL[i];
			if (!naD(ph) && (naD(S.cur.ph) || ph > S.cur.ph)) S.cur.ph = ph;
			if (!naD(pl) && (naD(S.cur.pl) || pl < S.cur.pl)) S.cur.pl = pl;
			S.cur.last = i;
		}
	}

	// ---- chart swings ----
	if (c.hasPair && i >= 2 * L)
	{
		const int m = i - L;
		bool isHi = true, isLo = true;
		const double hv = sc.High[m], lv = sc.Low[m];
		for (int k = i - 2 * L; k <= i; ++k)
		{
			if (k == m) continue;
			if (!(hv > sc.High[k])) isHi = false;
			if (!(lv < sc.Low[k])) isLo = false;
		}
		const int64_t swingTime = K.tms[m];
		const int window = (std::min)(1, L);   // PAIR_WINDOW = 1
		// Pine pairExtreme(): pair[k] for k = swingLen - window .. swingLen + window
		auto pairExtreme = [&](bool atHigh) -> double {
			double e = NA_D;
			for (int k = L - window; k <= L + window; ++k)
			{
				const int idx = i - k;
				if (idx < 0) continue;
				const double v = atHigh ? K.pairH[idx] : K.pairL[idx];
				if (!naD(v))
					e = naD(e) ? v : atHigh ? (std::max)(e, v) : (std::min)(e, v);
			}
			return e;
		};
		if (isHi && NewSwing(S, S.chart, -1, hv, pairExtreme(true), swingTime, c)) flags |= F_BEAR;
		if (isLo && NewSwing(S, S.chart, 1, lv, pairExtreme(false), swingTime, c)) flags |= F_BULL;
	}

	// ---- HTF swings (completed HTF candles, tested on the first bar of a new one) ----
	if (htfNewBar)
	{
		const int n = (int)S.bars.size();
		const int len = c.htfLen;
		if (n >= 2 * len + 1)
		{
			const int m = n - 1 - len;
			bool isHi = true, isLo = true;
			for (int k = m - len; k <= m + len; ++k)
			{
				if (k == m) continue;
				if (!(S.bars[m].h > S.bars[k].h)) isHi = false;
				if (!(S.bars[m].l < S.bars[k].l)) isLo = false;
			}
			const int w = (std::min)(1, len);
			double pHi = NA_D, pLo = NA_D;   // ta.highest / ta.lowest of the pair, na values skipped
			for (int k = m - w; k <= m + w; ++k)
			{
				if (k < 0 || k >= n) continue;
				if (!naD(S.bars[k].ph) && (naD(pHi) || S.bars[k].ph > pHi)) pHi = S.bars[k].ph;
				if (!naD(S.bars[k].pl) && (naD(pLo) || S.bars[k].pl < pLo)) pLo = S.bars[k].pl;
			}
			const int64_t barOpen = S.bars[m].t;
			const int64_t htfMs = (int64_t)c.htfMin * 60000;
			// Pine wickTime(): newest chart bar inside that HTF candle with the extreme
			auto wickTime = [&](bool atHigh, double price) -> int64_t {
				for (int k = i; k >= 0 && k >= i - c.searchBack; --k)
				{
					const int64_t tk = K.tms[k];
					if (tk >= barOpen && tk < barOpen + htfMs && (atHigh ? sc.High[k] == price : sc.Low[k] == price))
						return tk;
				}
				return barOpen;
			};
			if (isHi && NewSwing(S, S.htf, -1, S.bars[m].h, pHi, wickTime(true, S.bars[m].h), c)) flags |= F_HTF_BEAR;
			if (isLo && NewSwing(S, S.htf, 1, S.bars[m].l, pLo, wickTime(false, S.bars[m].l), c)) flags |= F_HTF_BULL;
		}
	}
	return flags;
}

} // namespace smt_z10

enum InputIndex
{
	IN_PAIR_CHART = 0,
	IN_SENS, IN_CUSTOM_LEN,
	IN_HTF_ON, IN_HTF_MIN, IN_HTF_LEN,
	IN_COLOR, IN_STYLE, IN_MAX_SHOWN, IN_LOOKBACK, IN_LABEL_SIZE,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

const int MAX_MARKS = 200;   // "Max visible" maximum (Pine limits 500 lines / 500 labels)
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_MARKS;
const int SLOT_TOTAL = SLOT_LABELS + MAX_MARKS;
static_assert(SLOT_TOTAL < 10000, "slots");

SCSFExport scsf_SMTPlus_z10(SCStudyInterfaceRef sc)
{
	using namespace smt_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	void*& r_State = sc.GetPersistentPointer(1);
	void*& r_Cache = sc.GetPersistentPointer(2);

	if (sc.SetDefaults)
	{
		sc.GraphName = "SMT+ z1.0";
		sc.StudyDescription = "Port of SMT (Pine v6) by arleay (@arleaynt). Swing SMT divergence against a correlated symbol from another chart.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_PAIR_CHART].Name = "01 Comparison chart number (pair, 0 = none)";
		sc.Input[IN_PAIR_CHART].SetInt(0); sc.Input[IN_PAIR_CHART].SetIntLimits(0, 1000);

		sc.Input[IN_SENS].Name = "02 Sensitivity";
		sc.Input[IN_SENS].SetCustomInputStrings("Low;Medium;High;Custom");
		sc.Input[IN_SENS].SetCustomInputIndex(1);
		sc.Input[IN_CUSTOM_LEN].Name = "02 Custom swing length";
		sc.Input[IN_CUSTOM_LEN].SetInt(5); sc.Input[IN_CUSTOM_LEN].SetIntLimits(1, 50);

		sc.Input[IN_HTF_ON].Name = "03 HTF SMT show";
		sc.Input[IN_HTF_ON].SetYesNo(1);
		sc.Input[IN_HTF_MIN].Name = "03 HTF timeframe (min, 1440 = D, 10080 = W)";
		sc.Input[IN_HTF_MIN].SetInt(15); sc.Input[IN_HTF_MIN].SetIntLimits(1, 43200);
		sc.Input[IN_HTF_LEN].Name = "03 HTF swing length";
		sc.Input[IN_HTF_LEN].SetInt(3); sc.Input[IN_HTF_LEN].SetIntLimits(1, 20);

		sc.Input[IN_COLOR].Name = "04 Color";
		sc.Input[IN_COLOR].SetColor(RGB(0, 0, 0));
		sc.Input[IN_STYLE].Name = "04 Line style";
		sc.Input[IN_STYLE].SetCustomInputStrings("Solid;Dashed;Dotted");
		sc.Input[IN_STYLE].SetCustomInputIndex(2);
		sc.Input[IN_MAX_SHOWN].Name = "04 Max visible";
		sc.Input[IN_MAX_SHOWN].SetInt(20); sc.Input[IN_MAX_SHOWN].SetIntLimits(1, MAX_MARKS);
		sc.Input[IN_LOOKBACK].Name = "04 Lookback period";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(1);
		sc.Input[IN_LABEL_SIZE].Name = "04 Label size";
		sc.Input[IN_LABEL_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_LABEL_SIZE].SetCustomInputIndex(1);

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
	const int sensIdx = (int)sc.Input[IN_SENS].GetIndex();
	const int customLen = sc.Input[IN_CUSTOM_LEN].GetInt();
	const bool htfOn = sc.Input[IN_HTF_ON].GetYesNo() != 0;
	const int htfMin = sc.Input[IN_HTF_MIN].GetInt();
	const int htfLen = sc.Input[IN_HTF_LEN].GetInt();
	const COLORREF lineCol = sc.Input[IN_COLOR].GetColor();
	const int styleIdx = (int)sc.Input[IN_STYLE].GetIndex();
	const int lineStyle = styleIdx == 0 ? LINESTYLE_SOLID : styleIdx == 1 ? LINESTYLE_DASH : LINESTYLE_DOT;
	const int maxShown = sc.Input[IN_MAX_SHOWN].GetInt();
	const int lookIdx = (int)sc.Input[IN_LOOKBACK].GetIndex();
	static const int FONT_SIZES[] = { 7, 9, 11, 14 };
	const int fontSize = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_LABEL_SIZE].GetIndex()))];
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	const int chartSec = sc.SecondsPerBar > 0 ? sc.SecondsPerBar : 60;
	const int swingLen = sensIdx == 0 ? 15 : sensIdx == 2 ? 3 : sensIdx == 3 ? customLen : 8;

	// pair chart (Pine request.security on the pair symbol)
	SCGraphData pairData;
	SCDateTimeArray pairDT;
	int pairSize = 0;
	if (pairChart > 0)
	{
		sc.GetChartBaseData(pairChart, pairData);
		sc.GetChartDateTimeArray(pairChart, pairDT);
		pairSize = (std::min)(pairData[SC_HIGH].GetArraySize(), pairDT.GetArraySize());
	}
	const bool hasPair = pairChart > 0 && pairSize > 0;

	Ctx c;
	c.swingLen = swingLen;
	c.hasPair = hasPair;
	c.htfActive = htfOn && hasPair && htfMin * 60 > chartSec;
	c.htfMin = htfMin;
	c.htfLen = htfLen;
	c.searchBack = (std::min)((int)((int64_t)(htfLen + 2) * htfMin * 60 / chartSec), 4900);
	c.maxShown = maxShown;
	c.lookbackMs = lookIdx == 0 ? 86400000LL : lookIdx == 1 ? 7LL * 86400000 : lookIdx == 2 ? 31LL * 86400000 : 0;

	if (r_State == nullptr) r_State = new State();
	if (r_Cache == nullptr) r_Cache = new Cache();
	State& S = *static_cast<State*>(r_State);
	Cache& K = *static_cast<Cache*>(r_Cache);

	if (sc.UpdateStartIndex == 0)
	{
		S.Reset(ChartTfName(chartSec), 60LL * chartSec * 1000, HtfName(htfMin), 20LL * htfMin * 60 * 1000);
		K.Reset();
	}

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	// ---- per-bar caches: UTC time and aligned pair high / low ----
	if ((int)K.tms.size() > sc.ArraySize) { K.tms.resize(sc.ArraySize); K.pairH.resize(sc.ArraySize); K.pairL.resize(sc.ArraySize); }
	auto pairAt = [&](int i, double& h, double& l) {
		h = NA_D; l = NA_D;
		if (!hasPair) return;
		const int j = sc.GetContainingIndexForDateTimeIndex(pairChart, i);
		if (j < 0 || j >= pairSize) return;
		if (pairDT[j] > sc.BaseDateTimeIn[i]) return;
		h = pairData[SC_HIGH][j];
		l = pairData[SC_LOW][j];
	};
	// the pair values of cached bars not committed yet (the previous forming bar,
	// which may have closed since the last update) can still change: read again
	for (int i = (std::max)(0, K.lastDone + 1); i < (int)K.tms.size(); ++i)
	{
		double h, l; pairAt(i, h, l);
		K.pairH[i] = h; K.pairL[i] = l;
	}
	for (int i = (int)K.tms.size(); i <= last; ++i)
	{
		K.tms.push_back(UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC)));
		double h, l; pairAt(i, h, l);
		K.pairH.push_back(h); K.pairL.push_back(l);
	}
	c.lastBarMs = K.tms[last];

	// ---- closed bars, committed once ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = K.lastDone + 1; i <= lastClosed; ++i)
	{
		K.lastDone = i;
		const int flags = Step(sc, S, K, i, c);
		if (alertsOn && flags != 0 && i == lastClosed && !sc.IsFullRecalculation && i != K.lastAlertBar)
		{
			K.lastAlertBar = i;
			if (flags & F_BEAR) sc.SetAlert(1, i, "Bearish SMT vs the pair");
			if (flags & F_BULL) sc.SetAlert(1, i, "Bullish SMT vs the pair");
			if (flags & F_HTF_BEAR) sc.SetAlert(1, i, "Bearish HTF SMT vs the pair");
			if (flags & F_HTF_BULL) sc.SetAlert(1, i, "Bullish HTF SMT vs the pair");
		}
	}

	// ---- forming bar on a copy (Pine realtime bar, rolled back each tick) ----
	State T = S;
	if (last > lastClosed)
		Step(sc, T, K, last, c);

	// ---- HideStudy ----
	const int lineBase = 75000000 + 29 * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedLabels = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

	int usedLines = 0, usedLabels = 0;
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
		t.BeginDateTime = toChart(m.x1);
		t.EndDateTime = toChart(m.x2);
		t.BeginValue = m.y1;
		t.EndValue = m.y2;
		t.Color = lineCol;
		t.LineWidth = 1;
		t.LineStyle = (SubgraphLineStyles)(lineStyle);
		sc.UseTool(t);
		++usedLines;

		// Pine mergeLabels(): first label at a price carries every tag at that price
		// (chart layer first, then HTF); the others are emptied. Quirk kept: only the
		// price is compared, not the time.
		bool first = true;
		for (int j = 0; j < k; ++j)
			if (T.marks[j].y2 == m.y2) first = false;
		if (!first)
			continue;
		std::string names;
		for (int r = 0; r <= 1; ++r)
			for (int q = 0; q < n; ++q)
				if (T.marks[q].rank == r && T.marks[q].y2 == m.y2)
					names += (names.empty() ? "" : " | ") + T.marks[q].tag;
		const std::string text = "SMT [" + names + "]";
		s_UseTool g;
		g.Clear();
		g.ChartNumber = sc.ChartNumber;
		g.DrawingType = DRAWING_TEXT;
		g.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		g.AddMethod = UTAM_ADD_OR_ADJUST;
		g.AddAsUserDrawnDrawing = 0;
		g.Region = sc.GraphRegion;
		g.BeginDateTime = toChart(m.x2);
		g.BeginValue = m.y2;
		g.Text = text.c_str();
		g.Color = lineCol;
		g.FontSize = fontSize;
		g.FontFace = "Consolas";
		g.TransparentLabelBackground = 1;
		// label_style_down (high side): text above the point; label_up: below
		g.TextAlignment = m.dir == -1 ? (DT_CENTER | DT_BOTTOM) : (DT_CENTER | DT_TOP);
		sc.UseTool(g);
		++usedLabels;
	}

	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		const int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_MARKS);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_MARKS);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
}
