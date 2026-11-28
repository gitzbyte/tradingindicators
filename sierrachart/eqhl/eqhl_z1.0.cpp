#include "sierrachart.h"
SCDLLName("EQHL+ z1.0")

/*
  EQHL+  -  Sierra Chart ACSIL port, version z1.0

  Original: "EQHL+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/eqhl/eqhl.pine in this repository.
  License:  No license notice in the original; credit to arleay (@arleaynt).

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - f_events: two consecutive swing highs (lows) within the tolerance (ATR % or
      ticks) and the bar-spacing limits form an equal-high (low) pool. It runs on
      the chart bars and, for each enabled higher timeframe, on HTF candles built
      from the chart bars. An HTF pool is checked on the first chart bar of the
      next HTF candle (Pine request.security of f_closedEvents with [1] and
      lookahead_on, "changed" stamp) and kept only if that bar's high (low) is not
      beyond it.
    - Pools are swept (removed, or kept faded with "Keep swept levels") when a
      closed bar trades through them, merged with nearby pools (the higher
      timeframe wins), and capped per source and side (Pine f_add / f_trim).
    - Everything is updated on closed bars only (Pine barstate.isconfirmed);
      unswept levels are extended to the forming bar on every update (Pine
      barstate.islast block).

  Differences from the Pine version
    - HTF candles: intraday periods (minutes) are anchored at the chart session
      start time (TradingView anchors at the exchange session open); 1440 = one
      trading day (Sierra trading-day date), 10080 = Monday-based week. A candle's
      time is the time of its first chart bar. The first candle on the chart is
      incomplete.
    - Pivot tie handling (assumption, owner may check): the center bar must be
      strictly higher (lower) than every other bar of the window.
    - Swept levels: Pine fades them to 75% transparency. Sierra lines have no
      alpha, so the colour is blended 75% toward the chart background instead.
    - Pine runtime.error cases (maximum gap below minimum, HTF not above the
      chart timeframe) make the study draw nothing and write a message to the
      Sierra message log.
    - Alerts: sc.SetAlert on the closed bar where Pine's alertcondition would be
      true (not on history), when "Enable alerts" is on.
    - HTF timeframes are inputs in minutes (Pine input.timeframe).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace eqhl_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
const int64_t NA_T = INT64_MIN;
inline bool naD(double v) { return std::isnan(v); }
inline double MinNa(double a, double b) { return (naD(a) || naD(b)) ? NA_D : (a < b ? a : b); }

// Pine var state inside f_events (one per source)
struct EvState
{
	double previousHigh = NA_D, previousLow = NA_D;
	int64_t previousHighTime = NA_T, previousLowTime = NA_T;
	int64_t previousHighIndex = NA_T, previousLowIndex = NA_T;
};

struct Ev
{
	double eqHigh = NA_D; int64_t highStart = NA_T, highEnd = NA_T;
	double eqLow = NA_D; int64_t lowStart = NA_T, lowEnd = NA_T;
	double allowed = NA_D;
};

struct HBar { double h, l, c; int64_t t; double atr; };

struct Src
{
	bool live = false;
	int64_t key = 0;
	HBar cur{};
	std::deque<HBar> bars;
	int64_t count = 0;   // HTF bar_index of the last completed candle + 1
	double prevClose = NA_D, atr = NA_D, trSum = 0;
	int trN = 0;
	EvState ev;
};

struct Pool
{
	int side; int origin; double price; double tolerance;
	int64_t startTime; int64_t pivotTime;
	bool isSwept; int64_t stopTime;
};

struct Inp
{
	bool ticksMode; double atrPercent; int toleranceTicks; int minGap, maxGap;
	double mintick;
};

struct State
{
	std::deque<Pool> pools;
	Src src[5];   // [0] unused for aggregation, ev state of the chart source
	double prevClose = NA_D, atr = NA_D, trSum = 0;
	int trN = 0;
	int lastDone = -1;
	int lastAlertBar = -1;
	std::vector<int64_t> tms;
	std::vector<double> atrs;
	void Reset()
	{
		pools.clear();
		for (Src& s : src) s = Src();
		prevClose = NA_D; atr = NA_D; trSum = 0; trN = 0;
		lastDone = -1; lastAlertBar = -1;
		tms.clear(); atrs.clear();
	}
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

static int64_t PeriodKey(SCStudyInterfaceRef sc, int i, int tfMin)
{
	const SCDateTime dt = sc.BaseDateTimeIn[i];
	if (tfMin >= 1440 && tfMin % 1440 == 0)
	{
		const int day = sc.GetTradingDayDate(dt);
		if (tfMin % 10080 == 0)
		{
			const int dow = SCDateTime((double)day).GetDayOfWeek();
			const int monday = day - ((dow + 6) % 7);
			return FloorDiv(FloorDiv(monday - 2, 7), tfMin / 10080);
		}
		return FloorDiv(day, tfMin / 1440);
	}
	const int64_t secs = (int64_t)dt.GetDate() * 86400 + dt.GetTimeInSeconds() - (sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1);
	return FloorDiv(secs, (int64_t)tfMin * 60);
}

// Pine f_tfName for an HTF given in minutes
static std::string TfName(int mins)
{
	const double seconds = mins * 60.0;
	char buf[32];
	if (seconds < 3600) { snprintf(buf, sizeof(buf), "%.0fm", seconds / 60); return buf; }
	if (seconds < 86400)
	{
		snprintf(buf, sizeof(buf), "%.2f", seconds / 3600);   // format "#.##"
		std::string s = buf;
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
		return s + "H";
	}
	if (mins == 1440) return "D";
	if (mins == 10080) return "W";
	if (mins % 10080 == 0) return std::to_string(mins / 10080) + "W";
	if (mins % 1440 == 0) return std::to_string(mins / 1440) + "D";
	return std::to_string(mins);
}

// Pine f_events() on a series: positions 0..cur, cur = current bar; barIndex is
// Pine bar_index of the current bar of that series.
template <class FH, class FL, class FT, class FA>
static Ev Events(EvState& st, int strength, int cur, int64_t barIndex, FH hi, FL lo, FT tm, FA atrAt, const Inp& in)
{
	Ev e;
	if (cur < 0) return e;
	double ph = NA_D, pl = NA_D;
	if (cur >= 2 * strength)
	{
		const int m = cur - strength;
		bool isHi = true, isLo = true;
		for (int k = cur - 2 * strength; k <= cur; ++k)
		{
			if (k == m) continue;
			if (!(hi(m) > hi(k))) isHi = false;
			if (!(lo(m) < lo(k))) isLo = false;
		}
		if (isHi) ph = hi(m);
		if (isLo) pl = lo(m);
	}
	// allowed: math.max(mintick, na) is na in Pine
	double atrS = cur - strength >= 0 ? atrAt(cur - strength) : NA_D;
	e.allowed = in.ticksMode ? in.toleranceTicks * in.mintick : (naD(atrS) ? NA_D : (std::max)(in.mintick, atrS * in.atrPercent / 100.0));
	double recentHigh = NA_D, recentLow = NA_D;
	for (int k = (std::max)(0, cur - strength + 1); k <= cur; ++k)
	{
		if (naD(recentHigh) || hi(k) > recentHigh) recentHigh = hi(k);
		if (naD(recentLow) || lo(k) < recentLow) recentLow = lo(k);
	}
	if (cur - strength + 1 < 0) { recentHigh = NA_D; recentLow = NA_D; }
	if (!naD(ph))
	{
		const int64_t pivotIndex = barIndex - strength;
		const int64_t tPivot = tm(cur - strength);
		if (!naD(st.previousHigh))
		{
			const int64_t spacing = pivotIndex - st.previousHighIndex;
			const double outerHigh = (std::max)(ph, st.previousHigh);
			if (spacing >= in.minGap && spacing <= in.maxGap && std::fabs(ph - st.previousHigh) <= e.allowed && recentHigh <= outerHigh)
			{
				e.eqHigh = outerHigh;
				e.highStart = st.previousHighTime;
				e.highEnd = tPivot;
			}
		}
		st.previousHigh = ph;
		st.previousHighTime = tPivot;
		st.previousHighIndex = pivotIndex;
	}
	if (!naD(pl))
	{
		const int64_t pivotIndex = barIndex - strength;
		const int64_t tPivot = tm(cur - strength);
		if (!naD(st.previousLow))
		{
			const int64_t spacing = pivotIndex - st.previousLowIndex;
			const double outerLow = (std::min)(pl, st.previousLow);
			if (spacing >= in.minGap && spacing <= in.maxGap && std::fabs(pl - st.previousLow) <= e.allowed && recentLow >= outerLow)
			{
				e.eqLow = outerLow;
				e.lowStart = st.previousLowTime;
				e.lowEnd = tPivot;
			}
		}
		st.previousLow = pl;
		st.previousLowTime = tPivot;
		st.previousLowIndex = pivotIndex;
	}
	return e;
}

struct SrcCfg
{
	bool enabled; int tfMin; bool highs, lows; int strength; int cap;
	COLORREF highColor, lowColor; int style; int width; bool labels; int labelSize;
	int seconds;
};

struct AddCtx
{
	const SrcCfg* cfg;   // [5]
	int64_t cutoff;
	bool mergeNearby;
};

// Pine f_remove / f_trim / f_add
static void Trim(State& S, int origin, int side, int budget)
{
	int count = 0, oldest = -1, sweptIndex = -1;
	for (int i = 0; i < (int)S.pools.size(); ++i)
	{
		const Pool& p = S.pools[i];
		if (p.origin == origin && p.side == side)
		{
			count += 1;
			if (oldest < 0) oldest = i;
			if (p.isSwept && sweptIndex < 0) sweptIndex = i;
		}
	}
	if (count > budget)
		S.pools.erase(S.pools.begin() + (sweptIndex < 0 ? oldest : sweptIndex));
}

static void Add(State& S, int side, int origin, double price, int64_t firstTime, int64_t lastTime, double allowed, const AddCtx& a)
{
	bool suppressed = false;
	int match = -1;
	if (lastTime >= a.cutoff && a.mergeNearby && !S.pools.empty())
	{
		for (int i = (int)S.pools.size() - 1; i >= 0; --i)
		{
			const Pool& p = S.pools[i];
			if (!p.isSwept && p.side == side && std::fabs(p.price - price) <= MinNa(p.tolerance, allowed))
			{
				if (p.origin != origin)
				{
					const double incomingSeconds = a.cfg[origin].seconds;
					const double existingSeconds = a.cfg[p.origin].seconds;
					const bool incomingWins = incomingSeconds > existingSeconds || (incomingSeconds == existingSeconds && origin < p.origin);
					if (incomingWins)
						S.pools.erase(S.pools.begin() + i);
					else
						suppressed = true;
				}
			}
		}
	}
	if (lastTime >= a.cutoff && !suppressed && a.mergeNearby && !S.pools.empty())
	{
		for (int i = 0; i < (int)S.pools.size(); ++i)
		{
			const Pool& p = S.pools[i];
			if (!p.isSwept && p.side == side && p.origin == origin && std::fabs(p.price - price) <= MinNa(p.tolerance, allowed))
			{
				match = i;
				break;
			}
		}
	}
	if (!suppressed && lastTime >= a.cutoff)
	{
		Pool pool;
		if (match < 0)
			pool = Pool{ side, origin, price, allowed, firstTime, lastTime, false, NA_T };
		else
		{
			pool = S.pools[match];
			pool.startTime = (std::min)(pool.startTime, firstTime);
			pool.pivotTime = lastTime;
			pool.price = side == 1 ? (std::max)(pool.price, price) : (std::min)(pool.price, price);
			pool.tolerance = MinNa(pool.tolerance, allowed);
			S.pools.erase(S.pools.begin() + match);
		}
		S.pools.push_back(pool);
		Trim(S, origin, side, a.cfg[origin].cap);
	}
}

static COLORREF Fade(COLORREF c, COLORREF bg, int transp)
{
	const double a = 1.0 - transp / 100.0;
	auto mix = [&](int x, int y) { return (int)std::lround(x * a + y * (1.0 - a)); };
	return RGB(mix(GetRValue(c), GetRValue(bg)), mix(GetGValue(c), GetGValue(bg)), mix(GetBValue(c), GetBValue(bg)));
}

enum
{
	A_CH_FORM = 1, A_CL_FORM = 2, A_CH_SWEEP = 4, A_CL_SWEEP = 8,
	A_HH_FORM = 16, A_HL_FORM = 32, A_HH_SWEEP = 64, A_HL_SWEEP = 128
};

} // namespace eqhl_z10

// htf group k (0..3): IN_HTF_BASE + k * HTF_FIELDS + field
enum HtfField { HF_ENABLED = 0, HF_TF, HF_HIGHS, HF_LOWS, HF_STRENGTH, HF_CAP, HF_HCOLOR, HF_LCOLOR, HF_STYLE, HF_WIDTH, HF_LABELS, HF_LSIZE, HTF_FIELDS };
enum InputIndex
{
	IN_TOL_MODE = 0, IN_ATR_PCT, IN_TOL_TICKS, IN_MIN_GAP, IN_MAX_GAP,
	IN_C_HIGHS, IN_C_LOWS, IN_C_STRENGTH, IN_C_CAP, IN_C_HCOLOR, IN_C_LCOLOR, IN_C_STYLE, IN_C_WIDTH, IN_C_LABELS, IN_C_LSIZE,
	IN_HTF_BASE,
	IN_LOOKBACK = IN_HTF_BASE + 4 * HTF_FIELDS, IN_EXTEND, IN_RIGHT_BARS, IN_KEEP_SWEPT, IN_MERGE,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

const int MAX_POOLS = 300;   // 5 sources x 2 sides x 30
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_POOLS;
const int SLOT_TOTAL = SLOT_LABELS + MAX_POOLS;
static_assert(SLOT_TOTAL < 10000, "slots");

SCSFExport scsf_EQHLPlus_z10(SCStudyInterfaceRef sc)
{
	using namespace eqhl_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_Logged = sc.GetPersistentInt(4);
	void*& r_State = sc.GetPersistentPointer(1);

	const char* STYLES = "Solid;Dashed;Dotted";
	const char* SIZES = "Tiny;Small;Normal;Large;Huge";

	if (sc.SetDefaults)
	{
		sc.GraphName = "EQHL+ z1.0";
		sc.StudyDescription = "Port of EQHL+ (Pine v6) by arleay (@arleaynt). Equal highs and lows on the chart and up to four higher timeframes.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_TOL_MODE].Name = "01 Tolerance method";
		sc.Input[IN_TOL_MODE].SetCustomInputStrings("ATR;Ticks");
		sc.Input[IN_TOL_MODE].SetCustomInputIndex(0);
		sc.Input[IN_ATR_PCT].Name = "01 ATR tolerance (%)";
		sc.Input[IN_ATR_PCT].SetFloat(5.0); sc.Input[IN_ATR_PCT].SetFloatLimits(0.0, 100.0);
		sc.Input[IN_TOL_TICKS].Name = "01 Tolerance (ticks)";
		sc.Input[IN_TOL_TICKS].SetInt(2); sc.Input[IN_TOL_TICKS].SetIntLimits(0, 100);
		sc.Input[IN_MIN_GAP].Name = "01 Minimum bars between pivots";
		sc.Input[IN_MIN_GAP].SetInt(3); sc.Input[IN_MIN_GAP].SetIntLimits(1, 100);
		sc.Input[IN_MAX_GAP].Name = "01 Maximum bars between pivots";
		sc.Input[IN_MAX_GAP].SetInt(100); sc.Input[IN_MAX_GAP].SetIntLimits(5, 500);

		sc.Input[IN_C_HIGHS].Name = "02 Chart equal highs";
		sc.Input[IN_C_HIGHS].SetYesNo(1);
		sc.Input[IN_C_LOWS].Name = "02 Chart equal lows";
		sc.Input[IN_C_LOWS].SetYesNo(1);
		sc.Input[IN_C_STRENGTH].Name = "02 Chart swing strength";
		sc.Input[IN_C_STRENGTH].SetInt(3); sc.Input[IN_C_STRENGTH].SetIntLimits(1, 20);
		sc.Input[IN_C_CAP].Name = "02 Chart levels per side";
		sc.Input[IN_C_CAP].SetInt(3); sc.Input[IN_C_CAP].SetIntLimits(1, 30);
		sc.Input[IN_C_HCOLOR].Name = "02 Chart highs color";
		sc.Input[IN_C_HCOLOR].SetColor(RGB(0, 0, 0));
		sc.Input[IN_C_LCOLOR].Name = "02 Chart lows color";
		sc.Input[IN_C_LCOLOR].SetColor(RGB(0, 0, 0));
		sc.Input[IN_C_STYLE].Name = "02 Chart line style";
		sc.Input[IN_C_STYLE].SetCustomInputStrings(STYLES);
		sc.Input[IN_C_STYLE].SetCustomInputIndex(2);
		sc.Input[IN_C_WIDTH].Name = "02 Chart line width";
		sc.Input[IN_C_WIDTH].SetInt(1); sc.Input[IN_C_WIDTH].SetIntLimits(1, 4);
		sc.Input[IN_C_LABELS].Name = "02 Chart show labels";
		sc.Input[IN_C_LABELS].SetYesNo(1);
		sc.Input[IN_C_LSIZE].Name = "02 Chart label size";
		sc.Input[IN_C_LSIZE].SetCustomInputStrings(SIZES);
		sc.Input[IN_C_LSIZE].SetCustomInputIndex(0);

		static const int TF_DEFAULT[4] = { 60, 240, 1440, 10080 };
		for (int k = 0; k < 4; ++k)
		{
			const int b = IN_HTF_BASE + k * HTF_FIELDS;
			char g[8];
			snprintf(g, sizeof(g), "%02d", 3 + k);
			const std::string p = std::string(g) + " HTF " + std::to_string(k + 1) + " ";
			sc.Input[b + HF_ENABLED].Name = (p + "use this timeframe").c_str();
			sc.Input[b + HF_ENABLED].SetYesNo(0);
			sc.Input[b + HF_TF].Name = (p + "timeframe (min, 1440 = D, 10080 = W)").c_str();
			sc.Input[b + HF_TF].SetInt(TF_DEFAULT[k]); sc.Input[b + HF_TF].SetIntLimits(1, 43200);
			sc.Input[b + HF_HIGHS].Name = (p + "equal highs").c_str();
			sc.Input[b + HF_HIGHS].SetYesNo(1);
			sc.Input[b + HF_LOWS].Name = (p + "equal lows").c_str();
			sc.Input[b + HF_LOWS].SetYesNo(1);
			sc.Input[b + HF_STRENGTH].Name = (p + "swing strength").c_str();
			sc.Input[b + HF_STRENGTH].SetInt(3); sc.Input[b + HF_STRENGTH].SetIntLimits(1, 20);
			sc.Input[b + HF_CAP].Name = (p + "levels per side").c_str();
			sc.Input[b + HF_CAP].SetInt(2); sc.Input[b + HF_CAP].SetIntLimits(1, 30);
			sc.Input[b + HF_HCOLOR].Name = (p + "highs color").c_str();
			sc.Input[b + HF_HCOLOR].SetColor(RGB(0, 0, 0));
			sc.Input[b + HF_LCOLOR].Name = (p + "lows color").c_str();
			sc.Input[b + HF_LCOLOR].SetColor(RGB(0, 0, 0));
			sc.Input[b + HF_STYLE].Name = (p + "line style").c_str();
			sc.Input[b + HF_STYLE].SetCustomInputStrings(STYLES);
			sc.Input[b + HF_STYLE].SetCustomInputIndex(1);
			sc.Input[b + HF_WIDTH].Name = (p + "line width").c_str();
			sc.Input[b + HF_WIDTH].SetInt(1); sc.Input[b + HF_WIDTH].SetIntLimits(1, 4);
			sc.Input[b + HF_LABELS].Name = (p + "show labels").c_str();
			sc.Input[b + HF_LABELS].SetYesNo(1);
			sc.Input[b + HF_LSIZE].Name = (p + "label size").c_str();
			sc.Input[b + HF_LSIZE].SetCustomInputStrings(SIZES);
			sc.Input[b + HF_LSIZE].SetCustomInputIndex(0);
		}

		sc.Input[IN_LOOKBACK].Name = "07 Show levels from";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(1);
		sc.Input[IN_EXTEND].Name = "07 Extend levels to the right";
		sc.Input[IN_EXTEND].SetYesNo(1);
		sc.Input[IN_RIGHT_BARS].Name = "07 Bars beyond current candle";
		sc.Input[IN_RIGHT_BARS].SetInt(3); sc.Input[IN_RIGHT_BARS].SetIntLimits(0, 20);
		sc.Input[IN_KEEP_SWEPT].Name = "07 Keep swept levels";
		sc.Input[IN_KEEP_SWEPT].SetYesNo(0);
		sc.Input[IN_MERGE].Name = "07 Combine nearby levels";
		sc.Input[IN_MERGE].SetYesNo(1);

		sc.Input[IN_ALERTS].Name = "08 Enable alerts (Sierra only)";
		sc.Input[IN_ALERTS].SetYesNo(0);
		return;
	}

	if (sc.LastCallToFunction)
	{
		if (r_State != nullptr) { delete static_cast<State*>(r_State); r_State = nullptr; }
		return;
	}

	// ---- inputs ----
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	auto fontOf = [&](int idx) { return FONT_SIZES[(std::min)(4, (std::max)(0, idx))]; };
	auto styleOf = [](int idx) { return idx == 0 ? LINESTYLE_SOLID : idx == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };

	const int chartSec = sc.SecondsPerBar > 0 ? sc.SecondsPerBar : 60;
	Inp in;
	in.ticksMode = (int)sc.Input[IN_TOL_MODE].GetIndex() == 1;
	in.atrPercent = sc.Input[IN_ATR_PCT].GetFloat();
	in.toleranceTicks = sc.Input[IN_TOL_TICKS].GetInt();
	in.minGap = sc.Input[IN_MIN_GAP].GetInt();
	in.maxGap = sc.Input[IN_MAX_GAP].GetInt();
	in.mintick = sc.TickSize;

	SrcCfg cfg[5];
	cfg[0].enabled = true;
	cfg[0].tfMin = chartSec / 60;
	cfg[0].highs = sc.Input[IN_C_HIGHS].GetYesNo() != 0;
	cfg[0].lows = sc.Input[IN_C_LOWS].GetYesNo() != 0;
	cfg[0].strength = sc.Input[IN_C_STRENGTH].GetInt();
	cfg[0].cap = sc.Input[IN_C_CAP].GetInt();
	cfg[0].highColor = sc.Input[IN_C_HCOLOR].GetColor();
	cfg[0].lowColor = sc.Input[IN_C_LCOLOR].GetColor();
	cfg[0].style = styleOf((int)sc.Input[IN_C_STYLE].GetIndex());
	cfg[0].width = sc.Input[IN_C_WIDTH].GetInt();
	cfg[0].labels = sc.Input[IN_C_LABELS].GetYesNo() != 0;
	cfg[0].labelSize = fontOf((int)sc.Input[IN_C_LSIZE].GetIndex());
	cfg[0].seconds = chartSec;
	std::string tfNames[5];
	for (int k = 0; k < 4; ++k)
	{
		const int b = IN_HTF_BASE + k * HTF_FIELDS;
		SrcCfg& s = cfg[k + 1];
		s.enabled = sc.Input[b + HF_ENABLED].GetYesNo() != 0;
		s.tfMin = sc.Input[b + HF_TF].GetInt();
		s.highs = sc.Input[b + HF_HIGHS].GetYesNo() != 0;
		s.lows = sc.Input[b + HF_LOWS].GetYesNo() != 0;
		s.strength = sc.Input[b + HF_STRENGTH].GetInt();
		s.cap = sc.Input[b + HF_CAP].GetInt();
		s.highColor = sc.Input[b + HF_HCOLOR].GetColor();
		s.lowColor = sc.Input[b + HF_LCOLOR].GetColor();
		s.style = styleOf((int)sc.Input[b + HF_STYLE].GetIndex());
		s.width = sc.Input[b + HF_WIDTH].GetInt();
		s.labels = sc.Input[b + HF_LABELS].GetYesNo() != 0;
		s.labelSize = fontOf((int)sc.Input[b + HF_LSIZE].GetIndex());
		s.seconds = s.tfMin * 60;
		tfNames[k + 1] = TfName(s.tfMin);
	}
	const int lookIdx = (int)sc.Input[IN_LOOKBACK].GetIndex();
	const bool extendActive = sc.Input[IN_EXTEND].GetYesNo() != 0;
	const int rightBars = sc.Input[IN_RIGHT_BARS].GetInt();
	const bool keepSwept = sc.Input[IN_KEEP_SWEPT].GetYesNo() != 0;
	const bool mergeNearby = sc.Input[IN_MERGE].GetYesNo() != 0;
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;
	const COLORREF bg = [&]() { uint32_t c = 0, w = 0; SubgraphLineStyles ls = LINESTYLE_SOLID; sc.GetGraphicsSetting(sc.ChartNumber, n_ACSIL::GRAPHICS_SETTING_CHART_BACKGROUND, c, w, ls); return (COLORREF)c; }();

	// Pine runtime.error checks
	bool cfgOk = in.maxGap >= in.minGap;
	for (int k = 1; k <= 4; ++k)
		if (cfg[k].enabled && cfg[k].seconds <= chartSec) cfgOk = false;

	if (r_State == nullptr) r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
	{
		S.Reset();
		r_Logged = 0;
	}
	if (!cfgOk && !r_Logged)
	{
		sc.AddMessageToLog("EQHL+ z1.0: maximum bars between pivots must be at least the minimum, and every enabled higher timeframe must be above the chart timeframe.", 1);
		r_Logged = 1;
	}

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	if ((int)S.tms.size() > sc.ArraySize) S.tms.resize(sc.ArraySize);
	for (int i = (int)S.tms.size(); i <= last; ++i)
		S.tms.push_back(UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC)));

	const int64_t chartMs = (int64_t)chartSec * 1000;
	const int64_t lastBarMs = S.tms[last];
	const int64_t lookbackMs = lookIdx == 0 ? 86400000LL : lookIdx == 1 ? 604800000LL : lookIdx == 2 ? 2678400000LL : 0;
	AddCtx actx;
	actx.cfg = cfg;
	actx.cutoff = lookbackMs > 0 ? lastBarMs - lookbackMs : 0;
	actx.mergeNearby = mergeNearby;

	// ---- closed bars (Pine barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; cfgOk && i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const int64_t time = S.tms[i];
		int flags = 0;

		// chart ATR(14)
		{
			const double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
			S.prevClose = C;
			if (naD(S.atr))
			{
				S.trSum += tr; S.trN += 1;
				if (S.trN == 14) S.atr = S.trSum / 14.0;
			}
			else
				S.atr = (S.atr * 13.0 + tr) / 14.0;
			S.atrs.resize(i + 1, NA_D);
			S.atrs[i] = S.atr;
		}

		// chart f_events
		const Ev ce = Events(S.src[0].ev, cfg[0].strength, i, i,
			[&](int k) { return (double)sc.High[k]; }, [&](int k) { return (double)sc.Low[k]; },
			[&](int k) { return S.tms[k]; }, [&](int k) { return k < (int)S.atrs.size() ? S.atrs[k] : NA_D; }, in);

		// HTF candles; events of the completed candle checked on the first bar of the next one
		bool changed[5] = { false, false, false, false, false };
		Ev hev[5];
		for (int k = 1; k <= 4; ++k)
		{
			if (!cfg[k].enabled) continue;
			Src& s = S.src[k];
			const int64_t key = PeriodKey(sc, i, cfg[k].tfMin);
			if (!s.live || key != s.key)
			{
				if (s.live)
				{
					HBar b = s.cur;
					const double tr = naD(s.prevClose) ? b.h - b.l : (std::max)(b.h - b.l, (std::max)(std::fabs(b.h - s.prevClose), std::fabs(b.l - s.prevClose)));
					s.prevClose = b.c;
					if (naD(s.atr))
					{
						s.trSum += tr; s.trN += 1;
						if (s.trN == 14) s.atr = s.trSum / 14.0;
					}
					else
						s.atr = (s.atr * 13.0 + tr) / 14.0;
					b.atr = s.atr;
					s.bars.push_back(b);
					if (s.bars.size() > 64) s.bars.pop_front();
					const int64_t barIndex = s.count;
					s.count += 1;
					const int cur = (int)s.bars.size() - 1;
					hev[k] = Events(s.ev, cfg[k].strength, cur, barIndex,
						[&](int q) { return s.bars[q].h; }, [&](int q) { return s.bars[q].l; },
						[&](int q) { return s.bars[q].t; }, [&](int q) { return s.bars[q].atr; }, in);
					changed[k] = true;
				}
				s.cur = HBar{ H, L, C, time, NA_D };
				s.key = key; s.live = true;
			}
			else
			{
				if (H > s.cur.h) s.cur.h = H;
				if (L < s.cur.l) s.cur.l = L;
				s.cur.c = C;
			}
		}

		// sweeps
		for (int p = (int)S.pools.size() - 1; p >= 0; --p)
		{
			Pool& pool = S.pools[p];
			if (pool.pivotTime < actx.cutoff)
				S.pools.erase(S.pools.begin() + p);
			else if (!pool.isSwept && (pool.side == 1 ? H > pool.price : L < pool.price))
			{
				if (pool.origin == 0) flags |= pool.side == 1 ? A_CH_SWEEP : A_CL_SWEEP;
				else flags |= pool.side == 1 ? A_HH_SWEEP : A_HL_SWEEP;
				if (keepSwept)
				{
					pool.isSwept = true;
					pool.stopTime = extendActive ? time : pool.pivotTime;
				}
				else
					S.pools.erase(S.pools.begin() + p);
			}
		}

		// chart pools
		if (cfg[0].highs && !naD(ce.eqHigh))
		{
			flags |= A_CH_FORM;
			Add(S, 1, 0, ce.eqHigh, ce.highStart, ce.highEnd, ce.allowed, actx);
		}
		if (cfg[0].lows && !naD(ce.eqLow))
		{
			flags |= A_CL_FORM;
			Add(S, -1, 0, ce.eqLow, ce.lowStart, ce.lowEnd, ce.allowed, actx);
		}

		// HTF pools (Pine f_htf)
		for (int k = 1; k <= 4; ++k)
		{
			if (!cfg[k].enabled || !changed[k]) continue;
			const Ev& e = hev[k];
			if (cfg[k].highs && !naD(e.eqHigh) && H <= e.eqHigh)
			{
				flags |= A_HH_FORM;
				Add(S, 1, k, e.eqHigh, e.highStart, e.highEnd, e.allowed, actx);
			}
			if (cfg[k].lows && !naD(e.eqLow) && L >= e.eqLow)
			{
				flags |= A_HL_FORM;
				Add(S, -1, k, e.eqLow, e.lowStart, e.lowEnd, e.allowed, actx);
			}
		}

		if (alertsOn && flags != 0 && i == lastClosed && !sc.IsFullRecalculation && i != S.lastAlertBar)
		{
			S.lastAlertBar = i;
			if (flags & A_CH_FORM) sc.SetAlert(1, i, "EQHL+: chart equal highs formed");
			if (flags & A_CL_FORM) sc.SetAlert(1, i, "EQHL+: chart equal lows formed");
			if (flags & A_HH_FORM) sc.SetAlert(1, i, "EQHL+: higher-timeframe equal highs formed");
			if (flags & A_HL_FORM) sc.SetAlert(1, i, "EQHL+: higher-timeframe equal lows formed");
			if (flags & A_CH_SWEEP) sc.SetAlert(1, i, "EQHL+: chart equal highs swept");
			if (flags & A_CL_SWEEP) sc.SetAlert(1, i, "EQHL+: chart equal lows swept");
			if (flags & A_HH_SWEEP) sc.SetAlert(1, i, "EQHL+: higher-timeframe equal highs swept");
			if (flags & A_HL_SWEEP) sc.SetAlert(1, i, "EQHL+: higher-timeframe equal lows swept");
		}
	}

	// ---- HideStudy ----
	const int lineBase = 75000000 + 26 * 1000000 + sc.StudyGraphInstanceID * 10000;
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
	// Pine rightTime on the last bar: time_close + chart bar length * rightBars
	const int64_t rightTime = lastBarMs + chartMs + (std::max)(chartMs, (int64_t)1000) * rightBars;

	int usedLines = 0, usedLabels = 0;
	if (cfgOk)
	{
		const int first = (std::max)(0, (int)S.pools.size() - MAX_POOLS);
		for (int p = first; p < (int)S.pools.size(); ++p)
		{
			const Pool& pool = S.pools[p];
			const SrcCfg& s = cfg[pool.origin];
			COLORREF ink = pool.side == 1 ? s.highColor : s.lowColor;
			if (pool.isSwept) ink = Fade(ink, bg, 75);
			const int64_t endTime = pool.isSwept ? pool.stopTime : extendActive ? rightTime : pool.pivotTime;

			s_UseTool t;
			t.Clear();
			t.ChartNumber = sc.ChartNumber;
			t.DrawingType = DRAWING_LINE;
			t.LineNumber = lineBase + SLOT_LINES + usedLines;
			t.AddMethod = UTAM_ADD_OR_ADJUST;
			t.AddAsUserDrawnDrawing = 0;
			t.Region = sc.GraphRegion;
			t.BeginDateTime = toChart(pool.startTime);
			t.EndDateTime = toChart(endTime);
			t.BeginValue = pool.price;
			t.EndValue = pool.price;
			t.Color = ink;
			t.LineWidth = s.width;
			t.LineStyle = (SubgraphLineStyles)(s.style);
			sc.UseTool(t);
			++usedLines;

			if (s.labels)
			{
				const std::string tag = (pool.origin > 0 ? tfNames[pool.origin] + " " : std::string()) + (pool.side == 1 ? "EQH" : "EQL");
				s_UseTool g;
				g.Clear();
				g.ChartNumber = sc.ChartNumber;
				g.DrawingType = DRAWING_TEXT;
				g.LineNumber = lineBase + SLOT_LABELS + usedLabels;
				g.AddMethod = UTAM_ADD_OR_ADJUST;
				g.AddAsUserDrawnDrawing = 0;
				g.Region = sc.GraphRegion;
				g.BeginDateTime = toChart(endTime);
				g.BeginValue = pool.price;
				g.Text = tag.c_str();
				g.Color = ink;
				g.FontSize = s.labelSize;
				g.FontFace = "Consolas";
				g.TransparentLabelBackground = 1;
				g.TextAlignment = DT_LEFT | DT_VCENTER;   // label_style_left
				sc.UseTool(g);
				++usedLabels;
			}
		}
	}

	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		const int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_POOLS);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_POOLS);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
}
