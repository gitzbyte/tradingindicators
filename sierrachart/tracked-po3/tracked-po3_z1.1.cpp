#include "sierrachart.h"
SCDLLName("Tracked PO3 z1.1")

/*
  Tracked PO3  -  Sierra Chart ACSIL port, version z1.1

  Original: "Tracked PO3 | @arleay" Pine Script v6 indicator by arleay
            (X: @arleaynt).
  Source:   pinescript/tracked-po3/tracked-po3.pine in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.
    z1.1 (2026-11-28)  Fixes the z1.0 build errors on Sierra's remote build
                       server, plus fixes from a full review against the Pine
                       source and the ACSIL headers:
                       - Renamed the variable far to farV: sierrachart.h
                         includes windows.h, which defines far as an empty
                         macro.
                       - Cast sc.Input[].GetIndex() to int: it returns an
                         unsigned value, so std::max / std::min with an int
                         did not build.
                       - Cast drawing line styles to SubgraphLineStyles,
                         which the current headers require.

  How the port maps the Pine script
    - PO3 candles are aggregated from chart bars with the Pine poKeyAt() key
      (New York clock of time + session shift). Closed bars are committed once;
      the forming bar is applied to a copy on every update, as Pine re-runs the
      `var` candle update on the realtime bar.
    - The phase engine (updatePhases / stepRead / seed) runs on closed chart
      bars when the chart is at or below "Timeframe limit". For Daily / Weekly
      PO3 on charts above that limit (up to 4h), Pine feeds the engine with
      request.security_lower_tf("1"); here the same engine runs on the bars of
      a 1-minute chart named by "1-minute chart number" (see below).
    - drawAll() and the panel run on every update of the last bar. The PO3
      candles sit to the right of the last bar in the chart's forward space.

  Differences from the Pine version
    - Lower-timeframe phase feed: Sierra cannot request 1-minute data inside a
      study, so it reads sc.GetChartBaseData of another chart (same symbol,
      1-minute bars, same time zone) set by "1-minute chart number". With 0, or
      without that chart, phases are off on charts above "Timeframe limit".
      The 1-minute chart's own history length decides where the engine starts;
      minutes before this chart's first bar are skipped, like Pine.
    - The candles are drawn in the forward projection area: give the chart
      enough right-side space (Chart Settings, "Fill Space" bars) for
      Offset + candles.
    - Countdown "now": the computer clock (sc.GetCurrentDateTime) while the last
      bar is still open, else the last bar's close time (Pine: timenow on the
      realtime bar, time_close otherwise). It refreshes when the chart updates.
    - Price range text has no currency suffix (Pine syminfo.currency): Sierra
      exposes no currency string to studies.
    - Tooltips (candle tip, phase tips, panel tips) do not exist in Sierra and
      are not drawn; the invisible tooltip label on each candle is dropped.
      The zero-width watermark characters are omitted; the credit row is kept.
    - Colours with transparency on lines and text (open and L/H lines 40 %,
      phase names 20 %) are drawn at full colour.
    - The panel is one fixed-position monospace text drawing with the panel
      background colour as its text background; it has one font size (Pine
      draws the countdown larger) and no frame.
    - Pine `int na != key` is read as true (the "Waiting for range" text needs
      it).
    - The chart must be time-based. The last bar is always treated as forming.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cctype>
#include <algorithm>
#include <limits>

namespace tpo3_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }
const int64_t MIN_MS = 60000;

struct Po { int64_t key, endT; int bar0; double o, h, l, c; int hBar, lBar; };

struct Read
{
	int dir; int state; int64_t key; double rHi, rLo; int rBars;
	double mo, manExt; int64_t manT0; double distExt; std::string why;
};

struct Board
{
	std::string blocked;
	double devHi = NA_D, devLo = NA_D;
	int devN = 0;
	int64_t devKey = NA_T;
};

struct Atr14
{
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trCount = 0;
	void Reset() { prevClose = NA_D; atr = NA_D; trSum = 0; trCount = 0; }
	void Add(double H, double L, double C)
	{
		double tr = naD(prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - prevClose), std::fabs(L - prevClose)));
		prevClose = C;
		if (naD(atr)) { trSum += tr; trCount += 1; if (trCount == 14) atr = trSum / 14.0; }
		else atr = (atr * 13.0 + tr) / 14.0;
	}
};

// Pine phaseFeed() `var` state, run on the 1-minute chart
struct Feed
{
	std::deque<Read> reads;
	Board board;
	Atr14 atr;
	bool haveKey = false;
	int64_t prevKey = 0;
	int startBar = 0;
	double parentOpen = NA_D;
	int done = -1;
	double doneDT = 0;
	void Reset() { reads.clear(); board = Board(); atr.Reset(); haveKey = false; prevKey = 0; startBar = 0; parentOpen = NA_D; done = -1; doneDT = 0; }
};

struct State
{
	std::deque<Po> candles;
	std::deque<Read> reads;
	Board st;
	Atr14 atr;
	bool haveKey = false;
	int64_t prevKey = 0;
	int lastDone = -1;
	Feed feed;
	void Reset()
	{
		candles.clear(); reads.clear(); st = Board(); atr.Reset();
		haveKey = false; prevKey = 0; lastDone = -1; feed.Reset();
	}
};

struct Inputs
{
	int pMin; int64_t shiftMs;
	bool po3Gate; int rangeMin, rangeMax; double rangeAtr; int driftPct; double dispAtr; int manipMin;
};

struct Series { SCFloatArray& O; SCFloatArray& H; SCFloatArray& L; SCFloatArray& C; };
struct BarCtx { int i; int64_t time, timeClose; double O, H, L, C; };

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms) { return SCDateTime(25569.0 + (double)ms / 86400000.0); }
inline SCDateTime NyOf(SCStudyInterfaceRef sc, int64_t ms)
{
	return sc.ConvertDateTimeFromChartTimeZone(sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC), TIMEZONE_NEW_YORK);
}
static std::string Clock(SCStudyInterfaceRef sc, int64_t t)
{
	if (naT(t)) return "--:--";
	SCDateTime ny = NyOf(sc, t);
	char buf[16];
	snprintf(buf, sizeof(buf), "%02d:%02d", ny.GetHour(), ny.GetMinute());
	return buf;
}

// Pine poKeyAt(t)
static int64_t PoKeyAt(SCStudyInterfaceRef sc, const Inputs& in, int64_t t)
{
	SCDateTime ny = NyOf(sc, t + in.shiftMs);
	int mDay = ny.GetHour() * 60 + ny.GetMinute();
	int pineDow = ny.GetDayOfWeek() + 1;   // Pine dayofweek: Sunday = 1
	int mWeek = ((pineDow + 5) % 7) * 1440 + mDay;
	return t - (int64_t)(in.pMin == 10080 ? mWeek : mDay % in.pMin) * MIN_MS;
}

static void Drop(SCStudyInterfaceRef sc, Read& r, const std::string& why, Board& st, const BarCtx& b)
{
	r.state = 5;
	r.why = why;
	st.blocked = std::string(r.dir == 1 ? "low" : "high") + " sweep " + Clock(sc, b.timeClose) + ": " + why;
}

static void StepRead(SCStudyInterfaceRef sc, const Inputs& in, Read& r, double atrV, Board& st, const BarCtx& b)
{
	bool isLong = r.dir == 1;
	bool through = isLong ? b.L < r.manExt : b.H > r.manExt;
	if (r.state == 2 && through)
	{
		double farV = isLong ? r.rHi : r.rLo;
		bool cleared = !naD(r.distExt) && (r.distExt - farV) * r.dir > 0;
		if (!cleared) { r.state = 1; r.manT0 = b.time; r.distExt = NA_D; }
	}
	if (r.state == 1)
	{
		if (isLong && b.L < r.manExt) r.manExt = b.L;
		else if (!isLong && b.H > r.manExt) r.manExt = b.H;
		bool farClose = isLong ? b.C > r.rHi : b.C < r.rLo;
		bool backIn = isLong ? b.C > r.rLo && b.C <= r.rHi : b.C < r.rHi && b.C >= r.rLo;
		bool strong = std::fabs(b.C - b.O) >= in.dispAtr * atrV && (isLong ? b.C > b.O : b.C < b.O);
		if (strong && (backIn || farClose))
		{
			bool passed = !in.po3Gate || (isLong ? r.manExt < r.mo : r.manExt > r.mo);
			if (passed) { r.state = 2; r.distExt = isLong ? b.H : b.L; }
			else Drop(sc, r, "sweep stayed inside the open", st, b);
		}
		else if (farClose)
			Drop(sc, r, "closed through the far side without a strong reversal body", st, b);
		else if (b.timeClose - r.manT0 >= in.manipMin * MIN_MS)
			Drop(sc, r, "no close back inside in " + std::to_string(in.manipMin) + " min", st, b);
	}
	else if (r.state == 2)
	{
		if (through)
		{
			r.state = 6;
			r.why = "traded back through the sweep at " + Clock(sc, b.timeClose);
		}
		else
			r.distExt = isLong ? (std::max)(r.distExt, b.H) : (std::min)(r.distExt, b.L);
	}
}

// Pine updatePhases(); S = series of the bars the engine runs on, b.i = index in it
static void UpdatePhases(SCStudyInterfaceRef sc, const Inputs& in, std::deque<Read>& reads, Board& st, int64_t poKey, bool newPo,
	int startBar, double parentOpen, double atrV, const Series& S, const BarCtx& b)
{
	if (newPo)
	{
		for (Read& r : reads)
		{
			if (r.key != poKey)
			{
				if (r.state == 1) Drop(sc, r, "candle closed before a move back in", st, b);
				else if (r.state == 2) r.state = 3;
			}
		}
		st.devKey = NA_T;
	}
	// Pine seed()
	int sd = 0, sN = 0;
	double sHi = NA_D, sLo = NA_D;
	bool sGood = false;
	{
		const int i = b.i;
		double hi = NA_D, lo = NA_D;
		int cap = (std::min)(in.rangeMax, i - startBar);
		if (cap >= in.rangeMin)
		{
			for (int k = 1; k <= cap; ++k)
			{
				if (i - k < 0) break;
				double hk = S.H[i - k], lk = S.L[i - k];
				hi = naD(hi) ? hk : (std::max)(hi, hk);
				lo = naD(lo) ? lk : (std::min)(lo, lk);
				if (hi - lo > in.rangeAtr * atrV) break;
				sN = k; sHi = hi; sLo = lo;
			}
		}
		sGood = sN >= in.rangeMin;
		if (sGood)
		{
			double height = sHi - sLo;
			sGood = height > 0 && std::fabs(S.C[i - 1] - S.C[i - sN]) <= in.driftPct / 100.0 * height;
		}
		if (sGood)
		{
			bool up = b.H > sHi, dn = b.L < sLo;
			if (up && !dn) sd = -1;
			else if (dn && !up) sd = 1;
			else if (up && dn) sd = 2;
		}
	}
	if (sGood && sd == 0) { st.devHi = sHi; st.devLo = sLo; st.devN = sN; st.devKey = poKey; }
	else st.devKey = NA_T;
	if (sd == 2)
		st.blocked = "range swept on both sides in one bar at " + Clock(sc, b.timeClose);
	else if (sd != 0)
	{
		bool overlap = false;
		for (const Read& r : reads)
		{
			if (r.key == poKey && (r.state == 1 || r.state == 2) && sLo < r.rHi && sHi > r.rLo)
			{
				overlap = true;
				if (r.dir != sd)
					st.blocked = "opposite sweep at " + Clock(sc, b.timeClose) + " while a read is live";
			}
		}
		if (!overlap)
			reads.push_back(Read{ sd, 1, poKey, sHi, sLo, sN, parentOpen, sd == 1 ? b.L : b.H, b.time, NA_D, "" });
	}
	for (Read& r : reads)
		if (r.key == poKey && (r.state == 1 || r.state == 2))
			StepRead(sc, in, r, atrV, st, b);
	while (reads.size() > 60)
	{
		int gone = -1;
		for (int k = 0; k < (int)reads.size(); ++k)
			if (gone < 0 && reads[k].state >= 3) gone = k;
		if (gone < 0) break;
		reads.erase(reads.begin() + gone);
	}
}

static const Read* SelectRead(const std::deque<Read>& reads, int64_t key)
{
	const Read* live = nullptr;
	const Read* last = nullptr;
	for (const Read& r : reads)
		if (r.key == key && r.state != 5)
		{
			last = &r;
			if (r.state <= 2) live = &r;
		}
	return live == nullptr ? last : live;
}

inline std::string PhaseName(const Read& r)
{
	return r.state == 1 ? "Manipulation" : r.state == 2 ? std::string("Distribution ") + (r.dir == 1 ? "up" : "down") : r.state == 3 ? "Complete" : r.state == 6 ? "Failed" : "Dropped";
}

static std::string Fmt2(double v)   // Pine "#.##"
{
	char buf[64];
	snprintf(buf, sizeof(buf), "%.2f", v);
	std::string s = buf;
	while (!s.empty() && s.back() == '0') s.pop_back();
	if (!s.empty() && s.back() == '.') s.pop_back();
	return s;
}

struct DLine { double x1, x2; double y1, y2; COLORREF c; int st; int w; };   // x in bar-index units
struct DLabel { double x; double y; std::string text; COLORREF c; int align; int font; };
struct DBox { double x1, x2; double top, bot; COLORREF border, fill; };

} // namespace tpo3_z11

enum InputIndex
{
	IN_TF = 0, IN_USE_MID, IN_SESS_OPEN, IN_COUNT,
	IN_OFFSET, IN_UP_BODY, IN_DN_BODY, IN_UP_BORDER, IN_DN_BORDER, IN_UP_WICK, IN_DN_WICK, IN_SIZE, IN_GAP,
	IN_PX_COL, IN_SHOW_PX, IN_PX_SIZE, IN_OPEN_COL, IN_SHOW_OPEN, IN_OPEN_W, IN_HL_COL, IN_SHOW_HL, IN_HL_W, IN_PROJ_STYLE,
	IN_SHOW_AMD, IN_PHASE_POS, IN_GATE, IN_SHOW_DEV, IN_SHOW_NAMES, IN_NAME_COL, IN_NAME_SIZE, IN_COLOR_DIR, IN_BULL_COL, IN_BEAR_COL, IN_PHASE_PAD, IN_TF_LIMIT,
	IN_RANGE_MIN, IN_RANGE_MAX, IN_RANGE_ATR, IN_DRIFT, IN_DISP_ATR, IN_MANIP_MIN,
	IN_TABLE, IN_LAYOUT, IN_UNITS, IN_TBL_Y, IN_TBL_X, IN_TBL_BG, IN_TBL_TXT, IN_PHASE_ROWS, IN_TBL_SIZE,
	IN_FEED_CHART,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 200, max_labels_count = 200, max_boxes_count = 200
// (a pass draws at most 18 lines, 5 boxes and 9 labels)
const int MAX_LINES = 200;
const int MAX_LABELS = 200;
const int MAX_BOXES = 200;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_BOXES + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 9;

SCSFExport scsf_TrackedPO3_z11(SCStudyInterfaceRef sc)
{
	using namespace tpo3_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "Tracked PO3 z1.1";
		sc.StudyDescription = "Port of Tracked PO3 (Pine v6) by arleay (@arleaynt). Higher-timeframe PO3 candles beside price with tracked accumulation / manipulation / distribution phases.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_TF].Name = "01 PO3 timeframe";
		sc.Input[IN_TF].SetCustomInputStrings("15m;30m;1H;4H;Daily;Weekly"); sc.Input[IN_TF].SetCustomInputIndex(3);
		sc.Input[IN_USE_MID].Name = "01 Use NY midnight (Daily)"; sc.Input[IN_USE_MID].SetYesNo(0);
		sc.Input[IN_SESS_OPEN].Name = "01 Session open";
		sc.Input[IN_SESS_OPEN].SetCustomInputStrings("Futures;Forex"); sc.Input[IN_SESS_OPEN].SetCustomInputIndex(0);
		sc.Input[IN_COUNT].Name = "01 Candles"; sc.Input[IN_COUNT].SetInt(1); sc.Input[IN_COUNT].SetIntLimits(1, 5);

		sc.Input[IN_OFFSET].Name = "02 Candle offset (bars)"; sc.Input[IN_OFFSET].SetInt(20); sc.Input[IN_OFFSET].SetIntLimits(1, 200);
		sc.Input[IN_UP_BODY].Name = "02 Body up"; sc.Input[IN_UP_BODY].SetColor(RGB(0x9E, 0x9E, 0x9E));
		sc.Input[IN_DN_BODY].Name = "02 Body down"; sc.Input[IN_DN_BODY].SetColor(RGB(0x2E, 0x2E, 0x2E));
		sc.Input[IN_UP_BORDER].Name = "02 Border up"; sc.Input[IN_UP_BORDER].SetColor(RGB(0, 0, 0));
		sc.Input[IN_DN_BORDER].Name = "02 Border down"; sc.Input[IN_DN_BORDER].SetColor(RGB(0, 0, 0));
		sc.Input[IN_UP_WICK].Name = "02 Wick up"; sc.Input[IN_UP_WICK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_DN_WICK].Name = "02 Wick down"; sc.Input[IN_DN_WICK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_SIZE].Name = "02 Candle size";
		sc.Input[IN_SIZE].SetCustomInputStrings("Small;Medium;Large"); sc.Input[IN_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_GAP].Name = "02 Spacing (bars)"; sc.Input[IN_GAP].SetInt(2); sc.Input[IN_GAP].SetIntLimits(1, 10);

		sc.Input[IN_PX_COL].Name = "03 OHLC price color"; sc.Input[IN_PX_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_SHOW_PX].Name = "03 OHLC price"; sc.Input[IN_SHOW_PX].SetYesNo(1);
		sc.Input[IN_PX_SIZE].Name = "03 OHLC price size";
		sc.Input[IN_PX_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge"); sc.Input[IN_PX_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_OPEN_COL].Name = "03 Open line color"; sc.Input[IN_OPEN_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_SHOW_OPEN].Name = "03 Open line"; sc.Input[IN_SHOW_OPEN].SetYesNo(1);
		sc.Input[IN_OPEN_W].Name = "03 Open line width"; sc.Input[IN_OPEN_W].SetInt(1); sc.Input[IN_OPEN_W].SetIntLimits(1, 4);
		sc.Input[IN_HL_COL].Name = "03 L/H lines color"; sc.Input[IN_HL_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_SHOW_HL].Name = "03 L/H lines"; sc.Input[IN_SHOW_HL].SetYesNo(1);
		sc.Input[IN_HL_W].Name = "03 L/H lines width"; sc.Input[IN_HL_W].SetInt(1); sc.Input[IN_HL_W].SetIntLimits(1, 4);
		sc.Input[IN_PROJ_STYLE].Name = "03 Line style";
		sc.Input[IN_PROJ_STYLE].SetCustomInputStrings("Dotted;Dashed;Solid"); sc.Input[IN_PROJ_STYLE].SetCustomInputIndex(0);

		sc.Input[IN_SHOW_AMD].Name = "04 Phases on the candle"; sc.Input[IN_SHOW_AMD].SetYesNo(1);
		sc.Input[IN_PHASE_POS].Name = "04 Phase text position";
		sc.Input[IN_PHASE_POS].SetCustomInputStrings("Above;Below;Right"); sc.Input[IN_PHASE_POS].SetCustomInputIndex(0);
		sc.Input[IN_GATE].Name = "04 Sweep must pass the open"; sc.Input[IN_GATE].SetYesNo(1);
		sc.Input[IN_SHOW_DEV].Name = "04 Developing range"; sc.Input[IN_SHOW_DEV].SetYesNo(1);
		sc.Input[IN_SHOW_NAMES].Name = "04 Phase names"; sc.Input[IN_SHOW_NAMES].SetYesNo(1);
		sc.Input[IN_NAME_COL].Name = "04 Phase name color"; sc.Input[IN_NAME_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_NAME_SIZE].Name = "04 Phase name size";
		sc.Input[IN_NAME_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge"); sc.Input[IN_NAME_SIZE].SetCustomInputIndex(0);
		sc.Input[IN_COLOR_DIR].Name = "04 Color phase text by direction"; sc.Input[IN_COLOR_DIR].SetYesNo(0);
		sc.Input[IN_BULL_COL].Name = "04 Bullish phase text"; sc.Input[IN_BULL_COL].SetColor(RGB(0x00, 0x80, 0x00));
		sc.Input[IN_BEAR_COL].Name = "04 Bearish phase text"; sc.Input[IN_BEAR_COL].SetColor(RGB(0xC6, 0x28, 0x28));
		sc.Input[IN_PHASE_PAD].Name = "04 Phase spacing (bars)"; sc.Input[IN_PHASE_PAD].SetInt(3); sc.Input[IN_PHASE_PAD].SetIntLimits(0, 10);
		sc.Input[IN_TF_LIMIT].Name = "04 Timeframe limit (min)"; sc.Input[IN_TF_LIMIT].SetInt(15); sc.Input[IN_TF_LIMIT].SetIntLimits(1, 10080);

		sc.Input[IN_RANGE_MIN].Name = "05 Range min bars"; sc.Input[IN_RANGE_MIN].SetInt(8); sc.Input[IN_RANGE_MIN].SetIntLimits(3, 60);
		sc.Input[IN_RANGE_MAX].Name = "05 Range max bars"; sc.Input[IN_RANGE_MAX].SetInt(60); sc.Input[IN_RANGE_MAX].SetIntLimits(10, 200);
		sc.Input[IN_RANGE_ATR].Name = "05 Range height max (ATR)"; sc.Input[IN_RANGE_ATR].SetFloat(5.0); sc.Input[IN_RANGE_ATR].SetFloatLimits(1.0, 1000.0);
		sc.Input[IN_DRIFT].Name = "05 Range max drift %"; sc.Input[IN_DRIFT].SetInt(50); sc.Input[IN_DRIFT].SetIntLimits(10, 100);
		sc.Input[IN_DISP_ATR].Name = "05 Return body min (ATR)"; sc.Input[IN_DISP_ATR].SetFloat(0.8); sc.Input[IN_DISP_ATR].SetFloatLimits(0.0, 1000.0);
		sc.Input[IN_MANIP_MIN].Name = "05 Manipulation expiry (min)"; sc.Input[IN_MANIP_MIN].SetInt(30); sc.Input[IN_MANIP_MIN].SetIntLimits(1, 100000);

		sc.Input[IN_TABLE].Name = "06 Panel"; sc.Input[IN_TABLE].SetYesNo(1);
		sc.Input[IN_LAYOUT].Name = "06 Panel layout";
		sc.Input[IN_LAYOUT].SetCustomInputStrings("Detailed;Compact"); sc.Input[IN_LAYOUT].SetCustomInputIndex(0);
		sc.Input[IN_UNITS].Name = "06 Range";
		sc.Input[IN_UNITS].SetCustomInputStrings("Price;Ticks;Percent"); sc.Input[IN_UNITS].SetCustomInputIndex(0);
		sc.Input[IN_TBL_Y].Name = "06 Panel vertical position";
		sc.Input[IN_TBL_Y].SetCustomInputStrings("Top;Middle;Bottom"); sc.Input[IN_TBL_Y].SetCustomInputIndex(0);
		sc.Input[IN_TBL_X].Name = "06 Panel horizontal position";
		sc.Input[IN_TBL_X].SetCustomInputStrings("Left;Center;Right"); sc.Input[IN_TBL_X].SetCustomInputIndex(2);
		sc.Input[IN_TBL_BG].Name = "06 Panel label (background)"; sc.Input[IN_TBL_BG].SetColor(RGB(0xF0, 0xF3, 0xFA));
		sc.Input[IN_TBL_TXT].Name = "06 Panel text"; sc.Input[IN_TBL_TXT].SetColor(RGB(0, 0, 0));
		sc.Input[IN_PHASE_ROWS].Name = "06 Phase rows"; sc.Input[IN_PHASE_ROWS].SetYesNo(1);
		sc.Input[IN_TBL_SIZE].Name = "06 Panel text size";
		sc.Input[IN_TBL_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge"); sc.Input[IN_TBL_SIZE].SetCustomInputIndex(0);

		sc.Input[IN_FEED_CHART].Name = "07 1-minute chart number for HTF phases (0 = none, Sierra only)";
		sc.Input[IN_FEED_CHART].SetInt(0); sc.Input[IN_FEED_CHART].SetIntLimits(0, 10000);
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
	static const char* TF_NAME[] = { "15m", "30m", "1H", "4H", "Daily", "Weekly" };
	static const int TF_MIN[] = { 15, 30, 60, 240, 1440, 10080 };
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	const int tfIdx = (std::min)(5, (std::max)(0, (int)sc.Input[IN_TF].GetIndex()));
	const char* po3Tf = TF_NAME[tfIdx];
	const bool useMid = sc.Input[IN_USE_MID].GetYesNo() != 0;
	const bool futures = (int)sc.Input[IN_SESS_OPEN].GetIndex() == 0;
	const int candleCount = sc.Input[IN_COUNT].GetInt();
	const int offsetBars = sc.Input[IN_OFFSET].GetInt();
	const COLORREF upBody = sc.Input[IN_UP_BODY].GetColor(), dnBody = sc.Input[IN_DN_BODY].GetColor();
	const COLORREF upBorder = sc.Input[IN_UP_BORDER].GetColor(), dnBorder = sc.Input[IN_DN_BORDER].GetColor();
	const COLORREF upWick = sc.Input[IN_UP_WICK].GetColor(), dnWick = sc.Input[IN_DN_WICK].GetColor();
	const int sizeIdx = (int)sc.Input[IN_SIZE].GetIndex();
	const int gapBars = sc.Input[IN_GAP].GetInt();
	const COLORREF pxCol = sc.Input[IN_PX_COL].GetColor();
	const bool showPx = sc.Input[IN_SHOW_PX].GetYesNo() != 0;
	const int pxFont = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_PX_SIZE].GetIndex()))];
	const COLORREF openCol = sc.Input[IN_OPEN_COL].GetColor();
	const bool showOpenLn = sc.Input[IN_SHOW_OPEN].GetYesNo() != 0;
	const int openW = sc.Input[IN_OPEN_W].GetInt();
	const COLORREF hlCol = sc.Input[IN_HL_COL].GetColor();
	const bool showHL = sc.Input[IN_SHOW_HL].GetYesNo() != 0;
	const int hlW = sc.Input[IN_HL_W].GetInt();
	const int projIdx = (int)sc.Input[IN_PROJ_STYLE].GetIndex();
	const int projSt = projIdx == 2 ? 0 : projIdx == 1 ? 1 : 2;   // 0 solid, 1 dashed, 2 dotted
	const bool showAmd = sc.Input[IN_SHOW_AMD].GetYesNo() != 0;
	const int phasePos = (int)sc.Input[IN_PHASE_POS].GetIndex();
	const bool showDev = sc.Input[IN_SHOW_DEV].GetYesNo() != 0;
	const bool showNames = sc.Input[IN_SHOW_NAMES].GetYesNo() != 0;
	const COLORREF nameCol = sc.Input[IN_NAME_COL].GetColor();
	const int nameFont = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_NAME_SIZE].GetIndex()))];
	const bool colorByDir = sc.Input[IN_COLOR_DIR].GetYesNo() != 0;
	const COLORREF bullPhaseColor = sc.Input[IN_BULL_COL].GetColor();
	const COLORREF bearPhaseColor = sc.Input[IN_BEAR_COL].GetColor();
	const int phasePad = sc.Input[IN_PHASE_PAD].GetInt();
	const int tfLimit = sc.Input[IN_TF_LIMIT].GetInt();
	Inputs in;
	in.pMin = TF_MIN[tfIdx];
	in.shiftMs = (tfIdx == 4 && useMid) ? 0 : (int64_t)(futures ? 6 : 7) * 3600000;
	in.po3Gate = sc.Input[IN_GATE].GetYesNo() != 0;
	in.rangeMin = sc.Input[IN_RANGE_MIN].GetInt();
	in.rangeMax = sc.Input[IN_RANGE_MAX].GetInt();
	in.rangeAtr = sc.Input[IN_RANGE_ATR].GetFloat();
	in.driftPct = sc.Input[IN_DRIFT].GetInt();
	in.dispAtr = sc.Input[IN_DISP_ATR].GetFloat();
	in.manipMin = sc.Input[IN_MANIP_MIN].GetInt();
	const bool showTable = sc.Input[IN_TABLE].GetYesNo() != 0;
	const bool compactPanel = (int)sc.Input[IN_LAYOUT].GetIndex() == 1;
	const int rangeUnits = (int)sc.Input[IN_UNITS].GetIndex();
	const int tblY = (int)sc.Input[IN_TBL_Y].GetIndex();
	const int tblX = (int)sc.Input[IN_TBL_X].GetIndex();
	const COLORREF tblBg = sc.Input[IN_TBL_BG].GetColor();
	const COLORREF tblTxt = sc.Input[IN_TBL_TXT].GetColor();
	const bool showPhaseRows = sc.Input[IN_PHASE_ROWS].GetYesNo() != 0;
	const int tblFont = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TBL_SIZE].GetIndex()))];
	const int feedChart = sc.Input[IN_FEED_CHART].GetInt();

	const int chartSec = sc.SecondsPerBar;
	const int64_t barMs = (int64_t)chartSec * 1000;
	const bool candleOk = chartSec > 0 && chartSec < 86400 && chartSec * 2 <= in.pMin * 60;
	const int phaseChartLimit = in.pMin >= 1440 ? (std::max)(tfLimit, 240) : tfLimit;
	const bool amdOk = candleOk && chartSec <= phaseChartLimit * 60;
	const bool useHtfPhaseFeed = amdOk && chartSec > tfLimit * 60;
	const int hw = sizeIdx == 0 ? 2 : sizeIdx == 1 ? 3 : 5;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	auto barTime = [&](int idx) -> int64_t { return UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[idx], TIMEZONE_UTC)); };
	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	Series chartSeries{ sc.Open, sc.High, sc.Low, sc.Close };

	// Pine candle update for one bar (applied to a candle list)
	auto feedCandle = [&](std::deque<Po>& candles, bool newPo, int64_t poKey, int i) {
		if (newPo || candles.empty())
		{
			candles.push_back(Po{ poKey, poKey + (int64_t)in.pMin * MIN_MS, i, sc.Open[i], sc.High[i], sc.Low[i], sc.Close[i], i, i });
			while (candles.size() > 8) candles.pop_front();
		}
		else
		{
			Po& cp = candles.back();
			if (sc.High[i] > cp.h) { cp.h = sc.High[i]; cp.hBar = i; }
			if (sc.Low[i] < cp.l) { cp.l = sc.Low[i]; cp.lBar = i; }
			cp.c = sc.Close[i];
		}
	};

	// ---- closed chart bars ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const int64_t time = barTime(i);
		S.atr.Add(sc.High[i], sc.Low[i], sc.Close[i]);
		const int64_t poKey = PoKeyAt(sc, in, time);
		const bool newPo = !S.haveKey || poKey != S.prevKey;
		S.haveKey = true;
		S.prevKey = poKey;
		if (candleOk)
			feedCandle(S.candles, newPo, poKey, i);
		if (amdOk && !useHtfPhaseFeed && !naD(S.atr.atr) && !S.candles.empty())
		{
			const Po& cur = S.candles.back();
			BarCtx b{ i, time, time + barMs, sc.Open[i], sc.High[i], sc.Low[i], sc.Close[i] };
			UpdatePhases(sc, in, S.reads, S.st, poKey, newPo, cur.bar0, cur.o, S.atr.atr, chartSeries, b);
		}
	}

	// ---- lower-timeframe phase feed (Pine request.security_lower_tf "1") ----
	bool feedOk = false;
	if (useHtfPhaseFeed && feedChart > 0 && sc.ArraySize > 0)
	{
		SCGraphData fd;
		sc.GetChartBaseData(feedChart, fd);
		SCDateTimeArray fdt;
		sc.GetChartDateTimeArray(feedChart, fdt);
		const int fn = fdt.GetArraySize();
		if (fn > 0)
		{
			feedOk = true;
			Feed& F = S.feed;
			// the other chart reloaded: start over
			if (F.done >= fn || (F.done >= 0 && fdt[F.done].GetAsDouble() != F.doneDT))
			{
				F.Reset();
				S.reads.clear();
				S.st = Board();
			}
			Series fs{ fd[SC_OPEN], fd[SC_HIGH], fd[SC_LOW], fd[SC_LAST] };
			const int64_t firstChartTime = barTime(0);
			for (int j = F.done + 1; j <= fn - 2; ++j)   // closed 1-minute bars only
			{
				F.done = j;
				F.doneDT = fdt[j].GetAsDouble();
				const int64_t tj = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(fdt[j], TIMEZONE_UTC));
				if (tj < firstChartTime)
					continue;
				const double fO = fs.O[j], fH = fs.H[j], fL = fs.L[j], fC = fs.C[j];
				const int64_t key = PoKeyAt(sc, in, tj);
				const bool newWindow = !F.haveKey || key != F.prevKey;
				F.haveKey = true;
				F.prevKey = key;
				F.atr.Add(fH, fL, fC);
				if (newWindow) { F.startBar = j; F.parentOpen = fO; }
				if (!naD(F.atr.atr))
				{
					BarCtx b{ j, tj, tj + 60000, fO, fH, fL, fC };
					UpdatePhases(sc, in, F.reads, F.board, key, newWindow, F.startBar, F.parentOpen, F.atr.atr, fs, b);
				}
				// chart-level snapshot list (processing each minute equals Pine's per-bar group ends)
				const Read* r = SelectRead(F.reads, key);
				if (!S.reads.empty())
				{
					Read& lastR = S.reads.back();
					if (lastR.key == key) S.reads.pop_back();
					else if (lastR.state == 1) lastR.state = 5;
					else if (lastR.state == 2) lastR.state = 3;
				}
				if (r != nullptr)
				{
					Read snap = *r;
					snap.mo = F.parentOpen;
					S.reads.push_back(snap);
					if (S.reads.size() > 8) S.reads.pop_front();
				}
				S.st = F.board;
			}
		}
	}
	const bool phasesAvailable = amdOk && (!useHtfPhaseFeed || feedOk);

	// ---- HideStudy ----
	const int lineBase = 75000000 + SITE_INDEX * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedLabels = r_UsedBoxes = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	int usedPanel = 0;

	if (last >= 0)
	{
		// candles including the forming bar (not committed)
		std::deque<Po> candles = S.candles;
		const int64_t lastTime = barTime(last);
		const int64_t timeClose = lastTime + barMs;
		{
			const int64_t key = PoKeyAt(sc, in, lastTime);
			const bool newPo = !S.haveKey || key != S.prevKey;
			if (candleOk && last > S.lastDone)
				feedCandle(candles, newPo, key, last);
		}

		auto rangeText = [&](const Po& p) -> std::string {
			double d = p.h - p.l;
			if (rangeUnits == 1) { char b[32]; snprintf(b, sizeof(b), "%.0f", std::floor(d / sc.TickSize + 0.5)); return std::string(b) + " ticks"; }
			if (rangeUnits == 2) return Fmt2(d / p.l * 100) + "%";
			return price(d);   // Pine adds syminfo.currency
		};
		auto sweepText = [&](const Read& r) -> std::string {
			bool past = r.dir == 1 ? r.manExt < r.mo : r.manExt > r.mo;
			return std::string(r.dir == 1 ? "low swept to " : "high swept to ") + price(r.manExt) + (past ? " past the open" : " inside the open");
		};

		// ---- Pine drawAll() ----
		const int n = (int)candles.size();
		if (candleOk && n > 0)
		{
			const bool phases = showAmd && showNames && phasesAvailable;
			const int pad = phases ? phasePad : 0;
			const int first = (std::max)(0, n - candleCount);
			const int step = 2 * hw + 1 + 2 * pad + gapBars;
			const int x0 = last + offsetBars + pad + hw;
			for (int i = first; i <= n - 1; ++i)
			{
				const Po& p = candles[i];
				const bool live = i == n - 1;
				const int xc = x0 + (i - first) * step;
				const int lb = xc - hw, rb = xc + hw;
				const bool up = p.c >= p.o;
				const COLORREF wk = up ? upWick : dnWick;
				const double top = (std::max)(p.o, p.c), bot = (std::min)(p.o, p.c);
				if (p.h > top) lines.push_back(DLine{ (double)xc, (double)xc, p.h, top, wk, 0, 1 });
				if (p.l < bot) lines.push_back(DLine{ (double)xc, (double)xc, bot, p.l, wk, 0, 1 });
				if (top - bot < sc.TickSize * 0.5)
					lines.push_back(DLine{ (double)lb, (double)rb, p.o, p.o, up ? upBorder : dnBorder, 0, 1 });
				else
					boxes.push_back(DBox{ (double)lb, (double)rb, top, bot, up ? upBorder : dnBorder, up ? upBody : dnBody });
				if (phases)
				{
					// Pine drawPhase()
					const Read* r = SelectRead(S.reads, p.key);
					const bool active = r != nullptr && r->state <= 2;
					const bool developing = live && showDev && !active && S.st.devKey == p.key;
					std::string tx;
					if (developing)
						tx = "Accumulating";
					else if (r != nullptr)
					{
						double farV = r->dir == 1 ? r->rHi : r->rLo;
						bool cleared = !naD(r->distExt) && (r->distExt - farV) * r->dir > 0;
						tx = r->state == 1 ? std::string("Manipulating") : r->state == 2 ? std::string(cleared ? "Distributing" : "Distributing?") : PhaseName(*r);
					}
					else if (live && S.st.devKey != p.key)
						tx = "Waiting for range";
					if (!tx.empty())
					{
						double x = phasePos == 2 ? (double)(rb + pad + 2) : (double)xc;
						double y = phasePos == 0 ? p.h : phasePos == 1 ? p.l : (p.h + p.l) / 2;
						int align = phasePos == 0 ? (DT_CENTER | DT_BOTTOM) : phasePos == 1 ? (DT_CENTER | DT_TOP) : (DT_LEFT | DT_VCENTER);
						COLORREF c = nameCol;
						if (colorByDir && !developing && r != nullptr)
							c = r->dir == 1 ? bullPhaseColor : bearPhaseColor;
						labels.push_back(DLabel{ x, y, tx, c, align, nameFont });
					}
				}
				// (Pine: invisible tooltip label at the candle top, dropped)
				if (live)
				{
					const int back = last - 4999;
					if (showOpenLn)
						lines.push_back(DLine{ (double)(std::max)(p.bar0, back), (double)lb, p.o, p.o, openCol, projSt, openW });
					if (showHL)
					{
						lines.push_back(DLine{ (double)(std::max)(p.hBar, back), (double)xc, p.h, p.h, hlCol, projSt, hlW });
						lines.push_back(DLine{ (double)(std::max)(p.lBar, back), (double)xc, p.l, p.l, hlCol, projSt, hlW });
					}
					if (showPx)
					{
						const double lv[4] = { p.o, p.h, p.l, p.c };
						std::vector<double> uP;
						for (int k = 0; k < 4; ++k)
						{
							int at = -1;
							for (int j = 0; j < (int)uP.size(); ++j)
								if (std::fabs(uP[j] - lv[k]) < sc.TickSize * 0.5) at = j;
							if (at < 0) uP.push_back(lv[k]);
						}
						for (double v : uP)
							labels.push_back(DLabel{ (double)(rb + pad + 2), v, price(v), pxCol, DT_LEFT | DT_VCENTER, pxFont });
					}
				}
			}
		}

		// ---- panel ----
		if (showTable)
		{
			auto countdown = [&](int64_t endT) -> std::string {
				// Pine: barstate.isrealtime ? timenow : time_close
				int64_t now = timeClose;
				const int64_t clockNow = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.GetCurrentDateTime(), TIMEZONE_UTC));
				if (clockNow >= lastTime && clockNow < timeClose)
					now = clockNow;
				int64_t s = (std::max)((int64_t)0, (int64_t)std::floor((endT - now) / 1000.0));
				int64_t d = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60;
				char buf[48];
				if (d > 0) snprintf(buf, sizeof(buf), "%lldd %02lld:%02lld:%02lld", (long long)d, (long long)h, (long long)m, (long long)(s % 60));
				else snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld", (long long)h, (long long)m, (long long)(s % 60));
				return buf;
			};
			const std::string DOT = " \xC2\xB7 ";
			std::vector<std::string> rows;
			std::string upper = po3Tf;
			for (char& ch : upper) ch = (char)std::toupper((unsigned char)ch);
			if (compactPanel)
			{
				std::string tfTitle = tfIdx == 4 ? "1D" : tfIdx == 5 ? "1W" : upper;
				rows.push_back(tfTitle + " CANDLE PO3\xC2\xB0");
				if (candleOk && n > 0)
				{
					const Po& p = candles.back();
					std::string compactRange = rangeUnits == 0 ? price(p.h - p.l) : rangeText(p);
					rows.push_back(countdown(p.endT));
					rows.push_back("Range: " + compactRange);
				}
				else
				{
					rows.push_back("--:--:--");
					rows.push_back("Range: \xE2\x80\x94");
				}
			}
			else
			{
				rows.push_back(upper + " CANDLE");
				if (!candleOk || n == 0)
					rows.push_back(std::string("use an intraday chart at or below half the ") + po3Tf + " candle");
				else
				{
					const Po& p = candles.back();
					rows.push_back(countdown(p.endT));
					rows.push_back("Range: " + rangeText(p));
					if (showPhaseRows && showAmd)
					{
						std::string ph = "Waiting", det = "no range in this candle yet";
						const Read* r = SelectRead(S.reads, p.key);
						const bool liveRead = r != nullptr && r->state <= 2;
						if (!amdOk)
						{
							ph = "Phases off";
							det = "needs a chart from 1m to " + std::to_string(phaseChartLimit) + "m";
						}
						else if (!phasesAvailable)
						{
							ph = "Phases off";
							det = "set the 1-minute chart number";   // Sierra only
						}
						else if (liveRead)
						{
							double farV = r->dir == 1 ? r->rHi : r->rLo;
							bool cleared = !naD(r->distExt) && (r->distExt - farV) * r->dir > 0;
							ph = PhaseName(*r);
							det = r->state == 1 ? sweepText(*r) + DOT + "reverse by " + Clock(sc, r->manT0 + in.manipMin * MIN_MS)
								: sweepText(*r) + (cleared ? std::string() : DOT + "needs " + price(farV));
						}
						else if (S.st.devKey == p.key)
						{
							ph = "Accumulation?";
							det = "range " + price(S.st.devLo) + " \xE2\x80\x93 " + price(S.st.devHi) + DOT + std::to_string(S.st.devN) + " bars";
						}
						else if (r != nullptr)
						{
							ph = PhaseName(*r);
							det = sweepText(*r) + (!r->why.empty() ? DOT + r->why : std::string());
						}
						rows.push_back(ph);
						rows.push_back(det);
					}
				}
				rows.push_back("free" + DOT + "@arleaynt on X");
			}
			std::string txt;
			for (const std::string& rw : rows) txt += rw + "\n";

			s_UseTool t;
			t.Clear();
			t.ChartNumber = sc.ChartNumber;
			t.DrawingType = DRAWING_TEXT;
			t.LineNumber = lineBase + SLOT_PANEL;
			t.AddMethod = UTAM_ADD_OR_ADJUST;
			t.AddAsUserDrawnDrawing = 0;
			t.Region = sc.GraphRegion;
			t.UseRelativeVerticalValues = 1;
			t.BeginDateTime = tblX == 0 ? 2.0 : tblX == 1 ? 50.0 : 98.0;
			t.BeginValue = tblY == 0 ? 98.0 : tblY == 1 ? 50.0 : 2.0;
			t.TextAlignment = (tblX == 0 ? DT_LEFT : tblX == 1 ? DT_CENTER : DT_RIGHT) | (tblY == 0 ? DT_TOP : tblY == 1 ? DT_VCENTER : DT_BOTTOM);
			t.Text = txt.c_str();
			t.Color = tblTxt;
			t.FontBackColor = tblBg;
			t.TransparentLabelBackground = 0;
			t.FontSize = tblFont;
			t.FontFace = "Consolas";
			sc.UseTool(t);
			usedPanel = 1;
		}
	}

	// ---- emit drawings ----
	// bar-index x (may be in the forward area) -> chart date-time
	auto xToDT = [&](double x) -> SCDateTime {
		int xi = (int)x;
		if (xi < 0) xi = 0;
		if (xi <= last) return sc.BaseDateTimeIn[xi];
		return SCDateTime(sc.BaseDateTimeIn[last].GetAsDouble() + (double)(xi - last) * chartSec / 86400.0);
	};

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
		t.BeginDateTime = xToDT(l.x1);
		t.EndDateTime = xToDT(l.x2);
		t.BeginValue = l.y1;
		t.EndValue = l.y2;
		t.Color = l.c;
		t.LineWidth = l.w;
		t.LineStyle = (SubgraphLineStyles)(l.st == 0 ? LINESTYLE_SOLID : l.st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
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
		t.BeginDateTime = xToDT(b.x1);
		t.EndDateTime = xToDT(b.x2);
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.border;
		t.SecondaryColor = b.fill;
		t.LineWidth = 1;
		t.TransparencyLevel = 0;
		sc.UseTool(t);
		++usedBoxes;
	}

	int usedLabels = 0;
	for (int k = (std::max)(0, (int)labels.size() - MAX_LABELS); k < (int)labels.size(); ++k)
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
		t.BeginDateTime = xToDT(g.x);
		t.BeginValue = g.y;
		t.Text = g.text.c_str();
		t.Color = g.c;
		t.FontSize = g.font;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = g.align;
		sc.UseTool(t);
		++usedLabels;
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
