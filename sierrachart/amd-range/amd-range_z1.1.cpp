#include "sierrachart.h"
SCDLLName("AMD Range Model+ z1.1")

/*
  AMD Range Model+  -  Sierra Chart ACSIL port, version z1.1

  Original: "AMD Range Model+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/amd-range/amd-range.pine in this repository.
  License:  the original carries the Mozilla Public License 2.0 notice
            (https://mozilla.org/MPL/2.0/), (c) arleay (the file has no
            copyright line of its own). This port is a derived work and is
            distributed under the same license.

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
    - Setups, swings and the board live in one persistent State and change
      only on closed bars (Pine `barstate.isconfirmed`), each bar once.
      Setups are shared pointers so "Last" keeps Pine's reference semantics.
    - The PO3 key, PO3 open, ATR(14), gaps and pivots are computed per bar as
      in Pine; the PO3 open of the forming bar is recomputed on every update
      without being committed (Pine updates that `var` on the realtime bar).
    - The `barstate.islast` drawing pass (drawAll + table) runs on every update.
      When a pass creates more than 300 lines / labels / boxes, only the newest
      300 are emitted, like Pine's drawing garbage collection. Quirk kept: Pine
      draws the newest setup first, so its objects are the first collected.

  Differences from the Pine version
    - Tooltips do not exist in Sierra. The trade note (contracts, $ risk) only
      appears in Pine tooltips, so "Risk per trade $" has no visible effect;
      it is kept for input parity.
    - Pine weekofyear() is not documented precisely; the weekly PO3 key here
      changes on Sunday (00:00 New York) and on 1 January.
    - ta.pivothigh / ta.pivotlow: assumed "centre strictly higher (lower) than
      every other bar of the window"; Pine does not document ties.
    - Colours with transparency on lines and text (40-60 % inks, 30 % pending
      colour, 35 % box text) are drawn at full colour: Sierra lines and text
      have no alpha. Box fills keep their transparency through the inputs next
      to each colour.
    - Box text is a separate text drawing anchored inside the box corner.
    - The table is one fixed-position monospace text drawing in one colour
      (input "Panel text color"; Pine used chart.fg_color). Cell backgrounds
      are not drawn.
    - alertcondition() / alert(): one Sierra alert (sc.SetAlert) on the bar
      close where Pine would fire, only for bars that close while the chart is
      live (never on history), and only when "Alerts" is on.
    - "#.##" number formats use printf rounding.
    - The chart must be time-based. The last bar is always treated as forming;
      Pine also runs the confirmed block on the final bar of a closed market.
*/

#include <deque>
#include <vector>
#include <string>
#include <memory>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace amd_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }
const int64_t MIN_MS = 60000;

struct Pv { double p; int64_t t; bool taken; };

struct Setup
{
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
	int64_t t0 = NA_T, endT = NA_T;
	std::string why, result;
};
typedef std::shared_ptr<Setup> SetupP;

struct State
{
	std::deque<SetupP> setups;
	std::deque<Pv> pHi, pLo;
	std::string blocked = "-";
	SetupP last;
	double poO = NA_D;
	int64_t poT = NA_T;
	bool havePrevKey = false;
	int64_t prevKey = 0;
	int lastDone = -1;
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trCount = 0;

	void Reset()
	{
		setups.clear(); pHi.clear(); pLo.clear();
		blocked = "-"; last.reset();
		poO = NA_D; poT = NA_T; havePrevKey = false; prevKey = 0;
		lastDone = -1;
		prevClose = NA_D; atr = NA_D; trSum = 0; trCount = 0;
	}
};

struct Inputs
{
	int entryMode;   // 0 Inversion, 1 Retest, 2 Either
	int targetMode;  // 0 2R, 1 Prior liquidity, 2 SD projection
	double rr;
	int rangeMin, rangeMax; double rangeAtr; int driftPct; double dispAtr; int manipMin, entryWin, legStrength;
	int po3Idx; bool showOpen, po3Gate, useBE;
	bool fullView, showBoxes, showProj, showPending, showPrices, showLabels; int maxSetups;
};

static const char* PO3_NAME[] = { "30m", "1H", "4H", "Daily", "Weekly" };

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms) { return SCDateTime(25569.0 + (double)ms / 86400000.0); }
static int64_t BarTimeMs(SCStudyInterfaceRef sc, int idx)
{
	return UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[idx], TIMEZONE_UTC));
}
static std::string Clock(SCStudyInterfaceRef sc, int64_t t)   // str.format_time(t, "HH:mm", NY)
{
	if (naT(t)) return "--:--";
	SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(t), TIMEZONE_UTC), TIMEZONE_NEW_YORK);
	char buf[16];
	snprintf(buf, sizeof(buf), "%02d:%02d", ny.GetHour(), ny.GetMinute());
	return buf;
}
static std::string Fmt2(double v)   // Pine "#.##"
{
	char buf[64];
	snprintf(buf, sizeof(buf), "%.2f", v);
	std::string s = buf;
	while (!s.empty() && s.back() == '0') s.pop_back();
	if (!s.empty() && s.back() == '.') s.pop_back();
	if (s == "-0") s = "0";
	return s;
}

