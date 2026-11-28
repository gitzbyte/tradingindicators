#include "sierrachart.h"
SCDLLName("Hidden OB+ z1.0")

/*
  Hidden OB+  -  Sierra Chart ACSIL port, version z1.0

  Original: "Hidden OB+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/hidden-ob/hidden-ob.pine in this repository.
  License:  No license notice in the original; credit to arleay (@arleaynt).

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - The chart bars are aggregated into pattern-timeframe candles. On the first
      chart bar of a new pattern candle the two last completed candles are tested
      for the wick-overlap pattern (Pine request.security [1]/[2] with
      lookahead_on, gated by timeframe.change), and a zone is added from the older
      candle's time to the current bar.
    - On every closed bar each zone is either removed (traded through its distal
      edge) or extended to the bar's close time when the bar touches it.
    - Closed bars are processed once and committed. The forming bar is evaluated
      on a copy of the state (Pine adds a zone on the realtime bar without
      barstate.isconfirmed and rolls it back each tick).
    - At most "Maximum Visible Zones" zones are kept, oldest removed first.

  Differences from the Pine version
    - Pattern candles: intraday periods (minutes) are anchored at the chart
      session start time (TradingView anchors at the exchange session open);
      1440 = one trading day (Sierra trading-day date), 10080 = Monday-based week.
      Other multiples of 1440 group calendar dates in fixed N-day blocks; there is
      no calendar-month timeframe (43200 is a 30-day block, not Pine "1M").
      A candle's time is the time of its first chart bar. The first candle on the
      chart is incomplete.
    - "Pattern timeframe below chart timeframe" (Pine runtime.error): the study
      draws nothing and writes a message to the Sierra message log.
    - Box text is a separate text drawing placed inside the box according to the
      alignment inputs; "Wrap Text" is not available and is ignored.
    - Box "Horizontal Extension": Right uses a rectangle extended to the right;
      Left starts the box at the first bar of the chart (Sierra rectangles cannot
      extend left). The CE line uses Sierra's line extension.
    - Tooltips do not exist in Sierra and are not drawn.
    - Alerts: sc.SetAlert on the closed bar where Pine's alertcondition would be
      true (not on history), when "Enable alerts" is on.
    - Pattern timeframe is an input in minutes (Pine input.timeframe).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace hob_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();

struct Zone { int side; int64_t left; int64_t right; double top; double bot; };
struct Candle { double o, h, l, c; int64_t t; };

struct State
{
	std::deque<Zone> zones;
	bool live = false;
	int64_t key = 0;
	Candle cur{};
	std::deque<Candle> done;   // completed pattern candles (last two are used)
	bool havePrevKey = false;
	int64_t prevKey = 0;
	void Reset() { zones.clear(); live = false; key = 0; cur = Candle{}; done.clear(); havePrevKey = false; prevKey = 0; }
};

struct Cache
{
	std::vector<int64_t> tms;
	int lastDone = -1;
	int lastAlertBar = -1;
	bool logged = false;
	void Reset() { tms.clear(); lastDone = -1; lastAlertBar = -1; logged = false; }
};

struct Ctx
{
	int patternMin;
	bool lookMax;
	int64_t lookbackStart;
	int maxVisible;
	bool showBullish, showBearish;
	int64_t chartMs;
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

// days since 1970-01-01 for a proleptic Gregorian date (month 1..12)
inline int64_t DaysFromCivil(int64_t y, int m, int d)
{
	y -= m <= 2;
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const int64_t yoe = y - era * 400;
	const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

struct NYFields { int y, mo, d, h, mi; };

static NYFields NYOf(SCStudyInterfaceRef sc, int64_t ms)
{
	const SCDateTime chartDT = sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC);
	const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(chartDT, TIMEZONE_NEW_YORK);
	return NYFields{ ny.GetYear(), ny.GetMonth(), ny.GetDay(), ny.GetHour(), ny.GetMinute() };
}

// Pine timestamp("America/New_York", y, m, d, h, mi); the day may be out of range
// (it rolls over like Pine does).
static int64_t NYTimestamp(SCStudyInterfaceRef sc, int y, int mo, int d, int h, int mi)
{
	const int64_t days = DaysFromCivil(y, mo, 1) + (d - 1);
	const SCDateTime local(25569.0 + (double)days + (h * 60 + mi) / 1440.0);
	const SCDateTime chartDT = sc.ConvertDateTimeToChartTimeZone(local, TIMEZONE_NEW_YORK);
	return UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(chartDT, TIMEZONE_UTC));
}

// Pine f_lookbackStart(). Quirk kept: "1 Month" steps back one minute from the
// first of the current month at the reference clock time, so unless that time is
// 00:00 it stays in the current month and the start is the 1st of this month.
static int64_t LookbackStart(SCStudyInterfaceRef sc, int choice, int64_t ref)
{
	const NYFields r = NYOf(sc, ref);
	const int64_t thisMonthStart = NYTimestamp(sc, r.y, r.mo, 1, r.h, r.mi);
	const NYFields p = NYOf(sc, thisMonthStart - 60000);
	const int previousMonthDay = (std::min)(r.d, p.d);
	if (choice == 0) return NYTimestamp(sc, r.y, r.mo, r.d - 1, r.h, r.mi);
	if (choice == 1) return NYTimestamp(sc, r.y, r.mo, r.d - 7, r.h, r.mi);
	if (choice == 2) return NYTimestamp(sc, p.y, p.mo, previousMonthDay, r.h, r.mi);
	return 0;
}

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

enum { F_BULL = 1, F_BEAR = 2 };

// One Pine bar of the script.
static int Step(SCStudyInterfaceRef sc, State& S, const Cache& K, int i, bool confirmed, const Ctx& c)
{
	const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
	const int64_t time = K.tms[i];

	// pattern candles from the chart bars
	const int64_t key = PeriodKey(sc, i, c.patternMin);
	const bool newPatternPeriod = S.havePrevKey && key != S.prevKey;   // timeframe.change(patternTf)
	S.havePrevKey = true; S.prevKey = key;
	if (!S.live || key != S.key)
	{
		if (S.live)
		{
			S.done.push_back(S.cur);
			if (S.done.size() > 4) S.done.pop_front();
		}
		S.cur = Candle{ O, H, L, C, time };
		S.key = key; S.live = true;
	}
	else
	{
		if (H > S.cur.h) S.cur.h = H;
		if (L < S.cur.l) S.cur.l = L;
		S.cur.c = C;
	}

	const int nd = (int)S.done.size();
	const bool havePair = nd >= 2;
	const Candle rc = havePair ? S.done[nd - 1] : Candle{ NA_D, NA_D, NA_D, NA_D, 0 };
	const Candle oc = havePair ? S.done[nd - 2] : Candle{ NA_D, NA_D, NA_D, NA_D, 0 };
	const bool withinLookback = c.lookMax || (havePair && rc.t >= c.lookbackStart);

	const double bullishOverlapLow = (std::max)(oc.c, rc.l);
	const double bullishOverlapHigh = (std::min)(oc.h, rc.o);
	const double bearishOverlapLow = (std::max)(oc.l, rc.o);
	const double bearishOverlapHigh = (std::min)(oc.c, rc.h);
	const bool bullishWicksOverlap = havePair && oc.c > oc.o && rc.c > rc.o && oc.h > oc.c && rc.l < rc.o && bullishOverlapHigh > bullishOverlapLow;
	const bool bearishWicksOverlap = havePair && oc.c < oc.o && rc.c < rc.o && oc.l < oc.c && rc.h > rc.o && bearishOverlapHigh > bearishOverlapLow;
	const bool bullishSignal = newPatternPeriod && withinLookback && bullishWicksOverlap;
	const bool bearishSignal = newPatternPeriod && withinLookback && bearishWicksOverlap;

	// extend / remove existing zones (closed bars only)
	if (confirmed && !S.zones.empty())
	{
		for (int z = (int)S.zones.size() - 1; z >= 0; --z)
		{
			Zone& zz = S.zones[z];
			const bool tradedThrough = zz.side == 1 ? L < zz.bot : H > zz.top;
			const bool touched = H >= zz.bot && L <= zz.top;
			if (tradedThrough)
				S.zones.erase(S.zones.begin() + z);
			else if (touched)
				zz.right = time + c.chartMs;   // time_close
		}
	}

	auto addZone = [&](int64_t left, int64_t right, double top, double bot, int side) {
		S.zones.push_back(Zone{ side, left, right, top, bot });
		while ((int)S.zones.size() > c.maxVisible)
			S.zones.pop_front();
	};
	if (bullishSignal && c.showBullish)
		addZone(oc.t, time, oc.h, rc.l, 1);
	if (bearishSignal && c.showBearish)
		addZone(oc.t, time, rc.h, oc.l, -1);

	return (bullishSignal ? F_BULL : 0) | (bearishSignal ? F_BEAR : 0);
}

} // namespace hob_z10

enum InputIndex
{
	IN_PATTERN_TF = 0, IN_LOOKBACK, IN_MAX_VISIBLE,
	IN_SHOW_BULL, IN_BULL_COLOR, IN_BULL_STYLE, IN_BULL_WIDTH, IN_BULL_TAG, IN_BULL_TAG_SIZE,
	IN_SHOW_BEAR, IN_BEAR_COLOR, IN_BEAR_STYLE, IN_BEAR_WIDTH, IN_BEAR_TAG, IN_BEAR_TAG_SIZE,
	IN_DISPLAY_MODE, IN_PRESET,
	IN_BULL_BOX_FILL, IN_BULL_BOX_TRANSP, IN_BULL_BOX_BORDER, IN_BULL_BOX_BSTYLE, IN_BULL_BOX_BWIDTH, IN_BULL_BOX_TEXT,
	IN_BEAR_BOX_FILL, IN_BEAR_BOX_TRANSP, IN_BEAR_BOX_BORDER, IN_BEAR_BOX_BSTYLE, IN_BEAR_BOX_BWIDTH, IN_BEAR_BOX_TEXT,
	IN_BOX_EXTEND, IN_SHOW_BOX_TEXT, IN_BOX_TEXT_COLOR, IN_BOX_TEXT_SIZE, IN_BOX_TEXT_HALIGN, IN_BOX_TEXT_VALIGN, IN_BOX_TEXT_WRAP,
	IN_SHOW_CE, IN_CE_COLOR, IN_CE_STYLE, IN_CE_WIDTH,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

const int MAX_ZONES = 200;
const int SLOT_LINES = 0;                          // upper + lower, or CE
const int SLOT_LABELS = SLOT_LINES + 2 * MAX_ZONES; // zone tag or box text
const int SLOT_BOXES = SLOT_LABELS + MAX_ZONES;
const int SLOT_TOTAL = SLOT_BOXES + MAX_ZONES;
static_assert(SLOT_TOTAL < 10000, "slots");

SCSFExport scsf_HiddenOBPlus_z10(SCStudyInterfaceRef sc)
{
	using namespace hob_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	void*& r_State = sc.GetPersistentPointer(1);
	void*& r_Cache = sc.GetPersistentPointer(2);

	const COLORREF PINE_BLACK = RGB(0x36, 0x3A, 0x45);   // Pine color.black
	const COLORREF PINE_TEAL = RGB(0x08, 0x99, 0x81);    // Pine color.teal
	const COLORREF PINE_RED = RGB(0xF2, 0x36, 0x45);     // Pine color.red
	const char* STYLES = "Dotted;Dashed;Solid";
	const char* SIZES = "Tiny;Small;Normal;Large;Huge";

	if (sc.SetDefaults)
	{
		sc.GraphName = "Hidden OB+ z1.0";
		sc.StudyDescription = "Port of Hidden OB+ (Pine v6) by arleay (@arleaynt). Higher-timeframe wick-overlap (hidden order block) zones.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_PATTERN_TF].Name = "01 Pattern timeframe (min, 1440 = D)";
		sc.Input[IN_PATTERN_TF].SetInt(240); sc.Input[IN_PATTERN_TF].SetIntLimits(1, 43200);
		sc.Input[IN_LOOKBACK].Name = "01 Historical lookback";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(2);
		sc.Input[IN_MAX_VISIBLE].Name = "01 Maximum visible zones";
		sc.Input[IN_MAX_VISIBLE].SetInt(30); sc.Input[IN_MAX_VISIBLE].SetIntLimits(1, MAX_ZONES);

		sc.Input[IN_SHOW_BULL].Name = "02 Show bullish zones";
		sc.Input[IN_SHOW_BULL].SetYesNo(1);
		sc.Input[IN_BULL_COLOR].Name = "02 Bullish line and label color";
		sc.Input[IN_BULL_COLOR].SetColor(PINE_BLACK);
		sc.Input[IN_BULL_STYLE].Name = "02 Bullish boundary line style";
		sc.Input[IN_BULL_STYLE].SetCustomInputStrings(STYLES);
		sc.Input[IN_BULL_STYLE].SetCustomInputIndex(0);
		sc.Input[IN_BULL_WIDTH].Name = "02 Bullish boundary line width";
		sc.Input[IN_BULL_WIDTH].SetInt(1); sc.Input[IN_BULL_WIDTH].SetIntLimits(1, 4);
		sc.Input[IN_BULL_TAG].Name = "02 Bullish show zone label";
		sc.Input[IN_BULL_TAG].SetYesNo(1);
		sc.Input[IN_BULL_TAG_SIZE].Name = "02 Bullish label size";
		sc.Input[IN_BULL_TAG_SIZE].SetCustomInputStrings(SIZES);
		sc.Input[IN_BULL_TAG_SIZE].SetCustomInputIndex(0);

		sc.Input[IN_SHOW_BEAR].Name = "03 Show bearish zones";
		sc.Input[IN_SHOW_BEAR].SetYesNo(1);
		sc.Input[IN_BEAR_COLOR].Name = "03 Bearish line and label color";
		sc.Input[IN_BEAR_COLOR].SetColor(PINE_BLACK);
		sc.Input[IN_BEAR_STYLE].Name = "03 Bearish boundary line style";
		sc.Input[IN_BEAR_STYLE].SetCustomInputStrings(STYLES);
		sc.Input[IN_BEAR_STYLE].SetCustomInputIndex(0);
		sc.Input[IN_BEAR_WIDTH].Name = "03 Bearish boundary line width";
		sc.Input[IN_BEAR_WIDTH].SetInt(1); sc.Input[IN_BEAR_WIDTH].SetIntLimits(1, 4);
		sc.Input[IN_BEAR_TAG].Name = "03 Bearish show zone label";
		sc.Input[IN_BEAR_TAG].SetYesNo(1);
		sc.Input[IN_BEAR_TAG_SIZE].Name = "03 Bearish label size";
		sc.Input[IN_BEAR_TAG_SIZE].SetCustomInputStrings(SIZES);
		sc.Input[IN_BEAR_TAG_SIZE].SetCustomInputIndex(0);

		sc.Input[IN_DISPLAY_MODE].Name = "04 Zone display";
		sc.Input[IN_DISPLAY_MODE].SetCustomInputStrings("Boundary Lines;Filled Boxes");
		sc.Input[IN_DISPLAY_MODE].SetCustomInputIndex(0);
		sc.Input[IN_PRESET].Name = "04 Line color scheme";
		sc.Input[IN_PRESET].SetCustomInputStrings("Monochrome;Directional Colors");
		sc.Input[IN_PRESET].SetCustomInputIndex(0);

		sc.Input[IN_BULL_BOX_FILL].Name = "05 Bullish box background color";
		sc.Input[IN_BULL_BOX_FILL].SetColor(PINE_TEAL);
		sc.Input[IN_BULL_BOX_TRANSP].Name = "05 Bullish box background transparency (0-100)";
		sc.Input[IN_BULL_BOX_TRANSP].SetInt(88); sc.Input[IN_BULL_BOX_TRANSP].SetIntLimits(0, 100);
		sc.Input[IN_BULL_BOX_BORDER].Name = "05 Bullish box border color";
		sc.Input[IN_BULL_BOX_BORDER].SetColor(PINE_TEAL);
		sc.Input[IN_BULL_BOX_BSTYLE].Name = "05 Bullish box border style";
		sc.Input[IN_BULL_BOX_BSTYLE].SetCustomInputStrings(STYLES);
		sc.Input[IN_BULL_BOX_BSTYLE].SetCustomInputIndex(2);
		sc.Input[IN_BULL_BOX_BWIDTH].Name = "05 Bullish box border width";
		sc.Input[IN_BULL_BOX_BWIDTH].SetInt(1); sc.Input[IN_BULL_BOX_BWIDTH].SetIntLimits(1, 4);
		sc.Input[IN_BULL_BOX_TEXT].Name = "05 Bullish box label text";
		sc.Input[IN_BULL_BOX_TEXT].SetString("HOB+");

		sc.Input[IN_BEAR_BOX_FILL].Name = "06 Bearish box background color";
		sc.Input[IN_BEAR_BOX_FILL].SetColor(PINE_RED);
		sc.Input[IN_BEAR_BOX_TRANSP].Name = "06 Bearish box background transparency (0-100)";
		sc.Input[IN_BEAR_BOX_TRANSP].SetInt(88); sc.Input[IN_BEAR_BOX_TRANSP].SetIntLimits(0, 100);
		sc.Input[IN_BEAR_BOX_BORDER].Name = "06 Bearish box border color";
		sc.Input[IN_BEAR_BOX_BORDER].SetColor(PINE_RED);
		sc.Input[IN_BEAR_BOX_BSTYLE].Name = "06 Bearish box border style";
		sc.Input[IN_BEAR_BOX_BSTYLE].SetCustomInputStrings(STYLES);
		sc.Input[IN_BEAR_BOX_BSTYLE].SetCustomInputIndex(2);
		sc.Input[IN_BEAR_BOX_BWIDTH].Name = "06 Bearish box border width";
		sc.Input[IN_BEAR_BOX_BWIDTH].SetInt(1); sc.Input[IN_BEAR_BOX_BWIDTH].SetIntLimits(1, 4);
		sc.Input[IN_BEAR_BOX_TEXT].Name = "06 Bearish box label text";
		sc.Input[IN_BEAR_BOX_TEXT].SetString("HOB-");

		sc.Input[IN_BOX_EXTEND].Name = "07 Box horizontal extension";
		sc.Input[IN_BOX_EXTEND].SetCustomInputStrings("None;Left;Right;Both");
		sc.Input[IN_BOX_EXTEND].SetCustomInputIndex(0);
		sc.Input[IN_SHOW_BOX_TEXT].Name = "07 Display box text";
		sc.Input[IN_SHOW_BOX_TEXT].SetYesNo(0);
		sc.Input[IN_BOX_TEXT_COLOR].Name = "07 Box text color";
		sc.Input[IN_BOX_TEXT_COLOR].SetColor(PINE_BLACK);
		sc.Input[IN_BOX_TEXT_SIZE].Name = "07 Box text size";
		sc.Input[IN_BOX_TEXT_SIZE].SetCustomInputStrings(SIZES);
		sc.Input[IN_BOX_TEXT_SIZE].SetCustomInputIndex(0);
		sc.Input[IN_BOX_TEXT_HALIGN].Name = "07 Box horizontal text alignment";
		sc.Input[IN_BOX_TEXT_HALIGN].SetCustomInputStrings("Left;Center;Right");
		sc.Input[IN_BOX_TEXT_HALIGN].SetCustomInputIndex(1);
		sc.Input[IN_BOX_TEXT_VALIGN].Name = "07 Box vertical text alignment";
		sc.Input[IN_BOX_TEXT_VALIGN].SetCustomInputStrings("Top;Center;Bottom");
		sc.Input[IN_BOX_TEXT_VALIGN].SetCustomInputIndex(1);
		sc.Input[IN_BOX_TEXT_WRAP].Name = "07 Wrap text (not available in Sierra)";
		sc.Input[IN_BOX_TEXT_WRAP].SetYesNo(1);

		sc.Input[IN_SHOW_CE].Name = "08 Show CE line";
		sc.Input[IN_SHOW_CE].SetYesNo(1);
		sc.Input[IN_CE_COLOR].Name = "08 CE line color";
		sc.Input[IN_CE_COLOR].SetColor(PINE_BLACK);
		sc.Input[IN_CE_STYLE].Name = "08 CE line style";
		sc.Input[IN_CE_STYLE].SetCustomInputStrings(STYLES);
		sc.Input[IN_CE_STYLE].SetCustomInputIndex(1);
		sc.Input[IN_CE_WIDTH].Name = "08 CE line width";
		sc.Input[IN_CE_WIDTH].SetInt(1); sc.Input[IN_CE_WIDTH].SetIntLimits(1, 4);

		sc.Input[IN_ALERTS].Name = "09 Enable alerts (Sierra only)";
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
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	auto fontOf = [&](int idx) { return FONT_SIZES[(std::min)(4, (std::max)(0, idx))]; };
	auto styleOf = [](int idx) { return idx == 2 ? LINESTYLE_SOLID : idx == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };

	const int patternMin = sc.Input[IN_PATTERN_TF].GetInt();
	const int lookIdx = (int)sc.Input[IN_LOOKBACK].GetIndex();
	const int maxVisible = sc.Input[IN_MAX_VISIBLE].GetInt();
	const bool showBullish = sc.Input[IN_SHOW_BULL].GetYesNo() != 0;
	const COLORREF bullColorIn = sc.Input[IN_BULL_COLOR].GetColor();
	const int bullStyle = styleOf((int)sc.Input[IN_BULL_STYLE].GetIndex());
	const int bullWidth = sc.Input[IN_BULL_WIDTH].GetInt();
	const bool bullTag = sc.Input[IN_BULL_TAG].GetYesNo() != 0;
	const int bullTagSize = fontOf((int)sc.Input[IN_BULL_TAG_SIZE].GetIndex());
	const bool showBearish = sc.Input[IN_SHOW_BEAR].GetYesNo() != 0;
	const COLORREF bearColorIn = sc.Input[IN_BEAR_COLOR].GetColor();
	const int bearStyle = styleOf((int)sc.Input[IN_BEAR_STYLE].GetIndex());
	const int bearWidth = sc.Input[IN_BEAR_WIDTH].GetInt();
	const bool bearTag = sc.Input[IN_BEAR_TAG].GetYesNo() != 0;
	const int bearTagSize = fontOf((int)sc.Input[IN_BEAR_TAG_SIZE].GetIndex());
	const bool filled = (int)sc.Input[IN_DISPLAY_MODE].GetIndex() == 1;
	const bool mono = (int)sc.Input[IN_PRESET].GetIndex() == 0;
	const COLORREF bullBoxFill = sc.Input[IN_BULL_BOX_FILL].GetColor();
	const int bullBoxTransp = sc.Input[IN_BULL_BOX_TRANSP].GetInt();
	const COLORREF bullBoxBorder = sc.Input[IN_BULL_BOX_BORDER].GetColor();
	const int bullBoxBStyle = styleOf((int)sc.Input[IN_BULL_BOX_BSTYLE].GetIndex());
	const int bullBoxBWidth = sc.Input[IN_BULL_BOX_BWIDTH].GetInt();
	const std::string bullBoxText = sc.Input[IN_BULL_BOX_TEXT].GetString();
	const COLORREF bearBoxFill = sc.Input[IN_BEAR_BOX_FILL].GetColor();
	const int bearBoxTransp = sc.Input[IN_BEAR_BOX_TRANSP].GetInt();
	const COLORREF bearBoxBorder = sc.Input[IN_BEAR_BOX_BORDER].GetColor();
	const int bearBoxBStyle = styleOf((int)sc.Input[IN_BEAR_BOX_BSTYLE].GetIndex());
	const int bearBoxBWidth = sc.Input[IN_BEAR_BOX_BWIDTH].GetInt();
	const std::string bearBoxText = sc.Input[IN_BEAR_BOX_TEXT].GetString();
	const int boxExtend = (int)sc.Input[IN_BOX_EXTEND].GetIndex();   // 0 none, 1 left, 2 right, 3 both
	const bool showBoxText = sc.Input[IN_SHOW_BOX_TEXT].GetYesNo() != 0;
	const COLORREF boxTextColor = sc.Input[IN_BOX_TEXT_COLOR].GetColor();
	const int boxTextSize = fontOf((int)sc.Input[IN_BOX_TEXT_SIZE].GetIndex());
	const int hAlign = (int)sc.Input[IN_BOX_TEXT_HALIGN].GetIndex();
	const int vAlign = (int)sc.Input[IN_BOX_TEXT_VALIGN].GetIndex();
	const bool showCE = sc.Input[IN_SHOW_CE].GetYesNo() != 0;
	const COLORREF ceColor = sc.Input[IN_CE_COLOR].GetColor();
	const int ceStyle = styleOf((int)sc.Input[IN_CE_STYLE].GetIndex());
	const int ceWidth = sc.Input[IN_CE_WIDTH].GetInt();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	const int chartSec = sc.SecondsPerBar > 0 ? sc.SecondsPerBar : 60;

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

	if ((int)K.tms.size() > sc.ArraySize) K.tms.resize(sc.ArraySize);
	for (int i = (int)K.tms.size(); i <= last; ++i)
		K.tms.push_back(UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC)));

	// Pine runtime.error: pattern timeframe below the chart timeframe
	const bool tfOk = (int64_t)patternMin * 60 >= chartSec;
	if (!tfOk && !K.logged)
	{
		sc.AddMessageToLog("Hidden OB+ z1.0: pattern timeframe must be equal to or higher than the chart timeframe.", 1);
		K.logged = true;
	}

	Ctx c;
	c.patternMin = patternMin;
	c.lookMax = lookIdx == 3;
	c.lookbackStart = LookbackStart(sc, lookIdx, K.tms[last]);   // last_bar_time
	c.maxVisible = maxVisible;
	c.showBullish = showBullish;
	c.showBearish = showBearish;
	c.chartMs = (int64_t)chartSec * 1000;

	const int lastClosed = sc.ArraySize - 2;
	if (tfOk)
	{
		for (int i = K.lastDone + 1; i <= lastClosed; ++i)
		{
			K.lastDone = i;
			const int flags = Step(sc, S, K, i, true, c);
			if (alertsOn && flags != 0 && i == lastClosed && !sc.IsFullRecalculation && i != K.lastAlertBar)
			{
				K.lastAlertBar = i;
				if (flags & F_BULL) sc.SetAlert(1, i, "Bullish ICT hidden order block pattern formed. This is a reference range, not entry confirmation.");
				if (flags & F_BEAR) sc.SetAlert(1, i, "Bearish ICT hidden order block pattern formed. This is a reference range, not entry confirmation.");
			}
		}
	}

	State T = S;
	if (tfOk && last > lastClosed)
		Step(sc, T, K, last, false, c);

	// ---- HideStudy ----
	const int lineBase = 75000000 + 34 * 1000000 + sc.StudyGraphInstanceID * 10000;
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

	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

	int usedLines = 0, usedLabels = 0, usedBoxes = 0;
	auto line = [&](int64_t x1, int64_t x2, double y, COLORREF col, int style, int width, bool extL, bool extR) {
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_LINE;
		t.LineNumber = lineBase + SLOT_LINES + usedLines;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(x1);
		t.EndDateTime = toChart(x2);
		t.BeginValue = y;
		t.EndValue = y;
		t.Color = col;
		t.LineWidth = width;
		t.LineStyle = (SubgraphLineStyles)(style);
		t.ExtendLeft = extL ? 1 : 0;
		t.ExtendRight = extR ? 1 : 0;
		sc.UseTool(t);
		++usedLines;
	};
	auto text = [&](int64_t x, double y, const std::string& s, COLORREF col, int size, int align) {
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(x);
		t.BeginValue = y;
		t.Text = s.c_str();
		t.Color = col;
		t.FontSize = size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = align;
		sc.UseTool(t);
		++usedLabels;
	};

	const bool extL = boxExtend == 1 || boxExtend == 3;
	const bool extR = boxExtend == 2 || boxExtend == 3;
	const int64_t firstBarMs = K.tms[0];

	for (int z = 0; z < (int)T.zones.size() && z < MAX_ZONES; ++z)
	{
		const Zone& zz = T.zones[z];
		const bool bull = zz.side == 1;
		if (filled)
		{
			s_UseTool t;
			t.Clear();
			t.ChartNumber = sc.ChartNumber;
			t.DrawingType = extR ? DRAWING_RECTANGLE_EXT_HIGHLIGHT : DRAWING_RECTANGLEHIGHLIGHT;
			t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
			t.AddMethod = UTAM_ADD_OR_ADJUST;
			t.AddAsUserDrawnDrawing = 0;
			t.Region = sc.GraphRegion;
			t.BeginDateTime = toChart(extL ? (std::min)(firstBarMs, zz.left) : zz.left);
			t.EndDateTime = toChart(zz.right);
			t.BeginValue = zz.top;
			t.EndValue = zz.bot;
			t.Color = bull ? bullBoxBorder : bearBoxBorder;
			t.SecondaryColor = bull ? bullBoxFill : bearBoxFill;
			t.TransparencyLevel = bull ? bullBoxTransp : bearBoxTransp;
			t.LineWidth = bull ? bullBoxBWidth : bearBoxBWidth;
			t.LineStyle = (SubgraphLineStyles)(bull ? bullBoxBStyle : bearBoxBStyle);
			t.DrawUnderneathMainGraph = 1;
			sc.UseTool(t);
			++usedBoxes;
			if (showBoxText)
			{
				const std::string& s = bull ? bullBoxText : bearBoxText;
				if (!s.empty())
				{
					const int64_t x = hAlign == 0 ? zz.left : hAlign == 2 ? zz.right : zz.left + (zz.right - zz.left) / 2;
					const double y = vAlign == 0 ? zz.top : vAlign == 2 ? zz.bot : (zz.top + zz.bot) * 0.5;
					const int ha = hAlign == 0 ? DT_LEFT : hAlign == 2 ? DT_RIGHT : DT_CENTER;
					const int va = vAlign == 0 ? DT_TOP : vAlign == 2 ? DT_BOTTOM : DT_VCENTER;
					text(x, y, s, boxTextColor, boxTextSize, ha | va);
				}
			}
			if (showCE)
				line(zz.left, zz.right, (zz.top + zz.bot) * 0.5, ceColor, ceStyle, ceWidth, extL, extR);
		}
		else
		{
			const COLORREF col = mono ? PINE_BLACK : bull ? bullColorIn : bearColorIn;
			const int st = bull ? bullStyle : bearStyle;
			const int w = bull ? bullWidth : bearWidth;
			line(zz.left, zz.right, zz.top, col, st, w, false, false);
			line(zz.left, zz.right, zz.bot, col, st, w, false, false);
			if (bull ? bullTag : bearTag)
			{
				const int64_t centerTime = zz.left + (int64_t)std::llround((zz.right - zz.left) * 0.5);
				text(centerTime, zz.top, bull ? "HOB+" : "HOB-", col, bull ? bullTagSize : bearTagSize, DT_CENTER | DT_VCENTER);
			}
		}
	}

	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		const int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, 2 * MAX_ZONES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_ZONES);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_ZONES);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
}
