#include "sierrachart.h"
SCDLLName("Wyckoff+ z1.1")

/*
  Wyckoff+  -  Sierra Chart ACSIL port, version z1.1

  Original: "Wyckoff+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/wyckoff-plus/wyckoff-plus.pine in this repository.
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
    - Ranges (climax, rally, retest, break) and trades are updated only on
      closed bars (Pine barstate.isconfirmed). Each closed bar is processed
      once, in order: trades are managed first, then step(1) and step(-1).
    - ta.atr / ta.sma / ta.pivot* / ta.highest / ta.lowest are rebuilt in code
      with Pine's definitions; their history (x[swingLen]) is kept per bar.
      Prices are mirrored for shorts (d * price) exactly like the Pine "n"
      values.
    - Every update of the last bar rebuilds the drawings (Pine drawAll() on
      barstate.islast). If a pass makes more objects than the Pine limits (500
      lines, 500 labels, 150 boxes) only the newest are drawn.

  Differences from the Pine version
    - ta.pivothigh / ta.pivotlow: assumed "centre bar strictly higher (lower)
      than every other bar of the window". ta.highestbars / ta.lowestbars:
      on a tie the most recent bar is taken. Both are assumptions to check.
    - Tooltips (trade notes with the checklist, stage explanations) do not
      exist in Sierra and are dropped, so the per-trade note is not built.
    - Box text (range phase, DEMAND / SUPPLY) is drawn as a separate text
      drawing at the box edge with the same alignment.
    - Line and text colours with alpha (dead range 40%, pending trade 60%) are
      drawn at full colour; Sierra lines and text have no transparency. Box
      fills keep their transparency (input next to the range colour; dead
      ranges use a fixed 94 like Pine).
    - The table is one fixed-position text drawing; its text colour is an input
      (Pine used the chart foreground colour). The zero-width watermark in the
      Pine strings is dropped; the credit row is kept.
    - "Last" time stamp uses the chart time zone (Pine: syminfo.timezone).
    - syminfo.pointvalue = sc.CurrencyValuePerTick / sc.TickSize. If the
      symbol settings carry no currency value per tick the size is 0.
    - Alerts: Pine alertcondition() -> sc.SetAlert on the bar that closes with
      an entry, only for a newly closed bar (never on history), when the alert
      input is on. Configure the alert sound in the study settings.
    - The chart must be time based (bar length from sc.SecondsPerBar).
*/

#include <deque>
#include <vector>
#include <string>
#include <memory>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <limits>

namespace wyk_z11 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

const int64_t MIN_MS = 60000;
const int64_t HOUR_MS = 3600000;

enum { M_SPRING = 0, M_SWEEP, M_VOLUME };

struct Rng
{
	int d = 0;
	int stage = 1;
	double nSup = NA_D;
	double nCrk = NA_D;
	double nSwing = NA_D;
	int64_t tC = 0;
	int bC = 0;
	int64_t tCrk = 0;
	int bCrk = 0;
	int64_t tSt = 0;
	double nSt = NA_D;
	bool frozen = false;
	bool armed = false;
	bool brk = false;
	int64_t tBrk = 0;
	double nSpr = NA_D;
	int64_t tSpr = 0;
	int bSpr = 0;
	double nImp = NA_D;
	bool lowVolBrk = false;
	bool qual = false;
	int64_t tQual = 0;
	int bQual = 0;
	bool tested = false;
	int64_t tTest = 0;
	int bTest = 0;
	double nTest = NA_D;
	int64_t tSos = 0;
	double nSosPx = NA_D;
	int64_t tEnd = 0;
	int tradeId = 0;
	bool hide = false;
	std::string why;
};
typedef std::shared_ptr<Rng> RngP;

struct Trade
{
	int id = 0;
	int d = 0;
	int state = 2;
	double nEntry = NA_D, nStop = NA_D, nStop0 = NA_D, nTp1 = NA_D, nTp2 = NA_D, nBe = NA_D, risk0 = NA_D;
	bool tp1Hit = false;
	bool beDone = false;
	int64_t t0 = 0, tIn = 0, tEnd = 0, exp = 0;
	int qty = 0;
	double riskUsd = 0;
	int score = 0;
	bool grade = false;
	std::string result;
	int kind = M_SPRING;
	double zTop = NA_D, zBot = NA_D;
	int64_t zT = 0;
	RngP rng;
};
typedef std::shared_ptr<Trade> TradeP;

struct State
{
	int lastDone = -1;
	std::string blocked = "-";
	TradeP last;
	bool lf = false, sf = false;
	int nextId = 0;
	RngP act[2];
	std::deque<RngP> rngs;
	std::deque<TradeP> trades;
	int64_t blockT[2] = { 0, 0 };
	// per-bar series
	std::vector<int64_t> timeMs;
	std::vector<double> atr, vAvg;
	double prevClose = NA_D, atrRun = NA_D, trSum = 0;
	int trCount = 0;

	void Reset()
	{
		lastDone = -1; blocked = "-"; last.reset(); lf = sf = false; nextId = 0;
		act[0].reset(); act[1].reset();
		rngs.clear(); trades.clear();
		blockT[0] = blockT[1] = 0;
		timeMs.clear(); atr.clear(); vAvg.clear();
		prevClose = NA_D; atrRun = NA_D; trSum = 0; trCount = 0;
	}
};

struct Inputs
{
	int mode; bool filtered; int dirMode; int swingLen; int trendMin; double depthAtr; int atrLen;
	double minH, maxH, stTol, rngHours; int winMin;
	bool springAny; bool testThen; int volLen; double lowVol, highVol, wideAtr, medAtr, narrowAtr, climaxAtr, climaxVol;
	bool sosSwing; int sosMin; bool entryMid; bool stopZone; int pullMin; bool zoneExit;
	int bufTicks; double fixedR, minR; bool useBE; double beR; bool showBeLine; double maxHold, riskPerTrade; bool showSizing;
	int minRangeMin; double maxSweepAtr;
	int viewMode; bool showRange, showEvents, showPending; int sltpText; bool delStopped, showPrices, showLabels; int pastSetups; int lookback;
	bool needSt, needClimax;
};

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

// Pine str.tostring(v, "#.##")
static std::string Hash2(double v)
{
	char buf[64];
	snprintf(buf, sizeof(buf), "%.2f", v);
	std::string s = buf;
	if (s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s;
}

// Pine str.tostring(v, "#,##0")
static std::string Thousands(double v)
{
	long long n = std::llround(v);
	bool neg = n < 0;
	unsigned long long u = neg ? (unsigned long long)(-(n + 1)) + 1 : (unsigned long long)n;
	std::string digits = std::to_string(u);
	std::string out;
	int cnt = 0;
	for (int k = (int)digits.size() - 1; k >= 0; --k)
	{
		out.insert(out.begin(), digits[k]);
		if (++cnt % 3 == 0 && k > 0) out.insert(out.begin(), ',');
	}
	return neg ? "-" + out : out;
}

static const char* SideTag(int d) { return d == 1 ? "WY+" : "WY-"; }
static const char* SideName(int d) { return d == 1 ? "ACC" : "DIST"; }
static const char* ModeName(int m) { return m == M_SPRING ? "Spring" : m == M_SWEEP ? "Sweep" : "Volume"; }

// drawing collection
enum { AL_LEFT = 0, AL_RIGHT, AL_UP, AL_DOWN };
struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string text; COLORREF c; int align; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; std::string text; int valign; };
struct Ev { int64_t x; double y; bool below; std::string s; };

} // namespace wyk_z11