// Pine poKey for one bar (New York clock)
static int64_t Po3Key(const SCDateTime& ny, int po3Idx)
{
	const int mNow = ny.GetHour() * 60 + ny.GetMinute();
	const int64_t dKey = (int64_t)ny.GetYear() * 10000 + ny.GetMonth() * 100 + ny.GetDay();
	const int slot4 = (mNow >= 1080 ? mNow - 1080 : mNow + 360) / 240;
	if (po3Idx == 0) return dKey * 100 + mNow / 30;
	if (po3Idx == 1) return dKey * 100 + mNow / 60;
	if (po3Idx == 2) return dKey * 100 + slot4;   // Quirk kept: also changes at midnight
	if (po3Idx == 3) return dKey;
	// weekly: year * 100 + weekofyear (see header: Sunday-based week)
	const int date = ny.GetDate();
	const int sunday = date - ny.GetDayOfWeek();
	return (int64_t)ny.GetYear() * 1000000 + sunday;
}

inline const char* SigOf(int d) { return d == 1 ? "AR+" : "AR-"; }
inline double SdLvl(const Setup& s, double k) { return s.origin + s.dir * k * std::fabs(s.manExt - s.origin); }

struct Bar { int i; int64_t time, timeClose; double O, H, L, C; double atr; int64_t poKey; };

static void LegOrigin(const State& S, const Setup& s, double& p, int64_t& pt)
{
	p = NA_D; pt = NA_T;
	const std::deque<Pv>& src = s.dir == 1 ? S.pHi : S.pLo;
	for (int i = (int)src.size() - 1; i >= 0; --i)
	{
		const Pv& v = src[i];
		if (v.t < s.manExtT && v.t >= s.rT0) { p = v.p; pt = v.t; break; }
	}
	if (naD(p)) { p = s.dir == 1 ? s.rHi : s.rLo; pt = s.rT0; }
}

static double FindLiq(const State& S, int dir, double entry)
{
	double best = NA_D;
	const std::deque<Pv>& src = dir == 1 ? S.pHi : S.pLo;
	for (const Pv& v : src)
		if (!v.taken && (v.p - entry) * dir > 0)
			if (naD(best) || (v.p - best) * dir < 0)
				best = v.p;
	return best;
}

static void Die(SCStudyInterfaceRef sc, State& S, Setup& s, const Bar& b, const std::string& why)
{
	s.state = 5;
	s.endT = b.timeClose;
	s.why = why;
	S.blocked = std::string(SigOf(s.dir)) + " dropped " + Clock(sc, b.timeClose) + ": " + why;
}

static void Finish(Setup& s, const Bar& b, const char* how, double exitPx)
{
	s.state = 4;
	s.endT = b.timeClose;
	double pts = std::fabs(s.entry - s.stop0);
	double r = pts > 0 ? (exitPx - s.entry) * s.dir / pts : 0.0;
	s.result = std::string(how) + " " + (r >= 0 ? "+" : "") + Fmt2(r) + "R";
}

static bool TryEnter(SCStudyInterfaceRef sc, State& S, const SetupP& sp, const Inputs& in, const Bar& b, const char* how, double gTop, double gBot, int64_t gT)
{
	Setup& s = *sp;
	bool isLong = s.dir == 1;
	double entry = b.C;
	double stop = s.manExt;
	double pts = std::fabs(entry - stop);
	double tp1 = NA_D, tp2 = NA_D;
	std::string n1, n2, miss;
	if (in.targetMode == 0)
	{
		tp2 = entry + s.dir * in.rr * pts;
		n2 = Fmt2(in.rr) + "R";
	}
	else if (in.targetMode == 1)
	{
		tp2 = FindLiq(S, s.dir, entry);
		n2 = isLong ? "Swing H" : "Swing L";
		miss = "no untaken swing ahead";
	}
	else
	{
		double t1 = SdLvl(s, 2.0), t2 = SdLvl(s, 4.0);
		miss = "entry is already past 2 SD";
		if ((t1 - entry) * s.dir > 0) { tp1 = t1; n1 = "2 SD"; tp2 = t2; n2 = "4 SD"; }
	}
	bool ok = pts > 0 && !naD(tp2);
	if (ok)
	{
		s.state = 3;
		s.how = how;
		s.trigTop = gTop; s.trigBot = gBot; s.trigT = gT;
		s.entry = entry; s.stop = stop; s.stop0 = stop;
		s.tp1 = tp1; s.tp2 = tp2; s.n1 = n1; s.n2 = n2;
		s.t0 = b.timeClose;
		// Pine qty / riskUsd / note feed tooltips only (not drawn here)
		S.last = sp;
		S.blocked = "-";
	}
	else
		S.blocked = std::string(SigOf(s.dir)) + " " + how + " " + Clock(sc, b.timeClose) + ", " + (pts > 0 ? miss : std::string("no stop distance"));
	return ok;
}

