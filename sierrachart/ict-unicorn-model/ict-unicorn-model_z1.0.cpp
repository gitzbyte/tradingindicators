#include "sierrachart.h"
SCDLLName("ICT Unicorn Model+ z1.0")

/*
  ICT Unicorn Model+  -  Sierra Chart ACSIL port, version z1.0

  Original: "ICT Unicorn Model+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/ict-unicorn-model/ict-unicorn-model.pine in this repository.
  License:  the original carries the Mozilla Public License 2.0 notice
            (https://mozilla.org/MPL/2.0/) without a copyright line; credit to
            arleay (@arleaynt). This port is a derived work and is distributed
            under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - Swings are pivots of "Swing confirmation" minutes per side; three
      alternating swings with a sweep of the first one and a valid breaker candle
      on the middle swing make a seed (Pine swings / seeds arrays).
    - A seed waits for the structure break, then for a displacement FVG that
      overlaps the breaker (the Unicorn zone); the zone waits for a closed-bar
      rejection retest, then the trade runs to stop or target (Pine setups).
    - All state is updated on closed bars only (Pine barstate.isconfirmed), each
      closed bar once; the drawing pass runs on every update of the last bar
      (Pine barstate.islast), with the forming bar's close time as "now".

  Differences from the Pine version
    - Pivot tie handling (assumption, owner may check): the center bar must be
      strictly higher (lower) than every other bar of the window.
    - "New York session" is two hhmm inputs (start inclusive, end exclusive, New
      York time of the bar open), instead of a Pine session string.
    - "Timeframe Limit" is an input in minutes (Pine input.timeframe).
    - Contract sizing uses Sierra's currency value per tick / tick size as the
      point value (Pine syminfo.pointvalue).
    - Pending lines: Pine fades them to 70% transparency. Sierra lines have no
      alpha, so the colour is blended 70% toward the chart background instead.
      Box fills keep their transparency through the transparency inputs.
    - Box texts (BRK / FVG) are separate text drawings at the box's right edge.
    - Tooltips do not exist in Sierra and are not drawn.
    - The panel (Pine table) is one fixed-position text drawing in a monospace
      font with a panel text colour input; the bold header and cell backgrounds
      are not reproduced.
    - Alerts: sc.SetAlert on the closed bar where Pine's alertcondition would be
      true (not on history), when "Enable alerts" is on.
    - The chart must be a time-based intraday chart (Pine chart.is_standard and
      timeframe.isintraday).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace uni_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
const int64_t NA_T = INT64_MIN;
inline bool naD(double v) { return std::isnan(v); }
inline bool naT(int64_t t) { return t == NA_T; }

struct Swing { int side; double price; int64_t stamp; double blockHi; double blockLo; int64_t blockTime; };

struct Seed
{
	int side; double level; int64_t levelTime; double extreme; int64_t sweepTime;
	double blockHi; double blockLo; int64_t blockTime;
	int64_t broken = NA_T;
	double sweptLevel = NA_D;
	int64_t sweptTime = NA_T;
};

struct Setup
{
	int side = 0;
	double zoneHi = NA_D, zoneLo = NA_D, blockHi = NA_D, blockLo = NA_D;
	int64_t blockTime = NA_T;
	double gapHi = NA_D, gapLo = NA_D;
	int64_t gapTime = NA_T;
	double level = NA_D;
	int64_t levelTime = NA_T, breakTime = NA_T;
	double extreme = NA_D;
	int64_t born = NA_T, lastTouch = NA_T;
	int state = 1;
	double entryPrice = NA_D, stopPrice = NA_D, targetPrice = NA_D;
	int64_t entryTime = NA_T, endTime = NA_T, entryBarTime = NA_T, tp1Time = NA_T;
	double sweptLevel = NA_D;
	int64_t sweptTime = NA_T, sweepTime = NA_T;
};

struct State
{
	std::deque<Swing> swings;
	std::deque<Seed> seeds;
	std::deque<Setup> setups;
	std::string lastEvent = "Waiting for sweep structure";
	// Pine var upHi / upLo / upTime / dnHi / dnLo / dnTime, kept per bar for [n]
	double upHi = NA_D, upLo = NA_D, dnHi = NA_D, dnLo = NA_D;
	int64_t upTime = NA_T, dnTime = NA_T;
	std::vector<double> vUpHi, vUpLo, vDnHi, vDnLo, vAtr;
	std::vector<int64_t> vUpTime, vDnTime, tms;
	double prevClose = NA_D, atr = NA_D, trSum = 0;
	int trN = 0;
	int lastDone = -1;
	int lastAlertBar = -1;

	void Reset()
	{
		swings.clear(); seeds.clear(); setups.clear();
		lastEvent = "Waiting for sweep structure";
		upHi = upLo = dnHi = dnLo = NA_D; upTime = dnTime = NA_T;
		vUpHi.clear(); vUpLo.clear(); vDnHi.clear(); vDnLo.clear(); vAtr.clear();
		vUpTime.clear(); vDnTime.clear(); tms.clear();
		prevClose = NA_D; atr = NA_D; trSum = 0; trN = 0;
		lastDone = -1; lastAlertBar = -1;
	}
};

struct Inp
{
	int direction; int seedMinutes, gapMinutes, retestMinutes; bool bodyRange;
	double displacement; int minGapTicks; double reward; int stopTicks;
	bool sessionFilter; int sessStart, sessEnd;
	int64_t cutoff;
};

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

static COLORREF Fade(COLORREF c, COLORREF bg, int transp)
{
	const double a = 1.0 - transp / 100.0;
	auto mix = [&](int x, int y) { return (int)std::lround(x * a + y * (1.0 - a)); };
	return RGB(mix(GetRValue(c), GetRValue(bg)), mix(GetGValue(c), GetGValue(bg)), mix(GetBValue(c), GetBValue(bg)));
}

// Pine str.tostring(float) with default formatting (trailing zeros trimmed)
static std::string Num(double v)
{
	char buf[64];
	snprintf(buf, sizeof(buf), "%.6f", v);
	std::string s = buf;
	if (s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	return s;
}

} // namespace uni_z10

enum InputIndex
{
	IN_DIRECTION = 0, IN_SWING_MIN, IN_SEED_MIN, IN_GAP_MIN, IN_RETEST_MIN, IN_BREAKER_RANGE, IN_DISPLACEMENT,
	IN_MIN_GAP_TICKS, IN_REWARD, IN_STOP_TICKS,
	IN_SESSION_FILTER, IN_SESS_START, IN_SESS_END,
	IN_MAX_TF, IN_LOOKBACK, IN_MAX_VISIBLE, IN_DISPLAY_MODE, IN_REMOVE_LOSS, IN_ENTRY_MIN,
	IN_SHOW_SIZING, IN_RISK_USD, IN_LONG_COLOR, IN_SHORT_COLOR,
	IN_SHOW_TP1,
	IN_SHOW_SWEEP, IN_SWEEP_COLOR, IN_SWEEP_STYLE, IN_SWEEP_WIDTH, IN_SWEEP_SIZE,
	IN_BREAKER_BULL, IN_BREAKER_BULL_T, IN_BREAKER_BEAR, IN_BREAKER_BEAR_T, IN_BREAKER_BORDER,
	IN_GAP_FILL, IN_GAP_FILL_T, IN_GAP_BORDER,
	IN_SHOW_PENDING, IN_TAIL_MIN,
	IN_SHOW_PANEL, IN_COMPACT,
	IN_ZONE_ON, IN_ZONE_COLOR, IN_ZONE_STYLE, IN_ZONE_WIDTH, IN_ZONE_SIZE,
	IN_CE_ON, IN_CE_COLOR, IN_CE_STYLE, IN_CE_WIDTH, IN_CE_SIZE,
	IN_BRK_ON, IN_BRK_COLOR, IN_BRK_STYLE, IN_BRK_WIDTH, IN_BRK_SIZE,
	IN_FVG_ON, IN_FVG_COLOR, IN_FVG_STYLE, IN_FVG_WIDTH, IN_FVG_SIZE,
	IN_MSS_ON, IN_MSS_COLOR, IN_MSS_STYLE, IN_MSS_WIDTH, IN_MSS_SIZE,
	IN_ENTRY_ON, IN_ENTRY_STYLE, IN_ENTRY_WIDTH, IN_ENTRY_SIZE,
	IN_STOP_ON, IN_STOP_COLOR, IN_STOP_STYLE, IN_STOP_WIDTH, IN_STOP_SIZE,
	IN_TARGET_ON, IN_TARGET_COLOR, IN_TARGET_STYLE, IN_TARGET_WIDTH, IN_TARGET_SIZE,
	IN_PANEL_COLOR, IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: 500 lines, 500 labels, 100 boxes
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 100;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_BOX_TEXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_BOX_TEXT + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slots");

SCSFExport scsf_ICTUnicornModelPlus_z10(SCStudyInterfaceRef sc)
{
	using namespace uni_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxText = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	const char* STYLES = "Dotted;Dashed;Solid";
	const char* SIZES = "Tiny;Small;Normal;Large;Huge";

	if (sc.SetDefaults)
	{
		sc.GraphName = "ICT Unicorn Model+ z1.0";
		sc.StudyDescription = "Port of ICT Unicorn Model+ (Pine v6) by arleay (@arleaynt). Sweep, structure break, breaker / FVG overlap and retest.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		auto styleIn = [&](int idx, const char* name, int def) { sc.Input[idx].Name = name; sc.Input[idx].SetCustomInputStrings(STYLES); sc.Input[idx].SetCustomInputIndex(def); };
		auto sizeIn = [&](int idx, const char* name) { sc.Input[idx].Name = name; sc.Input[idx].SetCustomInputStrings(SIZES); sc.Input[idx].SetCustomInputIndex(0); };
		auto widthIn = [&](int idx, const char* name, int def) { sc.Input[idx].Name = name; sc.Input[idx].SetInt(def); sc.Input[idx].SetIntLimits(1, 4); };
		auto yesNo = [&](int idx, const char* name, int def) { sc.Input[idx].Name = name; sc.Input[idx].SetYesNo(def); };
		auto color = [&](int idx, const char* name, COLORREF def) { sc.Input[idx].Name = name; sc.Input[idx].SetColor(def); };
		auto intIn = [&](int idx, const char* name, int def, int lo, int hi) { sc.Input[idx].Name = name; sc.Input[idx].SetInt(def); sc.Input[idx].SetIntLimits(lo, hi); };

		sc.Input[IN_DIRECTION].Name = "01 Direction";
		sc.Input[IN_DIRECTION].SetCustomInputStrings("Both;Long only;Short only");
		sc.Input[IN_DIRECTION].SetCustomInputIndex(0);
		intIn(IN_SWING_MIN, "01 Swing confirmation (minutes per side)", 3, 1, 60);
		intIn(IN_SEED_MIN, "01 Sweep to break timeout (minutes)", 120, 1, 1440);
		intIn(IN_GAP_MIN, "01 Break to FVG timeout (minutes)", 10, 1, 240);
		intIn(IN_RETEST_MIN, "01 Overlap to retest timeout (minutes)", 60, 1, 1440);
		sc.Input[IN_BREAKER_RANGE].Name = "01 Breaker range";
		sc.Input[IN_BREAKER_RANGE].SetCustomInputStrings("Wick;Body");
		sc.Input[IN_BREAKER_RANGE].SetCustomInputIndex(0);
		sc.Input[IN_DISPLACEMENT].Name = "01 FVG middle body / prior ATR(14)";
		sc.Input[IN_DISPLACEMENT].SetFloat(0.5); sc.Input[IN_DISPLACEMENT].SetFloatLimits(0, 1000);
		intIn(IN_MIN_GAP_TICKS, "01 Minimum FVG (ticks)", 1, 1, 1000000);
		sc.Input[IN_REWARD].Name = "01 Target (R)";
		sc.Input[IN_REWARD].SetFloat(2); sc.Input[IN_REWARD].SetFloatLimits(0.25, 1000);
		intIn(IN_STOP_TICKS, "01 Stop beyond sweep (ticks)", 1, 0, 1000000);

		yesNo(IN_SESSION_FILTER, "02 Filter confirmations by NY session", 0);
		intIn(IN_SESS_START, "02 New York session start (hhmm)", 830, 0, 2359);
		intIn(IN_SESS_END, "02 New York session end (hhmm)", 1100, 0, 2359);

		intIn(IN_MAX_TF, "03 Timeframe limit (min)", 15, 1, 1440);
		sc.Input[IN_LOOKBACK].Name = "03 Lookback";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(1);
		intIn(IN_MAX_VISIBLE, "03 Max visible", 5, 1, 25);
		sc.Input[IN_DISPLAY_MODE].Name = "03 Display";
		sc.Input[IN_DISPLAY_MODE].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_DISPLAY_MODE].SetCustomInputIndex(0);
		yesNo(IN_REMOVE_LOSS, "03 Hide stopped-out setups", 1);
		intIn(IN_ENTRY_MIN, "03 Entry extension (minutes)", 15, 0, 120);

		yesNo(IN_SHOW_SIZING, "04 Show contract sizing", 1);
		sc.Input[IN_RISK_USD].Name = "04 Risk ($)";
		sc.Input[IN_RISK_USD].SetFloat(350); sc.Input[IN_RISK_USD].SetFloatLimits(1, 1e9);
		color(IN_LONG_COLOR, "04 Long", RGB(0x29, 0x62, 0xFF));
		color(IN_SHORT_COLOR, "04 Short", RGB(0xF2, 0x36, 0x45));

		yesNo(IN_SHOW_TP1, "05 TP1 (1R)", 1);

		yesNo(IN_SHOW_SWEEP, "06 Sweep mark", 1);
		color(IN_SWEEP_COLOR, "06 Sweep color", RGB(0, 0, 0));
		styleIn(IN_SWEEP_STYLE, "06 Sweep style", 0);
		widthIn(IN_SWEEP_WIDTH, "06 Sweep width", 1);
		sizeIn(IN_SWEEP_SIZE, "06 Sweep label size");

		color(IN_BREAKER_BULL, "07 Breaker bullish fill", RGB(0x66, 0xBB, 0x6A));
		intIn(IN_BREAKER_BULL_T, "07 Breaker bullish fill transparency (0-100)", 85, 0, 100);
		color(IN_BREAKER_BEAR, "07 Breaker bearish fill", RGB(0xF2, 0x36, 0x45));
		intIn(IN_BREAKER_BEAR_T, "07 Breaker bearish fill transparency (0-100)", 85, 0, 100);
		yesNo(IN_BREAKER_BORDER, "07 Breaker border", 0);

		color(IN_GAP_FILL, "08 FVG fill", RGB(0x78, 0x7B, 0x86));
		intIn(IN_GAP_FILL_T, "08 FVG fill transparency (0-100)", 80, 0, 100);
		yesNo(IN_GAP_BORDER, "08 FVG border", 0);

		yesNo(IN_SHOW_PENDING, "03 Pending overlaps", 0);
		intIn(IN_TAIL_MIN, "03 Past last touch (minutes)", 1, 0, 30);

		yesNo(IN_SHOW_PANEL, "09 Panel", 0);
		yesNo(IN_COMPACT, "09 Compact", 1);

		yesNo(IN_ZONE_ON, "10 Overlap show", 0);
		color(IN_ZONE_COLOR, "10 Overlap color", RGB(0, 0, 0));
		styleIn(IN_ZONE_STYLE, "10 Overlap style", 0);
		widthIn(IN_ZONE_WIDTH, "10 Overlap width", 1);
		sizeIn(IN_ZONE_SIZE, "10 Overlap label size");

		yesNo(IN_CE_ON, "11 Overlap CE show", 0);
		color(IN_CE_COLOR, "11 Overlap CE color", RGB(0, 0, 0));
		styleIn(IN_CE_STYLE, "11 Overlap CE style", 0);
		widthIn(IN_CE_WIDTH, "11 Overlap CE width", 1);
		sizeIn(IN_CE_SIZE, "11 Overlap CE label size");

		yesNo(IN_BRK_ON, "07 Breaker show", 1);
		color(IN_BRK_COLOR, "07 Breaker color", RGB(0, 0, 0));
		styleIn(IN_BRK_STYLE, "07 Breaker style", 0);
		widthIn(IN_BRK_WIDTH, "07 Breaker width", 1);
		sizeIn(IN_BRK_SIZE, "07 Breaker label size");

		yesNo(IN_FVG_ON, "08 FVG show", 1);
		color(IN_FVG_COLOR, "08 FVG color", RGB(0, 0, 0));
		styleIn(IN_FVG_STYLE, "08 FVG style", 0);
		widthIn(IN_FVG_WIDTH, "08 FVG width", 1);
		sizeIn(IN_FVG_SIZE, "08 FVG label size");

		yesNo(IN_MSS_ON, "12 Structure break show", 1);
		color(IN_MSS_COLOR, "12 Structure break color", RGB(0, 0, 0));
		styleIn(IN_MSS_STYLE, "12 Structure break style", 0);
		widthIn(IN_MSS_WIDTH, "12 Structure break width", 1);
		sizeIn(IN_MSS_SIZE, "12 Structure break label size");

		yesNo(IN_ENTRY_ON, "13 Confirmation show", 1);
		styleIn(IN_ENTRY_STYLE, "13 Confirmation style", 2);
		widthIn(IN_ENTRY_WIDTH, "13 Confirmation width", 2);
		sizeIn(IN_ENTRY_SIZE, "13 Confirmation label size");

		yesNo(IN_STOP_ON, "14 Stop show", 1);
		color(IN_STOP_COLOR, "14 Stop color", RGB(0, 0, 0));
		styleIn(IN_STOP_STYLE, "14 Stop style", 0);
		widthIn(IN_STOP_WIDTH, "14 Stop width", 1);
		sizeIn(IN_STOP_SIZE, "14 Stop label size");

		yesNo(IN_TARGET_ON, "05 Target show", 1);
		color(IN_TARGET_COLOR, "05 Target color", RGB(0, 0, 0));
		styleIn(IN_TARGET_STYLE, "05 Target style", 0);
		widthIn(IN_TARGET_WIDTH, "05 Target width", 1);
		sizeIn(IN_TARGET_SIZE, "05 Target label size");

		color(IN_PANEL_COLOR, "09 Panel text color (Sierra only)", RGB(0x36, 0x3A, 0x45));
		yesNo(IN_ALERTS, "15 Enable alerts (Sierra only)", 0);
		return;
	}

	if (sc.LastCallToFunction)
	{
		if (r_State != nullptr) { delete static_cast<State*>(r_State); r_State = nullptr; }
		return;
	}

	// ---- inputs ----
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	auto fontOf = [&](int idx) { return FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[idx].GetIndex()))]; };
	auto styleOf = [&](int idx) { const int s = (int)sc.Input[idx].GetIndex(); return s == 2 ? LINESTYLE_SOLID : s == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };

	Inp in;
	in.direction = (int)sc.Input[IN_DIRECTION].GetIndex();
	const int swingMinutes = sc.Input[IN_SWING_MIN].GetInt();
	in.seedMinutes = sc.Input[IN_SEED_MIN].GetInt();
	in.gapMinutes = sc.Input[IN_GAP_MIN].GetInt();
	in.retestMinutes = sc.Input[IN_RETEST_MIN].GetInt();
	in.bodyRange = (int)sc.Input[IN_BREAKER_RANGE].GetIndex() == 1;
	in.displacement = sc.Input[IN_DISPLACEMENT].GetFloat();
	in.minGapTicks = sc.Input[IN_MIN_GAP_TICKS].GetInt();
	in.reward = sc.Input[IN_REWARD].GetFloat();
	in.stopTicks = sc.Input[IN_STOP_TICKS].GetInt();
	in.sessionFilter = sc.Input[IN_SESSION_FILTER].GetYesNo() != 0;
	const int ss = sc.Input[IN_SESS_START].GetInt(), se = sc.Input[IN_SESS_END].GetInt();
	in.sessStart = (ss / 100) * 60 + ss % 100;
	in.sessEnd = (se / 100) * 60 + se % 100;
	const int maxTf = sc.Input[IN_MAX_TF].GetInt();
	const int lookIdx = (int)sc.Input[IN_LOOKBACK].GetIndex();
	const int maxVisible = sc.Input[IN_MAX_VISIBLE].GetInt();
	const bool fullMode = (int)sc.Input[IN_DISPLAY_MODE].GetIndex() == 1;
	const bool removeLoss = sc.Input[IN_REMOVE_LOSS].GetYesNo() != 0;
	const int entryMinutes = sc.Input[IN_ENTRY_MIN].GetInt();
	const bool showSizing = sc.Input[IN_SHOW_SIZING].GetYesNo() != 0;
	const double riskUsd = sc.Input[IN_RISK_USD].GetFloat();
	const COLORREF longColor = sc.Input[IN_LONG_COLOR].GetColor();
	const COLORREF shortColor = sc.Input[IN_SHORT_COLOR].GetColor();
	const bool showTp1 = sc.Input[IN_SHOW_TP1].GetYesNo() != 0;
	const bool showSweep = sc.Input[IN_SHOW_SWEEP].GetYesNo() != 0;
	const COLORREF sweepColor = sc.Input[IN_SWEEP_COLOR].GetColor();
	const int sweepStyle = styleOf(IN_SWEEP_STYLE), sweepWidth = sc.Input[IN_SWEEP_WIDTH].GetInt(), sweepSize = fontOf(IN_SWEEP_SIZE);
	const COLORREF breakerBull = sc.Input[IN_BREAKER_BULL].GetColor();
	const int breakerBullT = sc.Input[IN_BREAKER_BULL_T].GetInt();
	const COLORREF breakerBear = sc.Input[IN_BREAKER_BEAR].GetColor();
	const int breakerBearT = sc.Input[IN_BREAKER_BEAR_T].GetInt();
	const bool breakerBorder = sc.Input[IN_BREAKER_BORDER].GetYesNo() != 0;
	const COLORREF gapFill = sc.Input[IN_GAP_FILL].GetColor();
	const int gapFillT = sc.Input[IN_GAP_FILL_T].GetInt();
	const bool gapBorder = sc.Input[IN_GAP_BORDER].GetYesNo() != 0;
	const bool showPending = sc.Input[IN_SHOW_PENDING].GetYesNo() != 0;
	const int tailMinutes = sc.Input[IN_TAIL_MIN].GetInt();
	const bool showPanel = sc.Input[IN_SHOW_PANEL].GetYesNo() != 0;
	const bool compact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	const bool zoneOn = sc.Input[IN_ZONE_ON].GetYesNo() != 0;
	const COLORREF zoneColor = sc.Input[IN_ZONE_COLOR].GetColor();
	const int zoneStyle = styleOf(IN_ZONE_STYLE), zoneWidth = sc.Input[IN_ZONE_WIDTH].GetInt(), zoneSize = fontOf(IN_ZONE_SIZE);
	const bool ceOn = sc.Input[IN_CE_ON].GetYesNo() != 0;
	const COLORREF ceColor = sc.Input[IN_CE_COLOR].GetColor();
	const int ceStyle = styleOf(IN_CE_STYLE), ceWidth = sc.Input[IN_CE_WIDTH].GetInt(), ceSize = fontOf(IN_CE_SIZE);
	const bool breakerOn = sc.Input[IN_BRK_ON].GetYesNo() != 0;
	const COLORREF breakerColor = sc.Input[IN_BRK_COLOR].GetColor();
	const int breakerStyle = styleOf(IN_BRK_STYLE), breakerWidth = sc.Input[IN_BRK_WIDTH].GetInt(), breakerSize = fontOf(IN_BRK_SIZE);
	const bool fvgOn = sc.Input[IN_FVG_ON].GetYesNo() != 0;
	const COLORREF fvgColor = sc.Input[IN_FVG_COLOR].GetColor();
	const int fvgStyle = styleOf(IN_FVG_STYLE), fvgWidth = sc.Input[IN_FVG_WIDTH].GetInt(), fvgSize = fontOf(IN_FVG_SIZE);
	const bool structureOn = sc.Input[IN_MSS_ON].GetYesNo() != 0;
	const COLORREF structureColor = sc.Input[IN_MSS_COLOR].GetColor();
	const int structureStyle = styleOf(IN_MSS_STYLE), structureWidth = sc.Input[IN_MSS_WIDTH].GetInt(), structureSize = fontOf(IN_MSS_SIZE);
	const bool entryOn = sc.Input[IN_ENTRY_ON].GetYesNo() != 0;
	const int entryStyle = styleOf(IN_ENTRY_STYLE), entryWidth = sc.Input[IN_ENTRY_WIDTH].GetInt(), entrySize = fontOf(IN_ENTRY_SIZE);
	const bool stopOn = sc.Input[IN_STOP_ON].GetYesNo() != 0;
	const COLORREF stopColor = sc.Input[IN_STOP_COLOR].GetColor();
	const int stopStyle = styleOf(IN_STOP_STYLE), stopWidth = sc.Input[IN_STOP_WIDTH].GetInt(), stopSize = fontOf(IN_STOP_SIZE);
	const bool targetOn = sc.Input[IN_TARGET_ON].GetYesNo() != 0;
	const COLORREF targetColor = sc.Input[IN_TARGET_COLOR].GetColor();
	const int targetStyle = styleOf(IN_TARGET_STYLE), targetWidth = sc.Input[IN_TARGET_WIDTH].GetInt(), targetSize = fontOf(IN_TARGET_SIZE);
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;
	const COLORREF bg = [&]() { uint32_t c = 0, w = 0; SubgraphLineStyles ls = LINESTYLE_SOLID; sc.GetGraphicsSetting(sc.ChartNumber, n_ACSIL::GRAPHICS_SETTING_CHART_BACKGROUND, c, w, ls); return (COLORREF)c; }();

	const double mintick = sc.TickSize;
	const int tfSecondsI = sc.SecondsPerBar;
	const double tfSeconds = tfSecondsI > 0 ? tfSecondsI : 60.0;
	const int strength = (int)(std::max)(1.0, std::ceil(swingMinutes * 60.0 / tfSeconds));
	const bool eligible = tfSecondsI > 0 && tfSecondsI < 86400 && tfSecondsI <= maxTf * 60 && strength <= 500;
	const int s = (std::min)(strength, 500);   // safeStrength
	const int64_t chartMs = (int64_t)tfSeconds * 1000;
	const int64_t tailMs = (int64_t)tailMinutes * 60000;
	const double pointValue = sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 0.0;

	if (r_State == nullptr) r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	if ((int)S.tms.size() > sc.ArraySize) S.tms.resize(sc.ArraySize);
	for (int i = (int)S.tms.size(); i <= last; ++i)
		S.tms.push_back(UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC)));
	const int64_t lastBarMs = S.tms[last];
	const int days = lookIdx == 0 ? 1 : lookIdx == 1 ? 7 : 30;
	in.cutoff = lookIdx == 3 ? 0 : lastBarMs - (int64_t)days * 86400000;

	// ---- closed bars (Pine barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const int64_t time = S.tms[i];
		const int64_t timeClose = time + chartMs;

		// ATR(14) on every bar
		{
			const double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
			S.prevClose = C;
			if (naD(S.atr)) { S.trSum += tr; S.trN += 1; if (S.trN == 14) S.atr = S.trSum / 14.0; }
			else S.atr = (S.atr * 13.0 + tr) / 14.0;
		}
		// last up / down candle (Pine var upHi ... dnTime)
		if (C > O) { S.upHi = in.bodyRange ? C : H; S.upLo = in.bodyRange ? O : L; S.upTime = time; }
		if (C < O) { S.dnHi = in.bodyRange ? O : H; S.dnLo = in.bodyRange ? C : L; S.dnTime = time; }
		S.vAtr.resize(i + 1, NA_D); S.vAtr[i] = S.atr;
		S.vUpHi.resize(i + 1, NA_D); S.vUpHi[i] = S.upHi;
		S.vUpLo.resize(i + 1, NA_D); S.vUpLo[i] = S.upLo;
		S.vDnHi.resize(i + 1, NA_D); S.vDnHi[i] = S.dnHi;
		S.vDnLo.resize(i + 1, NA_D); S.vDnLo[i] = S.dnLo;
		S.vUpTime.resize(i + 1, NA_T); S.vUpTime[i] = S.upTime;
		S.vDnTime.resize(i + 1, NA_T); S.vDnTime[i] = S.dnTime;

		if (!eligible)
			continue;

		bool longSignal = false, shortSignal = false;
		bool inSession = true;
		if (in.sessionFilter)
		{
			const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK);
			const int m = ny.GetHour() * 60 + ny.GetMinute();
			inSession = in.sessStart <= in.sessEnd ? (m >= in.sessStart && m < in.sessEnd) : (m >= in.sessStart || m < in.sessEnd);
		}

		// pivots
		double ph = NA_D, pl = NA_D;
		if (i >= 2 * s)
		{
			const int m = i - s;
			bool isHi = true, isLo = true;
			for (int k = i - 2 * s; k <= i; ++k)
			{
				if (k == m) continue;
				if (!(sc.High[m] > sc.High[k])) isHi = false;
				if (!(sc.Low[m] < sc.Low[k])) isLo = false;
			}
			if (isHi) ph = sc.High[m];
			if (isLo) pl = sc.Low[m];
		}

		if (!naD(ph) != !naD(pl))
		{
			const int side = !naD(ph) ? 1 : -1;
			const double px = side == 1 ? ph : pl;
			const int j = i - s;
			Swing sw{ side, px, S.tms[j], side == 1 ? S.vUpHi[j] : S.vDnHi[j], side == 1 ? S.vUpLo[j] : S.vDnLo[j], side == 1 ? S.vUpTime[j] : S.vDnTime[j] };
			bool changed = false;
			if (S.swings.empty())
			{
				S.swings.push_back(sw);
				changed = true;
			}
			else
			{
				const Swing& prev = S.swings.back();
				if (prev.side != side) { S.swings.push_back(sw); changed = true; }
				else if (side * px > side * prev.price) { S.swings.back() = sw; changed = true; }
			}
			if (S.swings.size() > 3)
				S.swings.pop_front();
			if (changed && S.swings.size() == 3)
			{
				const Swing a = S.swings[0], b = S.swings[1], c = S.swings[2];
				const int tradeSide = -c.side;
				const bool sweep = c.side * c.price > c.side * a.price;
				const bool allowed = in.direction == 0 || (tradeSide == 1 ? in.direction == 1 : in.direction == 2);
				const bool validBlock = !naT(b.blockTime) && b.blockTime > a.stamp && b.blockTime <= b.stamp && b.blockHi > b.blockLo;
				if (sweep && allowed && validBlock)
				{
					for (int q = (int)S.seeds.size() - 1; q >= 0; --q)
						if (S.seeds[q].side == tradeSide)
							S.seeds.erase(S.seeds.begin() + q);
					Seed sd{ tradeSide, b.price, b.stamp, c.price, c.stamp, b.blockHi, b.blockLo, b.blockTime };
					sd.sweptLevel = a.price;
					sd.sweptTime = a.stamp;
					S.seeds.push_back(sd);
					S.lastEvent = tradeSide == 1 ? "Sell-side swept; waiting for break" : "Buy-side swept; waiting for break";
				}
			}
		}

		for (int q = (int)S.setups.size() - 1; q >= 0; --q)
		{
			Setup& st = S.setups[q];
			bool removed = false;
			if (st.state == 1)
			{
				const bool expired = timeClose > st.born + (int64_t)in.retestMinutes * 60000;
				const bool invalid = st.side == 1 ? (L < st.zoneLo || L <= st.extreme) : (H > st.zoneHi || H >= st.extreme);
				const bool touch = L <= st.zoneHi && H >= st.zoneLo;
				const bool rejection = st.side == 1 ? (C > st.zoneHi && C > O) : (C < st.zoneLo && C < O);
				if (expired || invalid)
				{
					S.setups.erase(S.setups.begin() + q);
					removed = true;
					S.lastEvent = expired ? "Pending overlap expired" : "Pending overlap invalidated";
				}
				else if (timeClose > st.born && touch)
				{
					st.lastTouch = timeClose;
					if (rejection)
					{
						if (inSession)
						{
							st.state = 2;
							st.entryPrice = C;
							st.stopPrice = st.extreme - st.side * in.stopTicks * mintick;
							st.targetPrice = C + st.side * std::fabs(C - st.stopPrice) * in.reward;
							st.entryTime = timeClose;
							st.entryBarTime = time;
							longSignal = longSignal || st.side == 1;
							shortSignal = shortSignal || st.side == -1;
							S.lastEvent = st.side == 1 ? "UNI+ confirmed" : "UNI- confirmed";
						}
						else
						{
							S.setups.erase(S.setups.begin() + q);
							removed = true;
							S.lastEvent = "Retest blocked by NY session; spent";
						}
					}
				}
			}
			else if (st.state == 2 && timeClose > st.entryTime)
			{
				const bool stopped = st.side == 1 ? L <= st.stopPrice : H >= st.stopPrice;
				const bool targeted = st.side == 1 ? H >= st.targetPrice : L <= st.targetPrice;
				if (L <= st.zoneHi && H >= st.zoneLo)
					st.lastTouch = timeClose;
				const double firstTarget = st.entryPrice + st.side * std::fabs(st.entryPrice - st.stopPrice);
				const bool touchedFirst = st.side == 1 ? H >= firstTarget : L <= firstTarget;
				if (naT(st.tp1Time) && touchedFirst && !stopped)
					st.tp1Time = timeClose;
				if (stopped || targeted)
				{
					st.state = stopped ? 4 : 3;
					st.endTime = timeClose;
				}
			}
			// Pine reads the removed setup here through its old reference; it still
			// has state 1, so Pine never removes it twice. Skip it the same way.
			if (!removed && st.state != 1 && st.born < in.cutoff)
				S.setups.erase(S.setups.begin() + q);
		}

		for (int q = (int)S.seeds.size() - 1; q >= 0; --q)
		{
			Seed& sd = S.seeds[q];
			const bool invalid = sd.side == 1 ? L <= sd.extreme : H >= sd.extreme;
			const bool expired = naT(sd.broken) ? timeClose > sd.sweepTime + (int64_t)in.seedMinutes * 60000 : timeClose > sd.broken + (int64_t)in.gapMinutes * 60000;
			if (invalid || expired)
			{
				S.seeds.erase(S.seeds.begin() + q);
				continue;
			}
			const bool broke = sd.side == 1 ? C > (std::max)(sd.level, sd.blockHi) : C < (std::min)(sd.level, sd.blockLo);
			if (naT(sd.broken) && broke)
			{
				sd.broken = timeClose;
				S.lastEvent = "Structure broken; waiting for overlap";
			}
			if (!naT(sd.broken) && i >= 2)
			{
				const double H2 = sc.High[i - 2], L2 = sc.Low[i - 2];
				const double C1 = sc.Close[i - 1], O1 = sc.Open[i - 1];
				const double atr2 = S.vAtr[i - 2];
				const bool gap = sd.side == 1 ? L - H2 >= in.minGapTicks * mintick : L2 - H >= in.minGapTicks * mintick;
				const bool drive = sd.side * (C1 - O1) > 0 && std::fabs(C1 - O1) >= atr2 * in.displacement;
				const bool sameLeg = S.tms[i - 2] >= sd.sweepTime && timeClose >= sd.broken;
				if (gap && drive && sameLeg)
				{
					const double gapHi = sd.side == 1 ? L : L2;
					const double gapLo = sd.side == 1 ? H2 : H;
					const double zoneHi = (std::min)(sd.blockHi, gapHi);
					const double zoneLo = (std::max)(sd.blockLo, gapLo);
					const bool leftZone = sd.side == 1 ? C > zoneHi : C < zoneLo;
					if (zoneHi - zoneLo >= mintick && leftZone)
					{
						for (int j = (int)S.setups.size() - 1; j >= 0; --j)
							if (S.setups[j].state == 1 && S.setups[j].side == sd.side)
								S.setups.erase(S.setups.begin() + j);
						Setup ns;
						ns.side = sd.side; ns.zoneHi = zoneHi; ns.zoneLo = zoneLo;
						ns.blockHi = sd.blockHi; ns.blockLo = sd.blockLo; ns.blockTime = sd.blockTime;
						ns.gapHi = gapHi; ns.gapLo = gapLo; ns.gapTime = S.tms[i - 2];
						ns.level = sd.level; ns.levelTime = sd.levelTime; ns.breakTime = sd.broken;
						ns.extreme = sd.extreme; ns.born = timeClose; ns.lastTouch = timeClose;
						ns.sweptLevel = sd.sweptLevel; ns.sweptTime = sd.sweptTime; ns.sweepTime = sd.sweepTime;
						S.setups.push_back(ns);
						S.seeds.erase(S.seeds.begin() + q);
						S.lastEvent = "Overlap ready; waiting for retest";
					}
				}
			}
		}

		if (alertsOn && (longSignal || shortSignal) && i == lastClosed && !sc.IsFullRecalculation && i != S.lastAlertBar)
		{
			S.lastAlertBar = i;
			// manual looping: the alert needs the bar index (sc.Index is an auto-loop value)
			const std::string closeTxt(sc.FormatGraphValue(C, sc.BaseGraphValueFormat).GetChars());
			SCString msg;
			if (longSignal)
			{
				msg.Format("UNI+ confirmed | %s | close %s", sc.Symbol.GetChars(), closeTxt.c_str());
				sc.SetAlert(1, i, msg);
			}
			if (shortSignal)
			{
				msg.Format("UNI- confirmed | %s | close %s", sc.Symbol.GetChars(), closeTxt.c_str());
				sc.SetAlert(1, i, msg);
			}
		}
	}

	// ---- HideStudy ----
	const int lineBase = 75000000 + 27 * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedLabels = r_UsedBoxes = r_UsedBoxText = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	(void)price;

	int usedLines = 0, usedLabels = 0, usedBoxes = 0, usedBoxText = 0;

	// Pine f_line()
	auto fLine = [&](int64_t leftTime, int64_t rightTime, double y, const std::string& caption, COLORREF col, int style, int width, int size, bool pending, bool rightLabel) {
		const COLORREF ink = pending ? Fade(col, bg, 70) : col;
		const int64_t finish = (std::max)(leftTime + 1, rightTime);
		if (usedLines < MAX_LINES)
		{
			s_UseTool t;
			t.Clear();
			t.ChartNumber = sc.ChartNumber;
			t.DrawingType = DRAWING_LINE;
			t.LineNumber = lineBase + SLOT_LINES + usedLines;
			t.AddMethod = UTAM_ADD_OR_ADJUST;
			t.AddAsUserDrawnDrawing = 0;
			t.Region = sc.GraphRegion;
			t.BeginDateTime = toChart(leftTime);
			t.EndDateTime = toChart(finish);
			t.BeginValue = y;
			t.EndValue = y;
			t.Color = ink;
			t.LineWidth = width;
			t.LineStyle = (SubgraphLineStyles)(pending ? LINESTYLE_DASH : style);
			sc.UseTool(t);
			++usedLines;
		}
		if (!caption.empty() && usedLabels < MAX_LABELS)
		{
			s_UseTool g;
			g.Clear();
			g.ChartNumber = sc.ChartNumber;
			g.DrawingType = DRAWING_TEXT;
			g.LineNumber = lineBase + SLOT_LABELS + usedLabels;
			g.AddMethod = UTAM_ADD_OR_ADJUST;
			g.AddAsUserDrawnDrawing = 0;
			g.Region = sc.GraphRegion;
			g.BeginDateTime = toChart(rightLabel ? finish : (leftTime + finish) / 2);
			g.BeginValue = y;
			g.Text = caption.c_str();
			g.Color = ink;
			g.FontSize = size;
			g.FontFace = "Consolas";
			g.TransparentLabelBackground = 1;
			g.TextAlignment = rightLabel ? (DT_LEFT | DT_VCENTER) : (DT_CENTER | DT_VCENTER);
			sc.UseTool(g);
			++usedLabels;
		}
	};
	auto fBox = [&](int64_t left, double top, int64_t right, double bottom, COLORREF fill, int transp, bool border, COLORREF borderCol, int width, int style,
		const char* txt, COLORREF txtCol, int size, bool txtTop) {
		if (usedBoxes >= MAX_BOXES) return;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(left);
		t.EndDateTime = toChart(right);
		t.BeginValue = top;
		t.EndValue = bottom;
		t.Color = border ? borderCol : fill;
		t.SecondaryColor = fill;
		t.TransparencyLevel = transp;
		t.LineWidth = border ? width : 0;
		t.LineStyle = (SubgraphLineStyles)(style);
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
		// box text, right aligned, bottom (BRK) or top (FVG) of the box
		s_UseTool g;
		g.Clear();
		g.ChartNumber = sc.ChartNumber;
		g.DrawingType = DRAWING_TEXT;
		g.LineNumber = lineBase + SLOT_BOX_TEXT + usedBoxText;
		g.AddMethod = UTAM_ADD_OR_ADJUST;
		g.AddAsUserDrawnDrawing = 0;
		g.Region = sc.GraphRegion;
		g.BeginDateTime = toChart(right);
		g.BeginValue = txtTop ? top : bottom;
		g.Text = txt;
		g.Color = txtCol;
		g.FontSize = size;
		g.FontFace = "Consolas";
		g.TransparentLabelBackground = 1;
		g.TextAlignment = DT_RIGHT | (txtTop ? DT_TOP : DT_BOTTOM);
		sc.UseTool(g);
		++usedBoxText;
	};

	const int64_t nowClose = lastBarMs + chartMs;   // time_close of the last bar
	int shown = 0;
	if (eligible)
	{
		for (int q = (int)S.setups.size() - 1; q >= 0; --q)
		{
			const Setup& st = S.setups[q];
			const bool pending = st.state == 1;
			if (!(shown < maxVisible && st.born >= in.cutoff && (!pending || showPending) && (!removeLoss || st.state != 4)))
				continue;
			shown += 1;
			const int64_t zoneEnd = st.lastTouch + tailMs;
			const int64_t tradeEnd = naT(st.endTime) ? nowClose : st.endTime;
			const int64_t entryStart = naT(st.entryBarTime) ? st.born : st.entryBarTime;
			const int64_t entryEnd = (naT(st.entryTime) ? st.born : st.entryTime) + (int64_t)entryMinutes * 60000;
			const double riskPoints = std::fabs(st.entryPrice - st.stopPrice);
			const double perContract = riskPoints * pointValue;
			const int contracts = !naD(perContract) && perContract > 0 ? (int)std::floor(riskUsd / perContract) : 0;
			const COLORREF entryInk = st.side == 1 ? longColor : shortColor;
			const std::string tag = st.side == 1 ? "UNI+" : "UNI-";
			std::string sizing;
			if (showSizing)
			{
				char buf[96];
				snprintf(buf, sizeof(buf), " %d%s = $%lld", contracts, contracts == 1 ? " contract" : " contracts", (long long)std::llround(contracts * (naD(perContract) ? 0.0 : perContract)));
				sizing = buf;
			}
			if (pending)
			{
				if (entryOn)
					fLine(st.born, zoneEnd, st.side == 1 ? st.zoneHi : st.zoneLo, tag + " pending", entryInk, LINESTYLE_DASH, entryWidth, entrySize, true, true);
			}
			else
			{
				if (entryOn)
					fLine(entryStart, entryEnd, st.entryPrice, tag + sizing, entryInk, entryStyle, entryWidth, entrySize, false, true);
				if (stopOn)
					fLine(entryStart, tradeEnd, st.stopPrice, "SL", stopColor, stopStyle, stopWidth, stopSize, false, true);
				if (targetOn)
				{
					fLine(entryStart, tradeEnd, st.targetPrice, "TP2 " + Num(in.reward) + "R", targetColor, targetStyle, targetWidth, targetSize, false, true);
					if (showTp1 && in.reward > 1)
						fLine(entryStart, naT(st.tp1Time) ? tradeEnd : st.tp1Time, st.entryPrice + st.side * riskPoints, "TP1", targetColor, targetStyle, targetWidth, targetSize, false, true);
				}
				if (showSweep && !naT(st.sweptTime))
					fLine(st.sweptTime, st.sweepTime, st.sweptLevel, "$$$", sweepColor, sweepStyle, sweepWidth, sweepSize, false, false);
			}
			if (fullMode)
			{
				const int64_t contextEnd = pending ? zoneEnd : st.lastTouch;
				if (zoneOn)
				{
					fLine(st.born, zoneEnd, st.zoneHi, "UNI", zoneColor, zoneStyle, zoneWidth, zoneSize, pending, true);
					fLine(st.born, zoneEnd, st.zoneLo, "", zoneColor, zoneStyle, zoneWidth, zoneSize, pending, false);
				}
				if (ceOn)
					fLine(st.born, zoneEnd, (st.zoneHi + st.zoneLo) / 2, "CE", ceColor, ceStyle, ceWidth, ceSize, pending, true);
				if (breakerOn)
					fBox(st.blockTime, st.blockHi, contextEnd, st.blockLo, st.side == 1 ? breakerBull : breakerBear, st.side == 1 ? breakerBullT : breakerBearT,
						breakerBorder, breakerColor, breakerWidth, breakerStyle, "BRK", breakerColor, breakerSize, false);
				if (fvgOn)
					fBox(st.gapTime, st.gapHi, contextEnd, st.gapLo, gapFill, gapFillT, gapBorder, fvgColor, fvgWidth, fvgStyle, "FVG", fvgColor, fvgSize, true);
				if (structureOn)
					fLine(st.levelTime, st.breakTime, st.level, "MSS", structureColor, structureStyle, structureWidth, structureSize, pending, false);
			}
		}
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (showPanel)
	{
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 10) key += ' ';
			return key + v + "\n";
		};
		const std::string status = tfSecondsI <= 0 ? "Use standard candles" : !eligible ? "Timeframe outside limit" : S.lastEvent;
		std::string txt = row("UNICORN+", eligible ? "READY" : "HIDDEN");
		txt += row("State", status);
		if (!compact)
		{
			txt += row("Sequence", "Sweep > MSS > BRK/FVG > retest");
			txt += row("Swings", Num(s * tfSeconds / 60) + "m per side; confirmed only");
		}
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		t.BeginDateTime = 98.0;
		t.BeginValue = 98.0;
		t.TextAlignment = DT_RIGHT | DT_TOP;
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = 8;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedPanel = 1;
	}

	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		const int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_LINES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_LABELS);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_BOX_TEXT, usedBoxText, r_UsedBoxText, MAX_BOXES);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedBoxText = usedBoxText;
	r_UsedPanel = usedPanel;
}
