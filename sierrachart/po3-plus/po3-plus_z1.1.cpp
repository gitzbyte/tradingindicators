#include "sierrachart.h"
SCDLLName("PO3 Plus z1.1")

/*
  PO3 Plus  -  Sierra Chart ACSIL port, version z1.1

  Original: "PO3 Plus" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/po3-plus/po3-plus.pine in this repository.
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
                       - Alerts now pass the bar index to sc.SetAlert, so
                         they fire on the bar that triggered them (the study
                         loops over bars itself, and the short form uses
                         sc.Index).

  How the port maps the Pine script
    - The PO3 candle key (30m / 1H / 4H from 18:00 / daily / weekly, New York
      clock) is computed per bar from the bar time converted to New York time.
    - Candles, swings, range seeding, setups and trades are updated once per
      closed bar, in order (Pine `barstate.isconfirmed`). Pine `x[n]` history is
      read straight from the chart arrays.
    - The drawing pass and the table are rebuilt on every update of the last
      bar (Pine `barstate.islast`), using that bar's close and time_close like
      Pine. The Pine limits (300 lines, 300 labels, 300 boxes) are applied by
      keeping only the newest objects of the pass.

  Differences from the Pine version (Sierra has no direct equivalent)
    - Box text (Pine box `text`) is drawn as a separate text drawing anchored at
      the matching box corner / edge.
    - Line and text colours with transparency (Pine color.new(..., 30/35/45/60),
      the candle frame) are drawn at full colour; Sierra line and text drawings
      have no alpha. Box fills keep their transparency through the inputs.
    - Tooltips do not exist in Sierra. The trade note (contracts, $ risk) only
      appeared in tooltips, so "Risk per trade $" is not ported.
    - Weekly PO3 key: New York calendar weeks starting Sunday, also split on
      1 January (the key is year * 100 + week). Pine's weekofyear numbering is
      not documented; check if your weekly candles should start Monday.
    - ta.pivothigh / ta.pivotlow (assumption): the centre bar must be strictly
      higher (lower) than every other bar in the window.
    - Alerts: Pine alertcondition / alert() fire on the bar close of an entry.
      The port calls sc.SetAlert on the bar that just closed, only in real time
      (never while history is calculated), when "Alerts on entry" is enabled.
    - The table is one fixed-position text drawing in a monospace font with a
      panel text colour input (no cell backgrounds).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace po3p_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t MIN_MS = 60000;

// Pine label styles
enum { AL_LEFT = 0, AL_UP, AL_DOWN };

struct Pv { double p; int64_t t; bool taken; };
struct Po { int64_t t0; int64_t t1; double o, hi, lo; int64_t key; };

struct Setup
{
	int id = 0;
	int dir = 0;
	int state = 1;
	double rHi = NA_D, rLo = NA_D;
	int64_t rT0 = NA_T;
	int rBars = 0;
	double mo = NA_D;
	int64_t poKey = 0;
	int64_t manT0 = NA_T;
	double manExt = NA_D;
	int64_t manExtT = NA_T;
	int64_t retT = NA_T;
	double origin = NA_D;
	int64_t originT = NA_T;
	std::deque<double> fvTop, fvBot;
	std::deque<int64_t> fvT;
	double trigTop = NA_D, trigBot = NA_D;
	int64_t trigT = NA_T;
	std::string how;
	double entry = NA_D, stop = NA_D, stop0 = NA_D, tp1 = NA_D, tp2 = NA_D;
	std::string n1, n2;
	bool tp1Hit = false;
	int64_t t0 = NA_T;
	int64_t endT = NA_T;
	std::string why;
	std::string result;
};

struct State
{
	std::deque<Setup> setups;
	std::deque<Pv> pHi, pLo;
	std::deque<Po> candles;
	std::string blocked = "-";
	int lastId = 0;          // Pine st.last (0 = na)
	Setup lastGone;          // copy of st.last if it was trimmed from setups
	bool lastGoneSet = false;
	int nextId = 1;
	double poO = NA_D;
	int64_t poT = NA_T;
	int poBar = 0;
	bool hasPrevKey = false;
	int64_t prevKey = 0;
	// ATR(14) (Pine ta.atr: RMA of true range, seeded with an SMA)
	double prevClose = NA_D, atr = NA_D, trSum = 0;
	int trCount = 0;
	int lastDone = -1;

	void Reset() { *this = State(); }
};

struct Inputs
{
	int po3; bool gate; int entryMode; int targetMode; double rr;
	int rangeMin, rangeMax; double rangeAtr; int driftPct; double dispAtr;
	int manipMin, entryWin, legStrength; bool useBE; int tfLimit;
	bool full, showFrame, showOpen, showBoxes, showLeg, showTrades, showProj, showPending, showPrices, showLabels;
	int framesKept, maxSetups;
};

enum { EM_INV = 0, EM_RETEST, EM_EITHER };
enum { TM_2R = 0, TM_LIQ, TM_SD };
static const char* PO3_NAME[] = { "30m", "1H", "4H", "Daily", "Weekly" };

// ---------- date helpers (Sierra serial date: days since 1899-12-30) ----------

static void CivilFromSerial(int serial, int& y, int& m, int& d)
{
	int64_t z = (int64_t)serial - 25569 + 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const int64_t doe = z - era * 146097;
	const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const int64_t mp = (5 * doy + 2) / 153;
	d = (int)(doy - (153 * mp + 2) / 5 + 1);
	m = (int)(mp < 10 ? mp + 3 : mp - 9);
	y = (int)(yoe + era * 400 + (m <= 2 ? 1 : 0));
}

static int SerialFromCivil(int y, int m, int d)
{
	y -= m <= 2 ? 1 : 0;
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const int64_t yoe = y - era * 400;
	const int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
	const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return (int)(era * 146097 + doe - 719468 + 25569);
}

inline int DayOfWeekSun0(int serial) { return (int)(((int64_t)serial % 7 + 7 + 6) % 7); }

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

// Pine poKey (New York clock)
static int64_t PoKey(int po3, const SCDateTime& ny)
{
	const int date = ny.GetDate();
	const int mNow = ny.GetTimeInSeconds() / 60;
	int y, m, d;
	CivilFromSerial(date, y, m, d);
	const int64_t dKey = (int64_t)y * 10000 + m * 100 + d;
	const int slot4 = (mNow >= 1080 ? mNow - 1080 : mNow + 360) / 240;
	if (po3 == 0) return dKey * 100 + mNow / 30;
	if (po3 == 1) return dKey * 100 + mNow / 60;
	if (po3 == 2) return dKey * 100 + slot4;
	if (po3 == 3) return dKey;
	// weekofyear: weeks start Sunday, week 1 contains 1 January (see header)
	const int jan1 = SerialFromCivil(y, 1, 1);
	const int week = (date - jan1 + DayOfWeekSun0(jan1)) / 7 + 1;
	return (int64_t)y * 100 + week;
}

// Pine str.tostring(x, "#.##")
static std::string Hash2(double x)
{
	char buf[64];
	snprintf(buf, sizeof(buf), "%.2f", x);
	std::string s = buf;
	if (s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s;
}

inline const char* SigOf(int d) { return d == 1 ? "P3+" : "P3-"; }

// Pine sdLvl()
inline double sdLvl(const Setup& s, double k) { return s.origin + s.dir * k * std::fabs(s.manExt - s.origin); }

// ---------- drawing collection ----------

struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string tx; COLORREF c; int al; };
struct DBox
{
	int64_t x1, x2; double top, bot;
	COLORREF fill; int transp;
	bool border; COLORREF bc; int bst;
	std::string tx; COLORREF tc; int ha; int va;   // ha 0 left 1 center 2 right, va 0 top 1 center 2 bottom
};

} // namespace po3p_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_PO3_TF = 0, IN_GATE,
	IN_ENTRY, IN_TARGET, IN_RR,
	IN_RANGE_MIN, IN_RANGE_MAX, IN_RANGE_ATR, IN_DRIFT, IN_DISP_ATR, IN_MANIP_MIN, IN_ENTRY_WIN, IN_LEG,
	IN_USE_BE,
	IN_TF_LIMIT, IN_VIEW, IN_FRAME, IN_OPEN, IN_BOXES, IN_LEG_SHOW, IN_TRADES, IN_PROJ, IN_PENDING,
	IN_PRICES, IN_LABELS, IN_FRAMES_KEPT, IN_MAX_SETUPS, IN_TEXT_SIZE, IN_TABLE, IN_TABLE_POS,
	IN_LONG_COL, IN_SHORT_COL, IN_BE_COL,
	IN_ACC_COL, IN_ACC_TR, IN_MAN_COL, IN_MAN_TR, IN_DIST_COL, IN_DIST_TR, IN_GAP_COL, IN_GAP_TR,
	IN_LEG_COL, IN_FRAME_COL,
	IN_PANEL_COLOR, IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 300, max_labels_count = 300, max_boxes_count = 300
const int MAX_LINES = 300;
const int MAX_LABELS = 300;
const int MAX_BOXES = 300;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_BOXTEXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_BOXTEXT + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 22;

SCSFExport scsf_PO3Plus_z11(SCStudyInterfaceRef sc)
{
	using namespace po3p_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxText = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "PO3 Plus z1.1";
		sc.StudyDescription = "Port of PO3 Plus (Pine v6) by arleay (@arleaynt). Accumulation, manipulation and distribution inside a PO3 candle, with entries.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_PO3_TF].Name = "01 PO3 timeframe";
		sc.Input[IN_PO3_TF].SetCustomInputStrings("30m;1H;4H;Daily;Weekly");
		sc.Input[IN_PO3_TF].SetCustomInputIndex(2);
		sc.Input[IN_GATE].Name = "01 Sweep must pass the PO3 open";
		sc.Input[IN_GATE].SetYesNo(1);

		sc.Input[IN_ENTRY].Name = "02 Entry";
		sc.Input[IN_ENTRY].SetCustomInputStrings("Inversion;Retest;Either");
		sc.Input[IN_ENTRY].SetCustomInputIndex(0);
		sc.Input[IN_TARGET].Name = "02 Target";
		sc.Input[IN_TARGET].SetCustomInputStrings("2R;Prior liquidity;SD projection");
		sc.Input[IN_TARGET].SetCustomInputIndex(0);
		sc.Input[IN_RR].Name = "02 R multiple";
		sc.Input[IN_RR].SetFloat(2.0); sc.Input[IN_RR].SetFloatLimits(0.5, 100);

		sc.Input[IN_RANGE_MIN].Name = "03 Range min bars";
		sc.Input[IN_RANGE_MIN].SetInt(8); sc.Input[IN_RANGE_MIN].SetIntLimits(3, 60);
		sc.Input[IN_RANGE_MAX].Name = "03 Range max bars";
		sc.Input[IN_RANGE_MAX].SetInt(60); sc.Input[IN_RANGE_MAX].SetIntLimits(10, 200);
		sc.Input[IN_RANGE_ATR].Name = "03 Range height max (ATR)";
		sc.Input[IN_RANGE_ATR].SetFloat(5.0); sc.Input[IN_RANGE_ATR].SetFloatLimits(1.0, 1000);
		sc.Input[IN_DRIFT].Name = "03 Range max drift %";
		sc.Input[IN_DRIFT].SetInt(50); sc.Input[IN_DRIFT].SetIntLimits(10, 100);
		sc.Input[IN_DISP_ATR].Name = "03 Return body min (ATR)";
		sc.Input[IN_DISP_ATR].SetFloat(0.8); sc.Input[IN_DISP_ATR].SetFloatLimits(0.0, 1000);
		sc.Input[IN_MANIP_MIN].Name = "03 Manipulation expiry (min)";
		sc.Input[IN_MANIP_MIN].SetInt(30); sc.Input[IN_MANIP_MIN].SetIntLimits(1, 100000);
		sc.Input[IN_ENTRY_WIN].Name = "03 Entry window (min)";
		sc.Input[IN_ENTRY_WIN].SetInt(60); sc.Input[IN_ENTRY_WIN].SetIntLimits(1, 100000);
		sc.Input[IN_LEG].Name = "03 Swing bars each side";
		sc.Input[IN_LEG].SetInt(3); sc.Input[IN_LEG].SetIntLimits(1, 10);

		sc.Input[IN_USE_BE].Name = "04 Stop to entry after TP1";
		sc.Input[IN_USE_BE].SetYesNo(0);

		sc.Input[IN_TF_LIMIT].Name = "05 Timeframe limit (min)";
		sc.Input[IN_TF_LIMIT].SetInt(15); sc.Input[IN_TF_LIMIT].SetIntLimits(1, 100000);
		sc.Input[IN_VIEW].Name = "05 View";
		sc.Input[IN_VIEW].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_VIEW].SetCustomInputIndex(0);
		sc.Input[IN_FRAME].Name = "05 Candle frame";
		sc.Input[IN_FRAME].SetYesNo(1);
		sc.Input[IN_OPEN].Name = "05 PO3 open";
		sc.Input[IN_OPEN].SetYesNo(1);
		sc.Input[IN_BOXES].Name = "05 Stage boxes";
		sc.Input[IN_BOXES].SetYesNo(1);
		sc.Input[IN_LEG_SHOW].Name = "05 Manipulation leg";
		sc.Input[IN_LEG_SHOW].SetYesNo(1);
		sc.Input[IN_TRADES].Name = "05 Entries";
		sc.Input[IN_TRADES].SetYesNo(1);
		sc.Input[IN_PROJ].Name = "05 SD projection";
		sc.Input[IN_PROJ].SetYesNo(0);
		sc.Input[IN_PENDING].Name = "05 Pending setups";
		sc.Input[IN_PENDING].SetYesNo(1);
		sc.Input[IN_PRICES].Name = "05 Prices";
		sc.Input[IN_PRICES].SetYesNo(0);
		sc.Input[IN_LABELS].Name = "05 Labels";
		sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_FRAMES_KEPT].Name = "05 Candles kept";
		sc.Input[IN_FRAMES_KEPT].SetInt(3); sc.Input[IN_FRAMES_KEPT].SetIntLimits(1, 10);
		sc.Input[IN_MAX_SETUPS].Name = "05 Setups kept";
		sc.Input[IN_MAX_SETUPS].SetInt(4); sc.Input[IN_MAX_SETUPS].SetIntLimits(1, 20);
		sc.Input[IN_TEXT_SIZE].Name = "05 Text";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_TABLE].Name = "05 Table";
		sc.Input[IN_TABLE].SetYesNo(1);
		sc.Input[IN_TABLE_POS].Name = "05 Table position";
		sc.Input[IN_TABLE_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_TABLE_POS].SetCustomInputIndex(0);

		sc.Input[IN_LONG_COL].Name = "06 Long";
		sc.Input[IN_LONG_COL].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_SHORT_COL].Name = "06 Short";
		sc.Input[IN_SHORT_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_BE_COL].Name = "06 BE";
		sc.Input[IN_BE_COL].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_ACC_COL].Name = "06 Accumulation";
		sc.Input[IN_ACC_COL].SetColor(RGB(0x4C, 0xAF, 0x50));
		sc.Input[IN_ACC_TR].Name = "06 Accumulation transparency (0-100)";
		sc.Input[IN_ACC_TR].SetInt(88); sc.Input[IN_ACC_TR].SetIntLimits(0, 100);
		sc.Input[IN_MAN_COL].Name = "06 Manipulation";
		sc.Input[IN_MAN_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_MAN_TR].Name = "06 Manipulation transparency (0-100)";
		sc.Input[IN_MAN_TR].SetInt(85); sc.Input[IN_MAN_TR].SetIntLimits(0, 100);
		sc.Input[IN_DIST_COL].Name = "06 Distribution";
		sc.Input[IN_DIST_COL].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_DIST_TR].Name = "06 Distribution transparency (0-100)";
		sc.Input[IN_DIST_TR].SetInt(88); sc.Input[IN_DIST_TR].SetIntLimits(0, 100);
		sc.Input[IN_GAP_COL].Name = "06 Gaps and SD";
		sc.Input[IN_GAP_COL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_GAP_TR].Name = "06 Gaps and SD transparency (0-100)";
		sc.Input[IN_GAP_TR].SetInt(85); sc.Input[IN_GAP_TR].SetIntLimits(0, 100);
		sc.Input[IN_LEG_COL].Name = "06 Manipulation leg";
		sc.Input[IN_LEG_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_FRAME_COL].Name = "06 Candle frame (border, no alpha in Sierra)";
		sc.Input[IN_FRAME_COL].SetColor(RGB(0x78, 0x7B, 0x86));

		sc.Input[IN_PANEL_COLOR].Name = "07 Table text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_ALERTS].Name = "07 Alerts on entry (Sierra only)";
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
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	Inputs in;
	in.po3 = (std::min)(4, (std::max)(0, (int)sc.Input[IN_PO3_TF].GetIndex()));
	in.gate = sc.Input[IN_GATE].GetYesNo() != 0;
	in.entryMode = (int)sc.Input[IN_ENTRY].GetIndex();
	in.targetMode = (int)sc.Input[IN_TARGET].GetIndex();
	in.rr = sc.Input[IN_RR].GetFloat();
	in.rangeMin = sc.Input[IN_RANGE_MIN].GetInt();
	in.rangeMax = sc.Input[IN_RANGE_MAX].GetInt();
	in.rangeAtr = sc.Input[IN_RANGE_ATR].GetFloat();
	in.driftPct = sc.Input[IN_DRIFT].GetInt();
	in.dispAtr = sc.Input[IN_DISP_ATR].GetFloat();
	in.manipMin = sc.Input[IN_MANIP_MIN].GetInt();
	in.entryWin = sc.Input[IN_ENTRY_WIN].GetInt();
	in.legStrength = sc.Input[IN_LEG].GetInt();
	in.useBE = sc.Input[IN_USE_BE].GetYesNo() != 0;
	in.tfLimit = sc.Input[IN_TF_LIMIT].GetInt();
	in.full = (int)sc.Input[IN_VIEW].GetIndex() == 1;
	in.showFrame = sc.Input[IN_FRAME].GetYesNo() != 0;
	in.showOpen = sc.Input[IN_OPEN].GetYesNo() != 0;
	in.showBoxes = sc.Input[IN_BOXES].GetYesNo() != 0;
	in.showLeg = sc.Input[IN_LEG_SHOW].GetYesNo() != 0;
	in.showTrades = sc.Input[IN_TRADES].GetYesNo() != 0;
	in.showProj = sc.Input[IN_PROJ].GetYesNo() != 0;
	in.showPending = sc.Input[IN_PENDING].GetYesNo() != 0;
	in.showPrices = sc.Input[IN_PRICES].GetYesNo() != 0;
	in.showLabels = sc.Input[IN_LABELS].GetYesNo() != 0;
	in.framesKept = sc.Input[IN_FRAMES_KEPT].GetInt();
	in.maxSetups = sc.Input[IN_MAX_SETUPS].GetInt();
	const int fontSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	const bool showTable = sc.Input[IN_TABLE].GetYesNo() != 0;
	const int tablePos = (int)sc.Input[IN_TABLE_POS].GetIndex();
	const COLORREF longCol = sc.Input[IN_LONG_COL].GetColor();
	const COLORREF shortCol = sc.Input[IN_SHORT_COL].GetColor();
	const COLORREF beCol = sc.Input[IN_BE_COL].GetColor();
	const COLORREF accCol = sc.Input[IN_ACC_COL].GetColor();
	const int accTr = sc.Input[IN_ACC_TR].GetInt();
	const COLORREF manCol = sc.Input[IN_MAN_COL].GetColor();
	const int manTr = sc.Input[IN_MAN_TR].GetInt();
	const COLORREF distCol = sc.Input[IN_DIST_COL].GetColor();
	const int distTr = sc.Input[IN_DIST_TR].GetInt();
	const COLORREF gapCol = sc.Input[IN_GAP_COL].GetColor();
	const int gapTr = sc.Input[IN_GAP_TR].GetInt();
	const COLORREF legCol = sc.Input[IN_LEG_COL].GetColor();
	const COLORREF frameCol = sc.Input[IN_FRAME_COL].GetColor();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	const COLORREF ink = RGB(0, 0, 0);
	const COLORREF grey = RGB(0x78, 0x7B, 0x86);
	const std::string po3Tf = PO3_NAME[in.po3];
	const int chartSec = sc.SecondsPerBar;
	const int64_t barMs = (int64_t)chartSec * 1000;
	const int64_t pMs = in.po3 == 0 ? 1800000 : in.po3 == 1 ? 3600000 : in.po3 == 2 ? 14400000 : in.po3 == 3 ? 86400000 : 604800000;
	const bool chartOk = chartSec > 0 && chartSec < 86400 && chartSec <= in.tfLimit * 60 && (int64_t)chartSec * 2000 <= pMs;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	auto clock = [&](int64_t t) -> std::string {
		SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(t), TIMEZONE_UTC), TIMEZONE_NEW_YORK);
		int secs = ny.GetTimeInSeconds();
		char buf[16];
		snprintf(buf, sizeof(buf), "%02d:%02d", (secs / 3600) % 24, (secs / 60) % 60);
		return buf;
	};
	auto utcMs = [&](int idx) -> int64_t { return UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[idx], TIMEZONE_UTC)); };

	// ---- closed-bar processing ----
	const int lastClosed = sc.ArraySize - 2;
	const bool liveAlerts = alertsOn && sc.UpdateStartIndex > 0 && !sc.IsFullRecalculation;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const int64_t time = utcMs(i);
		const int64_t timeClose = time + barMs;
		const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK);
		const int64_t poKey = PoKey(in.po3, ny);
		const bool newPo = !S.hasPrevKey || poKey != S.prevKey;
		S.hasPrevKey = true;
		S.prevKey = poKey;

		if (chartOk && (newPo || naD(S.poO)))
		{
			S.poO = O;
			S.poT = time;
			S.poBar = i;
		}

		// ATR(14) on every bar
		{
			double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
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

		const bool bearG = i >= 2 && H < sc.Low[i - 2];
		const bool bullG = i >= 2 && L > sc.High[i - 2];
		// ta.pivothigh / pivotlow(legStrength, legStrength): centre strictly beyond the window (assumption)
		double phv = NA_D, plv = NA_D;
		const int ls = in.legStrength;
		if (i >= 2 * ls)
		{
			const int c = i - ls;
			bool isH = true, isL = true;
			for (int k = c - ls; k <= c + ls; ++k)
			{
				if (k == c) continue;
				if (!(sc.High[c] > sc.High[k])) isH = false;
				if (!(sc.Low[c] < sc.Low[k])) isL = false;
			}
			if (isH) phv = sc.High[c];
			if (isL) plv = sc.Low[c];
		}

		if (!(chartOk && !naD(atrV)))
			continue;

		std::string fillMsg;

		// ---- PO3 candles ----
		if (newPo || S.candles.empty())
		{
			if (!S.candles.empty())
				S.candles.back().t1 = time;
			S.candles.push_back(Po{ time, NA_T, O, H, L, poKey });
			while (S.candles.size() > 12)
				S.candles.pop_front();
		}
		else
		{
			Po& cp = S.candles.back();
			cp.hi = (std::max)(cp.hi, H);
			cp.lo = (std::min)(cp.lo, L);
		}

		// ---- swings ----
		for (Pv& v : S.pHi) if (H > v.p) v.taken = true;
		for (Pv& v : S.pLo) if (L < v.p) v.taken = true;
		if (!naD(phv)) S.pHi.push_back(Pv{ phv, utcMs(i - ls), false });
		if (!naD(plv)) S.pLo.push_back(Pv{ plv, utcMs(i - ls), false });
		while (S.pHi.size() > 40) S.pHi.pop_front();
		while (S.pLo.size() > 40) S.pLo.pop_front();

		// ---- seed(): range before this bar inside the PO3 candle ----
		{
			double hi = NA_D, lo = NA_D, bHi = NA_D, bLo = NA_D;
			int n = 0;
			const int cap = (std::min)(in.rangeMax, i - S.poBar);
			if (cap >= in.rangeMin)
			{
				for (int k = 1; k <= cap; ++k)
				{
					hi = naD(hi) ? (double)sc.High[i - k] : (std::max)(hi, (double)sc.High[i - k]);
					lo = naD(lo) ? (double)sc.Low[i - k] : (std::min)(lo, (double)sc.Low[i - k]);
					if (naD(hi) || naD(lo) || hi - lo > in.rangeAtr * atrV)
						break;
					n = k;
					bHi = hi;
					bLo = lo;
				}
			}
			bool good = n >= in.rangeMin;
			if (good)
			{
				const double height = bHi - bLo;
				good = height > 0 && std::fabs(sc.Close[i - 1] - sc.Close[i - n]) <= in.driftPct / 100.0 * height;
			}
			int sd = 0;
			if (good)
			{
				const bool up = H > bHi;
				const bool dn = L < bLo;
				if (up && !dn) sd = -1;
				else if (dn && !up) sd = 1;
				else if (up && dn) sd = 2;
			}
			if (sd == 2)
				S.blocked = "range swept on both sides in one bar";
			else if (sd != 0)
			{
				bool overlap = false;
				for (const Setup& s : S.setups)
				{
					if (s.state <= 3 && bLo < s.rHi && bHi > s.rLo)
					{
						overlap = true;
						if (s.dir != sd)
							S.blocked = std::string("opposite sweep while ") + SigOf(s.dir) + " is active";
					}
				}
				if (!overlap)
				{
					Setup ns;
					ns.id = S.nextId++;
					ns.dir = sd;
					ns.rHi = bHi;
					ns.rLo = bLo;
					ns.rT0 = n > 0 ? utcMs(i - n) : NA_T;
					ns.rBars = n;
					ns.manT0 = time;
					ns.manExt = sd == 1 ? L : H;
					ns.manExtT = time;
					ns.mo = S.poO;
					ns.poKey = poKey;
					S.setups.push_back(ns);
				}
			}
		}

		// ---- gaps formed since the sweep ----
		for (Setup& s : S.setups)
		{
			if (s.state == 1 || s.state == 2)
			{
				if (s.dir == 1 && bearG)
				{
					s.fvTop.push_back(sc.Low[i - 2]);
					s.fvBot.push_back(H);
					s.fvT.push_back(utcMs(i - 2));
				}
				else if (s.dir == -1 && bullG)
				{
					s.fvTop.push_back(L);
					s.fvBot.push_back(sc.High[i - 2]);
					s.fvT.push_back(utcMs(i - 2));
				}
				while (s.fvTop.size() > 20)
				{
					s.fvTop.pop_front();
					s.fvBot.pop_front();
					s.fvT.pop_front();
				}
			}
		}

		// ---- stepSetup ----
		auto die = [&](Setup& s, const std::string& why) {
			s.state = 5;
			s.endT = timeClose;
			s.why = why;
			S.blocked = std::string(SigOf(s.dir)) + " dropped " + clock(timeClose) + ": " + why;
		};
		auto finish = [&](Setup& s, const std::string& how, double exitPx) {
			s.state = 4;
			s.endT = timeClose;
			const double pts = std::fabs(s.entry - s.stop0);
			const double r = pts > 0 ? (exitPx - s.entry) * s.dir / pts : 0.0;
			s.result = how + " " + (r >= 0 ? "+" : "") + Hash2(r) + "R";
		};
		auto findLiq = [&](int dir, double entry) {
			double best = NA_D;
			const std::deque<Pv>& src = dir == 1 ? S.pHi : S.pLo;
			for (const Pv& v : src)
				if (!v.taken && (v.p - entry) * dir > 0)
					if (naD(best) || (v.p - best) * dir < 0)
						best = v.p;
			return best;
		};
		auto tryEnter = [&](Setup& s, const std::string& how, double gTop, double gBot, int64_t gT) -> bool {
			const bool isLong = s.dir == 1;
			const double entry = C;
			const double stop = s.manExt;
			const double pts = std::fabs(entry - stop);
			double tp1 = NA_D, tp2 = NA_D;
			std::string n1, n2, miss;
			if (in.targetMode == TM_2R)
			{
				tp2 = entry + s.dir * in.rr * pts;
				n2 = Hash2(in.rr) + "R";
			}
			else if (in.targetMode == TM_LIQ)
			{
				tp2 = findLiq(s.dir, entry);
				n2 = isLong ? "Swing H" : "Swing L";
				miss = "no untaken swing ahead";
			}
			else
			{
				const double t1 = sdLvl(s, 2.0);
				const double t2 = sdLvl(s, 4.0);
				miss = "entry is already past 2 SD";
				if ((t1 - entry) * s.dir > 0)
				{
					tp1 = t1; n1 = "2 SD";
					tp2 = t2; n2 = "4 SD";
				}
			}
			const bool ok = pts > 0 && !naD(tp2);
			if (ok)
			{
				s.state = 3;
				s.how = how;
				s.trigTop = gTop; s.trigBot = gBot; s.trigT = gT;
				s.entry = entry; s.stop = stop; s.stop0 = stop;
				s.tp1 = tp1; s.tp2 = tp2; s.n1 = n1; s.n2 = n2;
				s.t0 = timeClose;
				S.lastId = s.id;
				S.lastGoneSet = false;
				S.blocked = "-";
			}
			else
				S.blocked = std::string(SigOf(s.dir)) + " " + how + " " + clock(timeClose) + ", " + (pts > 0 ? miss : std::string("no stop distance"));
			return ok;
		};

		for (Setup& s : S.setups)
		{
			if (s.state > 3)
				continue;
			bool fired = false;
			const bool isLong = s.dir == 1;
			if (in.gate && (s.state == 1 || s.state == 2) && s.poKey != poKey)
				die(s, "PO3 candle ended");
			if (s.state == 1)
			{
				if (isLong && L < s.manExt) { s.manExt = L; s.manExtT = time; }
				else if (!isLong && H > s.manExt) { s.manExt = H; s.manExtT = time; }
				const bool farClose = isLong ? C > s.rHi : C < s.rLo;
				const bool backIn = isLong ? (C > s.rLo && C <= s.rHi) : (C < s.rHi && C >= s.rLo);
				const bool strong = std::fabs(C - O) >= in.dispAtr * atrV && (isLong ? C > O : C < O);
				if (farClose)
					die(s, "closed through the far side");
				else if (backIn && strong)
				{
					const bool passed = !in.gate || naD(s.mo) || (isLong ? s.manExt < s.mo : s.manExt > s.mo);
					if (passed)
					{
						s.state = 2;
						s.retT = time;
					}
					else
						die(s, "sweep did not pass the " + po3Tf + " open");
				}
				else if (timeClose - s.manT0 >= in.manipMin * MIN_MS)
					die(s, "no close back inside in " + std::to_string(in.manipMin) + " min");
			}
			if (s.state == 2)
			{
				// legOrigin(): last swing between the range start and the sweep extreme
				{
					double p = NA_D; int64_t pt = NA_T;
					const std::deque<Pv>& src = s.dir == 1 ? S.pHi : S.pLo;
					for (int k = (int)src.size() - 1; k >= 0; --k)
					{
						if (src[k].t < s.manExtT && src[k].t >= s.rT0)
						{
							p = src[k].p; pt = src[k].t;
							break;
						}
					}
					if (naD(p))
					{
						p = s.dir == 1 ? s.rHi : s.rLo;
						pt = s.rT0;
					}
					s.origin = p;
					s.originT = pt;
				}
				const bool breached = isLong ? L < s.manExt : H > s.manExt;
				const bool farClose = isLong ? C > s.rHi : C < s.rLo;
				if (breached)
					die(s, "stop level traded through");
				else if (farClose)
					die(s, "ran through the range");
				else if (timeClose - s.retT >= in.entryWin * MIN_MS)
					die(s, "entry window expired");
				else
				{
					double tTop = NA_D, tBot = NA_D; int64_t tT = NA_T;
					if (in.entryMode != EM_RETEST && !s.fvTop.empty())
					{
						for (int k = (int)s.fvTop.size() - 1; k >= 0; --k)
						{
							const bool inv = isLong ? C > s.fvTop[k] : C < s.fvBot[k];
							if (inv)
							{
								tTop = s.fvTop[k]; tBot = s.fvBot[k]; tT = s.fvT[k];
								break;
							}
						}
					}
					const bool hitInv = !naD(tTop);
					const bool hitRet = in.entryMode != EM_INV && time > s.retT && (isLong ? (L <= s.rLo && C > s.rLo) : (H >= s.rHi && C < s.rHi));
					if (hitInv || hitRet)
						fired = tryEnter(s, hitInv ? "IFVG" : "Retest", tTop, tBot, tT);
				}
			}
			if (s.state == 3 && timeClose > s.t0)
			{
				const bool stopTouched = isLong ? L <= s.stop : H >= s.stop;
				const bool tp1Touched = !s.tp1Hit && !naD(s.tp1) && (isLong ? H >= s.tp1 : L <= s.tp1);
				const bool tp2Touched = isLong ? H >= s.tp2 : L <= s.tp2;
				if (stopTouched)
					finish(s, s.tp1Hit && in.useBE ? "BE" : "SL", s.stop);
				else
				{
					if (tp1Touched)
					{
						s.tp1Hit = true;
						if (in.useBE)
							s.stop = s.entry;
					}
					if (tp2Touched)
						finish(s, "TP", s.tp2);
				}
			}
			if (fired)
				fillMsg = std::string("PO3 Plus ") + (s.dir == 1 ? "long " : "short ") + sc.Symbol.GetChars() + " @ " + price(s.entry) + " SL " + price(s.stop0) + " TP " + price(s.tp2);
		}

		while (S.setups.size() > 80)
		{
			int gone = -1;
			for (int k = 0; k < (int)S.setups.size(); ++k)
				if (gone < 0 && S.setups[k].state >= 4)
					gone = k;
			if (gone < 0)
				break;
			if (S.setups[gone].id == S.lastId)
			{
				S.lastGone = S.setups[gone];
				S.lastGoneSet = true;
			}
			S.setups.erase(S.setups.begin() + gone);
		}

		if (!fillMsg.empty() && liveAlerts && i == lastClosed)
			sc.SetAlert(1, i, fillMsg.c_str());   // manual looping: pass the bar index (the 2-argument form uses sc.Index)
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

	// ---- last-bar values (Pine runs these on the forming bar too) ----
	const int64_t lastTime = utcMs(last);
	const int64_t nowClose = lastTime + barMs;   // time_close of the last bar
	const double lastC = sc.Close[last];
	double dispPoO = S.poO;
	int64_t dispPoT = S.poT;
	if (chartOk && last > S.lastDone)
	{
		const int64_t k = PoKey(in.po3, sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_NEW_YORK));
		if (!S.hasPrevKey || k != S.prevKey || naD(S.poO))
		{
			dispPoO = sc.Open[last];
			dispPoT = lastTime;
		}
	}

	// ---- drawing pass (Pine drawAll) ----
	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	auto tagText = [&](const std::string& s) { return in.showLabels ? s : std::string(); };
	auto pr = [&](double p) { return in.showPrices ? " " + price(p) : std::string(); };
	auto boxAt = [&](int64_t l, double t, int64_t r, double b, COLORREF bg, int tr, const std::string& tx) {
		boxes.push_back(DBox{ l, r, (std::max)(t, b), (std::min)(t, b), bg, tr, false, bg, 0, tagText(tx), ink, 0, 0 });
	};
	auto lineAt = [&](int64_t x1, int64_t x2, double y, COLORREF c, int st, int w) { lines.push_back(DLine{ x1, x2, y, y, c, st, w }); };
	auto rightTag = [&](int64_t x, double y, const std::string& s, COLORREF c) { labels.push_back(DLabel{ x, y, tagText(s), c, AL_LEFT }); };

	auto drawSetup = [&](const Setup& s) {
		const bool isLong = s.dir == 1;
		const bool live = s.state <= 3;
		const bool dead = s.state == 5;
		const int64_t xEnd = live ? nowClose : s.endT;
		const COLORREF cDir = isLong ? longCol : shortCol;
		const double swept = isLong ? s.rLo : s.rHi;
		const double farV = isLong ? s.rHi : s.rLo;
		if (in.showBoxes)
		{
			boxAt(s.rT0, s.rHi, s.manT0, s.rLo, dead ? grey : accCol, dead ? 88 : accTr, "ACC");
			const int64_t manR = s.state == 1 ? xEnd : naT(s.retT) ? s.endT : s.retT + barMs;
			boxAt(s.manT0, swept, manR, s.manExt, dead ? grey : manCol, dead ? 88 : manTr, s.state == 1 ? "MANIP?" : "MANIP");
			if (!naT(s.retT))
			{
				const double goal = !naD(s.tp1) ? s.tp1 : !naD(s.tp2) ? s.tp2 : farV;
				boxAt(s.retT, swept, xEnd, goal, dead ? grey : distCol, dead ? 88 : distTr, naD(s.entry) ? "DIST?" : "DIST");
			}
		}
		if (in.showLeg)
		{
			const COLORREF lc = dead ? grey : legCol;
			lines.push_back(DLine{ s.manT0, s.manExtT, swept, s.manExt, lc, 0, 2 });
			const bool past = !naD(s.mo) && (isLong ? s.manExt < s.mo : s.manExt > s.mo);
			const std::string legTxt = "M " + price(std::fabs(s.manExt - swept)) + (past ? " past open" : "");
			labels.push_back(DLabel{ s.manExtT, s.manExt, tagText(legTxt), lc, isLong ? AL_UP : AL_DOWN });
		}
		if (in.showProj && !naT(s.retT) && !naD(s.origin) && std::fabs(s.manExt - s.origin) > 0)
		{
			lineAt(s.manExtT, xEnd, s.origin, ink, 2, 1);   // Pine color.new(ink, 60)
			rightTag(xEnd, s.origin, "0" + pr(s.origin), ink);
			boxAt(s.manExtT, sdLvl(s, 2.0), xEnd, sdLvl(s, 2.5), dead ? grey : gapCol, dead ? 88 : gapTr, "2 SD");
			boxAt(s.manExtT, sdLvl(s, 4.0), xEnd, sdLvl(s, 4.5), dead ? grey : gapCol, dead ? 88 : gapTr, "4 SD");
		}
		if (s.state == 2 && in.showPending)
		{
			const COLORREF pend = cDir;   // Pine color.new(cDir, 30)
			if (in.entryMode != EM_INV)
			{
				lineAt(s.retT, xEnd, swept, pend, 1, 1);
				rightTag(xEnd, swept, "RETEST?" + pr(swept), pend);
			}
			if (in.entryMode != EM_RETEST && !s.fvTop.empty())
			{
				int shown = 0;
				for (int k = (int)s.fvTop.size() - 1; k >= 0; --k)
				{
					if (shown < 2)
					{
						const bool inv = isLong ? lastC > s.fvTop[k] : lastC < s.fvBot[k];
						if (!inv)
						{
							shown += 1;
							boxes.push_back(DBox{ s.fvT[k], xEnd, s.fvTop[k], s.fvBot[k], gapCol, gapTr, true, grey, 1, tagText("IFVG?"), ink, 2, 1 });
						}
					}
				}
			}
			lineAt(s.retT, xEnd, s.manExt, ink, 2, 1);   // Pine color.new(ink, 60)
			rightTag(xEnd, s.manExt, "SL?" + pr(s.manExt), ink);
		}
		if (in.showTrades && !naD(s.entry))
		{
			const bool lost = s.state == 4 && s.result.compare(0, 2, "SL") == 0;
			const COLORREF ec = lost ? grey : cDir;
			const int64_t xe = s.t0 + 6 * barMs;
			const int64_t x2 = s.t0 + 12 * barMs;
			if (s.how == "IFVG")
				boxAt(s.trigT, s.trigTop, xe, s.trigBot, gapCol, gapTr, "IFVG");
			lineAt(s.t0, xe, s.entry, ec, 0, 2);
			rightTag(x2, s.entry, SigOf(s.dir), ec);
			lineAt(s.t0, x2, s.stop0, ink, 2, 1);
			if (s.state == 3)
				rightTag(x2, s.stop0, "SL" + pr(s.stop0), ink);
			lineAt(s.t0, x2, s.tp2, ink, 2, 1);
			if (s.state == 3)
				rightTag(x2, s.tp2, "TP " + s.n2 + pr(s.tp2), ink);
			if (!naD(s.tp1))
			{
				lineAt(s.t0, x2, s.tp1, ink, 2, 1);
				if (s.state == 3)
					rightTag(x2, s.tp1, "TP1 " + s.n1 + pr(s.tp1), ink);
				if (in.useBE)
					lineAt(xe, x2, s.entry, beCol, 2, 2);
			}
		}
	};

	auto candleRead = [&](const Po& p) -> std::string {
		const Setup* hit = nullptr;
		for (const Setup& s : S.setups)
			if (s.poKey == p.key && s.state != 5)
				hit = &s;
		std::string r;
		if (hit != nullptr)
		{
			const bool past = !naD(hit->mo) && (hit->dir == 1 ? hit->manExt < hit->mo : hit->manExt > hit->mo);
			r = std::string(hit->dir == 1 ? "low swept" : "high swept") + (past ? " past the open" : " inside the candle") + (hit->state >= 2 ? std::string(" | distribution ") + (hit->dir == 1 ? "up" : "down") : std::string(" | waiting"));
		}
		return r;
	};

	{
		int tradedShown = 0;
		for (int k = (int)S.setups.size() - 1; k >= 0; --k)
		{
			const Setup& s = S.setups[k];
			if ((s.state <= 4 || in.full) && tradedShown < in.maxSetups)
			{
				tradedShown += 1;
				drawSetup(s);
			}
		}
		if (chartOk && !S.candles.empty() && (in.showFrame || in.showOpen))
		{
			const int first = (std::max)(0, (int)S.candles.size() - in.framesKept);
			for (int k = first; k < (int)S.candles.size(); ++k)
			{
				const Po& p = S.candles[k];
				const bool cur = k == (int)S.candles.size() - 1;
				const int64_t xr = cur ? nowClose : p.t1;
				const std::string rd = candleRead(p);
				if (in.showFrame)
					boxes.push_back(DBox{ p.t0, xr, p.hi, p.lo, frameCol, 100, true, frameCol, 2, tagText("PO3 " + po3Tf + (!rd.empty() ? " | " + rd : "")), grey, 0, 2 });
				if (in.showOpen)
				{
					lineAt(p.t0, xr, p.o, ink, 2, 1);   // Pine color.new(ink, 60)
					if (cur)
						rightTag(xr, p.o, po3Tf + " O" + pr(p.o), ink);
				}
			}
		}
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	auto lineStyle = [](int st) { return st == 0 ? LINESTYLE_SOLID : st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };

	const int lineFirst = (std::max)(0, (int)lines.size() - MAX_LINES);
	int usedLines = 0;
	for (int k = lineFirst; k < (int)lines.size(); ++k)
	{
		const DLine& l = lines[k];
		if (naT(l.x1) || naT(l.x2) || naD(l.y1) || naD(l.y2))
			continue;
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
		t.LineStyle = (SubgraphLineStyles)(lineStyle(l.st));
		sc.UseTool(t);
		++usedLines;
	}

	const int boxFirst = (std::max)(0, (int)boxes.size() - MAX_BOXES);
	int usedBoxes = 0, usedBoxText = 0;
	for (int k = boxFirst; k < (int)boxes.size(); ++k)
	{
		const DBox& b = boxes[k];
		if (naT(b.x1) || naT(b.x2) || naD(b.top) || naD(b.bot))
			continue;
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
		t.Color = b.border ? b.bc : b.fill;
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = b.border ? 1 : 0;
		t.LineStyle = (SubgraphLineStyles)(lineStyle(b.bst));
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;

		if (!b.tx.empty())
		{
			s_UseTool x;
			x.Clear();
			x.ChartNumber = sc.ChartNumber;
			x.DrawingType = DRAWING_TEXT;
			x.LineNumber = lineBase + SLOT_BOXTEXT + usedBoxText;
			x.AddMethod = UTAM_ADD_OR_ADJUST;
			x.AddAsUserDrawnDrawing = 0;
			x.Region = sc.GraphRegion;
			x.BeginDateTime = toChart(b.ha == 0 ? b.x1 : b.ha == 2 ? b.x2 : b.x1 + (b.x2 - b.x1) / 2);
			x.BeginValue = b.va == 0 ? b.top : b.va == 2 ? b.bot : (b.top + b.bot) / 2;
			x.Text = b.tx.c_str();
			x.Color = b.tc;
			x.FontSize = fontSize;
			x.FontFace = "Consolas";
			x.TransparentLabelBackground = 1;
			x.TextAlignment = (b.ha == 0 ? DT_LEFT : b.ha == 2 ? DT_RIGHT : DT_CENTER) | (b.va == 0 ? DT_TOP : b.va == 2 ? DT_BOTTOM : DT_VCENTER);
			sc.UseTool(x);
			++usedBoxText;
		}
	}

	const int labFirst = (std::max)(0, (int)labels.size() - MAX_LABELS);
	int usedLabels = 0;
	for (int k = labFirst; k < (int)labels.size(); ++k)
	{
		const DLabel& g = labels[k];
		if (g.tx.empty() || naT(g.x) || naD(g.y))
			continue;   // Pine still creates an empty label; nothing visible to draw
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
		t.Text = g.tx.c_str();
		t.Color = g.c;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = g.al == AL_LEFT ? (DT_LEFT | DT_VCENTER) : g.al == AL_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- table ----
	int usedPanel = 0;
	if (showTable)
	{
		const Setup* cur = nullptr;
		int live = 0;
		for (const Setup& s : S.setups)
		{
			if (s.state <= 3)
			{
				live += 1;
				cur = &s;
			}
		}
		std::string stageText = chartOk ? "accumulating, waiting for a sweep out of the range" : "intraday chart, up to " + std::to_string(in.tfLimit) + "m and half of " + po3Tf;
		std::string rangeText = "-";
		std::string entryText = "-";
		std::string openText = chartOk && !naD(dispPoO) ? po3Tf + " open " + price(dispPoO) + " since " + clock(dispPoT) : "-";
		if (cur != nullptr)
		{
			const std::string side = cur->dir == 1 ? "low swept" : "high swept";
			if (cur->state == 1)
				stageText = "Manipulation | " + side + " | waiting for a close back in | drops " + clock(cur->manT0 + in.manipMin * MIN_MS);
			else if (cur->state == 2)
				stageText = std::string("Distribution expected ") + (cur->dir == 1 ? "up" : "down") + " | armed | window to " + clock(cur->retT + in.entryWin * MIN_MS);
			else
				stageText = std::string(SigOf(cur->dir)) + " open since " + clock(cur->t0);
			if (live > 1)
				stageText = std::to_string(live) + " live | " + stageText;
			rangeText = price(cur->rLo) + " - " + price(cur->rHi) + " | " + std::to_string(cur->rBars) + " bars";
			if (cur->state == 2)
				entryText = in.entryMode == EM_INV ? std::string("close ") + (cur->dir == 1 ? "above" : "below") + " a gap since the sweep" : in.entryMode == EM_RETEST ? "retest of " + price(cur->dir == 1 ? cur->rLo : cur->rHi) : std::string("gap close or retest");
			else if (cur->state == 3)
				entryText = cur->how + " | SL " + price(cur->stop) + " | TP " + price(cur->tp2);
			else
				entryText = "after the close back inside";
			if (!naD(cur->mo))
			{
				const bool beyond = cur->dir == 1 ? cur->manExt < cur->mo : cur->manExt > cur->mo;
				openText = beyond ? (cur->dir == 1 ? "sweep below the " + po3Tf + " open | low first" : "sweep above the " + po3Tf + " open | high first") : "sweep did not pass the " + po3Tf + " open";
			}
		}
		std::string lastText = "-";
		{
			const Setup* ls = nullptr;
			if (S.lastId != 0)
			{
				for (const Setup& s : S.setups)
					if (s.id == S.lastId) ls = &s;
				if (ls == nullptr && S.lastGoneSet)
					ls = &S.lastGone;
			}
			if (ls != nullptr)
				lastText = std::string(SigOf(ls->dir)) + " " + (!ls->result.empty() ? ls->result : std::string("open"));
		}
		auto row = [](const std::string& k, const std::string& v) {
			std::string key = k;
			while (key.size() < 9) key += ' ';
			return key + v + "\n";
		};
		std::string txt = "PO3 Plus\n";
		txt += row("Stage", stageText);
		txt += row("Range", rangeText);
		txt += row("Entry", entryText);
		txt += row("PO3", openText);
		txt += row("Blocked", S.blocked);
		txt += row("Last", lastText);

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = tablePos == 0 || tablePos == 1;
		const bool top = tablePos == 0 || tablePos == 2;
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
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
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