static bool StepSetup(SCStudyInterfaceRef sc, State& S, const SetupP& sp, const Inputs& in, const Bar& b)
{
	Setup& s = *sp;
	bool fired = false;
	bool isLong = s.dir == 1;
	if (in.po3Gate && (s.state == 1 || s.state == 2) && s.poKey != b.poKey)
		Die(sc, S, s, b, "PO3 candle ended");
	if (s.state == 1)
	{
		if (isLong && b.L < s.manExt) { s.manExt = b.L; s.manExtT = b.time; }
		else if (!isLong && b.H > s.manExt) { s.manExt = b.H; s.manExtT = b.time; }
		bool farClose = isLong ? b.C > s.rHi : b.C < s.rLo;
		bool backIn = isLong ? b.C > s.rLo && b.C <= s.rHi : b.C < s.rHi && b.C >= s.rLo;
		bool strong = std::fabs(b.C - b.O) >= in.dispAtr * b.atr && (isLong ? b.C > b.O : b.C < b.O);
		if (farClose)
			Die(sc, S, s, b, "closed through the far side");
		else if (backIn && strong)
		{
			bool passed = !in.po3Gate || naD(s.mo) || (isLong ? s.manExt < s.mo : s.manExt > s.mo);
			if (passed) { s.state = 2; s.retT = b.time; }
			else Die(sc, S, s, b, std::string("sweep did not pass the ") + PO3_NAME[in.po3Idx] + " open");
		}
		else if (b.timeClose - s.manT0 >= in.manipMin * MIN_MS)
			Die(sc, S, s, b, "no close back inside in " + std::to_string(in.manipMin) + " min");
	}
	if (s.state == 2)
	{
		double o; int64_t ot;
		LegOrigin(S, s, o, ot);
		s.origin = o; s.originT = ot;
		bool breached = isLong ? b.L < s.manExt : b.H > s.manExt;
		bool farClose = isLong ? b.C > s.rHi : b.C < s.rLo;
		if (breached) Die(sc, S, s, b, "stop level traded through");
		else if (farClose) Die(sc, S, s, b, "ran through the range");
		else if (b.timeClose - s.retT >= in.entryWin * MIN_MS) Die(sc, S, s, b, "entry window expired");
		else
		{
			double tTop = NA_D, tBot = NA_D; int64_t tT = NA_T;
			if (in.entryMode != 1 && !s.fvTop.empty())
			{
				for (int i = (int)s.fvTop.size() - 1; i >= 0; --i)
				{
					bool inv = isLong ? b.C > s.fvTop[i] : b.C < s.fvBot[i];
					if (inv) { tTop = s.fvTop[i]; tBot = s.fvBot[i]; tT = s.fvT[i]; break; }
				}
			}
			bool hitInv = !naD(tTop);
			bool hitRet = in.entryMode != 0 && b.time > s.retT && (isLong ? b.L <= s.rLo && b.C > s.rLo : b.H >= s.rHi && b.C < s.rHi);
			if (hitInv || hitRet)
				fired = TryEnter(sc, S, sp, in, b, hitInv ? "IFVG" : "Retest", tTop, tBot, tT);
		}
	}
	if (s.state == 3 && b.timeClose > s.t0)
	{
		bool stopTouched = isLong ? b.L <= s.stop : b.H >= s.stop;
		bool tp1Touched = !s.tp1Hit && !naD(s.tp1) && (isLong ? b.H >= s.tp1 : b.L <= s.tp1);
		bool tp2Touched = isLong ? b.H >= s.tp2 : b.L <= s.tp2;
		if (stopTouched)
			Finish(s, b, s.tp1Hit && in.useBE ? "BE" : "SL", s.stop);
		else
		{
			if (tp1Touched)
			{
				s.tp1Hit = true;
				if (in.useBE) s.stop = s.entry;
			}
			if (tp2Touched)
				Finish(s, b, "TP", s.tp2);
		}
	}
	return fired;
}

// ---------- drawing collection ----------
struct DLine { int64_t x1, x2; double y; COLORREF c; int st; int w; };   // st 0 solid, 1 dashed, 2 dotted
struct DLabel { int64_t x; double y; std::string text; COLORREF c; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; bool border; COLORREF borderC; std::string text; bool textRight; };

} // namespace amd_z11

enum InputIndex
{
	IN_ENTRY_MODE = 0, IN_TARGET, IN_RR,
	IN_RANGE_MIN, IN_RANGE_MAX, IN_RANGE_ATR, IN_DRIFT, IN_DISP_ATR, IN_MANIP_MIN, IN_ENTRY_WIN, IN_LEG,
	IN_PO3_TF, IN_SHOW_OPEN, IN_PO3_GATE,
	IN_USE_BE, IN_RISK,
	IN_TF_LIMIT, IN_VIEW, IN_BOXES, IN_PROJ, IN_PENDING, IN_PRICES, IN_LABELS, IN_MAX_SETUPS, IN_TEXT, IN_TABLE, IN_TABLE_POS,
	IN_LONG, IN_SHORT, IN_BE, IN_ACC, IN_ACC_T, IN_MAN, IN_MAN_T, IN_DIST, IN_DIST_T, IN_GAP, IN_GAP_T,
	IN_PANEL_COLOR, IN_ALERTS, IN_ALERT_NUM,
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
const int SLOT_BOX_TEXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_BOX_TEXT + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 24;

SCSFExport scsf_AMDRangeModelPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace amd_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxText = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "AMD Range Model+ z1.1";
		sc.StudyDescription = "Port of AMD Range Model+ (Pine v6) by arleay (@arleaynt). Accumulation range, sweep and distribution entries inside a PO3 candle.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_ENTRY_MODE].Name = "01 Setup: Entry";
		sc.Input[IN_ENTRY_MODE].SetCustomInputStrings("Inversion;Retest;Either"); sc.Input[IN_ENTRY_MODE].SetCustomInputIndex(0);
		sc.Input[IN_TARGET].Name = "01 Setup: Target";
		sc.Input[IN_TARGET].SetCustomInputStrings("2R;Prior liquidity;SD projection"); sc.Input[IN_TARGET].SetCustomInputIndex(0);
		sc.Input[IN_RR].Name = "01 Setup: R multiple"; sc.Input[IN_RR].SetFloat(2.0); sc.Input[IN_RR].SetFloatLimits(0.5, 100.0);

