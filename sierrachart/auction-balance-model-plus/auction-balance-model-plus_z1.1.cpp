#include "sierrachart.h"
SCDLLName("Auction Balance Model+ z1.1")

/*
  Auction Balance Model+  -  Sierra Chart ACSIL port, version z1.1

  Original: "Auction Balance Model+" Pine Script v6 indicator by arleay
            (X: @arleaynt).
  Source:   pinescript/auction-balance-model-plus/auction-balance-model-plus.pine
            in this repository.
  License:  No license notice in the original; credit to arleay (@arleaynt).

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
                       - sc.TransparencyLevel does not exist: the "Value
                         zone transparency" input is now applied with
                         sc.SetChartStudyTransparencyLevel whenever it
                         differs from the study's Transparency Level.

  How the port maps the Pine script
    - The session volume profile (900 bins), value area, VWAP bands, the
      balance / discovery state and the setups are updated only on closed bars
      (Pine barstate.isconfirmed and okTf), each closed bar once, in order.
    - Value high / low / point of control and the prior session value are
      subgraphs (Pine plot), the value zone is a transparent fill between the
      value high and value low subgraphs (Pine fill).
    - Setup drawings: Pine draws active setups on the live bar and finished
      setups once when they finish, then prunes them (closed trades shown,
      look-back, hidden stopped-out trades). The port keeps the same "drawn"
      bookkeeping in its state and rebuilds the drawings on every update.
      State tags, value level labels and the profile histogram follow the Pine
      rules (labels at the last closed bar + 2, refreshed when a bar closes).

  Differences from the Pine version
    - Pine `timenow` (look-back pruning) -> sc.CurrentSystemDateTime, read as
      chart time zone time.
    - "Hide above timeframe" is an input in minutes (Pine input.timeframe).
    - input.session (trade window) -> start / end time inputs (New York time).
    - Line and text colours with alpha are drawn at full colour (Sierra lines
      and text have no transparency): the pending line / label transparency
      input is therefore not offered, and the prior session value circles are
      drawn at full colour. The value zone fill keeps its transparency
      (the "Value zone transparency" input is written to the study's
      Transparency Level setting, overriding a manual edit of it);
      histogram boxes keep theirs.
    - Subgraph colours, widths and the point of control style are set from the
      inputs on every call (the "Clean" preset needs that), so edit them in the
      inputs rather than in the Subgraphs tab.
    - Panel (Pine table): one fixed-position text drawing; a single text colour
      (input; "Clean" still forces black) and an optional solid white card
      background (Pine: white at 8% transparency). Cell fills are not drawn.
    - Tooltips (setup notes, state explanations) are dropped.
    - Drawings that Pine places by bar_index to the right of the last bar are
      placed by extrapolating the bar time (sc.SecondsPerBar per bar).
    - syminfo.pointvalue = sc.CurrencyValuePerTick / sc.TickSize; size is 0
      when the symbol settings carry no currency value per tick.
    - Alerts: Pine alertcondition() -> sc.SetAlert on the closed bar that fills
      a setup, only for a newly closed bar (never on history), when the alert
      input is on.
    - The chart must be time based and intraday (sc.SecondsPerBar < 1 day).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <limits>

namespace amt_z11 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }
const int NA_I = INT_MIN;

const int64_t MIN_MS = 60000;
const int NB = 900;

struct Setup
{
	int kind = 0;
	int dir = 0;
	int st = 0;
	double entry = NA_D, sl = NA_D, slNow = NA_D, tp1 = NA_D, tp2 = NA_D, stopD = NA_D, ext = NA_D;
	int64_t tArm = 0, tFill = 0, tEnd = 0;
	int bArm = 0, bFill = 0, bEnd = 0;
	int res = 0;
	bool t1 = false;
	bool drawn = false;
	bool fin = false;
	bool counted = false;
	int cons = 0;
	double usd = 0.0;
};

struct Tag { int bar; double y; std::string text; COLORREF c; };

struct State
{
	int lastDone = -1;
	std::deque<Setup> setups;
	std::deque<Tag> tags;
	std::vector<double> prof;
	double pBase = NA_D;
	int pLo = NA_I, pHi = NA_I;
	double pTot = 0.0, pkV = 0.0;
	int pkI = 0;
	int64_t lastVaT = 0;
	double vah = NA_D, poc = NA_D, val = NA_D, pdH = NA_D, pdP = NA_D, pdL = NA_D;
	int st = 0, upC = 0, dnC = 0, inC = 0;
	double discExt = NA_D;
	bool fLok = true, fSok = true, cLok = false, cSok = false;
	double cLx = NA_D, cSx = NA_D;
	int sessBar = 0;
	int64_t sessT = 0;
	std::string blk = "-";
	std::string lastRes = "-";
	int nTp1 = 0, nStop = 0, nOther = 0, nFade = 0, nCont = 0;
	// series history
	int prevDayKey = NA_I;
	int64_t prevTime = 0;
	bool hasPrevTime = false;
	double sumV = 0, sumPV = 0, sumPPV = 0;

	void Reset()
	{
		lastDone = -1;
		setups.clear(); tags.clear();
		prof.assign(NB, 0.0);
		pBase = NA_D; pLo = pHi = NA_I; pTot = pkV = 0.0; pkI = 0; lastVaT = 0;
		vah = poc = val = pdH = pdP = pdL = NA_D;
		st = upC = dnC = inC = 0;
		discExt = NA_D;
		fLok = fSok = true; cLok = cSok = false;
		cLx = cSx = NA_D;
		sessBar = 0; sessT = 0;
		blk = "-"; lastRes = "-";
		nTp1 = nStop = nOther = nFade = nCont = 0;
		prevDayKey = NA_I; prevTime = 0; hasPrevTime = false;
		sumV = sumPV = sumPPV = 0;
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

inline bool InSess(int tod, int start, int end)
{
	if (start == end) return true;
	if (start < end) return tod >= start && tod < end;
	return tod >= start || tod < end;
}

static std::string Fmt(const char* f, double v)
{
	char buf[64];
	snprintf(buf, sizeof(buf), f, v);
	return buf;
}

static const char* ResName(int r) { return r == 1 ? "STOP" : r == 2 ? "TP1" : r == 3 ? "TP2" : r == 4 ? "BE" : r == 5 ? "TIME" : r == 6 ? "TP1>SL" : "-"; }
static const char* StateName(int s) { return s == 1 ? "BALANCE" : s == 2 ? "DISCOVERY UP" : s == 3 ? "DISCOVERY DOWN" : "FORMING"; }
static std::string Sig(const Setup& s) { return std::string(s.kind == 1 ? "VF" : "DC") + (s.dir == 1 ? "+" : "-"); }

// Pine f_va()
static void ValueArea(const std::vector<double>& a, double base, double bin, int lo0, int hi0, int pk, double tot, double pct, double& vh, double& pc, double& vl)
{
	double acc = a[pk];
	double need = tot * pct / 100.0;
	int lo = pk, hi = pk;
	while (acc < need && (lo > lo0 || hi < hi0))
	{
		double up = hi < hi0 ? a[hi + 1] : -1.0;
		double dn = lo > lo0 ? a[lo - 1] : -1.0;
		if (up >= dn) { hi += 1; acc += up; }
		else { lo -= 1; acc += dn; }
	}
	vh = base + (hi + 1) * bin;
	pc = base + (pk + 0.5) * bin;
	vl = base + lo * bin;
}

struct DLine { int x1, x2; double y; COLORREF c; int st; int w; };
struct DLabel { int x; double y; std::string text; COLORREF c; int size; };
struct DBox { int x1, x2; double top, bot; COLORREF fill; int transp; };

} // namespace amt_z11

enum SubgraphIndex
{
	SG_VAH = 0, SG_VAL, SG_POC, SG_FILL_TOP, SG_FILL_BOT, SG_PDH, SG_PDP, SG_PDL,
	SG_COUNT
};
static_assert(SG_COUNT <= SC_SUBGRAPHS_AVAILABLE, "too many subgraphs");

enum InputIndex
{
	IN_SETUP = 0, IN_RULES, IN_DIR, IN_HOLD, IN_FORM_MIN, IN_ARM_PCT, IN_PEND_MIN, IN_STOP_PCT, IN_STOP_TK, IN_MIN_RR,
	IN_HOURS_START, IN_HOURS_END, IN_BE, IN_MAX_SETUPS, IN_RISK, IN_SIZE_ON,
	IN_SRC, IN_VA_PCT, IN_BIN_TK, IN_SD, IN_VA_STEP, IN_SESS_HR,
	IN_MODE, IN_TF_LIMIT, IN_LOOK, IN_MAX_VIS, IN_TAG_MAX, IN_HIDE_DONE, IN_STAGE, IN_PEND, IN_PLAN, IN_LABELS,
	IN_XTEXT, IN_PRICES, IN_RES_TXT, IN_LV_LBL, IN_SHOW_PD, IN_HIST, IN_HIST_W, IN_HIST_TR, IN_EXT, IN_TAIL,
	IN_PRESET, IN_C_LONG, IN_C_SHORT, IN_C_EDGE, IN_EDGE_W, IN_C_POC, IN_POC_ST, IN_POC_W, IN_C_FILL, IN_FILL_TR,
	IN_C_RISK, IN_RISK_ST, IN_RISK_W, IN_C_BE, IN_PEND_ST, IN_E_W, IN_L_SZ, IN_X_SZ, IN_E_SZ,
	IN_PANEL, IN_PANEL_BG, IN_PANEL_POS, IN_PANEL_SZ, IN_COMPACT, IN_PANEL_COLOR,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500, max_boxes_count = 500
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 500;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_BOXES + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slots must stay below 10000");
const int SITE_INDEX = 19;

SCSFExport scsf_AuctionBalanceModelPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace amt_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "Auction Balance Model+ z1.1";
		sc.StudyDescription = "Port of Auction Balance Model+ (Pine v6) by arleay (@arleaynt). Session value area, balance / discovery state, value fade and discovery continuation setups.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;
		sc.DrawZeros = 0;

		sc.Subgraph[SG_VAH].Name = "Value high";
		sc.Subgraph[SG_VAH].DrawStyle = DRAWSTYLE_LINE_SKIP_ZEROS;
		sc.Subgraph[SG_VAL].Name = "Value low";
		sc.Subgraph[SG_VAL].DrawStyle = DRAWSTYLE_LINE_SKIP_ZEROS;
		sc.Subgraph[SG_POC].Name = "Point of control";
		sc.Subgraph[SG_POC].DrawStyle = DRAWSTYLE_LINE_SKIP_ZEROS;
		sc.Subgraph[SG_FILL_TOP].Name = "Value zone top";
		sc.Subgraph[SG_FILL_TOP].DrawStyle = DRAWSTYLE_TRANSPARENT_FILL_TOP;
		sc.Subgraph[SG_FILL_BOT].Name = "Value zone bottom";
		sc.Subgraph[SG_FILL_BOT].DrawStyle = DRAWSTYLE_TRANSPARENT_FILL_BOTTOM;
		sc.Subgraph[SG_PDH].Name = "Prior value high";
		sc.Subgraph[SG_PDH].DrawStyle = DRAWSTYLE_POINT;
		sc.Subgraph[SG_PDP].Name = "Prior point of control";
		sc.Subgraph[SG_PDP].DrawStyle = DRAWSTYLE_POINT;
		sc.Subgraph[SG_PDL].Name = "Prior value low";
		sc.Subgraph[SG_PDL].DrawStyle = DRAWSTYLE_POINT;
		for (int k = 0; k < SG_COUNT; ++k)
			sc.Subgraph[k].DrawZeros = 0;

		sc.Input[IN_SETUP].Name = "01 Setups";
		sc.Input[IN_SETUP].SetCustomInputStrings("Both;Value fade;Discovery continuation");
		sc.Input[IN_SETUP].SetCustomInputIndex(0);
		sc.Input[IN_RULES].Name = "01 Rules";
		sc.Input[IN_RULES].SetCustomInputStrings("Core;Filtered");
		sc.Input[IN_RULES].SetCustomInputIndex(0);
		sc.Input[IN_DIR].Name = "01 Trade direction";
		sc.Input[IN_DIR].SetCustomInputStrings("Both;Long only;Short only");
		sc.Input[IN_DIR].SetCustomInputIndex(0);
		sc.Input[IN_HOLD].Name = "01 Closes to confirm a state";
		sc.Input[IN_HOLD].SetInt(2); sc.Input[IN_HOLD].SetIntLimits(1, 10);
		sc.Input[IN_FORM_MIN].Name = "01 Value forms after (min)";
		sc.Input[IN_FORM_MIN].SetInt(30); sc.Input[IN_FORM_MIN].SetIntLimits(5, 240);
		sc.Input[IN_ARM_PCT].Name = "01 Arm distance (% of value width)";
		sc.Input[IN_ARM_PCT].SetFloat(30); sc.Input[IN_ARM_PCT].SetFloatLimits(5, 100);
		sc.Input[IN_PEND_MIN].Name = "01 Cancel limit after (min)";
		sc.Input[IN_PEND_MIN].SetInt(120); sc.Input[IN_PEND_MIN].SetIntLimits(5, 720);
		sc.Input[IN_STOP_PCT].Name = "01 Stop distance (% of value width)";
		sc.Input[IN_STOP_PCT].SetFloat(20); sc.Input[IN_STOP_PCT].SetFloatLimits(5, 100);
		sc.Input[IN_STOP_TK].Name = "01 Minimum stop distance (ticks)";
		sc.Input[IN_STOP_TK].SetInt(4); sc.Input[IN_STOP_TK].SetIntLimits(1, 200);
		sc.Input[IN_MIN_RR].Name = "01 Min reward to risk (Filtered)";
		sc.Input[IN_MIN_RR].SetFloat(1.0); sc.Input[IN_MIN_RR].SetFloatLimits(0.5, 1000);
		sc.Input[IN_HOURS_START].Name = "01 Trade window start (Filtered, NY)";
		sc.Input[IN_HOURS_START].SetTime(((9) * 3600 + ( 30) * 60 + ( 0)));
		sc.Input[IN_HOURS_END].Name = "01 Trade window end (Filtered, NY)";
		sc.Input[IN_HOURS_END].SetTime(((16) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_BE].Name = "01 Move stop to entry after TP1";
		sc.Input[IN_BE].SetYesNo(0);
		sc.Input[IN_MAX_SETUPS].Name = "01 Max setups at once";
		sc.Input[IN_MAX_SETUPS].SetInt(6); sc.Input[IN_MAX_SETUPS].SetIntLimits(1, 20);
		sc.Input[IN_RISK].Name = "01 Risk per trade ($)";
		sc.Input[IN_RISK].SetFloat(300); sc.Input[IN_RISK].SetFloatLimits(0, 100000000);
		sc.Input[IN_SIZE_ON].Name = "01 Sizing on entry label";
		sc.Input[IN_SIZE_ON].SetYesNo(0);

		sc.Input[IN_SRC].Name = "02 Value source";
		sc.Input[IN_SRC].SetCustomInputStrings("Session profile;Session VWAP");
		sc.Input[IN_SRC].SetCustomInputIndex(0);
		sc.Input[IN_VA_PCT].Name = "02 Value area (%)";
		sc.Input[IN_VA_PCT].SetFloat(70); sc.Input[IN_VA_PCT].SetFloatLimits(50, 90);
		sc.Input[IN_BIN_TK].Name = "02 Profile bin (ticks)";
		sc.Input[IN_BIN_TK].SetInt(4); sc.Input[IN_BIN_TK].SetIntLimits(1, 200);
		sc.Input[IN_SD].Name = "02 VWAP band (std dev)";
		sc.Input[IN_SD].SetFloat(1.0); sc.Input[IN_SD].SetFloatLimits(0.5, 3);
		sc.Input[IN_VA_STEP].Name = "02 Value update (min)";
		sc.Input[IN_VA_STEP].SetInt(1); sc.Input[IN_VA_STEP].SetIntLimits(1, 30);
		sc.Input[IN_SESS_HR].Name = "02 Session starts (NY hour)";
		sc.Input[IN_SESS_HR].SetInt(18); sc.Input[IN_SESS_HR].SetIntLimits(0, 23);

		sc.Input[IN_MODE].Name = "03 Detail level";
		sc.Input[IN_MODE].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_TF_LIMIT].Name = "03 Hide above timeframe (min)";
		sc.Input[IN_TF_LIMIT].SetInt(15); sc.Input[IN_TF_LIMIT].SetIntLimits(1, 1440);
		sc.Input[IN_LOOK].Name = "03 How far back";
		sc.Input[IN_LOOK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOK].SetCustomInputIndex(1);
		sc.Input[IN_MAX_VIS].Name = "03 Closed trades shown";
		sc.Input[IN_MAX_VIS].SetInt(8); sc.Input[IN_MAX_VIS].SetIntLimits(1, 40);
		sc.Input[IN_TAG_MAX].Name = "03 State tags shown";
		sc.Input[IN_TAG_MAX].SetInt(8); sc.Input[IN_TAG_MAX].SetIntLimits(1, 30);
		sc.Input[IN_HIDE_DONE].Name = "03 Hide stopped-out trades";
		sc.Input[IN_HIDE_DONE].SetYesNo(1);
		sc.Input[IN_STAGE].Name = "03 Show state tags";
		sc.Input[IN_STAGE].SetYesNo(1);
		sc.Input[IN_PEND].Name = "03 Show pending setups";
		sc.Input[IN_PEND].SetYesNo(1);
		sc.Input[IN_PLAN].Name = "03 Show SL / TP lines";
		sc.Input[IN_PLAN].SetYesNo(1);
		sc.Input[IN_LABELS].Name = "03 Show labels";
		sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_XTEXT].Name = "03 Show SL / TP text";
		sc.Input[IN_XTEXT].SetYesNo(1);
		sc.Input[IN_PRICES].Name = "03 Show prices on SL / TP";
		sc.Input[IN_PRICES].SetYesNo(1);
		sc.Input[IN_RES_TXT].Name = "03 Show result on closed trades";
		sc.Input[IN_RES_TXT].SetYesNo(0);
		sc.Input[IN_LV_LBL].Name = "03 Show value level labels";
		sc.Input[IN_LV_LBL].SetYesNo(1);
		sc.Input[IN_SHOW_PD].Name = "03 Prior session value (Full)";
		sc.Input[IN_SHOW_PD].SetYesNo(1);
		sc.Input[IN_HIST].Name = "03 Show volume profile";
		sc.Input[IN_HIST].SetYesNo(1);
		sc.Input[IN_HIST_W].Name = "03 Profile width (bars)";
		sc.Input[IN_HIST_W].SetInt(30); sc.Input[IN_HIST_W].SetIntLimits(5, 150);
		sc.Input[IN_HIST_TR].Name = "03 Profile transparency";
		sc.Input[IN_HIST_TR].SetInt(70); sc.Input[IN_HIST_TR].SetIntLimits(30, 95);
		sc.Input[IN_EXT].Name = "03 Line extension (bars)";
		sc.Input[IN_EXT].SetInt(12); sc.Input[IN_EXT].SetIntLimits(2, 100);
		sc.Input[IN_TAIL].Name = "03 Entry line length (bars)";
		sc.Input[IN_TAIL].SetInt(6); sc.Input[IN_TAIL].SetIntLimits(1, 60);

		sc.Input[IN_PRESET].Name = "04 Style preset";
		sc.Input[IN_PRESET].SetCustomInputStrings("Default;Clean");
		sc.Input[IN_PRESET].SetCustomInputIndex(0);
		sc.Input[IN_C_LONG].Name = "04 Long";
		sc.Input[IN_C_LONG].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_C_SHORT].Name = "04 Short";
		sc.Input[IN_C_SHORT].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_C_EDGE].Name = "04 Value edges";
		sc.Input[IN_C_EDGE].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_EDGE_W].Name = "04 Value edges width";
		sc.Input[IN_EDGE_W].SetInt(1); sc.Input[IN_EDGE_W].SetIntLimits(1, 4);
		sc.Input[IN_C_POC].Name = "04 Point of control";
		sc.Input[IN_C_POC].SetColor(RGB(0xD9, 0x90, 0x2B));
		sc.Input[IN_POC_ST].Name = "04 Point of control style";
		sc.Input[IN_POC_ST].SetCustomInputStrings("Line;Dotted");
		sc.Input[IN_POC_ST].SetCustomInputIndex(0);
		sc.Input[IN_POC_W].Name = "04 Point of control width";
		sc.Input[IN_POC_W].SetInt(1); sc.Input[IN_POC_W].SetIntLimits(1, 4);
		sc.Input[IN_C_FILL].Name = "04 Value zone";
		sc.Input[IN_C_FILL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_FILL_TR].Name = "04 Value zone transparency";
		sc.Input[IN_FILL_TR].SetInt(92); sc.Input[IN_FILL_TR].SetIntLimits(50, 98);
		sc.Input[IN_C_RISK].Name = "04 SL / TP";
		sc.Input[IN_C_RISK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_RISK_ST].Name = "04 SL / TP style";
		sc.Input[IN_RISK_ST].SetCustomInputStrings("Solid;Dashed;Dotted");
		sc.Input[IN_RISK_ST].SetCustomInputIndex(2);
		sc.Input[IN_RISK_W].Name = "04 SL / TP width";
		sc.Input[IN_RISK_W].SetInt(1); sc.Input[IN_RISK_W].SetIntLimits(1, 4);
		sc.Input[IN_C_BE].Name = "04 Break-even";
		sc.Input[IN_C_BE].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_PEND_ST].Name = "04 Pending line style";
		sc.Input[IN_PEND_ST].SetCustomInputStrings("Solid;Dashed;Dotted");
		sc.Input[IN_PEND_ST].SetCustomInputIndex(1);
		sc.Input[IN_E_W].Name = "04 Entry line width";
		sc.Input[IN_E_W].SetInt(2); sc.Input[IN_E_W].SetIntLimits(1, 4);
		sc.Input[IN_L_SZ].Name = "04 Text size: value and state";
		sc.Input[IN_L_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_L_SZ].SetCustomInputIndex(0);
		sc.Input[IN_X_SZ].Name = "04 Text size: SL / TP";
		sc.Input[IN_X_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_X_SZ].SetCustomInputIndex(0);
		sc.Input[IN_E_SZ].Name = "04 Text size: entry";
		sc.Input[IN_E_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_E_SZ].SetCustomInputIndex(1);

		sc.Input[IN_PANEL].Name = "05 Show panel";
		sc.Input[IN_PANEL].SetYesNo(1);
		sc.Input[IN_PANEL_BG].Name = "05 Card background";
		sc.Input[IN_PANEL_BG].SetYesNo(1);
		sc.Input[IN_PANEL_POS].Name = "05 Position";
		sc.Input[IN_PANEL_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_PANEL_POS].SetCustomInputIndex(0);
		sc.Input[IN_PANEL_SZ].Name = "05 Text size";
		sc.Input[IN_PANEL_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_PANEL_SZ].SetCustomInputIndex(1);
		sc.Input[IN_COMPACT].Name = "05 Compact";
		sc.Input[IN_COMPACT].SetYesNo(0);
		sc.Input[IN_PANEL_COLOR].Name = "05 Panel text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0x13, 0x17, 0x22));

		sc.Input[IN_ALERTS].Name = "06 Entry alerts (Sierra only)";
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
	const int iSetup = (int)sc.Input[IN_SETUP].GetIndex();          // 0 both, 1 value fade, 2 discovery
	const bool filtered = (int)sc.Input[IN_RULES].GetIndex() == 1;
	const int iDir = (int)sc.Input[IN_DIR].GetIndex();               // 0 both, 1 long only, 2 short only
	const int iHold = sc.Input[IN_HOLD].GetInt();
	const int iFormMin = sc.Input[IN_FORM_MIN].GetInt();
	const double iArmPct = sc.Input[IN_ARM_PCT].GetFloat();
	const int iPendMin = sc.Input[IN_PEND_MIN].GetInt();
	const double iStopPct = sc.Input[IN_STOP_PCT].GetFloat();
	const int iStopTk = sc.Input[IN_STOP_TK].GetInt();
	const double iMinRR = sc.Input[IN_MIN_RR].GetFloat();
	const int hoursStart = sc.Input[IN_HOURS_START].GetTime();
	const int hoursEnd = sc.Input[IN_HOURS_END].GetTime();
	const bool iBE = sc.Input[IN_BE].GetYesNo() != 0;
	const int iMaxSetups = sc.Input[IN_MAX_SETUPS].GetInt();
	const double iRisk = sc.Input[IN_RISK].GetFloat();
	const bool iSizeOn = sc.Input[IN_SIZE_ON].GetYesNo() != 0;
	const bool srcVwap = (int)sc.Input[IN_SRC].GetIndex() == 1;
	const double iVaPct = sc.Input[IN_VA_PCT].GetFloat();
	const int iBinTk = sc.Input[IN_BIN_TK].GetInt();
	const double iSd = sc.Input[IN_SD].GetFloat();
	const int iVaStep = sc.Input[IN_VA_STEP].GetInt();
	const int iSessHr = sc.Input[IN_SESS_HR].GetInt();
	const bool full = (int)sc.Input[IN_MODE].GetIndex() == 1;
	const int iTfLimit = sc.Input[IN_TF_LIMIT].GetInt();
	const int iLook = (int)sc.Input[IN_LOOK].GetIndex();
	const int iMaxVis = sc.Input[IN_MAX_VIS].GetInt();
	const int iTagMax = sc.Input[IN_TAG_MAX].GetInt();
	const bool iHideDone = sc.Input[IN_HIDE_DONE].GetYesNo() != 0;
	const bool iStage = sc.Input[IN_STAGE].GetYesNo() != 0;
	const bool iPend = sc.Input[IN_PEND].GetYesNo() != 0;
	const bool iPlan = sc.Input[IN_PLAN].GetYesNo() != 0;
	const bool iLabels = sc.Input[IN_LABELS].GetYesNo() != 0;
	const bool iXText = sc.Input[IN_XTEXT].GetYesNo() != 0;
	const bool iPrices = sc.Input[IN_PRICES].GetYesNo() != 0;
	const bool iResTxt = sc.Input[IN_RES_TXT].GetYesNo() != 0;
	const bool iLvLbl = sc.Input[IN_LV_LBL].GetYesNo() != 0;
	const bool iShowPd = sc.Input[IN_SHOW_PD].GetYesNo() != 0;
	const bool iHist = sc.Input[IN_HIST].GetYesNo() != 0;
	const int iHistW = sc.Input[IN_HIST_W].GetInt();
	const int histTr = sc.Input[IN_HIST_TR].GetInt();
	const int iExt = sc.Input[IN_EXT].GetInt();
	const int iTail = sc.Input[IN_TAIL].GetInt();
	const bool clean = (int)sc.Input[IN_PRESET].GetIndex() == 1;
	auto f_c = [&](COLORREF c) -> COLORREF { return clean ? RGB(0, 0, 0) : c; };
	const COLORREF cLong = f_c(sc.Input[IN_C_LONG].GetColor());
	const COLORREF cShort = f_c(sc.Input[IN_C_SHORT].GetColor());
	const COLORREF cEdge = f_c(sc.Input[IN_C_EDGE].GetColor());
	const int edgeW = sc.Input[IN_EDGE_W].GetInt();
	const COLORREF cPoc = f_c(sc.Input[IN_C_POC].GetColor());
	const bool pocDotted = (int)sc.Input[IN_POC_ST].GetIndex() == 1;
	const int pocW = sc.Input[IN_POC_W].GetInt();
	const COLORREF cFill = f_c(sc.Input[IN_C_FILL].GetColor());
	const int fillTr = sc.Input[IN_FILL_TR].GetInt();
	// z1.1: sc.TransparencyLevel does not exist in ACSIL; apply the fill transparency
	// input to the study transparency level when it differs.
	if (!sc.LastCallToFunction && sc.GetChartStudyTransparencyLevel(sc.ChartNumber, sc.StudyGraphInstanceID) != fillTr)
		sc.SetChartStudyTransparencyLevel(sc.ChartNumber, sc.StudyGraphInstanceID, fillTr);
	const COLORREF cRisk = f_c(sc.Input[IN_C_RISK].GetColor());
	const int riskSt = (int)sc.Input[IN_RISK_ST].GetIndex();         // 0 solid, 1 dashed, 2 dotted
	const int riskW = sc.Input[IN_RISK_W].GetInt();
	const COLORREF cBe = sc.Input[IN_C_BE].GetColor();           // Pine: not passed through f_c
	const int pendSt = (int)sc.Input[IN_PEND_ST].GetIndex();
	const int eW = sc.Input[IN_E_W].GetInt();
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	auto fsz = [&](int idx) { return FONT_SIZES[(std::min)(4, (std::max)(0, idx))]; };
	const int lSz = fsz((int)sc.Input[IN_L_SZ].GetIndex());
	const int xSz = fsz((int)sc.Input[IN_X_SZ].GetIndex());
	const int eSz = fsz((int)sc.Input[IN_E_SZ].GetIndex());
	const bool iPanel = sc.Input[IN_PANEL].GetYesNo() != 0;
	const bool iPanelBg = sc.Input[IN_PANEL_BG].GetYesNo() != 0;
	const int iPanelPos = (int)sc.Input[IN_PANEL_POS].GetIndex();
	const int panelSz = fsz((std::min)(3, (int)sc.Input[IN_PANEL_SZ].GetIndex()));
	const bool iCompact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	const COLORREF panelColor = f_c(sc.Input[IN_PANEL_COLOR].GetColor());
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	const int chartSec = sc.SecondsPerBar;
	const bool okTf = chartSec > 0 && chartSec < 86400;
	const bool showDraw = okTf && chartSec <= iTfLimit * 60;
	const int64_t lbMs = iLook == 0 ? 86400000LL : iLook == 1 ? 604800000LL : iLook == 2 ? 2592000000LL : 0;
	const double mintick = sc.TickSize;
	const double binSz = iBinTk * mintick;
	const bool needProf = !srcVwap || (iHist && showDraw);
	const int64_t sessOff = (int64_t)(24 - iSessHr) * 3600000;
	const bool allowL = iDir != 2;
	const bool allowS = iDir != 1;
	const double pointValue = sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 0.0;

	// subgraph look follows the inputs (Pine plot colours / widths / styles)
	sc.Subgraph[SG_VAH].PrimaryColor = cEdge; sc.Subgraph[SG_VAH].LineWidth = edgeW;
	sc.Subgraph[SG_VAL].PrimaryColor = cEdge; sc.Subgraph[SG_VAL].LineWidth = edgeW;
	sc.Subgraph[SG_POC].PrimaryColor = cPoc; sc.Subgraph[SG_POC].LineWidth = pocW;
	sc.Subgraph[SG_POC].DrawStyle = pocDotted ? DRAWSTYLE_POINT : DRAWSTYLE_LINE_SKIP_ZEROS;
	sc.Subgraph[SG_FILL_TOP].PrimaryColor = cFill;
	sc.Subgraph[SG_FILL_BOT].PrimaryColor = cFill;
	sc.Subgraph[SG_PDH].PrimaryColor = cEdge; sc.Subgraph[SG_PDH].LineWidth = 1;
	sc.Subgraph[SG_PDP].PrimaryColor = cPoc; sc.Subgraph[SG_PDP].LineWidth = 1;
	sc.Subgraph[SG_PDL].PrimaryColor = cEdge; sc.Subgraph[SG_PDL].LineWidth = 1;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	const bool fullRecalc = sc.IsFullRecalculation || sc.UpdateStartIndex == 0;
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	auto price = [&](double p) -> std::string { return naD(p) ? std::string("-") : std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	const int64_t timenow = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.CurrentSystemDateTime, TIMEZONE_UTC));

	auto setPlots = [&](int idx) {
		bool plotOk = showDraw && S.st > 0 && !naD(S.vah);
		bool pdOk = showDraw && full && iShowPd && !naD(S.pdH);
		sc.Subgraph[SG_VAH][idx] = plotOk ? S.vah : 0;
		sc.Subgraph[SG_VAL][idx] = plotOk ? S.val : 0;
		sc.Subgraph[SG_POC][idx] = plotOk ? S.poc : 0;
		sc.Subgraph[SG_FILL_TOP][idx] = plotOk ? S.vah : 0;
		sc.Subgraph[SG_FILL_BOT][idx] = plotOk ? S.val : 0;
		sc.Subgraph[SG_PDH][idx] = pdOk ? S.pdH : 0;
		sc.Subgraph[SG_PDP][idx] = pdOk && !naD(S.pdP) ? S.pdP : 0;
		sc.Subgraph[SG_PDL][idx] = pdOk && !naD(S.pdL) ? S.pdL : 0;
	};

	// ---- closed-bar processing (Pine: if barstate.isconfirmed and okTf) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const double V = sc.Volume[i];
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));
		const int64_t prevTime = S.hasPrevTime ? S.prevTime : time;   // Pine nz(time[1], time)
		S.prevTime = time;
		S.hasPrevTime = true;

		// Pine dayKey = dayofmonth(time + sessOff, NY); newSess on change or the first bar
		const SCDateTime shifted = sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(time + sessOff), TIMEZONE_UTC);
		const int dayKey = sc.ConvertDateTimeFromChartTimeZone(shifted, TIMEZONE_NEW_YORK).GetDay();
		const bool newSess = i == 0 || dayKey != (S.prevDayKey == NA_I ? dayKey : S.prevDayKey);
		S.prevDayKey = dayKey;

		// Pine ta.vwap(hlc3, newSess, iSd): volume-weighted mean and deviation
		const double hlc3 = (H + L + C) / 3.0;
		if (newSess) { S.sumV = 0; S.sumPV = 0; S.sumPPV = 0; }
		S.sumV += V;
		S.sumPV += hlc3 * V;
		S.sumPPV += hlc3 * hlc3 * V;
		double vw = NA_D, vwU = NA_D, vwL = NA_D;
		if (S.sumV > 0)
		{
			vw = S.sumPV / S.sumV;
			double var = S.sumPPV / S.sumV - vw * vw;
			double sd = std::sqrt(var > 0 ? var : 0.0);
			vwU = vw + sd * iSd;
			vwL = vw - sd * iSd;
		}
		const int tod = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK).GetTimeInSeconds();
		const bool inWin = InSess(tod, hoursStart, hoursEnd);
		double hiN = NA_D, loN = NA_D;
		if (i >= iHold - 1)
		{
			hiN = H; loN = L;
			for (int k = i - iHold + 1; k < i; ++k)
			{
				if (sc.High[k] > hiN) hiN = sc.High[k];
				if (sc.Low[k] < loN) loN = sc.Low[k];
			}
		}

		if (!okTf)
		{
			setPlots(i);
			continue;
		}

		bool fireL = false, fireS = false;

		auto f_tag = [&](const std::string& t, double y, COLORREF c) {
			if (iStage && showDraw)
			{
				S.tags.push_back(Tag{ i, y, t, c });
				if ((int)S.tags.size() > iTagMax)
					S.tags.pop_front();
			}
		};
		auto f_new = [&](int k, int d, double e, double sl, double t1, double t2, double sd, double ex) {
			double ppc = sd * pointValue;
			int n = ppc > 0 ? (int)std::floor(iRisk / ppc) : 0;
			Setup s;
			s.kind = k; s.dir = d; s.entry = e; s.sl = sl; s.slNow = sl; s.tp1 = t1; s.tp2 = t2; s.stopD = sd; s.ext = ex;
			s.tArm = time; s.bArm = i; s.cons = n; s.usd = n * ppc;
			S.setups.push_back(s);
		};
		auto f_active = [&]() { int n = 0; for (const Setup& s : S.setups) if (s.st < 2) n += 1; return n; };
		auto f_has = [&](int k, int d) { for (const Setup& s : S.setups) if (s.st == 0 && s.kind == k && s.dir == d) return true; return false; };
		// Pine f_draw() bookkeeping for finished setups (the drawing itself is rebuilt later)
		auto f_drawFlag = [&](Setup& s) {
			bool hide = s.st == 2 && iHideDone && (s.res == 1 || s.res == 5 || s.res == 6);
			bool old = s.st == 2 && lbMs > 0 && (timenow - s.tEnd) > lbMs;
			s.drawn = showDraw && !hide && !old && s.st < 3;
		};

		if (newSess)
		{
			if (!naD(S.vah) && !naD(S.val))
			{
				S.pdH = S.vah;
				S.pdP = S.poc;
				S.pdL = S.val;
			}
			std::fill(S.prof.begin(), S.prof.end(), 0.0);
			S.pBase = O - (NB / 2) * binSz;
			S.pLo = NA_I; S.pHi = NA_I;
			S.pTot = 0.0; S.pkV = 0.0; S.pkI = 0;
			S.lastVaT = 0;
			S.st = 0; S.upC = 0; S.dnC = 0; S.inC = 0;
			S.discExt = NA_D;
			S.fLok = true; S.fSok = true; S.cLok = false; S.cSok = false;
			S.cLx = NA_D; S.cSx = NA_D;
			S.sessBar = i;
			S.sessT = time;
			S.vah = NA_D; S.poc = NA_D; S.val = NA_D;
		}

		const bool aged = (double)(time - S.sessT) / MIN_MS >= iFormMin;
		if (needProf && binSz > 0)
		{
			int i0 = (std::max)(0, (std::min)(NB - 1, (int)std::floor((L - S.pBase) / binSz)));
			int i1 = (std::max)(0, (std::min)(NB - 1, (int)std::floor((H - S.pBase) / binSz)));
			double vv = V > 0 ? V : 1.0;
			double share = vv / (i1 - i0 + 1);
			for (int k = i0; k <= i1; ++k)
			{
				double nv = S.prof[k] + share;
				S.prof[k] = nv;
				if (nv > S.pkV) { S.pkV = nv; S.pkI = k; }
			}
			S.pTot += vv;
			S.pLo = S.pLo == NA_I ? i0 : (std::min)(S.pLo, i0);
			S.pHi = S.pHi == NA_I ? i1 : (std::max)(S.pHi, i1);
		}
		if (!srcVwap)
		{
			if (aged && (time - S.lastVaT) >= iVaStep * MIN_MS && S.pLo != NA_I)
			{
				double a1, a2, a3;
				ValueArea(S.prof, S.pBase, binSz, S.pLo, S.pHi, S.pkI, S.pTot, iVaPct, a1, a2, a3);
				if (a1 > a3)
				{
					S.vah = a1; S.poc = a2; S.val = a3;
					S.lastVaT = time;
				}
			}
		}
		else if (aged && !naD(vwU) && !naD(vwL) && vwU > vwL)
		{
			S.vah = vwU; S.poc = vw; S.val = vwL;
		}

		const bool formed = aged && !naD(S.vah);

		const int prevSt = S.st;
		if (formed)
		{
			S.upC = C > S.vah ? S.upC + 1 : 0;
			S.dnC = C < S.val ? S.dnC + 1 : 0;
			S.inC = C <= S.vah && C >= S.val ? S.inC + 1 : 0;
			if (S.st == 0)
				S.st = 1;
			if (S.upC >= iHold && S.st != 2)
			{
				S.st = 2; S.discExt = hiN; S.cLok = true; S.cLx = NA_D;
			}
			else if (S.dnC >= iHold && S.st != 3)
			{
				S.st = 3; S.discExt = loN; S.cSok = true; S.cSx = NA_D;
			}
			else if ((S.st == 2 || S.st == 3) && S.inC >= iHold)
			{
				S.st = 1; S.fLok = true; S.fSok = true;
			}
			if (S.st == 2)
				S.discExt = (std::max)(naD(S.discExt) ? H : S.discExt, H);
			if (S.st == 3)
				S.discExt = (std::min)(naD(S.discExt) ? L : S.discExt, L);
			if (S.st == 1)
			{
				if (C >= S.poc) S.fLok = true;
				if (C <= S.poc) S.fSok = true;
			}
			if (S.st == 2 && !S.cLok && !naD(S.cLx) && H > S.cLx)
				S.cLok = true;
			if (S.st == 3 && !S.cSok && !naD(S.cSx) && L < S.cSx)
				S.cSok = true;
			if (S.st != prevSt)
			{
				if (S.st == 1)
					f_tag(prevSt == 0 ? "BAL" : "NEW BAL", S.poc, cEdge);
				else if (S.st == 2)
					f_tag("DISC \xE2\x96\xB2", S.vah, cLong);
				else if (S.st == 3)
					f_tag("DISC \xE2\x96\xBC", S.val, cShort);
			}
		}

		const bool flat = newSess || (filtered && !inWin);
		for (Setup& s : S.setups)
		{
			if (s.st == 0)
			{
				bool filled = false;
				bool kill = newSess;
				std::string why = "new session";
				if (!kill)
				{
					bool tapped = s.dir == 1 ? L <= s.entry : H >= s.entry;
					if (tapped)
					{
						if (s.kind == 1)
						{
							bool rej = !filtered || (s.dir == 1 ? C > s.entry : C < s.entry);
							if (rej) filled = true;
							else { kill = true; why = "no rejection close"; }
						}
						else
						{
							bool hold = s.dir == 1 ? C >= s.entry : C <= s.entry;
							if (hold) filled = true;
							else { kill = true; why = "edge lost"; }
						}
					}
				}
				if (!filled && !kill)
				{
					bool stateBad = s.kind == 1 ? S.st != 1 : S.st != (s.dir == 1 ? 2 : 3);
					if (stateBad) { kill = true; why = "state changed"; }
					else if (filtered && !inWin) { kill = true; why = "window closed"; }
					else if (time - s.tArm > iPendMin * MIN_MS) { kill = true; why = "expired"; }
				}
				if (filled)
				{
					s.st = 1;
					s.tFill = time;
					s.bFill = i;
					if (s.kind == 1)
					{
						S.nFade += 1;
						if (s.dir == 1) S.fLok = false; else S.fSok = false;
					}
					else
					{
						S.nCont += 1;
						if (s.dir == 1) { S.cLok = false; S.cLx = s.ext; }
						else { S.cSok = false; S.cSx = s.ext; }
					}
					if (s.dir == 1) fireL = true; else fireS = true;
					bool stopped = s.dir == 1 ? L <= s.sl : H >= s.sl;
					if (stopped)
					{
						s.st = 2;
						s.res = 1;
						s.tEnd = time;
						s.bEnd = i;
					}
				}
				else if (kill)
				{
					s.st = 3;
					S.blk = Sig(s) + " dropped: " + why;
				}
			}
			else if (s.st == 1 && s.bFill < i)
			{
				int r = 0;
				if (flat)
					r = s.t1 ? 2 : 5;
				else
				{
					bool lg = s.dir == 1;
					bool hitSl = lg ? L <= s.slNow : H >= s.slNow;
					bool hitT1 = lg ? H >= s.tp1 : L <= s.tp1;
					bool hitT2 = lg ? H >= s.tp2 : L <= s.tp2;
					if (hitSl)
						r = s.t1 ? (iBE ? 4 : 6) : 1;
					else if (hitT2)
						r = 3;
					else if (hitT1 && !s.t1)
					{
						s.t1 = true;
						if (iBE) s.slNow = s.entry;
					}
				}
				if (r > 0)
				{
					s.st = 2;
					s.res = r;
					s.tEnd = newSess ? prevTime : time;
					s.bEnd = newSess ? (std::max)(i - 1, s.bFill + 1) : i;
				}
			}
		}

		for (Setup& s : S.setups)
		{
			if (s.st == 2 && !s.counted)
			{
				s.counted = true;
				S.lastRes = Sig(s) + " " + ResName(s.res);
				if (s.res == 2 || s.res == 3 || s.res == 6) S.nTp1 += 1;
				else if (s.res == 1) S.nStop += 1;
				else S.nOther += 1;
			}
		}

		const bool armOk = formed && (!filtered || inWin);
		if (armOk)
		{
			double w = S.vah - S.val;
			double armD = iArmPct / 100.0 * w;
			double stopD = (std::max)(iStopTk * mintick, iStopPct / 100.0 * w);
			if (S.st == 1 && iSetup != 2)
			{
				if (allowL && S.fLok && !f_has(1, 1) && C >= S.val && C - S.val <= armD)
				{
					double rr = (S.poc - S.val) / stopD;
					if (S.poc - S.val < 2 * mintick)
						S.blk = "VF+ point of control at the edge";
					else if (filtered && rr < iMinRR)
						S.blk = "VF+ reward " + Fmt("%.1f", rr) + "R under " + Fmt("%.1f", iMinRR) + "R";
					else if (f_active() >= iMaxSetups)
						S.blk = "SETUP CAP";
					else
						f_new(1, 1, S.val, S.val - stopD, S.poc, S.vah, stopD, NA_D);
				}
				if (allowS && S.fSok && !f_has(1, -1) && C <= S.vah && S.vah - C <= armD)
				{
					double rr = (S.vah - S.poc) / stopD;
					if (S.vah - S.poc < 2 * mintick)
						S.blk = "VF- point of control at the edge";
					else if (filtered && rr < iMinRR)
						S.blk = "VF- reward " + Fmt("%.1f", rr) + "R under " + Fmt("%.1f", iMinRR) + "R";
					else if (f_active() >= iMaxSetups)
						S.blk = "SETUP CAP";
					else
						f_new(1, -1, S.vah, S.vah + stopD, S.poc, S.val, stopD, NA_D);
				}
			}
			if (S.st == 2 && iSetup != 1 && allowL && S.cLok && !f_has(2, 1) && C > S.vah && C - S.vah <= armD)
			{
				double t1 = (std::max)(S.discExt, S.vah + stopD);
				double rr = (t1 - S.vah) / stopD;
				if (filtered && rr < iMinRR)
					S.blk = "DC+ reward " + Fmt("%.1f", rr) + "R under " + Fmt("%.1f", iMinRR) + "R";
				else if (f_active() >= iMaxSetups)
					S.blk = "SETUP CAP";
				else
					f_new(2, 1, S.vah, S.vah - stopD, t1, t1 + w, stopD, S.discExt);
			}
			if (S.st == 3 && iSetup != 1 && allowS && S.cSok && !f_has(2, -1) && C < S.val && S.val - C <= armD)
			{
				double t1 = (std::min)(S.discExt, S.val - stopD);
				double rr = (S.val - t1) / stopD;
				if (filtered && rr < iMinRR)
					S.blk = "DC- reward " + Fmt("%.1f", rr) + "R under " + Fmt("%.1f", iMinRR) + "R";
				else if (f_active() >= iMaxSetups)
					S.blk = "SETUP CAP";
				else
					f_new(2, -1, S.val, S.val + stopD, t1, t1 - w, stopD, S.discExt);
			}
		}

		// Pine draw loop: finished setups are drawn once (fin), active ones on live bars
		for (Setup& s : S.setups)
		{
			if (s.st >= 2 && !s.fin)
			{
				f_drawFlag(s);
				s.fin = true;
			}
		}
		int cd = 0;
		for (const Setup& s : S.setups)
			if (s.st == 2 && s.drawn) cd += 1;
		for (Setup& s : S.setups)
		{
			bool old = s.st == 2 && lbMs > 0 && (timenow - s.tEnd) > lbMs;
			if (s.st == 2 && s.drawn && (cd > iMaxVis || old))
			{
				s.drawn = false;
				cd -= 1;
			}
		}
		for (size_t j = 0; j < S.setups.size();)
		{
			const Setup& q = S.setups[j];
			if (q.st >= 2 && !q.drawn && q.fin)
				S.setups.erase(S.setups.begin() + j);
			else
				++j;
		}

		setPlots(i);

		if (alertsOn && !fullRecalc && i == lastClosed)
		{
			if (fireL) sc.SetAlert(1, i, "Auction Model long entry");
			if (fireS) sc.SetAlert(2, i, "Auction Model short entry");
		}
	}

	// forming bar: plots show the state after the last closed bar (Pine plots var values)
	const int last = sc.ArraySize - 1;
	if (last >= 0)
		setPlots(last);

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

	if (last < 0)
		return;

	// bar index -> chart date-time, extrapolated to the right of the last bar
	auto idxTime = [&](int idx) -> SCDateTime {
		if (idx < 0) idx = 0;
		if (idx <= last) return sc.BaseDateTimeIn[idx];
		double secs = (double)(idx - last) * (chartSec > 0 ? chartSec : 60);
		return SCDateTime(sc.BaseDateTimeIn[last].GetAsDouble() + secs / 86400.0);
	};
	auto lineStyle = [](int st) { return st == 0 ? LINESTYLE_SOLID : st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };

	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	const int bi = S.lastDone;   // bar_index of the last confirmed bar (Pine draws inside the confirmed block)
	const bool plotOk = showDraw && S.st > 0 && !naD(S.vah);
	const bool pdOk = showDraw && full && iShowPd && !naD(S.pdH);

	// setups (Pine f_draw)
	if (showDraw && bi >= 0)
	{
		for (const Setup& s : S.setups)
		{
			bool active = s.st < 2;
			if (!active && !(s.st == 2 && s.drawn))
				continue;
			COLORREF cd = s.dir == 1 ? cLong : cShort;
			COLORREF cr = cRisk;
			if (s.st == 0)
			{
				if (iPend)
				{
					int x2 = bi + iExt;
					// Pine color.new(cd / cr, pendT): full colour, no alpha in Sierra
					lines.push_back(DLine{ s.bArm, x2, s.entry, cd, pendSt, 1 });
					if (iPlan)
					{
						lines.push_back(DLine{ s.bArm, x2, s.sl, cr, pendSt, 1 });
						lines.push_back(DLine{ s.bArm, x2, s.tp1, cr, pendSt, 1 });
					}
					if (iLabels)
						labels.push_back(DLabel{ x2, s.entry, Sig(s) + "? " + price(s.entry), cd, eSz });
				}
			}
			else
			{
				int xe = s.bFill + iTail;
				int x2 = s.st == 1 ? bi + iExt : (std::max)(s.bEnd, s.bFill + 1);
				lines.push_back(DLine{ s.bFill, xe, s.entry, cd, 0, eW });
				if (iPlan)
				{
					lines.push_back(DLine{ s.bFill, x2, s.sl, cr, riskSt, riskW });
					lines.push_back(DLine{ s.bFill, x2, s.tp1, cr, riskSt, riskW });
					lines.push_back(DLine{ s.bFill, x2, s.tp2, cr, riskSt, riskW });
					if (iBE && s.t1)
						lines.push_back(DLine{ s.bFill, x2, s.entry, cBe, 2, riskW });
				}
				if (iLabels)
				{
					std::string et = Sig(s) + (iSizeOn ? " " + std::to_string(s.cons) + " contracts = $" + Fmt("%.0f", s.usd) : std::string()) + (iResTxt && s.st == 2 ? std::string(" ") + ResName(s.res) : std::string());
					labels.push_back(DLabel{ xe, s.entry, et, cd, eSz });
					if (iPlan && (iXText || iPrices))
					{
						auto lv = [&](const char* nm, double p) {
							return (iXText ? std::string(nm) : std::string()) + (iXText && iPrices ? " " : "") + (iPrices ? price(p) : std::string());
						};
						labels.push_back(DLabel{ x2, s.sl, lv("SL", s.sl), cr, xSz });
						labels.push_back(DLabel{ x2, s.tp1, lv("TP1", s.tp1), cr, xSz });
						labels.push_back(DLabel{ x2, s.tp2, lv("TP2", s.tp2), cr, xSz });
					}
				}
			}
		}
	}
	// state tags
	for (const Tag& g : S.tags)
		labels.push_back(DLabel{ g.bar, g.y, g.text, g.c, lSz });
	// value level labels (Pine f_edge at the last confirmed bar + 2)
	if (bi >= 0 && iLvLbl && iLabels && plotOk)
	{
		auto edge = [&](double y, const char* t, COLORREF c) {
			if (!naD(y)) labels.push_back(DLabel{ bi + 2, y, std::string(t) + " " + price(y), c, lSz });
		};
		edge(S.vah, "VAH", cEdge);
		edge(S.poc, srcVwap ? "VWAP" : "POC", cPoc);
		edge(S.val, "VAL", cEdge);
		if (pdOk)
		{
			edge(S.pdH, "PD VAH", cEdge);
			edge(S.pdP, "PD POC", cPoc);
			edge(S.pdL, "PD VAL", cEdge);
		}
	}
	// volume profile histogram
	if (bi >= 0 && iHist && showDraw && S.pLo != NA_I)
	{
		int span = S.pHi - S.pLo + 1;
		int stride = (std::max)(1, (int)std::ceil(span / 160.0));
		int nBk = (int)std::ceil(span / (double)stride);
		std::vector<double> agg(nBk, 0.0);
		double mxv = 0.0;
		int pkB = 0;
		for (int k = 0; k < nBk; ++k)
		{
			double sm = 0.0;
			for (int m = 0; m < stride; ++m)
			{
				int ix = S.pLo + k * stride + m;
				if (ix <= S.pHi) sm += S.prof[ix];
			}
			agg[k] = sm;
			if (sm > mxv) { mxv = sm; pkB = k; }
		}
		if (mxv > 0)
		{
			for (int k = 0; k < nBk; ++k)
			{
				double bot = S.pBase + (S.pLo + k * stride) * binSz;
				double top = bot + stride * binSz;
				double mid = (bot + top) / 2;
				bool inVa = !naD(S.vah) && mid >= S.val && mid <= S.vah;
				int wd = (std::max)(1, (int)std::lround(agg[k] / mxv * iHistW));
				COLORREF hc = k == pkB ? cPoc : cEdge;
				int ht = k == pkB ? (std::max)(30, histTr - 30) : inVa ? histTr : (std::min)(98, histTr + 18);
				boxes.push_back(DBox{ S.sessBar, S.sessBar + wd, top, bot, hc, ht });
			}
		}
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
		t.BeginDateTime = idxTime(l.x1);
		t.EndDateTime = idxTime(l.x2);
		t.BeginValue = l.y;
		t.EndValue = l.y;
		t.Color = l.c;
		t.LineWidth = l.w;
		t.LineStyle = (SubgraphLineStyles)(lineStyle(l.st));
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
		t.BeginDateTime = idxTime(b.x1);
		t.EndDateTime = idxTime(b.x2);
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.fill;           // Pine border fully transparent
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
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
		t.BeginDateTime = idxTime(g.x);
		t.BeginValue = g.y;
		t.Text = g.text.c_str();
		t.Color = g.c;
		t.FontSize = g.size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = DT_LEFT | DT_VCENTER;   // Pine label.style_label_left
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (iPanel)
	{
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 17) key += ' ';
			return key + v + "\n";
		};
		int np = 0, no = 0;
		for (const Setup& s : S.setups)
		{
			if (s.st == 0) np += 1;
			else if (s.st == 1) no += 1;
		}
		const char* lab[9] = { "Auction Model+", "State", "Setups", "Last", "Value high", "Point of control", "Value low", "Width", "Blocked" };
		std::string vl[9];
		vl[0] = srcVwap ? std::string("VWAP bands") : "Profile " + Fmt("%.0f", iVaPct) + "%";
		vl[1] = okTf ? std::string(StateName(S.st)) + (filtered && !InSess(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_NEW_YORK).GetTimeInSeconds(), hoursStart, hoursEnd) ? " (OUT OF WINDOW)" : "") : std::string("INTRADAY ONLY");
		vl[2] = std::to_string(np) + " pending / " + std::to_string(no) + " open";
		vl[3] = S.lastRes + " (" + std::to_string(S.nTp1) + " TP1 / " + std::to_string(S.nStop) + " stop / " + std::to_string(S.nTp1 + S.nStop + S.nOther) + " total)";
		vl[4] = price(S.vah);
		vl[5] = price(S.poc);
		vl[6] = price(S.val);
		vl[7] = naD(S.vah) ? std::string("-") : price(S.vah - S.val);
		vl[8] = S.blk;
		const int shown = iCompact ? 4 : 9;
		std::string txt;
		for (int r = 0; r < shown; ++r)
			txt += row(lab[r], vl[r]);

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = iPanelPos == 0 || iPanelPos == 1;
		const bool top = iPanelPos == 0 || iPanelPos == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = panelSz;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = iPanelBg ? 0 : 1;
		t.FontBackColor = RGB(255, 255, 255);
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
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedPanel = usedPanel;
}