enum InputIndex
{
	IN_MODE = 0, IN_PRESET, IN_DIR, IN_SWING, IN_TREND_MIN, IN_DEPTH_ATR, IN_ATR_LEN, IN_MIN_H, IN_MAX_H, IN_ST_TOL, IN_RNG_HOURS, IN_WIN_MIN,
	IN_SPRING_VOL, IN_TRIGGER, IN_VOL_LEN, IN_LOW_VOL, IN_HIGH_VOL, IN_WIDE_ATR, IN_MED_ATR, IN_NARROW_ATR, IN_CLIMAX_ATR, IN_CLIMAX_VOL,
	IN_SOS_SRC, IN_SOS_MIN, IN_ENTRY_AT, IN_STOP_AT, IN_PULL_MIN, IN_ZONE_EXIT,
	IN_BUF_TICKS, IN_FIXED_R, IN_MIN_R, IN_USE_BE, IN_BE_R, IN_SHOW_BE_LINE, IN_MAX_HOLD, IN_RISK, IN_SHOW_SIZING,
	IN_MIN_RANGE_MIN, IN_MAX_SWEEP_ATR,
	IN_VIEW, IN_SHOW_RANGE, IN_SHOW_EVENTS, IN_SHOW_PENDING, IN_SLTP_TEXT, IN_DEL_STOPPED, IN_SHOW_PRICES, IN_SHOW_LABELS,
	IN_PAST_SETUPS, IN_LOOKBACK, IN_TEXT_SIZE, IN_SHOW_TABLE, IN_TABLE_SPOT,
	IN_LONG_COL, IN_SHORT_COL, IN_BE_COL, IN_ZONE_FILL, IN_ZONE_TRANSP, IN_ZONE_TEXT, IN_PANEL_COLOR,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500, max_boxes_count = 150
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 150;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_BOXTEXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_BOXTEXT + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slots must stay below 10000");
const int SITE_INDEX = 21;

SCSFExport scsf_WyckoffPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace wyk_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxText = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "Wyckoff+ z1.1";
		sc.StudyDescription = "Port of Wyckoff+ (Pine v6) by arleay (@arleaynt). Accumulation / distribution ranges with spring, sweep and volume entries.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_MODE].Name = "01 Version";
		sc.Input[IN_MODE].SetCustomInputStrings("Spring;Sweep;Volume");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_PRESET].Name = "01 Rules";
		sc.Input[IN_PRESET].SetCustomInputStrings("Core;Filtered");
		sc.Input[IN_PRESET].SetCustomInputIndex(0);
		sc.Input[IN_DIR].Name = "01 Direction";
		sc.Input[IN_DIR].SetCustomInputStrings("Both;Long;Short");
		sc.Input[IN_DIR].SetCustomInputIndex(0);
		sc.Input[IN_SWING].Name = "01 Swing strength (bars)";
		sc.Input[IN_SWING].SetInt(5); sc.Input[IN_SWING].SetIntLimits(2, 20);
		sc.Input[IN_TREND_MIN].Name = "01 Markdown lookback (minutes)";
		sc.Input[IN_TREND_MIN].SetInt(240); sc.Input[IN_TREND_MIN].SetIntLimits(15, 100000);
		sc.Input[IN_DEPTH_ATR].Name = "01 Markdown depth (ATR)";
		sc.Input[IN_DEPTH_ATR].SetFloat(3); sc.Input[IN_DEPTH_ATR].SetFloatLimits(0.5, 1000);
		sc.Input[IN_ATR_LEN].Name = "01 ATR length";
		sc.Input[IN_ATR_LEN].SetInt(14); sc.Input[IN_ATR_LEN].SetIntLimits(2, 100);
		sc.Input[IN_MIN_H].Name = "01 Range min height (ATR)";
		sc.Input[IN_MIN_H].SetFloat(2); sc.Input[IN_MIN_H].SetFloatLimits(0.5, 1000);
		sc.Input[IN_MAX_H].Name = "01 Range max height (ATR)";
		sc.Input[IN_MAX_H].SetFloat(12); sc.Input[IN_MAX_H].SetFloatLimits(1, 1000);
		sc.Input[IN_ST_TOL].Name = "01 Retest tolerance (ATR)";
		sc.Input[IN_ST_TOL].SetFloat(0.5); sc.Input[IN_ST_TOL].SetFloatLimits(0.1, 1000);
		sc.Input[IN_RNG_HOURS].Name = "01 Range expires (hours)";
		sc.Input[IN_RNG_HOURS].SetFloat(48); sc.Input[IN_RNG_HOURS].SetFloatLimits(1, 10000);
		sc.Input[IN_WIN_MIN].Name = "01 Recovery window (minutes)";
		sc.Input[IN_WIN_MIN].SetInt(120); sc.Input[IN_WIN_MIN].SetIntLimits(5, 100000);

		sc.Input[IN_SPRING_VOL].Name = "02 Break candle volume";
		sc.Input[IN_SPRING_VOL].SetCustomInputStrings("Low volume;Any");
		sc.Input[IN_SPRING_VOL].SetCustomInputIndex(0);
		sc.Input[IN_TRIGGER].Name = "02 Trigger";
		sc.Input[IN_TRIGGER].SetCustomInputStrings("Intent candle;Test then intent");
		sc.Input[IN_TRIGGER].SetCustomInputIndex(0);
		sc.Input[IN_VOL_LEN].Name = "02 Volume average length";
		sc.Input[IN_VOL_LEN].SetInt(20); sc.Input[IN_VOL_LEN].SetIntLimits(2, 200);
		sc.Input[IN_LOW_VOL].Name = "02 Low volume (x average)";
		sc.Input[IN_LOW_VOL].SetFloat(0.8); sc.Input[IN_LOW_VOL].SetFloatLimits(0.1, 1000);
		sc.Input[IN_HIGH_VOL].Name = "02 High volume (x average)";
		sc.Input[IN_HIGH_VOL].SetFloat(1); sc.Input[IN_HIGH_VOL].SetFloatLimits(0.5, 1000);
		sc.Input[IN_WIDE_ATR].Name = "02 Wide candle (ATR)";
		sc.Input[IN_WIDE_ATR].SetFloat(1.2); sc.Input[IN_WIDE_ATR].SetFloatLimits(0.3, 1000);
		sc.Input[IN_MED_ATR].Name = "02 Medium candle (ATR)";
		sc.Input[IN_MED_ATR].SetFloat(0.8); sc.Input[IN_MED_ATR].SetFloatLimits(0.2, 1000);
		sc.Input[IN_NARROW_ATR].Name = "02 Narrow candle (ATR)";
		sc.Input[IN_NARROW_ATR].SetFloat(0.7); sc.Input[IN_NARROW_ATR].SetFloatLimits(0.1, 1000);
		sc.Input[IN_CLIMAX_ATR].Name = "02 Climax candle (ATR)";
		sc.Input[IN_CLIMAX_ATR].SetFloat(1.5); sc.Input[IN_CLIMAX_ATR].SetFloatLimits(0.5, 1000);
		sc.Input[IN_CLIMAX_VOL].Name = "02 Climax volume (x average)";
		sc.Input[IN_CLIMAX_VOL].SetFloat(1.5); sc.Input[IN_CLIMAX_VOL].SetFloatLimits(0.5, 1000);

		sc.Input[IN_SOS_SRC].Name = "03 Break level";
		sc.Input[IN_SOS_SRC].SetCustomInputStrings("Range high;Swing high");
		sc.Input[IN_SOS_SRC].SetCustomInputIndex(0);
		sc.Input[IN_SOS_MIN].Name = "03 Break window (minutes)";
		sc.Input[IN_SOS_MIN].SetInt(480); sc.Input[IN_SOS_MIN].SetIntLimits(5, 100000);
		sc.Input[IN_ENTRY_AT].Name = "03 Entry at";
		sc.Input[IN_ENTRY_AT].SetCustomInputStrings("Zone top;Zone midpoint");
		sc.Input[IN_ENTRY_AT].SetCustomInputIndex(0);
		sc.Input[IN_STOP_AT].Name = "03 Stop at";
		sc.Input[IN_STOP_AT].SetCustomInputStrings("Sweep low;Zone low");
		sc.Input[IN_STOP_AT].SetCustomInputIndex(0);
		sc.Input[IN_PULL_MIN].Name = "03 Limit expires (minutes)";
		sc.Input[IN_PULL_MIN].SetInt(240); sc.Input[IN_PULL_MIN].SetIntLimits(5, 100000);
		sc.Input[IN_ZONE_EXIT].Name = "03 Exit on close through zone";
		sc.Input[IN_ZONE_EXIT].SetYesNo(1);

		sc.Input[IN_BUF_TICKS].Name = "04 Stop buffer (ticks)";
		sc.Input[IN_BUF_TICKS].SetInt(2); sc.Input[IN_BUF_TICKS].SetIntLimits(0, 50);
		sc.Input[IN_FIXED_R].Name = "04 Second target (R)";
		sc.Input[IN_FIXED_R].SetFloat(2); sc.Input[IN_FIXED_R].SetFloatLimits(0.5, 1000);
		sc.Input[IN_MIN_R].Name = "04 Min first target (R)";
		sc.Input[IN_MIN_R].SetFloat(1); sc.Input[IN_MIN_R].SetFloatLimits(0.5, 1000);
		sc.Input[IN_USE_BE].Name = "04 Stop to entry";
		sc.Input[IN_USE_BE].SetYesNo(1);
		sc.Input[IN_BE_R].Name = "04 Stop to entry at (R)";
		sc.Input[IN_BE_R].SetFloat(1); sc.Input[IN_BE_R].SetFloatLimits(0.1, 1000);
		sc.Input[IN_SHOW_BE_LINE].Name = "04 BE marker";
		sc.Input[IN_SHOW_BE_LINE].SetYesNo(1);
		sc.Input[IN_MAX_HOLD].Name = "04 Trade expires (hours)";
		sc.Input[IN_MAX_HOLD].SetFloat(24); sc.Input[IN_MAX_HOLD].SetFloatLimits(1, 10000);
		sc.Input[IN_RISK].Name = "04 Risk per trade $";
		sc.Input[IN_RISK].SetFloat(300); sc.Input[IN_RISK].SetFloatLimits(1, 100000000);
		sc.Input[IN_SHOW_SIZING].Name = "04 Sizing on entry label";
		sc.Input[IN_SHOW_SIZING].SetYesNo(0);

		sc.Input[IN_MIN_RANGE_MIN].Name = "05 Min range time (minutes)";
		sc.Input[IN_MIN_RANGE_MIN].SetInt(60); sc.Input[IN_MIN_RANGE_MIN].SetIntLimits(0, 100000);
		sc.Input[IN_MAX_SWEEP_ATR].Name = "05 Max sweep depth (ATR)";
		sc.Input[IN_MAX_SWEEP_ATR].SetFloat(3); sc.Input[IN_MAX_SWEEP_ATR].SetFloatLimits(0.5, 1000);

		sc.Input[IN_VIEW].Name = "06 View";
		sc.Input[IN_VIEW].SetCustomInputStrings("Minimal;Full;Entries only");
		sc.Input[IN_VIEW].SetCustomInputIndex(0);
		sc.Input[IN_SHOW_RANGE].Name = "06 Range";
		sc.Input[IN_SHOW_RANGE].SetYesNo(1);
		sc.Input[IN_SHOW_EVENTS].Name = "06 Stage labels";
		sc.Input[IN_SHOW_EVENTS].SetYesNo(1);
		sc.Input[IN_SHOW_PENDING].Name = "06 Pending setups";
		sc.Input[IN_SHOW_PENDING].SetYesNo(1);
		sc.Input[IN_SLTP_TEXT].Name = "06 SL and TP text";
		sc.Input[IN_SLTP_TEXT].SetCustomInputStrings("Off;R only;Price");
		sc.Input[IN_SLTP_TEXT].SetCustomInputIndex(0);
		sc.Input[IN_DEL_STOPPED].Name = "06 Delete stopped setups";
		sc.Input[IN_DEL_STOPPED].SetYesNo(1);
		sc.Input[IN_SHOW_PRICES].Name = "06 Prices";
		sc.Input[IN_SHOW_PRICES].SetYesNo(1);
		sc.Input[IN_SHOW_LABELS].Name = "06 Labels";
		sc.Input[IN_SHOW_LABELS].SetYesNo(1);
		sc.Input[IN_PAST_SETUPS].Name = "06 Past setups shown";
		sc.Input[IN_PAST_SETUPS].SetInt(6); sc.Input[IN_PAST_SETUPS].SetIntLimits(1, 20);
		sc.Input[IN_LOOKBACK].Name = "06 Lookback";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(3);
		sc.Input[IN_TEXT_SIZE].Name = "06 Text";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_SHOW_TABLE].Name = "06 Table";
		sc.Input[IN_SHOW_TABLE].SetYesNo(1);
		sc.Input[IN_TABLE_SPOT].Name = "06 Table position";
		sc.Input[IN_TABLE_SPOT].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_TABLE_SPOT].SetCustomInputIndex(0);

		sc.Input[IN_LONG_COL].Name = "07 Long";
		sc.Input[IN_LONG_COL].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_SHORT_COL].Name = "07 Short";
		sc.Input[IN_SHORT_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_BE_COL].Name = "07 BE";
		sc.Input[IN_BE_COL].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_ZONE_FILL].Name = "07 Range";
		sc.Input[IN_ZONE_FILL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_ZONE_TRANSP].Name = "07 Range transparency (0-100)";
		sc.Input[IN_ZONE_TRANSP].SetInt(88); sc.Input[IN_ZONE_TRANSP].SetIntLimits(0, 100);
		sc.Input[IN_ZONE_TEXT].Name = "07 Range text";
		sc.Input[IN_ZONE_TEXT].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_PANEL_COLOR].Name = "07 Table text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0xB2, 0xB5, 0xBE));

		sc.Input[IN_ALERTS].Name = "08 Entry alerts (Sierra only)";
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
	Inputs in;
	in.mode = (std::min)(2, (std::max)(0, (int)sc.Input[IN_MODE].GetIndex()));
	in.filtered = (int)sc.Input[IN_PRESET].GetIndex() == 1;
	in.dirMode = (int)sc.Input[IN_DIR].GetIndex();
	in.swingLen = sc.Input[IN_SWING].GetInt();
	in.trendMin = sc.Input[IN_TREND_MIN].GetInt();
	in.depthAtr = sc.Input[IN_DEPTH_ATR].GetFloat();
	in.atrLen = sc.Input[IN_ATR_LEN].GetInt();
	in.minH = sc.Input[IN_MIN_H].GetFloat();
	in.maxH = sc.Input[IN_MAX_H].GetFloat();
	in.stTol = sc.Input[IN_ST_TOL].GetFloat();
	in.rngHours = sc.Input[IN_RNG_HOURS].GetFloat();
	in.winMin = sc.Input[IN_WIN_MIN].GetInt();
	in.springAny = (int)sc.Input[IN_SPRING_VOL].GetIndex() == 1;
	in.testThen = (int)sc.Input[IN_TRIGGER].GetIndex() == 1;
	in.volLen = sc.Input[IN_VOL_LEN].GetInt();
	in.lowVol = sc.Input[IN_LOW_VOL].GetFloat();
	in.highVol = sc.Input[IN_HIGH_VOL].GetFloat();
	in.wideAtr = sc.Input[IN_WIDE_ATR].GetFloat();
	in.medAtr = sc.Input[IN_MED_ATR].GetFloat();
	in.narrowAtr = sc.Input[IN_NARROW_ATR].GetFloat();
	in.climaxAtr = sc.Input[IN_CLIMAX_ATR].GetFloat();
	in.climaxVol = sc.Input[IN_CLIMAX_VOL].GetFloat();
	in.sosSwing = (int)sc.Input[IN_SOS_SRC].GetIndex() == 1;
	in.sosMin = sc.Input[IN_SOS_MIN].GetInt();
	in.entryMid = (int)sc.Input[IN_ENTRY_AT].GetIndex() == 1;
	in.stopZone = (int)sc.Input[IN_STOP_AT].GetIndex() == 1;
	in.pullMin = sc.Input[IN_PULL_MIN].GetInt();
	in.zoneExit = sc.Input[IN_ZONE_EXIT].GetYesNo() != 0;
	in.bufTicks = sc.Input[IN_BUF_TICKS].GetInt();
	in.fixedR = sc.Input[IN_FIXED_R].GetFloat();
	in.minR = sc.Input[IN_MIN_R].GetFloat();
	in.useBE = sc.Input[IN_USE_BE].GetYesNo() != 0;
	in.beR = sc.Input[IN_BE_R].GetFloat();
	in.showBeLine = sc.Input[IN_SHOW_BE_LINE].GetYesNo() != 0;
	in.maxHold = sc.Input[IN_MAX_HOLD].GetFloat();
	in.riskPerTrade = sc.Input[IN_RISK].GetFloat();
	in.showSizing = sc.Input[IN_SHOW_SIZING].GetYesNo() != 0;
	in.minRangeMin = sc.Input[IN_MIN_RANGE_MIN].GetInt();
	in.maxSweepAtr = sc.Input[IN_MAX_SWEEP_ATR].GetFloat();
	in.viewMode = (int)sc.Input[IN_VIEW].GetIndex();
	in.showRange = sc.Input[IN_SHOW_RANGE].GetYesNo() != 0;
	in.showEvents = sc.Input[IN_SHOW_EVENTS].GetYesNo() != 0;
	in.showPending = sc.Input[IN_SHOW_PENDING].GetYesNo() != 0;
	in.sltpText = (int)sc.Input[IN_SLTP_TEXT].GetIndex();
	in.delStopped = sc.Input[IN_DEL_STOPPED].GetYesNo() != 0;
	in.showPrices = sc.Input[IN_SHOW_PRICES].GetYesNo() != 0;
	in.showLabels = sc.Input[IN_SHOW_LABELS].GetYesNo() != 0;
	in.pastSetups = sc.Input[IN_PAST_SETUPS].GetInt();
	in.lookback = (int)sc.Input[IN_LOOKBACK].GetIndex();
	in.needSt = in.mode == M_VOLUME || in.filtered;
	in.needClimax = in.mode == M_VOLUME || in.filtered;
	static const int FONT_SIZES[] = { 7, 9, 11, 14 };
	const int fontSize = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	const bool showTable = sc.Input[IN_SHOW_TABLE].GetYesNo() != 0;
	const int tableSpot = (int)sc.Input[IN_TABLE_SPOT].GetIndex();
	const COLORREF longCol = sc.Input[IN_LONG_COL].GetColor();
	const COLORREF shortCol = sc.Input[IN_SHORT_COL].GetColor();
	const COLORREF beCol = sc.Input[IN_BE_COL].GetColor();
	const COLORREF zoneFill = sc.Input[IN_ZONE_FILL].GetColor();
	const int zoneTransp = sc.Input[IN_ZONE_TRANSP].GetInt();
	const COLORREF zoneText = sc.Input[IN_ZONE_TEXT].GetColor();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;
	const COLORREF ink = RGB(0, 0, 0);
	const COLORREF grey = RGB(0x78, 0x7B, 0x86);

	const int chartSec = sc.SecondsPerBar > 0 ? sc.SecondsPerBar : 60;
	const int64_t barMs = (int64_t)chartSec * 1000;
	const double tick = sc.TickSize;
	const double pointValue = sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 0.0;
	const int64_t lookMs = in.lookback == 0 ? 86400000LL : in.lookback == 1 ? 604800000LL : in.lookback == 2 ? 2592000000LL : 0;
	// Pine barsFor(trendMin)
	const int trendBars = (std::max)(2 * in.swingLen + 1, (std::max)(1, (int)std::lround(in.trendMin * 60.0 / chartSec)));
	const int SW = in.swingLen;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	const bool fullRecalc = sc.IsFullRecalculation || sc.UpdateStartIndex == 0;
	if (sc.UpdateStartIndex == 0)
		S.Reset();
	if ((int)S.timeMs.size() < sc.ArraySize)
	{
		S.timeMs.resize(sc.ArraySize, 0);
		S.atr.resize(sc.ArraySize, NA_D);
		S.vAvg.resize(sc.ArraySize, NA_D);
	}

	auto dirOk = [&](int d) { return in.dirMode == 0 || (in.dirMode == 1 && d == 1) || (in.dirMode == 2 && d == -1); };
	auto volOkAt = [&](int k) { return sc.Volume[k] > 0; };

	// ---- closed-bar processing (Pine: if barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const double V = sc.Volume[i];
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));
		const int64_t timeClose = time + barMs;
		S.timeMs[i] = time;

		// ta.atr(atrLen): RMA of true range seeded with an SMA
		{
			double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
			S.prevClose = C;
			if (naD(S.atrRun))
			{
				S.trSum += tr;
				S.trCount += 1;
				if (S.trCount == in.atrLen) S.atrRun = S.trSum / in.atrLen;
			}
			else
				S.atrRun = (S.atrRun * (in.atrLen - 1) + tr) / in.atrLen;
			S.atr[i] = S.atrRun;
		}
		// ta.sma(volume, volLen)
		if (i >= in.volLen - 1)
		{
			double sum = 0;
			for (int k = i - in.volLen + 1; k <= i; ++k) sum += sc.Volume[k];
			S.vAvg[i] = sum / in.volLen;
		}
		const double atrV = S.atr[i];
		const double vAvg = S.vAvg[i];
		const bool volOk = V > 0;

		// ta.pivotlow / ta.pivothigh (centre = i - swingLen)
		double pLo = NA_D, pHi = NA_D;
		if (i >= 2 * SW)
		{
			const int c = i - SW;
			bool lo = true, hi = true;
			for (int k = c - SW; k <= c + SW; ++k)
			{
				if (k == c) continue;
				if (!(sc.Low[c] < sc.Low[k])) lo = false;
				if (!(sc.High[c] > sc.High[k])) hi = false;
			}
			if (lo) pLo = sc.Low[c];
			if (hi) pHi = sc.High[c];
		}
		// ta.highest / lowest / highestbars / lowestbars (swingLen, current bar included)
		double hhA = NA_D, llA = NA_D;
		int hbA = 0, lbA = 0;
		if (i >= SW - 1)
		{
			hhA = sc.High[i]; llA = sc.Low[i];
			for (int k = 1; k < SW; ++k)
			{
				if (sc.High[i - k] > hhA) { hhA = sc.High[i - k]; hbA = -k; }
				if (sc.Low[i - k] < llA) { llA = sc.Low[i - k]; lbA = -k; }
			}
		}
		// ta.lowest(low, trendBars)[swingLen] and ta.highest(high, trendBars)[swingLen]
		auto trendExt = [&](bool low) -> double {
			int end = i - SW;
			if (end - trendBars + 1 < 0) return NA_D;
			double v = low ? sc.Low[end] : sc.High[end];
			for (int k = end - trendBars + 1; k < end; ++k)
			{
				double w = low ? sc.Low[k] : sc.High[k];
				if (low ? w < v : w > v) v = w;
			}
			return v;
		};

		auto seedOk = [&](int d) -> bool {
			double p = d == 1 ? pLo : pHi;
			bool ok = !naD(p);
			if (ok)
			{
				double lowTr = trendExt(true), highTr = trendExt(false);
				double extTr = d == 1 ? lowTr : highTr;
				double depth = d == 1 ? highTr - p : p - lowTr;
				ok = p == extTr && depth >= in.depthAtr * S.atr[i - SW];
			}
			if (ok && in.needClimax)
			{
				const int k = i - SW;
				bool wideC = sc.High[k] - sc.Low[k] >= in.climaxAtr * S.atr[k];
				bool volC = volOkAt(k) && sc.Volume[k] >= in.climaxVol * S.vAvg[k];
				ok = wideC && volC;
			}
			return ok;
		};

		auto killRng = [&](const RngP& r, int ix, const std::string& why) {
			r->stage = 0;
			r->why = why;
			r->tEnd = timeClose;
			S.act[ix].reset();
			S.blocked = std::string(SideName(r->d)) + " " + why;
		};

		auto openTrade = [&](const RngP& r, int ix, double nEnt, double nStop, double tgtA, bool pend, double zTop, double zBot, int64_t zT) -> bool {
			int d = r->d;
			double risk = nEnt - nStop;
			double tgtB = nEnt + in.fixedR * risk;
			double tA = tgtA > nEnt ? tgtA : tgtB;
			double tp1 = (std::min)(tA, tgtB);
			double tp2 = (std::max)(tA, tgtB);
			double r1 = risk > 0 ? (tp1 - nEnt) / risk : 0.0;
			bool phaseOk = r->tSt > 0 && (r->tBrk - r->tSt) >= (r->tSt - r->tC);
			bool volTrig = volOk && V >= in.highVol * vAvg;
			std::string why;
			if (risk <= 0)
				why = "no valid stop";
			else if (in.filtered && r1 < in.minR)
				why = "first target under " + Hash2(in.minR) + "R";
			else if (in.filtered && !phaseOk)
				why = "phase B shorter than phase A";
			if (!why.empty())
				killRng(r, ix, why);
			else
			{
				S.nextId += 1;
				TradeP t = std::make_shared<Trade>();
				t->id = S.nextId;
				t->d = d;
				t->state = pend ? 1 : 2;
				t->nEntry = nEnt;
				t->nStop = nStop;
				t->nStop0 = nStop;
				t->nTp1 = tp1;
				t->nTp2 = tp2;
				t->nBe = nEnt + in.beR * risk;
				t->risk0 = risk;
				t->t0 = time;
				t->tIn = time;
				t->exp = pend ? timeClose + in.pullMin * MIN_MS : timeClose + (int64_t)(in.maxHold * HOUR_MS);
				t->qty = pointValue > 0 ? (int)std::floor(in.riskPerTrade / (risk * pointValue)) : 0;
				t->riskUsd = t->qty * risk * pointValue;
				t->score = (r->tSt > 0 ? 1 : 0) + (phaseOk ? 1 : 0) + (r->lowVolBrk ? 1 : 0) + (volTrig ? 1 : 0) + (r1 >= 2 ? 1 : 0);
				t->grade = t->score >= 4;
				t->kind = in.mode;
				t->zTop = zTop;
				t->zBot = zBot;
				t->zT = zT;
				t->rng = r;
				S.trades.push_back(t);
				if (S.trades.size() > 80)
					S.trades.pop_front();
				r->stage = 4;
				r->tradeId = t->id;
				r->tEnd = timeClose;
				S.act[ix].reset();
				S.blockT[ix] = time;
				if (!pend)
				{
					if (d == 1) S.lf = true; else S.sf = true;
				}
			}
			return why.empty();
		};

		auto finish = [&](const TradeP& t, const std::string& how, double nExit) {
			t->state = 3;
			t->tEnd = timeClose;
			double rr = t->risk0 > 0 ? (nExit - t->nEntry) / t->risk0 : 0.0;
			t->result = how + " " + (rr >= 0 ? "+" : "") + Hash2(rr) + "R";
			S.last = t;
			if (how == "SL" && t->rng)
				t->rng->hide = true;
		};

		auto manage = [&](const TradeP& t) {
			int d = t->d;
			double nl = d == 1 ? L : -H;
			double nh = d == 1 ? H : -L;
			double nc = d * C;
			if (t->state == 1)
			{
				if (nl <= t->nEntry)
				{
					t->state = 2;
					t->tIn = time;
					t->exp = timeClose + (int64_t)(in.maxHold * HOUR_MS);
					if (d == 1) S.lf = true; else S.sf = true;
				}
				else if (nh >= t->nTp1)
				{
					t->state = 3;
					t->result = "cancelled";
					t->tEnd = timeClose;
					S.blocked = std::string(SideTag(d)) + " limit cancelled, target traded first";
				}
				else if (timeClose >= t->exp)
				{
					t->state = 3;
					t->result = "cancelled";
					t->tEnd = timeClose;
					S.blocked = std::string(SideTag(d)) + " limit cancelled, expired";
				}
			}
			else if (t->state == 2 && time > t->tIn)
			{
				if (nl <= t->nStop)
					finish(t, t->beDone ? "BE" : "SL", t->nStop);
				else if (nh >= t->nTp2)
					finish(t, "TP2", t->nTp2);
				else
				{
					if (!t->tp1Hit && nh >= t->nTp1)
					{
						t->tp1Hit = true;
						if (in.useBE) { t->beDone = true; t->nStop = t->nEntry; }
					}
					if (in.useBE && !t->beDone && nh >= t->nBe)
					{
						t->beDone = true;
						t->nStop = t->nEntry;
					}
					if (t->kind == M_SWEEP && in.zoneExit && nc < t->zBot)
						finish(t, "ZONE", nc);
					else if (timeClose >= t->exp)
						finish(t, "EXP", nc);
				}
			}
		};

		auto step = [&](int d) {
			int ix = d == 1 ? 0 : 1;
			RngP r = S.act[ix];
			bool seed = dirOk(d) && i >= SW && S.timeMs[i - SW] > S.blockT[ix] && seedOk(d);
			bool fresh = false;
			if (seed)
			{
				if (!r)
				{
					// Pine newRng(d)
					r = std::make_shared<Rng>();
					int off = d == 1 ? hbA : lbA;
					r->d = d;
					r->nSup = d == 1 ? pLo : -pHi;
					r->tC = S.timeMs[i - SW];
					r->bC = i - SW;
					r->nCrk = d == 1 ? hhA : -llA;
					r->tCrk = S.timeMs[i + off];
					r->bCrk = i + off;
					S.act[ix] = r;
					S.rngs.push_back(r);
					if (S.rngs.size() > 90)
						S.rngs.pop_front();
					fresh = true;
				}
				else if (!r->brk)
					S.blocked = std::string(SideName(d)) + " climax ignored, a range is still open";
			}
			if (!r || fresh)
				return;
			double nl = d == 1 ? L : -H;
			double nh = d == 1 ? H : -L;
			double nc = d * C;
			double no = d * O;
			double tol = in.stTol * atrV;
			double buf = in.bufTicks * tick;
			double pivN = d == 1 ? pHi : -pLo;
			if (timeClose - r->tC > (int64_t)(in.rngHours * HOUR_MS))
				killRng(r, ix, "range expired");
			if (r->stage == 1 && !r->brk)
			{
				if (nl < r->nSup)
				{
					if (r->armed)
					{
						r->brk = true;
						r->tBrk = time;
						r->nSpr = nl;
						r->tSpr = time;
						r->bSpr = i;
						r->nImp = nh;
						r->lowVolBrk = volOk && V < in.lowVol * vAvg;
					}
					else
						killRng(r, ix, "support broke before the range formed");
				}
				else
				{
					if (!r->frozen && nh > r->nCrk)
					{
						r->nCrk = nh;
						r->tCrk = time;
						r->bCrk = i;
					}
					double h = r->nCrk - r->nSup;
					if (!r->frozen && h > in.maxH * atrV)
						killRng(r, ix, "range too tall");
					else
					{
						if (!naD(pivN) && pivN > r->nSup && pivN <= r->nCrk && i - SW > r->bC)
							r->nSwing = pivN;
						bool tallEnough = h >= in.minH * atrV && i > r->bCrk;
						if (r->tSt == 0 && tallEnough && nl <= r->nSup + tol)
						{
							r->tSt = time;
							r->nSt = nl;
							r->frozen = true;
						}
						if (!r->frozen && tallEnough && nc < (r->nSup + r->nCrk) / 2)
							r->frozen = true;
						if (r->frozen && nc > r->nCrk)
							killRng(r, ix, "broke out without a spring");
						else
						{
							bool oldEnough = timeClose - r->tC >= (in.filtered ? in.minRangeMin : 0) * MIN_MS;
							r->armed = r->armed || (r->frozen && h >= in.minH * atrV && (!in.needSt || r->tSt > 0) && oldEnough);
						}
					}
				}
			}
			if (r->stage == 1 && r->brk)
			{
				if (nl < r->nSpr)
				{
					r->nSpr = nl;
					r->tSpr = time;
					r->bSpr = i;
				}
				r->nImp = (std::max)(r->nImp, nh);
				double rngBar = nh - nl;
				bool wide = rngBar >= in.wideAtr * atrV;
				bool lowV = volOk && V < in.lowVol * vAvg;
				bool intent = nc > no && rngBar >= in.medAtr * atrV && volOk && V >= in.highVol * vAvg && nc > r->nSup;
				int64_t winStart = r->qual ? r->tQual : r->tBrk;
				bool inWin = timeClose - winStart <= in.winMin * MIN_MS;
				if (in.mode == M_SPRING)
				{
					bool engulf = i >= 1 && d * sc.Close[i - 1] < d * sc.Open[i - 1] && nc > d * sc.Open[i - 1];
					bool rec = nc > r->nSup && nc > no && (!in.filtered || engulf);
					if (rec)
						openTrade(r, ix, nc, r->nSpr - buf, r->nCrk, false, NA_D, NA_D, 0);
					else if (!inWin)
						killRng(r, ix, "no recovery inside the window");
				}
				else if (in.mode == M_SWEEP)
				{
					double sosLvl = in.sosSwing && !naD(r->nSwing) ? r->nSwing : r->nCrk;
					bool tooDeep = in.filtered && r->nSup - r->nSpr > in.maxSweepAtr * atrV;
					if (tooDeep)
						killRng(r, ix, "sweep too deep");
					else if (nc > sosLvl)
					{
						int span = i - r->bSpr;
						int kz = (std::max)(span, 1);
						int kEnd = (std::max)(2, (std::min)(span, 300));
						for (int k = 2; k <= kEnd; ++k)
						{
							if (k <= span && kz == (std::max)(span, 1))
							{
								bool bear = d * sc.Close[i - k] < d * sc.Open[i - k];
								double gapLow = d == 1 ? sc.Low[i - k + 2] : -sc.High[i - k + 2];
								double candHigh = d == 1 ? sc.High[i - k] : -sc.Low[i - k];
								if (bear && gapLow > candHigh)
									kz = k;
							}
						}
						double zTop = d == 1 ? sc.High[i - kz] : -sc.Low[i - kz];
						double zBot = d == 1 ? sc.Low[i - kz] : -sc.High[i - kz];
						int64_t zT = S.timeMs[i - kz];
						double entN = !in.entryMid ? zTop : (zTop + zBot) / 2;
						double sweepStop = r->nSpr - buf;
						double zoneStop = zBot - buf;
						double stopN = !in.stopZone ? sweepStop : zoneStop;
						double riskTry = entN - stopN;
						if (!in.stopZone && riskTry > 0 && (r->nImp - entN) / riskTry < in.minR)
							stopN = zoneStop;
						r->tSos = time;
						r->nSosPx = nh;
						openTrade(r, ix, entN, stopN, r->nImp, true, zTop, zBot, zT);
					}
					else if (timeClose - r->tBrk > in.sosMin * MIN_MS)
						killRng(r, ix, "no break of the range");
				}
				else
				{
					if (nl < r->nSup && wide && (in.springAny || lowV) && !r->qual)
					{
						r->qual = true;
						r->tQual = time;
						r->bQual = i;
						r->lowVolBrk = lowV;
					}
					if (r->qual)
					{
						if (i > r->bQual)
						{
							if (!in.testThen)
							{
								if (intent)
									openTrade(r, ix, nc, r->nSpr - buf, r->nCrk, false, NA_D, NA_D, 0);
							}
							else
							{
								if (!r->tested)
								{
									if (nl <= r->nSup + tol && nc >= r->nSup && rngBar <= in.narrowAtr * atrV)
									{
										r->tested = true;
										r->tTest = time;
										r->bTest = i;
										r->nTest = nl;
									}
								}
								else if (intent && i > r->bTest)
									openTrade(r, ix, nc, r->nSpr - buf, r->nCrk, false, NA_D, NA_D, 0);
							}
						}
						if (r->stage == 1 && !inWin)
							killRng(r, ix, "no trigger inside the window");
					}
					else if (!inWin)
						killRng(r, ix, "break was not a wide candle");
				}
			}
		};

		// Pine: st.lf := false / st.sf := false, then the confirmed block
		S.lf = false;
		S.sf = false;
		for (size_t q = 0; q < S.trades.size(); ++q)
		{
			TradeP t = S.trades[q];
			if (t->state < 3)
				manage(t);
		}
		step(1);
		step(-1);

		if (alertsOn && !fullRecalc && i == lastClosed)
		{
			const std::string CR = "free script by @arleaynt \xC2\xB7 if you paid for this, you were scammed";
			std::string px = std::string(sc.FormatGraphValue(C, sc.BaseGraphValueFormat).GetChars());
			if (S.lf)
			{
				std::string msg = "WY+ - Long " + std::string(sc.Symbol.GetChars()) + " @ " + px + " \xC2\xB7 " + CR;
				sc.SetAlert(1, i, SCString(msg.c_str()));
			}
			if (S.sf)
			{
				std::string msg = "WY+ - Short " + std::string(sc.Symbol.GetChars()) + " @ " + px + " \xC2\xB7 " + CR;
				sc.SetAlert(2, i, SCString(msg.c_str()));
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
		r_UsedLines = r_UsedLabels = r_UsedBoxes = r_UsedBoxText = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	auto pr = [&](double p) -> std::string { return in.showPrices ? " " + price(p) : std::string(); };
	auto tagText = [&](const std::string& s) -> std::string { return in.showLabels ? s : std::string(); };
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	const std::string DOT = " \xC2\xB7 ";   // " · "

	const int64_t lastTime = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
	const int64_t nowClose = lastTime + barMs;   // Pine time_close on the last bar
	auto inLook = [&](int64_t t) { return lookMs == 0 || nowClose - t <= lookMs; };

	// ---- drawing pass (Pine drawAll() on barstate.islast) ----
	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	std::vector<Ev> evs;

	auto rightTag = [&](int64_t x, double y, const std::string& s, COLORREF c) {
		if (in.showLabels && !s.empty()) labels.push_back(DLabel{ x, y, s, c, AL_LEFT });
	};
	auto leftTag = [&](int64_t x, double y, const std::string& s, COLORREF c) {
		if (in.showLabels && !s.empty()) labels.push_back(DLabel{ x, y, s, c, AL_RIGHT });
	};
	auto evTag = [&](int64_t x, double y, const std::string& s, bool below) {
		if (in.showLabels && in.showEvents) evs.push_back(Ev{ x, y, below, s });
	};
	auto lineTag = [&](const std::string& nm, double rr, double p) -> std::string {
		if (in.sltpText == 0) return std::string();
		if (in.sltpText == 1) return (rr >= 0 ? "+" : "") + Hash2(rr) + "R";
		return nm + pr(p);
	};
	auto phaseOf = [](const Rng& r) -> const char* { return r.stage == 4 ? "D" : r.brk ? "C" : r.armed ? "B" : "A"; };

	auto drawRange = [&](const Rng& r) {
		int d = r.d;
		double pS = d * r.nSup;
		double pC = d * r.nCrk;
		bool live = r.stage == 1;
		bool dead = r.stage == 0;
		int64_t x2 = live ? nowClose : r.tEnd;
		COLORREF kc = dead ? grey : ink;   // Pine color.new(grey, 40): no alpha in Sierra
		if (in.showRange)
		{
			std::string bt = live || in.viewMode == 1 ? std::string(SideName(d)) + " " + phaseOf(r) + (dead ? DOT + r.why : std::string()) : std::string();
			boxes.push_back(DBox{ r.tC, x2, (std::max)(pS, pC), (std::min)(pS, pC), zoneFill, dead ? 94 : zoneTransp, tagText(bt), d == 1 ? 0 : 1 });
			lines.push_back(DLine{ r.tC, x2, pS, pS, kc, 0, 1 });
			lines.push_back(DLine{ r.tCrk, x2, pC, pC, kc, 0, 1 });
			leftTag(r.tC, pS, std::string(d == 1 ? "SUP" : "RES") + pr(pS), kc);
			leftTag(r.tC, pC, std::string(d == 1 ? "CREEK" : "ICE") + pr(pC), kc);
			if (in.viewMode == 1)
				lines.push_back(DLine{ r.tC, x2, (pS + pC) / 2, (pS + pC) / 2, grey, 2, 1 });
		}
		if (!dead)
		{
			evTag(r.tC, pS, d == 1 ? "SC" : "BC", d == 1);
			evTag(r.tCrk, pC, "AR", d == -1);
		}
		if (r.tSt > 0 && !dead)
			evTag(r.tSt, d * r.nSt, "ST", d == 1);
		if (r.brk && !dead)
			evTag(r.tSpr, d * r.nSpr, in.mode == M_SWEEP ? "SWEEP" : d == 1 ? "SPRING" : "UTAD", d == 1);
		if (r.tested && !dead)
			evTag(r.tTest, d * r.nTest, "TEST", d == 1);
		if (r.tSos > 0 && !dead)
			evTag(r.tSos, d * r.nSosPx, d == 1 ? "SOS" : "SOW", d == -1);
	};

	auto drawTrade = [&](const Trade& t) {
		int d = t.d;
		COLORREF c = d == 1 ? longCol : shortCol;
		bool pend = t.state == 1;
		bool lost = t.state == 3 && (t.result.compare(0, 2, "SL") == 0 || t.result == "cancelled");
		COLORREF lc = pend ? c : lost ? grey : c;   // Pine color.new(c, 60) when pending: no alpha
		COLORREF kc = ink;                           // Pine color.new(ink, 60) when pending: no alpha
		int64_t x1 = pend ? t.t0 : t.tIn;
		int64_t x2 = pend ? nowClose + 3 * barMs : t.tIn + 12 * barMs;
		double pe = d * t.nEntry;
		double ps = d * t.nStop0;
		double p1 = d * t.nTp1;
		double p2 = d * t.nTp2;
		double pb = d * t.nBe;
		if (t.kind == M_SWEEP && !naD(t.zTop) && in.showRange && in.viewMode != 2)
		{
			double za = d * t.zTop;
			double zb = d * t.zBot;
			boxes.push_back(DBox{ t.zT, x2, (std::max)(za, zb), (std::min)(za, zb), zoneFill, zoneTransp, tagText(d == 1 ? "DEMAND" : "SUPPLY"), 2 });
			lines.push_back(DLine{ t.zT, x2, (za + zb) / 2, (za + zb) / 2, grey, 2, 1 });
		}
		lines.push_back(DLine{ x1, x2, pe, pe, lc, pend ? 1 : 0, 2 });
		std::string tag = std::string(SideTag(d)) + (t.grade ? " \xE2\x97\x8F" : "") + (in.showSizing ? " " + std::to_string(t.qty) + " contracts = $" + Thousands(t.riskUsd) : std::string()) + (pend ? " LIMIT?" : "");
		rightTag(x2, pe, tag, lc);
		lines.push_back(DLine{ x1, x2, ps, ps, kc, 2, 1 });
		rightTag(x2, ps, lineTag("SL", -1.0, ps), kc);
		lines.push_back(DLine{ x1, x2, p1, p1, kc, 2, 1 });
		rightTag(x2, p1, lineTag("TP1", (t.nTp1 - t.nEntry) / t.risk0, p1), kc);
		if (std::fabs(p2 - p1) >= tick)
		{
			lines.push_back(DLine{ x1, x2, p2, p2, kc, 2, 1 });
			rightTag(x2, p2, lineTag("TP2", (t.nTp2 - t.nEntry) / t.risk0, p2), kc);
		}
		if (in.useBE && in.showBeLine)
		{
			lines.push_back(DLine{ x1, x2, pb, pb, beCol, 2, 1 });
			rightTag(x2, pb, "BE" + pr(pb), beCol);
		}
	};

	{
		const int nT = (int)S.trades.size();
		const int firstId = nT >= in.pastSetups ? S.trades[nT - in.pastSetups]->id : 0;
		int deadShown = 0;
		for (int k = (int)S.rngs.size() - 1; k >= 0; --k)
		{
			const Rng& r = *S.rngs[k];
			bool live = r.stage == 1;
			bool done = r.stage == 4 && r.tradeId >= firstId && inLook(r.tC) && !(in.delStopped && r.hide);
			bool gone = in.viewMode == 1 && r.stage == 0 && deadShown < 3 && inLook(r.tC);
			if (gone)
				deadShown += 1;
			if ((live || done || gone) && in.viewMode != 2)
				drawRange(r);
		}
		for (const TradeP& tp : S.trades)
		{
			const Trade& t = *tp;
			bool keep = t.state < 3 || (t.id >= firstId && inLook(t.t0));
			if (keep && (t.state > 1 || in.showPending))
			{
				bool stoppedOut = t.result.compare(0, 2, "SL") == 0;
				if (!(t.state == 3 && (t.result == "cancelled" || (in.delStopped && stoppedOut))))
					drawTrade(t);
			}
		}
		// Pine flushEv(): merge stage tags on the same side within one bar
		const int n = (int)evs.size();
		for (int a = 0; a < n; ++a)
		{
			bool merged = false;
			for (int b = 0; b < a && !merged; ++b)
			{
				if (!evs[b].s.empty() && evs[b].below == evs[a].below && std::llabs(evs[b].x - evs[a].x) <= barMs)
				{
					if (evs[b].s.find(evs[a].s) == std::string::npos)
						evs[b].s += "/" + evs[a].s;
					merged = true;
				}
			}
			if (merged)
				evs[a].s.clear();
		}
		for (const Ev& e : evs)
			if (!e.s.empty())
				labels.push_back(DLabel{ e.x, e.y, e.s, ink, e.below ? AL_UP : AL_DOWN });
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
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
		t.BeginDateTime = toChart(l.x1);
		t.EndDateTime = toChart(l.x2);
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
	int usedBoxText = 0;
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
		t.BeginDateTime = toChart(b.x1);
		t.EndDateTime = toChart(b.x2);
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.fill;          // Pine border_color = na: border takes the fill colour
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
		if (!b.text.empty())
		{
			// Pine box text (tiny, left aligned, top / bottom / centre)
			s_UseTool x;
			x.Clear();
			x.ChartNumber = sc.ChartNumber;
			x.DrawingType = DRAWING_TEXT;
			x.LineNumber = lineBase + SLOT_BOXTEXT + usedBoxText;
			x.AddMethod = UTAM_ADD_OR_ADJUST;
			x.AddAsUserDrawnDrawing = 0;
			x.Region = sc.GraphRegion;
			x.BeginDateTime = toChart(b.x1);
			x.BeginValue = b.valign == 0 ? b.top : b.valign == 1 ? b.bot : (b.top + b.bot) / 2;
			x.Text = b.text.c_str();
			x.Color = zoneText;
			x.FontSize = 7;
			x.FontFace = "Consolas";
			x.TransparentLabelBackground = 1;
			x.TextAlignment = DT_LEFT | (b.valign == 0 ? DT_TOP : b.valign == 1 ? DT_BOTTOM : DT_VCENTER);
			sc.UseTool(x);
			++usedBoxText;
		}
	}

	const int labelFirst = (std::max)(0, (int)labels.size() - MAX_LABELS);
	int usedLabels = 0;
	for (int k = labelFirst; k < (int)labels.size(); ++k)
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
		t.BeginDateTime = toChart(g.x);
		t.BeginValue = g.y;
		t.Text = g.text.c_str();
		t.Color = g.c;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = g.align == AL_LEFT ? (DT_LEFT | DT_VCENTER) : g.align == AL_RIGHT ? (DT_RIGHT | DT_VCENTER) : g.align == AL_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (showTable)
	{
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 12) key += ' ';
			return key + v + "\n";
		};
		auto sideText = [&](int d) -> std::string {
			const RngP& r = S.act[d == 1 ? 0 : 1];
			if (!dirOk(d)) return "off";
			if (!r) return "waiting for a climax";
			if (r->brk)
				return std::string(in.mode == M_SWEEP ? "swept " : "broke ") + price(d * r->nSpr) + ", waiting for " + (in.mode == M_SWEEP ? std::string("the range break") : in.mode == M_VOLUME ? std::string(r->qual ? "the trigger" : "a wide low volume break") : std::string("a close back inside"));
			if (r->armed)
				return "armed " + price(d * r->nSup) + " \xE2\x80\x93 " + price(d * r->nCrk);
			return "forming " + price(d * r->nSup) + " \xE2\x80\x93 " + price(d * r->nCrk);
		};
		auto clock = [&](int64_t t) -> std::string {
			static const char* MON[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
			SCDateTime c = toChart(t);
			int m = c.GetMonth();
			char buf[32];
			snprintf(buf, sizeof(buf), "%02d %s %02d:%02d", c.GetDay(), MON[(std::min)(11, (std::max)(0, m - 1))], c.GetHour(), c.GetMinute());
			return buf;
		};
		const bool volOkLast = sc.Volume[last] > 0;
		std::string txt = row("Wyckoff+", std::string(ModeName(in.mode)) + DOT + (in.filtered ? "Filtered" : "Core") + (in.mode == M_VOLUME && !volOkLast ? DOT + "no volume data" : std::string()));
		std::string setupText = "-";
		for (const TradeP& t : S.trades)
		{
			if (t->state == 1)
				setupText = std::string(SideTag(t->d)) + " limit " + price(t->d * t->nEntry) + DOT + "SL " + price(t->d * t->nStop) + DOT + "TP " + price(t->d * t->nTp1);
			else if (t->state == 2)
				setupText = std::string(SideTag(t->d)) + " in " + price(t->d * t->nEntry) + DOT + "SL " + price(t->d * t->nStop) + DOT + "TP " + price(t->d * t->nTp1);
		}
		std::string lastText = "-";
		if (S.last)
			lastText = std::string(SideTag(S.last->d)) + " " + S.last->result + DOT + clock(S.last->tEnd);
		txt += row("Long side", sideText(1));
		txt += row("Short side", sideText(-1));
		txt += row("Setup", setupText);
		txt += row("Blocked", S.blocked);
		txt += row("Last", lastText);
		txt += row("Credit", "free" + DOT + "@arleaynt on X");

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = tableSpot == 0 || tableSpot == 1;
		const bool top = tableSpot == 0 || tableSpot == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedPanel = 1;
	}

	// ---- incremental deletion of slots no longer used ----
	const bool fullSweep = fullRecalc || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_LINES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_LABELS);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_BOXTEXT, usedBoxText, r_UsedBoxText, MAX_BOXES);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedBoxText = usedBoxText;
	r_UsedPanel = usedPanel;
}