		sc.Input[IN_RANGE_MIN].Name = "02 Range: min bars"; sc.Input[IN_RANGE_MIN].SetInt(8); sc.Input[IN_RANGE_MIN].SetIntLimits(3, 60);
		sc.Input[IN_RANGE_MAX].Name = "02 Range: max bars"; sc.Input[IN_RANGE_MAX].SetInt(60); sc.Input[IN_RANGE_MAX].SetIntLimits(10, 200);
		sc.Input[IN_RANGE_ATR].Name = "02 Range: height max (ATR)"; sc.Input[IN_RANGE_ATR].SetFloat(5.0); sc.Input[IN_RANGE_ATR].SetFloatLimits(1.0, 1000.0);
		sc.Input[IN_DRIFT].Name = "02 Range: max drift %"; sc.Input[IN_DRIFT].SetInt(50); sc.Input[IN_DRIFT].SetIntLimits(10, 100);
		sc.Input[IN_DISP_ATR].Name = "02 Range: return body min (ATR)"; sc.Input[IN_DISP_ATR].SetFloat(0.8); sc.Input[IN_DISP_ATR].SetFloatLimits(0.0, 1000.0);
		sc.Input[IN_MANIP_MIN].Name = "02 Range: manipulation expiry (min)"; sc.Input[IN_MANIP_MIN].SetInt(30); sc.Input[IN_MANIP_MIN].SetIntLimits(1, 100000);
		sc.Input[IN_ENTRY_WIN].Name = "02 Range: entry window (min)"; sc.Input[IN_ENTRY_WIN].SetInt(60); sc.Input[IN_ENTRY_WIN].SetIntLimits(1, 100000);
		sc.Input[IN_LEG].Name = "02 Range: swing bars each side"; sc.Input[IN_LEG].SetInt(3); sc.Input[IN_LEG].SetIntLimits(1, 10);

		sc.Input[IN_PO3_TF].Name = "03 PO3 timeframe";
		sc.Input[IN_PO3_TF].SetCustomInputStrings("30m;1H;4H;Daily;Weekly"); sc.Input[IN_PO3_TF].SetCustomInputIndex(3);
		sc.Input[IN_SHOW_OPEN].Name = "03 PO3 open"; sc.Input[IN_SHOW_OPEN].SetYesNo(1);
		sc.Input[IN_PO3_GATE].Name = "03 Sweep must pass the PO3 open"; sc.Input[IN_PO3_GATE].SetYesNo(0);

		sc.Input[IN_USE_BE].Name = "04 Risk: stop to entry after TP1"; sc.Input[IN_USE_BE].SetYesNo(0);
		sc.Input[IN_RISK].Name = "04 Risk: risk per trade $ (tooltip only in Pine, unused)"; sc.Input[IN_RISK].SetFloat(300); sc.Input[IN_RISK].SetFloatLimits(1, 1000000000.0);

