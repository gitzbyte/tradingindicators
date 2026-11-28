#include "sierrachart.h"
SCDLLName("SDRange+ z1.1")

/*
  SDRange+  -  Sierra Chart ACSIL port, version z1.1

  Original: "SDRange+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/sdrange-plus/sdrange-plus.pine in this repository.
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
                       - Replaced HMS_TIME(), which the current headers do
                         not have, with plain seconds arithmetic.
                       - Cast drawing line styles to SubgraphLineStyles,
                         which the current headers require.

  How the port maps the Pine script
    - The range window and the two pivot sessions are tested on each bar's open
      time converted to New York time, like Pine time(timeframe.period, sess, NY).
    - Ranges and session pivots are updated only on closed bars (Pine
      barstate.isconfirmed); each closed bar is processed once, in order.
    - Every update of the last bar rebuilds the drawings (Pine barstate.islast
      block with drawBag.clean()). If a pass makes more objects than the Pine
      limits (500 lines, 500 labels, 100 boxes) only the newest are drawn, as
      Pine's drawing garbage collection would keep.

  Differences from the Pine version
    - input.session -> two time-of-day inputs (start / end, New York time) per
      session. A start equal to the end means the whole day.
    - The table is one fixed-position text drawing (monospace). Pine's cell
      background and border colours are not reproduced; the text colour is an
      input. The table tooltip is dropped.
    - Line colours with alpha (25/75 lines at 35%, zone lines at 25%) are drawn
      at full colour: Sierra line drawings have no transparency. The zone fill
      keeps its transparency through a transparency input.
    - "Monospace labels" off leaves the font to Sierra's default.
    - The chart must be time based and intraday, at most 1 hour per bar
      (Pine: timeframe.isintraday and <= 3600 s). Tick/range/volume bars are
      treated as not OK and draw nothing.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <limits>

namespace sdr_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t DAY_MS = 86400000;

struct Rng { int64_t endT; double open; double hi; int64_t hiT; double lo; int64_t loT; };
struct Pv { double hi; int64_t hiT; double lo; int64_t loT; int64_t hiSw; int64_t loSw; };

struct Sess
{
	bool live = false;
	double hi = NA_D, lo = NA_D;
	int64_t hiT = NA_T, loT = NA_T;
	bool prevIn = false;
	std::deque<Pv> done;
	void Reset() { live = false; hi = lo = NA_D; hiT = loT = NA_T; prevIn = false; done.clear(); }
};

struct State
{
	int lastDone = -1;
	bool prevInRange = false;
	bool curOk = false;
	Rng cur{ NA_T, NA_D, NA_D, NA_T, NA_D, NA_T };
	std::deque<Rng> rngs;
	Sess s1, s2;
	void Reset()
	{
		lastDone = -1; prevInRange = false; curOk = false;
		rngs.clear(); s1.Reset(); s2.Reset();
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

// Pine session test on a time of day (seconds). start == end: whole day.
inline bool InSess(int tod, int start, int end)
{
	if (start == end) return true;
	if (start < end) return tod >= start && tod < end;
	return tod >= start || tod < end;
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

// Pine parse(): split on spaces (commas count as spaces), keep numbers > 0
static std::vector<double> Parse(const char* src)
{
	std::vector<double> out;
	std::string s = src != nullptr ? src : "";
	for (char& ch : s)
		if (ch == ',') ch = ' ';
	size_t pos = 0;
	while (pos <= s.size())
	{
		size_t sp = s.find(' ', pos);
		if (sp == std::string::npos) sp = s.size();
		std::string tok = s.substr(pos, sp - pos);
		if (!tok.empty())
		{
			char* endp = nullptr;
			double v = strtod(tok.c_str(), &endp);
			if (endp != nullptr && *endp == '\0' && std::isfinite(v) && v > 0)
				out.push_back(v);
		}
		pos = sp + 1;
	}
	return out;
}

static std::string Hhmm(int sec)
{
	char buf[8];
	snprintf(buf, sizeof(buf), "%02d%02d", (sec / 3600) % 24, (sec / 60) % 60);
	return buf;
}

// Pine stepSess()
static void StepSess(Sess& s, bool on, bool inS, int pvBack, int64_t time, double H, double L)
{
	bool wasIn = s.prevIn;
	s.prevIn = inS;
	if (!on) return;
	if (inS && !wasIn)
	{
		s.live = true;
		s.hi = H; s.hiT = time;
		s.lo = L; s.loT = time;
	}
	else if (inS && s.live)
	{
		if (H > s.hi) { s.hi = H; s.hiT = time; }
		if (L < s.lo) { s.lo = L; s.loT = time; }
	}
	if (!inS && wasIn && s.live)
	{
		s.live = false;
		s.done.push_back(Pv{ s.hi, s.hiT, s.lo, s.loT, NA_T, NA_T });
		while ((int)s.done.size() > pvBack) s.done.pop_front();
	}
	for (Pv& pv : s.done)
	{
		if (naT(pv.hiSw) && time > pv.hiT && H > pv.hi) pv.hiSw = time;
		if (naT(pv.loSw) && time > pv.loT && L < pv.lo) pv.loSw = time;
	}
}

struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string text; COLORREF c; };
struct DBox { int64_t x1, x2; double top, bot; };

} // namespace sdr_z11

enum InputIndex
{
	IN_RNG_START = 0, IN_RNG_END, IN_SHOWN, IN_PAST_HOUR, IN_EXT_BARS,
	IN_PROJ_STR, IN_ZONE_ON, IN_ZONE_A, IN_ZONE_B, IN_PZ_STR,
	IN_SHOW_HL, IN_SHOW_MID, IN_SHOW_QUART, IN_SHOW_OPEN, IN_SHOW_PROJ, IN_SHOW_PZ, IN_SHOW_VLINE,
	IN_PV_ON1, IN_PV1_START, IN_PV1_END, IN_PV_ON2, IN_PV2_START, IN_PV2_END,
	IN_PV_NAME1, IN_PV_NAME2, IN_PV_BACK, IN_PV_KEEP,
	IN_HL_COL, IN_MID_COL, IN_QUART_COL, IN_PROJ_COL, IN_ZONE_BORDER, IN_ZONE_FILL, IN_ZONE_TRANSP,
	IN_PZ_COL, IN_NAME_COL, IN_PV_COL1, IN_PV_COL2, IN_HL_WIDTH, IN_SHOW_LABELS, IN_SHOW_PRICES,
	IN_TEXT_SIZE, IN_MONO, IN_TABLE_SIZE, IN_SHOW_TABLE, IN_TABLE_SPOT, IN_PANEL_COLOR,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500, max_boxes_count = 100
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 100;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_BOXES + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slots must stay below 10000");
const int SITE_INDEX = 20;

SCSFExport scsf_SDRangePlus_z11(SCStudyInterfaceRef sc)
{
	using namespace sdr_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "SDRange+ z1.1";
		sc.StudyDescription = "Port of SDRange+ (Pine v6) by arleay (@arleaynt). New York session range with 25/50/75%, projections, zones and session pivots.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_RNG_START].Name = "01 Range session start (NY)";
		sc.Input[IN_RNG_START].SetTime(((6) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_RNG_END].Name = "01 Range session end (NY)";
		sc.Input[IN_RNG_END].SetTime(((9) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_SHOWN].Name = "01 Ranges shown";
		sc.Input[IN_SHOWN].SetInt(1); sc.Input[IN_SHOWN].SetIntLimits(1, 10);
		sc.Input[IN_PAST_HOUR].Name = "01 Older ranges end (hour)";
		sc.Input[IN_PAST_HOUR].SetInt(17); sc.Input[IN_PAST_HOUR].SetIntLimits(10, 23);
		sc.Input[IN_EXT_BARS].Name = "01 Extend right (bars)";
		sc.Input[IN_EXT_BARS].SetInt(8); sc.Input[IN_EXT_BARS].SetIntLimits(1, 50);

		sc.Input[IN_PROJ_STR].Name = "02 Projections (multiples, space separated)";
		sc.Input[IN_PROJ_STR].SetString("0.5 1 2 2.5");
		sc.Input[IN_ZONE_ON].Name = "02 Shaded zone";
		sc.Input[IN_ZONE_ON].SetYesNo(1);
		sc.Input[IN_ZONE_A].Name = "02 Shaded zone from (x range)";
		sc.Input[IN_ZONE_A].SetFloat(1.33); sc.Input[IN_ZONE_A].SetFloatLimits(0.1, 1000);
		sc.Input[IN_ZONE_B].Name = "02 Shaded zone to (x range)";
		sc.Input[IN_ZONE_B].SetFloat(1.66); sc.Input[IN_ZONE_B].SetFloatLimits(0.1, 1000);
		sc.Input[IN_PZ_STR].Name = "02 Zone lines (fractions, space separated)";
		sc.Input[IN_PZ_STR].SetString("0.1 0.2 0.3");

		sc.Input[IN_SHOW_HL].Name = "03 High / low";
		sc.Input[IN_SHOW_HL].SetYesNo(1);
		sc.Input[IN_SHOW_MID].Name = "03 50%";
		sc.Input[IN_SHOW_MID].SetYesNo(1);
		sc.Input[IN_SHOW_QUART].Name = "03 25% / 75%";
		sc.Input[IN_SHOW_QUART].SetYesNo(1);
		sc.Input[IN_SHOW_OPEN].Name = "03 Range open";
		sc.Input[IN_SHOW_OPEN].SetYesNo(0);
		sc.Input[IN_SHOW_PROJ].Name = "03 Projections";
		sc.Input[IN_SHOW_PROJ].SetYesNo(1);
		sc.Input[IN_SHOW_PZ].Name = "03 Zone lines";
		sc.Input[IN_SHOW_PZ].SetYesNo(1);
		sc.Input[IN_SHOW_VLINE].Name = "03 Range end line";
		sc.Input[IN_SHOW_VLINE].SetYesNo(1);

		sc.Input[IN_PV_ON1].Name = "04 Session 1 pivots";
		sc.Input[IN_PV_ON1].SetYesNo(0);
		sc.Input[IN_PV1_START].Name = "04 Session 1 start (NY)";
		sc.Input[IN_PV1_START].SetTime(((20) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_PV1_END].Name = "04 Session 1 end (NY)";
		sc.Input[IN_PV1_END].SetTime(((0) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_PV_ON2].Name = "04 Session 2 pivots";
		sc.Input[IN_PV_ON2].SetYesNo(0);
		sc.Input[IN_PV2_START].Name = "04 Session 2 start (NY)";
		sc.Input[IN_PV2_START].SetTime(((2) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_PV2_END].Name = "04 Session 2 end (NY)";
		sc.Input[IN_PV2_END].SetTime(((5) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_PV_NAME1].Name = "04 Session 1 name";
		sc.Input[IN_PV_NAME1].SetString("Asia");
		sc.Input[IN_PV_NAME2].Name = "04 Session 2 name";
		sc.Input[IN_PV_NAME2].SetString("London");
		sc.Input[IN_PV_BACK].Name = "04 Sessions back";
		sc.Input[IN_PV_BACK].SetInt(3); sc.Input[IN_PV_BACK].SetIntLimits(1, 10);
		sc.Input[IN_PV_KEEP].Name = "04 Keep swept pivots";
		sc.Input[IN_PV_KEEP].SetYesNo(1);

		sc.Input[IN_HL_COL].Name = "05 High / low";
		sc.Input[IN_HL_COL].SetColor(RGB(0x13, 0x17, 0x22));
		sc.Input[IN_MID_COL].Name = "05 50%";
		sc.Input[IN_MID_COL].SetColor(RGB(0x2E, 0x7D, 0x32));
		sc.Input[IN_QUART_COL].Name = "05 25 / 75";
		sc.Input[IN_QUART_COL].SetColor(RGB(0xE2, 0x4B, 0x4B));
		sc.Input[IN_PROJ_COL].Name = "05 Projections";
		sc.Input[IN_PROJ_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_ZONE_BORDER].Name = "05 Zone border";
		sc.Input[IN_ZONE_BORDER].SetColor(RGB(0x26, 0xA6, 0x5B));
		sc.Input[IN_ZONE_FILL].Name = "05 Zone fill";
		sc.Input[IN_ZONE_FILL].SetColor(RGB(0x6F, 0x8F, 0x78));
		sc.Input[IN_ZONE_TRANSP].Name = "05 Zone fill transparency (0-100)";
		sc.Input[IN_ZONE_TRANSP].SetInt(78); sc.Input[IN_ZONE_TRANSP].SetIntLimits(0, 100);
		sc.Input[IN_PZ_COL].Name = "05 Zone lines";
		sc.Input[IN_PZ_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_NAME_COL].Name = "05 High / low text";
		sc.Input[IN_NAME_COL].SetColor(RGB(0x5D, 0x60, 0x6B));
		sc.Input[IN_PV_COL1].Name = "05 Pivots session 1";
		sc.Input[IN_PV_COL1].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_PV_COL2].Name = "05 Pivots session 2";
		sc.Input[IN_PV_COL2].SetColor(RGB(0x08, 0x99, 0x81));
		sc.Input[IN_HL_WIDTH].Name = "05 High / low width";
		sc.Input[IN_HL_WIDTH].SetInt(2); sc.Input[IN_HL_WIDTH].SetIntLimits(1, 5);
		sc.Input[IN_SHOW_LABELS].Name = "05 Labels";
		sc.Input[IN_SHOW_LABELS].SetYesNo(1);
		sc.Input[IN_SHOW_PRICES].Name = "05 Prices";
		sc.Input[IN_SHOW_PRICES].SetYesNo(0);
		sc.Input[IN_TEXT_SIZE].Name = "05 Text";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_MONO].Name = "05 Monospace labels";
		sc.Input[IN_MONO].SetYesNo(1);
		sc.Input[IN_TABLE_SIZE].Name = "05 Table text";
		sc.Input[IN_TABLE_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_TABLE_SIZE].SetCustomInputIndex(2);
		sc.Input[IN_SHOW_TABLE].Name = "05 Table";
		sc.Input[IN_SHOW_TABLE].SetYesNo(1);
		sc.Input[IN_TABLE_SPOT].Name = "05 Table position";
		sc.Input[IN_TABLE_SPOT].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left;Bottom Center;Top Center");
		sc.Input[IN_TABLE_SPOT].SetCustomInputIndex(4);
		sc.Input[IN_PANEL_COLOR].Name = "05 Table text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0x55, 0x55, 0x55));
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
	const int rngStart = sc.Input[IN_RNG_START].GetTime();
	const int rngEnd = sc.Input[IN_RNG_END].GetTime();
	const int shown = sc.Input[IN_SHOWN].GetInt();
	const int pastHour = sc.Input[IN_PAST_HOUR].GetInt();
	const int extBars = sc.Input[IN_EXT_BARS].GetInt();
	const std::vector<double> projArr = Parse(sc.Input[IN_PROJ_STR].GetString());
	const bool zoneOn = sc.Input[IN_ZONE_ON].GetYesNo() != 0;
	const double zoneA = sc.Input[IN_ZONE_A].GetFloat();
	const double zoneB = sc.Input[IN_ZONE_B].GetFloat();
	const std::vector<double> pzArr = Parse(sc.Input[IN_PZ_STR].GetString());
	const bool showHL = sc.Input[IN_SHOW_HL].GetYesNo() != 0;
	const bool showMid = sc.Input[IN_SHOW_MID].GetYesNo() != 0;
	const bool showQuart = sc.Input[IN_SHOW_QUART].GetYesNo() != 0;
	const bool showOpen = sc.Input[IN_SHOW_OPEN].GetYesNo() != 0;
	const bool showProj = sc.Input[IN_SHOW_PROJ].GetYesNo() != 0;
	const bool showPz = sc.Input[IN_SHOW_PZ].GetYesNo() != 0;
	const bool showVline = sc.Input[IN_SHOW_VLINE].GetYesNo() != 0;
	const bool pvOn1 = sc.Input[IN_PV_ON1].GetYesNo() != 0;
	const int pv1Start = sc.Input[IN_PV1_START].GetTime();
	const int pv1End = sc.Input[IN_PV1_END].GetTime();
	const bool pvOn2 = sc.Input[IN_PV_ON2].GetYesNo() != 0;
	const int pv2Start = sc.Input[IN_PV2_START].GetTime();
	const int pv2End = sc.Input[IN_PV2_END].GetTime();
	const std::string pvName1 = sc.Input[IN_PV_NAME1].GetString();
	const std::string pvName2 = sc.Input[IN_PV_NAME2].GetString();
	const int pvBack = sc.Input[IN_PV_BACK].GetInt();
	const bool pvKeep = sc.Input[IN_PV_KEEP].GetYesNo() != 0;
	const COLORREF hlCol = sc.Input[IN_HL_COL].GetColor();
	const COLORREF midCol = sc.Input[IN_MID_COL].GetColor();
	const COLORREF quartCol = sc.Input[IN_QUART_COL].GetColor();
	const COLORREF projCol = sc.Input[IN_PROJ_COL].GetColor();
	const COLORREF zoneBorder = sc.Input[IN_ZONE_BORDER].GetColor();
	const COLORREF zoneFill = sc.Input[IN_ZONE_FILL].GetColor();
	const int zoneTransp = sc.Input[IN_ZONE_TRANSP].GetInt();
	const COLORREF pzCol = sc.Input[IN_PZ_COL].GetColor();
	const COLORREF nameCol = sc.Input[IN_NAME_COL].GetColor();
	const COLORREF pvCol1 = sc.Input[IN_PV_COL1].GetColor();
	const COLORREF pvCol2 = sc.Input[IN_PV_COL2].GetColor();
	const int hlWidth = sc.Input[IN_HL_WIDTH].GetInt();
	const bool showLabels = sc.Input[IN_SHOW_LABELS].GetYesNo() != 0;
	const bool showPrices = sc.Input[IN_SHOW_PRICES].GetYesNo() != 0;
	static const int FONT_SIZES[] = { 7, 9, 11, 14 };
	const int fontSize = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	const bool monoFont = sc.Input[IN_MONO].GetYesNo() != 0;
	const int tableFont = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_TABLE_SIZE].GetIndex()))];
	const bool showTable = sc.Input[IN_SHOW_TABLE].GetYesNo() != 0;
	const int tableSpot = (int)sc.Input[IN_TABLE_SPOT].GetIndex();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const COLORREF grey = RGB(0x78, 0x7B, 0x86);

	const int chartSec = sc.SecondsPerBar;
	const int64_t barMs = (int64_t)chartSec * 1000;
	const bool chartOk = chartSec > 0 && chartSec <= 3600;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	// ---- closed-bar processing (Pine: barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i];
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));
		const int tod = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK).GetTimeInSeconds();
		const bool inRange = InSess(tod, rngStart, rngEnd);
		const bool inP1 = InSess(tod, pv1Start, pv1End);
		const bool inP2 = InSess(tod, pv2Start, pv2End);
		const bool wasInRange = S.prevInRange;
		S.prevInRange = inRange;

		if (inRange && !wasInRange)
		{
			S.cur = Rng{ NA_T, O, H, time, L, time };
			S.curOk = true;
		}
		else if (inRange && S.curOk)
		{
			if (H > S.cur.hi) { S.cur.hi = H; S.cur.hiT = time; }
			if (L < S.cur.lo) { S.cur.lo = L; S.cur.loT = time; }
		}
		if (!inRange && wasInRange && S.curOk)
		{
			S.cur.endT = time;
			S.rngs.push_back(S.cur);
			while ((int)S.rngs.size() > shown + 10) S.rngs.pop_front();
			S.curOk = false;
		}

		StepSess(S.s1, pvOn1, inP1, pvBack, time, H, L);
		StepSess(S.s2, pvOn2, inP2, pvBack, time, H, L);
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
		r_UsedLines = r_UsedLabels = r_UsedBoxes = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };

	// ---- drawing pass (Pine: if barstate.islast and chartOk) ----
	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	auto seg = [&](int64_t x1, int64_t x2, double y, COLORREF c, int w, int st) {
		lines.push_back(DLine{ x1, x2, y, y, c, st, w });
	};
	auto lbl = [&](int64_t x, double y, const std::string& s, COLORREF c) {
		if (showLabels)
			labels.push_back(DLabel{ x + barMs, y, s + (showPrices ? " " + price(y) : ""), c });
	};

	if (chartOk)
	{
		const int64_t lastTime = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
		const int64_t right = lastTime + extBars * barMs;
		const int n = (std::min)(shown, (int)S.rngs.size());
		for (int k = 0; k < n; ++k)
		{
			const Rng& r = S.rngs[S.rngs.size() - 1 - k];
			const double h = r.hi - r.lo;
			if (!(h > 0))
				continue;
			const int64_t x1 = r.endT;
			int64_t x2 = right;
			if (k > 0)
			{
				// Pine timestamp(NY, year/month/day of endT in NY, pastHour, 0)
				SCDateTime endChart = sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(r.endT), TIMEZONE_UTC);
				SCDateTime endNy = sc.ConvertDateTimeFromChartTimeZone(endChart, TIMEZONE_NEW_YORK);
				SCDateTime dNy((double)endNy.GetDate() + pastHour / 24.0);
				SCDateTime dChart = sc.ConvertDateTimeToChartTimeZone(dNy, TIMEZONE_NEW_YORK);
				int64_t d = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(dChart, TIMEZONE_UTC));
				// Quirk kept: one fixed day is added (no DST correction), as in Pine
				x2 = d > r.endT ? d : d + DAY_MS;
			}
			if (showVline)
				lines.push_back(DLine{ x1, x1, r.hi, r.lo, projCol, 2, 1 });
			if (showHL)
			{
				seg(r.hiT, x2, r.hi, hlCol, hlWidth, 0);
				seg(r.loT, x2, r.lo, hlCol, hlWidth, 0);
				lbl(x2, r.hi, "HIGH", nameCol);
				lbl(x2, r.lo, "LOW", nameCol);
			}
			if (showMid)
			{
				double m = r.lo + h * 0.5;
				seg(x1, x2, m, midCol, 1, 0);
				lbl(x2, m, "EQ", midCol);
			}
			if (showQuart)
			{
				double q1 = r.lo + h * 0.25;
				double q3 = r.lo + h * 0.75;
				// Pine color.new(quartCol, 35): full colour, Sierra lines have no alpha
				seg(x1, x2, q1, quartCol, 1, 2);
				seg(x1, x2, q3, quartCol, 1, 2);
				lbl(x2, q1, "25%", quartCol);
				lbl(x2, q3, "75%", quartCol);
			}
			if (showOpen)
			{
				seg(x1, x2, r.open, grey, 1, 2);
				lbl(x2, r.open, "RO", grey);
			}
			if (showPz)
			{
				for (double f : pzArr)
				{
					seg(x1, x2, r.hi + f * h, pzCol, 1, 2);
					seg(x1, x2, r.lo - f * h, pzCol, 1, 2);
				}
			}
			if (showProj)
			{
				for (double p : projArr)
				{
					std::string pt = Hash2(p);
					seg(x1, x2, r.hi + p * h, projCol, 1, 2);
					seg(x1, x2, r.lo - p * h, projCol, 1, 2);
					lbl(x2, r.hi + p * h, "+" + pt, projCol);
					lbl(x2, r.lo - p * h, "-" + pt, projCol);
				}
			}
			if (zoneOn && zoneB > zoneA)
			{
				double uA = r.hi + zoneA * h;
				double uB = r.hi + zoneB * h;
				double dA = r.lo - zoneA * h;
				double dB = r.lo - zoneB * h;
				boxes.push_back(DBox{ x1, x2, uB, uA });
				boxes.push_back(DBox{ x1, x2, dA, dB });
				lbl(x2, uA, "+" + Hash2(zoneA), zoneBorder);
				lbl(x2, uB, "+" + Hash2(zoneB), zoneBorder);
				lbl(x2, dA, "-" + Hash2(zoneA), zoneBorder);
				lbl(x2, dB, "-" + Hash2(zoneB), zoneBorder);
			}
		}
		const Sess* sessList[2] = { &S.s1, &S.s2 };
		const bool sessOn[2] = { pvOn1, pvOn2 };
		const std::string sessName[2] = { pvName1, pvName2 };
		const COLORREF sessCol[2] = { pvCol1, pvCol2 };
		for (int q = 0; q < 2; ++q)
		{
			if (!sessOn[q])
				continue;
			for (const Pv& pv : sessList[q]->done)
			{
				if (naT(pv.hiSw) || pvKeep)
				{
					seg(pv.hiT, naT(pv.hiSw) ? right : pv.hiSw, pv.hi, sessCol[q], 1, 1);
					if (naT(pv.hiSw))
						lbl(right, pv.hi, sessName[q] + " H", sessCol[q]);
				}
				if (naT(pv.loSw) || pvKeep)
				{
					seg(pv.loT, naT(pv.loSw) ? right : pv.loSw, pv.lo, sessCol[q], 1, 1);
					if (naT(pv.loSw))
						lbl(right, pv.lo, sessName[q] + " L", sessCol[q]);
				}
			}
		}
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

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
		t.Color = zoneBorder;
		t.SecondaryColor = zoneFill;
		t.TransparencyLevel = zoneTransp;
		t.LineWidth = 1;
		t.LineStyle = LINESTYLE_DOT;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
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
		if (monoFont)
			t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = DT_LEFT | DT_VCENTER;   // Pine label.style_label_left
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- table (Pine table: Range | session | size of the latest range) ----
	int usedPanel = 0;
	if (showTable)
	{
		std::string sizeTxt = !S.rngs.empty() ? price(S.rngs.back().hi - S.rngs.back().lo) : "-";
		std::string txt = "Range  " + Hhmm(rngStart) + "-" + Hhmm(rngEnd) + "  " + sizeTxt;

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		// 0 TR, 1 BR, 2 TL, 3 BL, 4 BC, 5 TC
		const bool top = tableSpot == 0 || tableSpot == 2 || tableSpot == 5;
		const int hz = (tableSpot == 0 || tableSpot == 1) ? 2 : (tableSpot == 2 || tableSpot == 3) ? 0 : 1;
		t.BeginDateTime = hz == 2 ? 98.0 : hz == 0 ? 2.0 : 50.0;   // horizontal position in %
		t.BeginValue = top ? 98.0 : 2.0;                            // vertical position in %
		t.TextAlignment = (hz == 2 ? DT_RIGHT : hz == 0 ? DT_LEFT : DT_CENTER) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = tableFont;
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
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedPanel = usedPanel;
}