		sc.Input[IN_TF_LIMIT].Name = "05 Timeframe limit (min)"; sc.Input[IN_TF_LIMIT].SetInt(15); sc.Input[IN_TF_LIMIT].SetIntLimits(1, 10080);
		sc.Input[IN_VIEW].Name = "05 View";
		sc.Input[IN_VIEW].SetCustomInputStrings("Minimal;Full"); sc.Input[IN_VIEW].SetCustomInputIndex(0);
		sc.Input[IN_BOXES].Name = "05 Stage boxes"; sc.Input[IN_BOXES].SetYesNo(1);
		sc.Input[IN_PROJ].Name = "05 SD projection"; sc.Input[IN_PROJ].SetYesNo(0);
		sc.Input[IN_PENDING].Name = "05 Pending setups"; sc.Input[IN_PENDING].SetYesNo(1);
		sc.Input[IN_PRICES].Name = "05 Prices"; sc.Input[IN_PRICES].SetYesNo(0);
		sc.Input[IN_LABELS].Name = "05 Labels"; sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_MAX_SETUPS].Name = "05 Setups kept"; sc.Input[IN_MAX_SETUPS].SetInt(4); sc.Input[IN_MAX_SETUPS].SetIntLimits(1, 20);
		sc.Input[IN_TEXT].Name = "05 Text";
		sc.Input[IN_TEXT].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge"); sc.Input[IN_TEXT].SetCustomInputIndex(1);
		sc.Input[IN_TABLE].Name = "05 Table"; sc.Input[IN_TABLE].SetYesNo(1);
		sc.Input[IN_TABLE_POS].Name = "05 Table position";
		sc.Input[IN_TABLE_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left"); sc.Input[IN_TABLE_POS].SetCustomInputIndex(0);

		sc.Input[IN_LONG].Name = "06 Long"; sc.Input[IN_LONG].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_SHORT].Name = "06 Short"; sc.Input[IN_SHORT].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_BE].Name = "06 BE"; sc.Input[IN_BE].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_ACC].Name = "06 Accumulation"; sc.Input[IN_ACC].SetColor(RGB(0x4C, 0xAF, 0x50));
		sc.Input[IN_ACC_T].Name = "06 Accumulation transparency (0-100)"; sc.Input[IN_ACC_T].SetInt(88); sc.Input[IN_ACC_T].SetIntLimits(0, 100);
		sc.Input[IN_MAN].Name = "06 Manipulation"; sc.Input[IN_MAN].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_MAN_T].Name = "06 Manipulation transparency (0-100)"; sc.Input[IN_MAN_T].SetInt(85); sc.Input[IN_MAN_T].SetIntLimits(0, 100);
		sc.Input[IN_DIST].Name = "06 Distribution"; sc.Input[IN_DIST].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_DIST_T].Name = "06 Distribution transparency (0-100)"; sc.Input[IN_DIST_T].SetInt(88); sc.Input[IN_DIST_T].SetIntLimits(0, 100);
		sc.Input[IN_GAP].Name = "06 Gaps and SD"; sc.Input[IN_GAP].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_GAP_T].Name = "06 Gaps and SD transparency (0-100)"; sc.Input[IN_GAP_T].SetInt(85); sc.Input[IN_GAP_T].SetIntLimits(0, 100);

		sc.Input[IN_PANEL_COLOR].Name = "07 Panel text color (Sierra only)"; sc.Input[IN_PANEL_COLOR].SetColor(RGB(0x13, 0x17, 0x22));
		sc.Input[IN_ALERTS].Name = "07 Alerts on entries (Sierra only)"; sc.Input[IN_ALERTS].SetYesNo(0);
		sc.Input[IN_ALERT_NUM].Name = "07 Alert sound number (Sierra only)"; sc.Input[IN_ALERT_NUM].SetInt(1); sc.Input[IN_ALERT_NUM].SetIntLimits(1, 150);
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
	in.entryMode = (int)sc.Input[IN_ENTRY_MODE].GetIndex();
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
	in.po3Idx = (std::min)(4, (std::max)(0, (int)sc.Input[IN_PO3_TF].GetIndex()));
	in.showOpen = sc.Input[IN_SHOW_OPEN].GetYesNo() != 0;
	in.po3Gate = sc.Input[IN_PO3_GATE].GetYesNo() != 0;
	in.useBE = sc.Input[IN_USE_BE].GetYesNo() != 0;
	const int tfLimit = sc.Input[IN_TF_LIMIT].GetInt();
	in.fullView = (int)sc.Input[IN_VIEW].GetIndex() == 1;
	in.showBoxes = sc.Input[IN_BOXES].GetYesNo() != 0;
	in.showProj = sc.Input[IN_PROJ].GetYesNo() != 0;
	in.showPending = sc.Input[IN_PENDING].GetYesNo() != 0;
	in.showPrices = sc.Input[IN_PRICES].GetYesNo() != 0;
	in.showLabels = sc.Input[IN_LABELS].GetYesNo() != 0;
	in.maxSetups = sc.Input[IN_MAX_SETUPS].GetInt();
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	const int fontSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TEXT].GetIndex()))];
	const bool showTable = sc.Input[IN_TABLE].GetYesNo() != 0;
	const int tablePos = (int)sc.Input[IN_TABLE_POS].GetIndex();
	const COLORREF longCol = sc.Input[IN_LONG].GetColor();
	const COLORREF shortCol = sc.Input[IN_SHORT].GetColor();
	const COLORREF beCol = sc.Input[IN_BE].GetColor();
	const COLORREF accCol = sc.Input[IN_ACC].GetColor();
	const int accT = sc.Input[IN_ACC_T].GetInt();
	const COLORREF manCol = sc.Input[IN_MAN].GetColor();
	const int manT = sc.Input[IN_MAN_T].GetInt();
	const COLORREF distCol = sc.Input[IN_DIST].GetColor();
	const int distT = sc.Input[IN_DIST_T].GetInt();
	const COLORREF gapCol = sc.Input[IN_GAP].GetColor();
	const int gapT = sc.Input[IN_GAP_T].GetInt();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;
	const int alertNum = sc.Input[IN_ALERT_NUM].GetInt();
	const COLORREF ink = RGB(0, 0, 0);
	const COLORREF grey = RGB(0x78, 0x7B, 0x86);
	const char* po3Name = PO3_NAME[in.po3Idx];

	const int chartSec = sc.SecondsPerBar;
	const int64_t barMs = (int64_t)chartSec * 1000;
	static const int64_t PMS[] = { 1800000, 3600000, 14400000, 86400000, 604800000 };
	const int64_t pMs = PMS[in.po3Idx];
	const bool chartOk = chartSec > 0 && chartSec < 86400 && chartSec <= tfLimit * 60 && (int64_t)chartSec * 2000 <= pMs;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	auto pr = [&](double p) -> std::string { return in.showPrices ? " " + price(p) : std::string(); };

	// ---- closed-bar processing ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const int64_t time = BarTimeMs(sc, i);
		const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK);

		// ta.atr(14)
		{
			double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
			S.prevClose = C;
			if (naD(S.atr))
			{
				S.trSum += tr; S.trCount += 1;
				if (S.trCount == 14) S.atr = S.trSum / 14.0;
			}
			else
				S.atr = (S.atr * 13.0 + tr) / 14.0;
		}

		// PO3 key / open
		const int64_t poKey = Po3Key(ny, in.po3Idx);
		const bool newPo = !S.havePrevKey || poKey != S.prevKey;
		S.havePrevKey = true;
		S.prevKey = poKey;
		if (chartOk && (newPo || naD(S.poO)))
		{
			S.poO = O;
			S.poT = time;
		}

		if (!chartOk || naD(S.atr))
			continue;

		Bar b{ i, time, time + barMs, O, H, L, C, S.atr, poKey };
		const bool bearG = i >= 2 && H < sc.Low[i - 2];
		const bool bullG = i >= 2 && L > sc.High[i - 2];
		// ta.pivothigh / pivotlow(legStrength, legStrength), strict centre
		double phv = NA_D, plv = NA_D;
		const int ls = in.legStrength;
		if (i >= 2 * ls)
		{
			const int m = i - ls;
			bool okH = true, okL = true;
			for (int j = i - 2 * ls; j <= i; ++j)
			{
				if (j == m) continue;
				if (!(sc.High[m] > sc.High[j])) okH = false;
				if (!(sc.Low[m] < sc.Low[j])) okL = false;
			}
			if (okH) phv = sc.High[m];
			if (okL) plv = sc.Low[m];
		}

		for (Pv& v : S.pHi) if (H > v.p) v.taken = true;
		for (Pv& v : S.pLo) if (L < v.p) v.taken = true;
		if (!naD(phv)) S.pHi.push_back(Pv{ phv, BarTimeMs(sc, i - ls), false });
		if (!naD(plv)) S.pLo.push_back(Pv{ plv, BarTimeMs(sc, i - ls), false });
		while (S.pHi.size() > 40) S.pHi.pop_front();
		while (S.pLo.size() > 40) S.pLo.pop_front();

		// Pine seed()
		int sd = 0, sN = 0;
		double sHi = NA_D, sLo = NA_D;
		int64_t sT0 = NA_T;
		{
			double hi = NA_D, lo = NA_D;
			for (int k = 1; k <= in.rangeMax; ++k)
			{
				if (i - k < 0) break;   // high[k] is na
				hi = naD(hi) ? sc.High[i - k] : (std::max)(hi, (double)sc.High[i - k]);
				lo = naD(lo) ? sc.Low[i - k] : (std::min)(lo, (double)sc.Low[i - k]);
				if (hi - lo > in.rangeAtr * S.atr) break;
				sN = k; sHi = hi; sLo = lo;
			}
			bool good = sN >= in.rangeMin;
			if (good)
			{
				double height = sHi - sLo;
				good = height > 0 && std::fabs(sc.Close[i - 1] - sc.Close[i - sN]) <= in.driftPct / 100.0 * height;
			}
			if (good)
			{
				bool up = H > sHi, dn = L < sLo;
				if (up && !dn) sd = -1;
				else if (dn && !up) sd = 1;
				else if (up && dn) sd = 2;
			}
			sT0 = sN > 0 ? BarTimeMs(sc, i - sN) : NA_T;
		}
		if (sd == 2)
			S.blocked = "range swept on both sides in one bar";
		else if (sd != 0)
		{
			bool overlap = false;
			for (const SetupP& s : S.setups)
			{
				if (s->state <= 3 && sLo < s->rHi && sHi > s->rLo)
				{
					overlap = true;
					if (s->dir != sd)
						S.blocked = std::string("opposite sweep while ") + SigOf(s->dir) + " is active";
				}
			}
			if (!overlap)
			{
				SetupP ns = std::make_shared<Setup>();
				ns->dir = sd; ns->rHi = sHi; ns->rLo = sLo; ns->rT0 = sT0; ns->rBars = sN;
				ns->manT0 = time;
				ns->manExt = sd == 1 ? L : H;
				ns->manExtT = time;
				ns->mo = S.poO;
				ns->poKey = poKey;
				S.setups.push_back(ns);
			}
		}

		for (const SetupP& sp : S.setups)
		{
			Setup& s = *sp;
			if (s.state == 1 || s.state == 2)
			{
				if (s.dir == 1 && bearG)
				{
					s.fvTop.push_back(sc.Low[i - 2]); s.fvBot.push_back(H); s.fvT.push_back(BarTimeMs(sc, i - 2));
				}
				else if (s.dir == -1 && bullG)
				{
					s.fvTop.push_back(L); s.fvBot.push_back(sc.High[i - 2]); s.fvT.push_back(BarTimeMs(sc, i - 2));
				}
				while (s.fvTop.size() > 20) { s.fvTop.pop_front(); s.fvBot.pop_front(); s.fvT.pop_front(); }
			}
		}

		std::string fillMsg;
		for (const SetupP& sp : S.setups)
		{
			if (sp->state <= 3)
			{
				bool fired = StepSetup(sc, S, sp, in, b);
				if (fired)
					fillMsg = std::string("AMD Range Model+ ") + (sp->dir == 1 ? "long " : "short ") + sc.Symbol.GetChars()
						+ " @ " + price(sp->entry) + " SL " + price(sp->stop0) + " TP " + price(sp->tp2);
			}
		}

		while (S.setups.size() > 80)
		{
			int gone = -1;
			for (int k = 0; k < (int)S.setups.size(); ++k)
				if (gone < 0 && S.setups[k]->state >= 4) gone = k;
			if (gone < 0) break;
			S.setups.erase(S.setups.begin() + gone);
		}

		// alert(fillMsg, alert.freq_once_per_bar_close): live bar closes only
		if (alertsOn && !fillMsg.empty() && sc.UpdateStartIndex != 0 && i == lastClosed)
			sc.SetAlert(alertNum, i, SCString(fillMsg.c_str()));
	}

	// ---- HideStudy ----
	const int lineBase = 75000000 + SITE_INDEX * 1000000 + sc.StudyGraphInstanceID * 10000;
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

	const int last = sc.ArraySize - 1;
	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	int usedPanel = 0;

	if (last >= 0)
	{
		const double close = sc.Close[last];
		const int64_t lastTime = BarTimeMs(sc, last);
		const int64_t timeClose = lastTime + barMs;
		// forming bar's PO3 open (Pine updates the var on the realtime bar)
		double poO = S.poO;
		int64_t poT = S.poT;
		{
			const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_NEW_YORK);
			const int64_t key = Po3Key(ny, in.po3Idx);
			if (chartOk && (!S.havePrevKey || key != S.prevKey || naD(poO)))
			{
				poO = sc.Open[last];
				poT = lastTime;
			}
		}

		auto tagText = [&](const std::string& s) -> std::string { return in.showLabels ? s : std::string(); };
		auto boxAt = [&](int64_t l, double t, int64_t r, double bt, COLORREF bg, int transp, const std::string& tx) {
			boxes.push_back(DBox{ l, r, (std::max)(t, bt), (std::min)(t, bt), bg, transp, false, bg, tagText(tx), false });
		};
		auto lineAt = [&](int64_t x1, int64_t x2, double y, COLORREF c, int st, int w) {
			lines.push_back(DLine{ x1, x2, y, c, st, w });
		};
		auto rightTag = [&](int64_t x, double y, const std::string& s, COLORREF c) {
			labels.push_back(DLabel{ x, y, tagText(s), c });
		};

		auto drawSetup = [&](const Setup& s) {
			bool isLong = s.dir == 1;
			bool live = s.state <= 3;
			bool dead = s.state == 5;
			int64_t xEnd = live ? timeClose : s.endT;
			COLORREF cDir = isLong ? longCol : shortCol;
			const COLORREF fade = grey; const int fadeT = 88;
			double swept = isLong ? s.rLo : s.rHi;
			double farV = isLong ? s.rHi : s.rLo;
			if (in.showBoxes)
			{
				boxAt(s.rT0, s.rHi, s.manT0, s.rLo, dead ? fade : accCol, dead ? fadeT : accT, "ACC");
				int64_t manR = s.state == 1 ? xEnd : naT(s.retT) ? s.endT : s.retT + barMs;
				boxAt(s.manT0, swept, manR, s.manExt, dead ? fade : manCol, dead ? fadeT : manT, s.state == 1 ? "MANIP?" : "MANIP");
				if (!naT(s.retT))
				{
					double goal = !naD(s.tp1) ? s.tp1 : !naD(s.tp2) ? s.tp2 : farV;
					boxAt(s.retT, swept, xEnd, goal, dead ? fade : distCol, dead ? fadeT : distT, naD(s.entry) ? "DIST?" : "DIST");
				}
			}
			if (in.showProj && !naT(s.retT) && !naD(s.origin) && std::fabs(s.manExt - s.origin) > 0)
			{
				lineAt(s.manExtT, xEnd, s.origin, ink, 2, 1);   // color.new(ink, 60): full colour
				rightTag(xEnd, s.origin, "0" + pr(s.origin), ink);
				boxAt(s.manExtT, SdLvl(s, 2.0), xEnd, SdLvl(s, 2.5), dead ? fade : gapCol, dead ? fadeT : gapT, "2 SD");
				boxAt(s.manExtT, SdLvl(s, 4.0), xEnd, SdLvl(s, 4.5), dead ? fade : gapCol, dead ? fadeT : gapT, "4 SD");
			}
			if (s.state == 2 && in.showPending)
			{
				// color.new(cDir, 30): full colour
				if (in.entryMode != 0)
				{
					lineAt(s.retT, xEnd, swept, cDir, 1, 1);
					rightTag(xEnd, swept, "RETEST?" + pr(swept), cDir);
				}
				if (in.entryMode != 1 && !s.fvTop.empty())
				{
					int shown = 0;
					for (int i = (int)s.fvTop.size() - 1; i >= 0; --i)
					{
						if (shown < 2)
						{
							bool inv = isLong ? close > s.fvTop[i] : close < s.fvBot[i];
							if (!inv)
							{
								shown += 1;
								boxes.push_back(DBox{ s.fvT[i], xEnd, s.fvTop[i], s.fvBot[i], gapCol, gapT, true, grey, tagText("IFVG?"), true });
							}
						}
					}
				}
				lineAt(s.retT, xEnd, s.manExt, ink, 2, 1);
				rightTag(xEnd, s.manExt, "SL?" + pr(s.manExt), ink);
			}
			if (!naD(s.entry))
			{
				bool lost = s.state == 4 && s.result.compare(0, 2, "SL") == 0;
				COLORREF ec = lost ? grey : cDir;
				int64_t xe = s.t0 + 6 * barMs;
				int64_t x2 = s.t0 + 12 * barMs;
				if (s.how == "IFVG")
					boxAt(s.trigT, s.trigTop, xe, s.trigBot, gapCol, gapT, "IFVG");
				lineAt(s.t0, xe, s.entry, ec, 0, 2);
				rightTag(x2, s.entry, SigOf(s.dir), ec);
				lineAt(s.t0, x2, s.stop0, ink, 2, 1);
				if (s.state == 3) rightTag(x2, s.stop0, "SL" + pr(s.stop0), ink);
				lineAt(s.t0, x2, s.tp2, ink, 2, 1);
				if (s.state == 3) rightTag(x2, s.tp2, "TP " + s.n2 + pr(s.tp2), ink);
				if (!naD(s.tp1))
				{
					lineAt(s.t0, x2, s.tp1, ink, 2, 1);
					if (s.state == 3) rightTag(x2, s.tp1, "TP1 " + s.n1 + pr(s.tp1), ink);
					if (in.useBE) lineAt(xe, x2, s.entry, beCol, 2, 2);
				}
			}
		};

		// Pine drawAll()
		int tradedShown = 0, deadShown = 0;
		for (int k = (int)S.setups.size() - 1; k >= 0; --k)
		{
			const Setup& s = *S.setups[k];
			bool show = false;
			if (s.state <= 3) show = true;
			else if (s.state == 4 && tradedShown < in.maxSetups) { show = true; tradedShown += 1; }
			else if (s.state == 5 && in.fullView && deadShown < in.maxSetups) { show = true; deadShown += 1; }
			if (show) drawSetup(s);
		}
		if (chartOk && !naD(poO) && in.showOpen)
		{
			lineAt(poT, timeClose, poO, ink, 2, 1);
			rightTag(timeClose, poO, std::string(po3Name) + " O" + pr(poO), ink);
		}

		// Pine table
		if (showTable)
		{
			const std::string DOT = " \xC2\xB7 ";
			const std::string DASH = " \xE2\x80\x93 ";
			const Setup* cur = nullptr;
			int live = 0;
			for (const SetupP& s : S.setups)
				if (s->state <= 3) { live += 1; cur = s.get(); }
			std::string stageText = chartOk ? std::string("waiting for a sweep out of a range") : "intraday chart, up to " + std::to_string(tfLimit) + "m and half of " + po3Name;
			std::string rangeText = "-", entryText = "-";
			std::string dailyText = chartOk && !naD(poO) ? std::string(po3Name) + " open " + price(poO) + " since " + Clock(sc, poT) : std::string("-");
			if (cur != nullptr)
			{
				std::string side = cur->dir == 1 ? "low swept" : "high swept";
				if (cur->state == 1)
					stageText = "Manipulation" + DOT + side + DOT + "waiting for a close back in" + DOT + "drops " + Clock(sc, cur->manT0 + in.manipMin * MIN_MS);
				else if (cur->state == 2)
					stageText = std::string("Distribution expected ") + (cur->dir == 1 ? "up" : "down") + DOT + "armed" + DOT + "window to " + Clock(sc, cur->retT + in.entryWin * MIN_MS);
				else
					stageText = std::string(SigOf(cur->dir)) + " open since " + Clock(sc, cur->t0);
				if (live > 1)
					stageText = std::to_string(live) + " live" + DOT + stageText;
				rangeText = price(cur->rLo) + DASH + price(cur->rHi) + DOT + std::to_string(cur->rBars) + " bars";
				if (cur->state == 2)
					entryText = in.entryMode == 0 ? std::string("close ") + (cur->dir == 1 ? "above" : "below") + " a gap since the sweep"
						: in.entryMode == 1 ? "retest of " + price(cur->dir == 1 ? cur->rLo : cur->rHi) : std::string("gap close or retest");
				else if (cur->state == 3)
					entryText = cur->how + DOT + "SL " + price(cur->stop) + DOT + "TP " + price(cur->tp2);
				else
					entryText = "after the close back inside";
				if (!naD(cur->mo))
				{
					bool beyond = cur->dir == 1 ? cur->manExt < cur->mo : cur->manExt > cur->mo;
					dailyText = beyond ? (cur->dir == 1 ? "sweep below the " + std::string(po3Name) + " open" + DOT + "OLHC read" : "sweep above the " + std::string(po3Name) + " open" + DOT + "OHLC read")
						: "sweep did not pass the " + std::string(po3Name) + " open";
				}
			}
			std::string lastText = "-";
			if (S.last)
				lastText = std::string(SigOf(S.last->dir)) + " " + (!S.last->result.empty() ? S.last->result : std::string("open"));
			auto row = [](const std::string& k, const std::string& v) -> std::string {
				std::string key = k;
				while (key.size() < 9) key += ' ';
				return key + v + "\n";
			};
			std::string txt = "AMD Range Model+\n";
			txt += row("Stage", stageText);
			txt += row("Range", rangeText);
			txt += row("Entry", entryText);
			txt += row("PO3", dailyText);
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
			t.BeginDateTime = right ? 98.0 : 2.0;
			t.BeginValue = top ? 98.0 : 2.0;
			t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
			t.Text = txt.c_str();
			t.Color = panelColor;
			t.FontSize = fontSize;
			t.FontFace = "Consolas";
			t.TransparentLabelBackground = 1;
			sc.UseTool(t);
			usedPanel = 1;
		}
	}

	// ---- emit drawings (newest 300 of each kind, like Pine's garbage collection) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	auto textAt = [&](int slot, int64_t x, double y, const std::string& s, COLORREF c, int align) {
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + slot;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(x);
		t.BeginValue = y;
		t.Text = s.c_str();
		t.Color = c;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = align;
		sc.UseTool(t);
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
		t.BeginDateTime = toChart(l.x1);
		t.EndDateTime = toChart(l.x2);
		t.BeginValue = l.y;
		t.EndValue = l.y;
		t.Color = l.c;
		t.LineWidth = l.w;
		t.LineStyle = (SubgraphLineStyles)(l.st == 0 ? LINESTYLE_SOLID : l.st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
		++usedLines;
	}

	int usedLabels = 0;
	{
		int first = (std::max)(0, (int)labels.size() - MAX_LABELS);
		for (int k = first; k < (int)labels.size(); ++k)
		{
			const DLabel& g = labels[k];
			if (g.text.empty()) continue;
			textAt(SLOT_LABELS + usedLabels, g.x, g.y, g.text, g.c, DT_LEFT | DT_VCENTER);   // label_left
			++usedLabels;
		}
	}

	int usedBoxes = 0, usedBoxText = 0;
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
		t.BeginDateTime = toChart(b.x1);
		t.EndDateTime = toChart(b.x2);
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.border ? b.borderC : b.fill;
		t.LineWidth = b.border ? 1 : 0;
		t.LineStyle = (SubgraphLineStyles)(b.border ? LINESTYLE_DASH : LINESTYLE_SOLID);
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		if (!b.text.empty())
		{
			// box text: top-left (stage boxes) or right-centre (pending gaps); color.new(ink, 35) at full colour
			if (b.textRight)
				textAt(SLOT_BOX_TEXT + usedBoxText, b.x2, (b.top + b.bot) / 2, b.text, ink, DT_RIGHT | DT_VCENTER);
			else
				textAt(SLOT_BOX_TEXT + usedBoxText, b.x1, b.top, b.text, ink, DT_LEFT | DT_TOP);
			++usedBoxText;
		}
		++usedBoxes;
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
	sweep(SLOT_BOX_TEXT, usedBoxText, r_UsedBoxText, MAX_BOXES);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedBoxText = usedBoxText;
	r_UsedPanel = usedPanel;
}
