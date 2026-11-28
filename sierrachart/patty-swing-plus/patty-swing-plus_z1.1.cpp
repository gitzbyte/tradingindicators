#include "sierrachart.h"
SCDLLName("PattySwingPlus z1.1")

/*
  PattySwingPlus  -  Sierra Chart ACSIL port, version z1.1

  Original: "PSwingPlus" (PattySwingPlus) Pine Script v6 indicator by arleay
            (X: @arleaynt).
  Source:   pinescript/patty-swing-plus/patty-swing-plus.pine in this repository.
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
    - All model state (day record, gaps, swing levels, key taps, armed gaps,
      pending setups, trades, record) is updated only on closed bars, like the
      Pine `barstate.isconfirmed and chartOk` block, once per bar, in order.
    - Trades keep flags for each of their Pine drawings (entry line, labels, iFVG
      box, leg, SL / TP / BE lines); extend / recolour / clear / delete change those
      flags and the drawing pass emits them. Context drawings (ranges, gaps,
      swings, pending setup) and the panel are rebuilt on every update, like the
      Pine `barstate.islast` blocks.
    - Times are UTC milliseconds like Pine `time`; New York times (premarket,
      window, 09:30 open, hold hour) come from Sierra's time zone conversion.

  Differences from the Pine version
    - 5m / 15m / 1H / 4H gaps and swings, the 1H EMA bias and the 15m ATR
      (Pine request.security, lookahead on, [1]) are built from the chart's own
      bars. HTF candles are aligned to the start of Sierra's trading day (chart
      session times); the HTF candle time is the time of its first chart bar.
      The first HTF candles on the chart have no history (no gaps / swings yet).
      On a chart slower than an HTF, that HTF behaves like the chart timeframe.
    - Sessions are pairs of time inputs (New York time); "Hide above timeframe"
      is an input in minutes.
    - Contract sizing uses Currency Value per Tick / Tick Size as the point value
      (Pine syminfo.pointvalue); a Sierra-only input can override it.
    - Tooltips (entry note, result, label tips) do not exist in Sierra: dropped.
    - Line colours with transparency (open line 50%, leg 40-50%, gap mid 60%,
      edges 25%, BE 40%) are drawn at full colour: Sierra lines have no alpha.
      Box fills keep their transparency. Invisible borders take the fill colour.
    - The panel (Pine table) is one fixed-position text drawing in a monospace
      font; its text colour is an input (Pine used the chart foreground colour).
    - The invisible zero-width watermark characters are not drawn; the visible
      credit text is kept.
    - Pine alert(): sc.SetAlert on the bar that just closed (never on historical
      bars), switched by an input. Alert number 1.
    - Pine str.tostring "#.00" style formats are printed with a leading zero.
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

namespace patty_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int CAPG = 10;
const int CAPL = 5;
const int CAPA = 8;
static const int HTF_MIN[4] = { 5, 15, 60, 240 };
static const char* CR = "free script by @arleaynt \xC2\xB7 if you paid for this, you were scammed :(";

enum { ST_LEFT = 0, ST_RIGHT, ST_UP, ST_DOWN };

struct Day
{
	int64_t openT = NA_T, winEndT = NA_T, pmT0 = NA_T;
	double pmHi = NA_D, pmLo = NA_D, openPx = NA_D;
	int64_t swHiT = NA_T, swLoT = NA_T;
	double rHi = NA_D; int64_t rHiT = NA_T; int rHiIdx = INT_MIN;
	double rLo = NA_D; int64_t rLoT = NA_T; int rLoIdx = INT_MIN;
	double hiBL = NA_D; int64_t hiBLT = NA_T; double cumAtLow = NA_D;
	double loBH = NA_D; int64_t loBHT = NA_T; double cumAtHigh = NA_D;
	double cum = 0.0;
	int trades = 0;
};

struct Gap { int id; int tf; bool bull; double top, bot; int64_t t0; bool dead, keyed, used; };
struct Lvl { int tf; bool isHigh; double px; int64_t t0; };
struct Key { int dir; std::string name; double px; int64_t t; int gapId; };
struct Arm { int dir; double top, bot; int64_t t0; bool used; };
struct Pend { int dir; double gTop, gBot; int64_t gT0; double invClose, body, rng; int wait; bool fresh; std::string keyTxt; };

struct Trade
{
	int dir = 1;
	double entry = NA_D, sl = NA_D, tp = NA_D, beTrig = NA_D, risk = NA_D;
	int64_t t0 = NA_T, holdT = NA_T;
	int state = 0;
	int64_t x2 = NA_T;
	double rExit = NA_D;
	int contracts = 0;
	// Pine drawing handles (true while the object exists)
	bool ln = false, tag = false, gapBx = false, legLn = false;
	bool slLn = false, slTag = false, tpLn = false, tpTag = false, beLn = false, beTag = false;
	bool gray = false, beHit = false;
	std::string tagTxt, slTxt, tpTxt, beTxt;
	int64_t legT1 = NA_T, legT2 = NA_T; double legP1 = NA_D, legP2 = NA_D;
	int64_t gT0 = NA_T, gX2 = NA_T; double gTop = NA_D, gBot = NA_D;
};

struct HBar { double h, l, c; int64_t t; };

// HTF candles built from chart bars (Pine request.security, lookahead on, [1])
struct Htf
{
	int mins = 5;
	int64_t id = INT64_MIN;
	bool open = false;
	HBar cur{ 0, 0, 0, 0 };
	std::deque<HBar> done;
	// EMA of closes (1H bias) and ATR(14) (15m), values after the last closed candle
	int emaLen = 0; int emaN = 0; double emaSum = 0; double ema = NA_D;
	int atrN = 0; double trSum = 0; double atr = NA_D;

	// returns true on the first chart bar of a new candle
	bool Feed(int64_t pid, double H, double L, double C, int64_t t)
	{
		if (!open || pid != id)
		{
			if (open) Close();
			cur = HBar{ H, L, C, t };
			id = pid;
			open = true;
			return true;
		}
		if (H > cur.h) cur.h = H;
		if (L < cur.l) cur.l = L;
		cur.c = C;
		return false;
	}
	void Close()
	{
		// ATR (Pine ta.atr: RMA of true range, seeded with an SMA; first TR = high - low)
		double tr = done.empty() ? cur.h - cur.l : (std::max)(cur.h - cur.l, (std::max)(std::fabs(cur.h - done.back().c), std::fabs(cur.l - done.back().c)));
		if (naD(atr)) { trSum += tr; atrN += 1; if (atrN == 14) atr = trSum / 14.0; }
		else atr = (atr * 13.0 + tr) / 14.0;
		// EMA (Pine ta.ema: alpha 2/(n+1), seeded with an SMA)
		if (emaLen > 0)
		{
			if (naD(ema)) { emaSum += cur.c; emaN += 1; if (emaN == emaLen) ema = emaSum / emaLen; }
			else { double a = 2.0 / (emaLen + 1); ema = a * cur.c + (1 - a) * ema; }
		}
		done.push_back(cur);
		if (done.size() > 5) done.pop_front();
	}
};

struct State
{
	Day D;
	std::deque<Day> days;
	std::deque<Gap> gaps;
	std::deque<Lvl> lvls;
	std::deque<Key> keys;
	std::deque<Arm> arms;
	std::deque<Pend> pends;
	std::deque<Trade> trades;
	int wins = 0, losses = 0, bes = 0, blocked = 0;
	double rSum = 0.0;
	std::string blockedTxt = "none";
	int nextGapId = 1;
	Htf htf[4];
	// chart ATR(14)
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trN = 0;
	// day caches
	int lastNyDate = INT_MIN;
	int64_t openT = NA_T, winEndT = NA_T, holdT = NA_T;
	int lastTd = INT_MIN; int64_t dayStart = 0;
	int64_t tm1 = NA_T, tm2 = NA_T;   // time[1], time[2]
	int lastDone = -1;

	void Reset(int emaLen)
	{
		*this = State();
		for (int k = 0; k < 4; ++k) htf[k].mins = HTF_MIN[k];
		htf[2].emaLen = emaLen;
	}
};

struct Inputs
{
	bool filt, full;
	int pmSt, pmEn, winSt, winEn;
	bool g[4], s5, s60;
	int gapMin; bool legGap; int extra, maxDay, maxOpen;
	bool fBias; bool fPm; double pmMax; bool fSweep, fDisp; double disp; int bodyPct; bool fLeg; double eff;
	int stopBuf; double maxSl; bool tpLevel; double minR, fixedR; bool be; double minBeR, risk; int hold;
	bool inLabels, showPrices;
	bool inFvg, inLeg, slOn, tpOn, riskText, oldRisk, delStopped, sizing;
	int fvgExt;
};

inline int64_t Secs(const SCDateTime& d) { return (int64_t)d.GetDate() * 86400 + d.GetTimeInSeconds(); }
inline int64_t UtcMsFromSC(const SCDateTime& utc) { return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000; }
inline SCDateTime SCFromUtcMs(int64_t ms) { return SCDateTime(25569.0 + (double)ms / 86400000.0); }

// Pine timestamp("America/New_York", y, m, d, h, mi)
static int64_t NyToUtcMs(SCStudyInterfaceRef sc, int nyDate, int secOfDay)
{
	SCDateTime ny((double)nyDate + secOfDay / 86400.0);
	SCDateTime chart = sc.ConvertDateTimeToChartTimeZone(ny, TIMEZONE_NEW_YORK);
	return UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(chart, TIMEZONE_UTC));
}

inline bool InSession(int sec, int st, int en)
{
	if (st == en) return true;
	if (st < en) return sec >= st && sec < en;
	return sec >= st || sec < en;
}

static const char* TfName(int i) { return i == 0 ? "5m" : i == 1 ? "15m" : i == 2 ? "1H" : "4H"; }

// Pine "#.#" / "#.##" (optional decimals) and "#.0" / "#.00" (fixed decimals)
static std::string FmtNum(double v, int dec, bool fixed)
{
	char b[64];
	snprintf(b, sizeof(b), "%.*f", dec, v);
	std::string s = b;
	if (!fixed && s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s;
}

// Pine f_free: keeps labels apart
static bool Free(std::vector<double>& a, double y, double gap)
{
	for (double v : a)
		if (std::fabs(v - y) < gap)
			return false;
	a.push_back(y);
	return true;
}

static void CapGaps(State& S, int ti)
{
	int c = 0, oldest = -1;
	for (int i = 0; i < (int)S.gaps.size(); ++i)
		if (S.gaps[i].tf == ti) { c += 1; if (oldest < 0) oldest = i; }
	if (c > CAPG && oldest >= 0)
		S.gaps.erase(S.gaps.begin() + oldest);
}

static void CapLvls(State& S, int ti, bool isHigh)
{
	int c = 0, oldest = -1;
	for (int i = 0; i < (int)S.lvls.size(); ++i)
		if (S.lvls[i].tf == ti && S.lvls[i].isHigh == isHigh) { c += 1; if (oldest < 0) oldest = i; }
	if (c > CAPL && oldest >= 0)
		S.lvls.erase(S.lvls.begin() + oldest);
}

static void Ingest(State& S, const Inputs& in, int ti)
{
	const Htf& h = S.htf[ti];
	int n = (int)h.done.size();
	if (n < 3) return;   // Pine: na history makes every comparison false
	double h1 = h.done[n - 1].h, h2 = h.done[n - 2].h, h3 = h.done[n - 3].h;
	double l1 = h.done[n - 1].l, l2 = h.done[n - 2].l, l3 = h.done[n - 3].l;
	int64_t t2 = h.done[n - 2].t, t3 = h.done[n - 3].t;
	bool gOn = in.g[ti];
	bool sOn = ti == 0 ? in.s5 : ti == 2 ? in.s60 : false;
	if (gOn)
	{
		if (l1 > h3) { S.gaps.push_back(Gap{ S.nextGapId++, ti, true, l1, h3, t3, false, false, false }); CapGaps(S, ti); }
		if (h1 < l3) { S.gaps.push_back(Gap{ S.nextGapId++, ti, false, l3, h1, t3, false, false, false }); CapGaps(S, ti); }
	}
	if (sOn)
	{
		if (h2 > h1 && h2 > h3) { S.lvls.push_back(Lvl{ ti, true, h2, t2 }); CapLvls(S, ti, true); }
		if (l2 < l1 && l2 < l3) { S.lvls.push_back(Lvl{ ti, false, l2, t2 }); CapLvls(S, ti, false); }
	}
}

// Pine f_targets
static void Targets(const State& S, const Inputs& in, bool bull, double entry, double risk, double& tpPx, std::string& tpN, double& bePx, std::string& beN)
{
	std::vector<double> cp;
	std::vector<std::string> cn;
	for (const Gap& g : S.gaps)
	{
		double edge = bull ? g.bot : g.top;
		if (bull ? edge > entry : edge < entry) { cp.push_back(edge); cn.push_back(std::string(TfName(g.tf)) + " FVG"); }
	}
	for (const Lvl& lv : S.lvls)
	{
		if (bull ? (lv.isHigh && lv.px > entry) : (!lv.isHigh && lv.px < entry))
		{ cp.push_back(lv.px); cn.push_back(std::string(TfName(lv.tf)) + (lv.isHigh ? " high" : " low")); }
	}
	tpPx = NA_D; double tpD = NA_D; tpN = "";
	bePx = NA_D; double beD = NA_D; beN = "";
	int n = (int)cp.size();
	if (n > 0 && in.tpLevel)
	{
		for (int i = 0; i < n; ++i)
		{
			double d = std::fabs(cp[i] - entry);
			if (d >= in.minR * risk && (naD(tpD) || d < tpD)) { tpD = d; tpPx = cp[i]; tpN = cn[i]; }
		}
	}
	if (naD(tpPx))
	{
		tpD = in.fixedR * risk;
		tpPx = bull ? entry + tpD : entry - tpD;
		tpN = "fixed R";
	}
	if (in.be && n > 0)
	{
		for (int i = 0; i < n; ++i)
		{
			double d = std::fabs(cp[i] - entry);
			if (d >= in.minBeR * risk && d < tpD && (naD(beD) || d < beD)) { beD = d; bePx = cp[i]; beN = cn[i]; }
		}
	}
}

// Pine f_gate
static std::string Gate(const State& S, const Inputs& in, bool bull, double body, double rng, int bias, double atr15, double atrV)
{
	std::string r;
	if (in.filt)
	{
		const Day& D = S.D;
		double legN = bull ? D.hiBL - D.rLo : D.rHi - D.loBH;
		double legS = bull ? D.cumAtLow : D.cumAtHigh;
		double eff = legS > 0 ? legN / legS : 0.0;
		if (in.fBias && (bull ? bias != 1 : bias != -1))
			r = "1H bias against";
		else if (in.fPm && (naD(D.pmHi) || D.pmHi - D.pmLo > in.pmMax * atr15))
			r = "premarket range wide";
		else if (in.fSweep && (bull ? naT(D.swLoT) : naT(D.swHiT)))
			r = "no premarket sweep";
		else if (in.fDisp && (body < in.disp * atrV || body < in.bodyPct / 100.0 * rng))
			r = "weak inversion candle";
		else if (in.fLeg && eff < in.eff)
			r = "choppy leg";
		// Quirk kept: na ATR values make those comparisons false (the check passes)
	}
	return r;
}

// Pine f_manage
static int Manage(Trade& t, int64_t time, double H, double L, double C)
{
	int before = t.state;
	if (t.t0 < time && (before == 0 || before == 1))
	{
		double stopNow = before == 1 ? t.entry : t.sl;
		bool hitSl = t.dir == 1 ? L <= stopNow : H >= stopNow;
		bool hitTp = t.dir == 1 ? H >= t.tp : L <= t.tp;
		bool hitBe = !naD(t.beTrig) && (t.dir == 1 ? H >= t.beTrig : L <= t.beTrig);
		if (hitSl) t.state = before == 1 ? 3 : 4;
		else if (hitTp) t.state = 2;
		else if (before == 0 && hitBe) t.state = 1;
		else if (time >= t.holdT)
		{
			t.state = 5;
			t.rExit = t.dir * (C - t.entry) / t.risk;
		}
	}
	return t.state;
}

static double Result(const Trade& t)
{
	return t.state == 2 ? std::fabs(t.tp - t.entry) / t.risk : t.state == 3 ? 0.0 : t.state == 4 ? -1.0 : (naD(t.rExit) ? 0.0 : t.rExit);
}

static void ClearRisk(Trade& t) { t.slLn = t.tpLn = t.beLn = t.slTag = t.tpTag = t.beTag = false; }
static void DeleteTrade(Trade& t) { ClearRisk(t); t.ln = t.legLn = t.gapBx = t.tag = false; }

// ---------- drawing collection ----------
struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string txt; COLORREF c; int style; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; bool border; COLORREF borderC; int borderSt; std::string txt; COLORREF txtC; };

} // namespace patty_z11

enum InputIndex
{
	IN_PRESET = 0, IN_MODE, IN_PM_START, IN_PM_END, IN_WIN_START, IN_WIN_END,
	IN_G5, IN_G15, IN_G60, IN_G240, IN_S5, IN_S60,
	IN_GAP_MIN, IN_LEG_GAP, IN_EXTRA, IN_MAX_DAY, IN_MAX_OPEN,
	IN_F_BIAS, IN_BIAS_LEN, IN_F_PM, IN_PM_MAX, IN_F_SWEEP, IN_F_DISP, IN_DISP, IN_BODY_PCT, IN_F_LEG, IN_EFF,
	IN_STOP_BUF, IN_MAX_SL, IN_TP_MODE, IN_MIN_R, IN_FIXED_R, IN_BE, IN_MIN_BE_R, IN_RISK, IN_HOLD,
	IN_C_LONG, IN_C_SHORT, IN_C_INK, IN_C_BE, IN_C_BOX, IN_BOX_TR, IN_BOX_BORDER, IN_TEXT_SIZE, IN_LABELS, IN_PRICES,
	IN_ENTRIES_ONLY, IN_IN_PM, IN_IN_GAPS, IN_IN_SW, IN_IN_PENDING, IN_IN_LEG, IN_REACH, IN_PER_SIDE, IN_DAYS, IN_TRADES_SHOWN, IN_HIDE,
	IN_IN_FVG, IN_FVG_LONG, IN_FVG_SHORT, IN_FVG_TR, IN_FVG_BORDER, IN_FVG_TEXT, IN_FVG_EXT,
	IN_SL_ON, IN_TP_ON, IN_RISK_TEXT, IN_OLD_RISK, IN_DEL_STOPPED, IN_SIZING,
	IN_TABLE, IN_COMPACT, IN_CORNER, IN_PANEL_COLOR,
	IN_POINT_VALUE, IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500, max_boxes_count = 300
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 300;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_BOX_TEXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_BOX_TEXT + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 14;

SCSFExport scsf_PattySwingPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace patty_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxText = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "PattySwingPlus z1.1";
		sc.StudyDescription = "Port of PSwingPlus (Pine v6) by arleay (@arleaynt). Key level tap after the open, then a gap inversion inside the entry window.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_PRESET].Name = "01 Rules";
		sc.Input[IN_PRESET].SetCustomInputStrings("Core;Filtered");
		sc.Input[IN_PRESET].SetCustomInputIndex(0);
		sc.Input[IN_MODE].Name = "01 Display";
		sc.Input[IN_MODE].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_PM_START].Name = "01 Premarket range start (New York)";
		sc.Input[IN_PM_START].SetTime(((9) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_PM_END].Name = "01 Premarket range end (New York)";
		sc.Input[IN_PM_END].SetTime(((9) * 3600 + ( 30) * 60 + ( 0)));
		sc.Input[IN_WIN_START].Name = "01 Entry window start (New York)";
		sc.Input[IN_WIN_START].SetTime(((9) * 3600 + ( 30) * 60 + ( 0)));
		sc.Input[IN_WIN_END].Name = "01 Entry window end (New York)";
		sc.Input[IN_WIN_END].SetTime(((9) * 3600 + ( 50) * 60 + ( 0)));
		sc.Input[IN_G5].Name = "01 5m gaps"; sc.Input[IN_G5].SetYesNo(1);
		sc.Input[IN_G15].Name = "01 15m gaps"; sc.Input[IN_G15].SetYesNo(1);
		sc.Input[IN_G60].Name = "01 1H gaps"; sc.Input[IN_G60].SetYesNo(1);
		sc.Input[IN_G240].Name = "01 4H gaps"; sc.Input[IN_G240].SetYesNo(1);
		sc.Input[IN_S5].Name = "01 5m swings"; sc.Input[IN_S5].SetYesNo(1);
		sc.Input[IN_S60].Name = "01 1H swings"; sc.Input[IN_S60].SetYesNo(1);

		sc.Input[IN_GAP_MIN].Name = "02 Min chart gap (ticks)";
		sc.Input[IN_GAP_MIN].SetInt(0); sc.Input[IN_GAP_MIN].SetIntLimits(0, 100000);
		sc.Input[IN_LEG_GAP].Name = "02 Gap inside the opening leg";
		sc.Input[IN_LEG_GAP].SetYesNo(1);
		sc.Input[IN_EXTRA].Name = "02 Extra confirm candles";
		sc.Input[IN_EXTRA].SetInt(0); sc.Input[IN_EXTRA].SetIntLimits(0, 2);
		sc.Input[IN_MAX_DAY].Name = "02 Max trades a day (0 is off)";
		sc.Input[IN_MAX_DAY].SetInt(2); sc.Input[IN_MAX_DAY].SetIntLimits(0, 10);
		sc.Input[IN_MAX_OPEN].Name = "02 Max open trades";
		sc.Input[IN_MAX_OPEN].SetInt(1); sc.Input[IN_MAX_OPEN].SetIntLimits(1, 5);

		sc.Input[IN_F_BIAS].Name = "03 1H bias agrees"; sc.Input[IN_F_BIAS].SetYesNo(1);
		sc.Input[IN_BIAS_LEN].Name = "03 1H EMA length";
		sc.Input[IN_BIAS_LEN].SetInt(50); sc.Input[IN_BIAS_LEN].SetIntLimits(5, 200);
		sc.Input[IN_F_PM].Name = "03 Compact premarket"; sc.Input[IN_F_PM].SetYesNo(1);
		sc.Input[IN_PM_MAX].Name = "03 Max premarket range (x 15m ATR)";
		sc.Input[IN_PM_MAX].SetFloat(2.5); sc.Input[IN_PM_MAX].SetFloatLimits(0.5, 1000);
		sc.Input[IN_F_SWEEP].Name = "03 Premarket sweep first"; sc.Input[IN_F_SWEEP].SetYesNo(1);
		sc.Input[IN_F_DISP].Name = "03 Strong inversion candle"; sc.Input[IN_F_DISP].SetYesNo(1);
		sc.Input[IN_DISP].Name = "03 Min body (x ATR)";
		sc.Input[IN_DISP].SetFloat(1.0); sc.Input[IN_DISP].SetFloatLimits(0, 1000);
		sc.Input[IN_BODY_PCT].Name = "03 Min body (% of range)";
		sc.Input[IN_BODY_PCT].SetInt(50); sc.Input[IN_BODY_PCT].SetIntLimits(0, 100);
		sc.Input[IN_F_LEG].Name = "03 Clean opening leg"; sc.Input[IN_F_LEG].SetYesNo(1);
		sc.Input[IN_EFF].Name = "03 Min leg efficiency";
		sc.Input[IN_EFF].SetFloat(0.35); sc.Input[IN_EFF].SetFloatLimits(0, 1);

		sc.Input[IN_STOP_BUF].Name = "04 Stop buffer (ticks)";
		sc.Input[IN_STOP_BUF].SetInt(2); sc.Input[IN_STOP_BUF].SetIntLimits(0, 100000);
		sc.Input[IN_MAX_SL].Name = "04 Max stop (price points, 0 is off)";
		sc.Input[IN_MAX_SL].SetFloat(0); sc.Input[IN_MAX_SL].SetFloatLimits(0, 1000000);
		sc.Input[IN_TP_MODE].Name = "04 Target";
		sc.Input[IN_TP_MODE].SetCustomInputStrings("Level;Fixed R");
		sc.Input[IN_TP_MODE].SetCustomInputIndex(0);
		sc.Input[IN_MIN_R].Name = "04 Min R to a level";
		sc.Input[IN_MIN_R].SetFloat(1.0); sc.Input[IN_MIN_R].SetFloatLimits(0.5, 1000);
		sc.Input[IN_FIXED_R].Name = "04 Fixed R";
		sc.Input[IN_FIXED_R].SetFloat(1.0); sc.Input[IN_FIXED_R].SetFloatLimits(0.5, 1000);
		sc.Input[IN_BE].Name = "04 Stop to entry at the next level"; sc.Input[IN_BE].SetYesNo(1);
		sc.Input[IN_MIN_BE_R].Name = "04 Min R to the BE level";
		sc.Input[IN_MIN_BE_R].SetFloat(0.25); sc.Input[IN_MIN_BE_R].SetFloatLimits(0, 1000);
		sc.Input[IN_RISK].Name = "04 Risk per trade $";
		sc.Input[IN_RISK].SetFloat(300); sc.Input[IN_RISK].SetFloatLimits(1, 100000000);
		sc.Input[IN_HOLD].Name = "04 Close open trades at (hour, New York)";
		sc.Input[IN_HOLD].SetInt(11); sc.Input[IN_HOLD].SetIntLimits(10, 16);

		sc.Input[IN_C_LONG].Name = "05 Long"; sc.Input[IN_C_LONG].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_C_SHORT].Name = "05 Short"; sc.Input[IN_C_SHORT].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_C_INK].Name = "05 Lines"; sc.Input[IN_C_INK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_C_BE].Name = "05 BE"; sc.Input[IN_C_BE].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_C_BOX].Name = "05 Boxes"; sc.Input[IN_C_BOX].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_BOX_TR].Name = "05 Transparency";
		sc.Input[IN_BOX_TR].SetInt(85); sc.Input[IN_BOX_TR].SetIntLimits(0, 100);
		sc.Input[IN_BOX_BORDER].Name = "05 Box border"; sc.Input[IN_BOX_BORDER].SetYesNo(0);
		sc.Input[IN_TEXT_SIZE].Name = "05 Text size";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_LABELS].Name = "05 Labels"; sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_PRICES].Name = "05 Prices in labels"; sc.Input[IN_PRICES].SetYesNo(0);

		sc.Input[IN_ENTRIES_ONLY].Name = "06 Entries only"; sc.Input[IN_ENTRIES_ONLY].SetYesNo(0);
		sc.Input[IN_IN_PM].Name = "06 Premarket range"; sc.Input[IN_IN_PM].SetYesNo(1);
		sc.Input[IN_IN_GAPS].Name = "06 Key gaps"; sc.Input[IN_IN_GAPS].SetYesNo(1);
		sc.Input[IN_IN_SW].Name = "06 Swing levels"; sc.Input[IN_IN_SW].SetYesNo(1);
		sc.Input[IN_IN_PENDING].Name = "06 Pending setup"; sc.Input[IN_IN_PENDING].SetYesNo(1);
		sc.Input[IN_IN_LEG].Name = "06 Leg line (Full)"; sc.Input[IN_IN_LEG].SetYesNo(1);
		sc.Input[IN_REACH].Name = "06 Level reach (bars)";
		sc.Input[IN_REACH].SetInt(120); sc.Input[IN_REACH].SetIntLimits(20, 2000);
		sc.Input[IN_PER_SIDE].Name = "06 Levels per side";
		sc.Input[IN_PER_SIDE].SetInt(2); sc.Input[IN_PER_SIDE].SetIntLimits(1, 8);
		sc.Input[IN_DAYS].Name = "06 Sessions kept";
		sc.Input[IN_DAYS].SetInt(3); sc.Input[IN_DAYS].SetIntLimits(1, 10);
		sc.Input[IN_TRADES_SHOWN].Name = "06 Trades shown";
		sc.Input[IN_TRADES_SHOWN].SetInt(10); sc.Input[IN_TRADES_SHOWN].SetIntLimits(1, 50);
		sc.Input[IN_HIDE].Name = "06 Hide above timeframe (min)";
		sc.Input[IN_HIDE].SetInt(5); sc.Input[IN_HIDE].SetIntLimits(1, 1440);

		sc.Input[IN_IN_FVG].Name = "07 iFVG box on entries"; sc.Input[IN_IN_FVG].SetYesNo(1);
		sc.Input[IN_FVG_LONG].Name = "07 iFVG long"; sc.Input[IN_FVG_LONG].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_FVG_SHORT].Name = "07 iFVG short"; sc.Input[IN_FVG_SHORT].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_FVG_TR].Name = "07 iFVG transparency";
		sc.Input[IN_FVG_TR].SetInt(85); sc.Input[IN_FVG_TR].SetIntLimits(0, 100);
		sc.Input[IN_FVG_BORDER].Name = "07 iFVG border"; sc.Input[IN_FVG_BORDER].SetYesNo(0);
		sc.Input[IN_FVG_TEXT].Name = "07 iFVG text"; sc.Input[IN_FVG_TEXT].SetYesNo(0);
		sc.Input[IN_FVG_EXT].Name = "07 Extend after entry (bars)";
		sc.Input[IN_FVG_EXT].SetInt(4); sc.Input[IN_FVG_EXT].SetIntLimits(0, 100);

		sc.Input[IN_SL_ON].Name = "08 SL line"; sc.Input[IN_SL_ON].SetYesNo(1);
		sc.Input[IN_TP_ON].Name = "08 TP line"; sc.Input[IN_TP_ON].SetYesNo(1);
		sc.Input[IN_RISK_TEXT].Name = "08 SL / TP text"; sc.Input[IN_RISK_TEXT].SetYesNo(1);
		sc.Input[IN_OLD_RISK].Name = "08 SL / TP on closed trades"; sc.Input[IN_OLD_RISK].SetYesNo(0);
		sc.Input[IN_DEL_STOPPED].Name = "08 Delete stopped-out setups"; sc.Input[IN_DEL_STOPPED].SetYesNo(1);
		sc.Input[IN_SIZING].Name = "08 Sizing on entry label"; sc.Input[IN_SIZING].SetYesNo(0);

		sc.Input[IN_TABLE].Name = "09 Table"; sc.Input[IN_TABLE].SetYesNo(1);
		sc.Input[IN_COMPACT].Name = "09 Compact table"; sc.Input[IN_COMPACT].SetYesNo(0);
		sc.Input[IN_CORNER].Name = "09 Table corner";
		sc.Input[IN_CORNER].SetCustomInputStrings("Top left;Top right;Bottom left;Bottom right");
		sc.Input[IN_CORNER].SetCustomInputIndex(1);
		sc.Input[IN_PANEL_COLOR].Name = "09 Table text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0xB2, 0xB5, 0xBE));

		sc.Input[IN_POINT_VALUE].Name = "10 Point value $ (0 = symbol settings, Sierra only)";
		sc.Input[IN_POINT_VALUE].SetFloat(0); sc.Input[IN_POINT_VALUE].SetFloatLimits(0, 1000000);
		sc.Input[IN_ALERTS].Name = "10 Alerts on entries (Sierra only)";
		sc.Input[IN_ALERTS].SetYesNo(1);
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
	in.filt = (int)sc.Input[IN_PRESET].GetIndex() == 1;
	in.full = (int)sc.Input[IN_MODE].GetIndex() == 1;
	in.pmSt = sc.Input[IN_PM_START].GetTime();
	in.pmEn = sc.Input[IN_PM_END].GetTime();
	in.winSt = sc.Input[IN_WIN_START].GetTime();
	in.winEn = sc.Input[IN_WIN_END].GetTime();
	in.g[0] = sc.Input[IN_G5].GetYesNo() != 0;
	in.g[1] = sc.Input[IN_G15].GetYesNo() != 0;
	in.g[2] = sc.Input[IN_G60].GetYesNo() != 0;
	in.g[3] = sc.Input[IN_G240].GetYesNo() != 0;
	in.s5 = sc.Input[IN_S5].GetYesNo() != 0;
	in.s60 = sc.Input[IN_S60].GetYesNo() != 0;
	in.gapMin = sc.Input[IN_GAP_MIN].GetInt();
	in.legGap = sc.Input[IN_LEG_GAP].GetYesNo() != 0;
	in.extra = sc.Input[IN_EXTRA].GetInt();
	in.maxDay = sc.Input[IN_MAX_DAY].GetInt();
	in.maxOpen = sc.Input[IN_MAX_OPEN].GetInt();
	in.fBias = sc.Input[IN_F_BIAS].GetYesNo() != 0;
	const int biasLen = sc.Input[IN_BIAS_LEN].GetInt();
	in.fPm = sc.Input[IN_F_PM].GetYesNo() != 0;
	in.pmMax = sc.Input[IN_PM_MAX].GetFloat();
	in.fSweep = sc.Input[IN_F_SWEEP].GetYesNo() != 0;
	in.fDisp = sc.Input[IN_F_DISP].GetYesNo() != 0;
	in.disp = sc.Input[IN_DISP].GetFloat();
	in.bodyPct = sc.Input[IN_BODY_PCT].GetInt();
	in.fLeg = sc.Input[IN_F_LEG].GetYesNo() != 0;
	in.eff = sc.Input[IN_EFF].GetFloat();
	in.stopBuf = sc.Input[IN_STOP_BUF].GetInt();
	in.maxSl = sc.Input[IN_MAX_SL].GetFloat();
	in.tpLevel = (int)sc.Input[IN_TP_MODE].GetIndex() == 0;
	in.minR = sc.Input[IN_MIN_R].GetFloat();
	in.fixedR = sc.Input[IN_FIXED_R].GetFloat();
	in.be = sc.Input[IN_BE].GetYesNo() != 0;
	in.minBeR = sc.Input[IN_MIN_BE_R].GetFloat();
	in.risk = sc.Input[IN_RISK].GetFloat();
	in.hold = sc.Input[IN_HOLD].GetInt();
	const COLORREF cLong = sc.Input[IN_C_LONG].GetColor();
	const COLORREF cShort = sc.Input[IN_C_SHORT].GetColor();
	const COLORREF cInk = sc.Input[IN_C_INK].GetColor();
	const COLORREF cBe = sc.Input[IN_C_BE].GetColor();
	const COLORREF cBox = sc.Input[IN_C_BOX].GetColor();
	const int boxTr = sc.Input[IN_BOX_TR].GetInt();
	const bool boxBorder = sc.Input[IN_BOX_BORDER].GetYesNo() != 0;
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	const int fontSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	in.inLabels = sc.Input[IN_LABELS].GetYesNo() != 0;
	in.showPrices = sc.Input[IN_PRICES].GetYesNo() != 0;
	const bool entriesOnly = sc.Input[IN_ENTRIES_ONLY].GetYesNo() != 0;
	const bool inPmOn = sc.Input[IN_IN_PM].GetYesNo() != 0;
	const bool inGaps = sc.Input[IN_IN_GAPS].GetYesNo() != 0;
	const bool inSw = sc.Input[IN_IN_SW].GetYesNo() != 0;
	const bool inPending = sc.Input[IN_IN_PENDING].GetYesNo() != 0;
	in.inLeg = sc.Input[IN_IN_LEG].GetYesNo() != 0;
	const int reach = sc.Input[IN_REACH].GetInt();
	const int perSide = sc.Input[IN_PER_SIDE].GetInt();
	const int daysKept = sc.Input[IN_DAYS].GetInt();
	const int tradesShown = sc.Input[IN_TRADES_SHOWN].GetInt();
	const int hideMin = sc.Input[IN_HIDE].GetInt();
	in.inFvg = sc.Input[IN_IN_FVG].GetYesNo() != 0;
	const COLORREF fvgLong = sc.Input[IN_FVG_LONG].GetColor();
	const COLORREF fvgShort = sc.Input[IN_FVG_SHORT].GetColor();
	const int fvgTr = sc.Input[IN_FVG_TR].GetInt();
	const bool fvgBorder = sc.Input[IN_FVG_BORDER].GetYesNo() != 0;
	const bool fvgText = sc.Input[IN_FVG_TEXT].GetYesNo() != 0;
	in.fvgExt = sc.Input[IN_FVG_EXT].GetInt();
	in.slOn = sc.Input[IN_SL_ON].GetYesNo() != 0;
	in.tpOn = sc.Input[IN_TP_ON].GetYesNo() != 0;
	in.riskText = sc.Input[IN_RISK_TEXT].GetYesNo() != 0;
	in.oldRisk = sc.Input[IN_OLD_RISK].GetYesNo() != 0;
	in.delStopped = sc.Input[IN_DEL_STOPPED].GetYesNo() != 0;
	in.sizing = sc.Input[IN_SIZING].GetYesNo() != 0;
	const bool tableOn = sc.Input[IN_TABLE].GetYesNo() != 0;
	const bool compact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	const int corner = (int)sc.Input[IN_CORNER].GetIndex();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const double pvInput = sc.Input[IN_POINT_VALUE].GetFloat();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	const bool full = in.full;
	const bool showCtx = !entriesOnly;
	const double mintick = sc.TickSize;
	const double pointValue = pvInput > 0 ? pvInput : (sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 0.0);
	const int chartSec = sc.SecondsPerBar;
	const bool chartOk = chartSec >= 15 && chartSec <= hideMin * 60;
	const int64_t barMs = chartOk ? (int64_t)chartSec * 1000 : 60000;
	const COLORREF gray = RGB(0x78, 0x7B, 0x86);
	const std::string DOT = " \xC2\xB7 ";

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset(biasLen);

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };

	// ---- closed-bar processing (Pine: if barstate.isconfirmed and chartOk) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const SCDateTime dt = sc.BaseDateTimeIn[i];
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));
		const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_NEW_YORK);
		const int nyDate = ny.GetDate();
		const int nySec = ny.GetTimeInSeconds();
		const bool newDay = nyDate != S.lastNyDate;
		if (newDay)
		{
			S.lastNyDate = nyDate;
			S.openT = NyToUtcMs(sc, nyDate, ((9) * 3600 + ( 30) * 60 + ( 0)));
			S.winEndT = NyToUtcMs(sc, nyDate, in.winEn);
			S.holdT = NyToUtcMs(sc, nyDate, in.hold * 3600);
		}
		const bool inPm = InSession(nySec, in.pmSt, in.pmEn);
		const bool inWin = InSession(nySec, in.winSt, in.winEn);

		// chart ATR(14)
		{
			double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
			S.prevClose = C;
			if (naD(S.atr)) { S.trSum += tr; S.trN += 1; if (S.trN == 14) S.atr = S.trSum / 14.0; }
			else S.atr = (S.atr * 13.0 + tr) / 14.0;
		}
		const double atrV = S.atr;

		// HTF candles (5m, 15m, 1H, 4H)
		bool nHtf[4];
		{
			const int td = sc.GetTradingDayDate(dt);
			if (td != S.lastTd)
			{
				S.lastTd = td;
				S.dayStart = Secs(sc.GetStartDateTimeForTradingDate(td));
			}
			int64_t off = Secs(dt) - S.dayStart;
			if (off < 0) off = 0;
			for (int k = 0; k < 4; ++k)
				nHtf[k] = S.htf[k].Feed((int64_t)td * 1000000 + off / (HTF_MIN[k] * 60), H, L, C, time);
		}
		const Htf& h60 = S.htf[2];
		const double b1c = h60.done.empty() ? NA_D : h60.done.back().c;
		const double b1e = h60.ema;
		const double atr15 = S.htf[1].atr;
		const int bias = b1c > b1e ? 1 : -1;   // na gives -1, as in Pine

		const int64_t time2 = S.tm2;
		S.tm2 = S.tm1;
		S.tm1 = time;

		if (!chartOk)
			continue;

		const double low2 = i >= 2 ? sc.Low[i - 2] : NA_D;
		const double high2 = i >= 2 ? sc.High[i - 2] : NA_D;
		const double close1 = i >= 1 ? sc.Close[i - 1] : NA_D;
		Day& D = S.D;

		if (newDay)
		{
			if (!naD(D.pmHi))
			{
				S.days.push_back(D);
				while ((int)S.days.size() > daysKept) S.days.pop_front();
			}
			S.D = Day();
			S.D.openT = S.openT;
			S.D.winEndT = S.winEndT;
			S.keys.clear(); S.arms.clear(); S.pends.clear();
		}

		if (inPm)
		{
			if (naT(D.pmT0)) { D.pmT0 = time; D.pmHi = H; D.pmLo = L; }
			else { if (H > D.pmHi) D.pmHi = H; if (L < D.pmLo) D.pmLo = L; }
		}

		const bool act = !naT(D.openT) && time >= D.openT && time < D.winEndT;
		if (act)
		{
			if (!naD(D.pmHi))
			{
				if (H > D.pmHi && naT(D.swHiT)) D.swHiT = time;
				if (L < D.pmLo && naT(D.swLoT)) D.swLoT = time;
			}
			D.cum += H - L;
			if (naD(D.rHi))
			{
				D.openPx = O;
				D.rHi = H; D.rHiT = time; D.rHiIdx = i;
				D.rLo = L; D.rLoT = time; D.rLoIdx = i;
				D.hiBL = H; D.hiBLT = time; D.cumAtLow = D.cum;
				D.loBH = L; D.loBHT = time; D.cumAtHigh = D.cum;
			}
			else
			{
				if (H > D.rHi)
				{
					D.rHi = H; D.rHiT = time; D.rHiIdx = i;
					D.loBH = D.rLo; D.loBHT = D.rLoT; D.cumAtHigh = D.cum;
				}
				if (L < D.rLo)
				{
					D.rLo = L; D.rLoT = time; D.rLoIdx = i;
					D.hiBL = D.rHi; D.hiBLT = D.rHiT; D.cumAtLow = D.cum;
				}
			}
		}

		if (!naT(D.winEndT) && time >= D.winEndT && (!S.keys.empty() || !S.arms.empty() || !S.pends.empty()))
		{
			S.keys.clear(); S.arms.clear(); S.pends.clear();
		}

		for (int k = 0; k < 4; ++k)
			if (nHtf[k])
				Ingest(S, in, k);

		std::vector<int> deadIds;
		for (int gi = (int)S.gaps.size() - 1; gi >= 0; --gi)
		{
			Gap& g = S.gaps[gi];
			if (act && !g.keyed && !g.dead)
			{
				if (g.bull && L <= g.top && close1 >= g.top && C >= g.bot)
				{
					g.keyed = true;
					S.keys.push_back(Key{ 0, std::string(TfName(g.tf)) + " FVG", g.top, time, g.id });
				}
				else if (!g.bull && H >= g.bot && close1 <= g.bot && C <= g.top)
				{
					g.keyed = true;
					S.keys.push_back(Key{ 1, std::string(TfName(g.tf)) + " FVG", g.bot, time, g.id });
				}
			}
			if ((g.bull && C < g.bot) || (!g.bull && C > g.top))
			{
				g.dead = true;
				deadIds.push_back(g.id);
				S.gaps.erase(S.gaps.begin() + gi);
			}
		}

		for (int li = (int)S.lvls.size() - 1; li >= 0; --li)
		{
			const Lvl lv = S.lvls[li];
			bool taken = lv.isHigh ? H > lv.px : L < lv.px;
			if (taken)
			{
				if (act)
					S.keys.push_back(Key{ lv.isHigh ? 1 : 0, std::string(TfName(lv.tf)) + (lv.isHigh ? " high" : " low"), lv.px, time, 0 });
				S.lvls.erase(S.lvls.begin() + li);
			}
		}

		// keys whose gap died (gaps removed by the per-timeframe cap are not "dead")
		for (int ki = (int)S.keys.size() - 1; ki >= 0; --ki)
		{
			int gid = S.keys[ki].gapId;
			if (gid != 0 && std::find(deadIds.begin(), deadIds.end(), gid) != deadIds.end())
				S.keys.erase(S.keys.begin() + ki);
		}

		int openN = 0;
		for (int ix = (int)S.trades.size() - 1; ix >= 0; --ix)
		{
			Trade& t = S.trades[ix];
			int was = t.state;
			int cur = Manage(t, time, H, L, C);
			bool removed = false;
			if (was != cur)
			{
				if (cur == 1)
					t.beHit = true;   // BE line opaque (no alpha in Sierra anyway), label "BE hit"
				if (cur >= 2)
				{
					double rr = Result(t);
					if (rr > 0.05) S.wins += 1;
					else if (rr < -0.05) S.losses += 1;
					else S.bes += 1;
					S.rSum += rr;
					t.x2 = time;   // Pine f_extend(t, time)
					if (cur == 4)
						t.gray = true;
					if (!in.oldRisk)
						ClearRisk(t);
					if (cur == 4 && in.delStopped)
					{
						DeleteTrade(t);
						S.trades.erase(S.trades.begin() + ix);
						removed = true;
					}
				}
			}
			if (!removed && (t.state == 0 || t.state == 1))
			{
				openN += 1;
				t.x2 = time + 4 * barMs;
			}
		}

		bool longFire = false, shortFire = false;
		std::string alertMsg;

		for (int dr = 0; dr <= 1; ++dr)
		{
			const bool bull = dr == 0;
			const bool gapNow = i >= 2 && (bull ? H < low2 : L > high2);
			if (act && gapNow && time2 >= D.openT)
			{
				double gTop = bull ? low2 : L;
				double gBot = bull ? H : high2;
				bool inLeg = !in.legGap || (bull ? D.rLoIdx >= i - 1 : D.rHiIdx >= i - 1);
				if (inLeg && gTop - gBot >= in.gapMin * mintick)
				{
					S.arms.push_back(Arm{ dr, gTop, gBot, time2, false });
					int cntA = 0, oldA = -1;
					for (int k = 0; k < (int)S.arms.size(); ++k)
						if (S.arms[k].dir == dr) { cntA += 1; if (oldA < 0) oldA = k; }
					if (cntA > CAPA)
						S.arms.erase(S.arms.begin() + oldA);
				}
			}

			int kN = 0;
			std::string keyTxt;
			for (const Key& kk : S.keys)
				if (kk.dir == dr) { kN += 1; keyTxt += (keyTxt.empty() ? "" : " + ") + kk.name; }

			if (act && kN > 0 && !S.arms.empty())
			{
				bool hasNp = false;
				Pend np{};
				for (Arm& a : S.arms)
				{
					if (a.dir == dr && !a.used)
					{
						bool inv = bull ? C > a.top : C < a.bot;
						if (inv)
						{
							a.used = true;
							if (!hasNp)
							{
								np = Pend{ dr, a.top, a.bot, a.t0, C, std::fabs(C - O), H - L, in.extra, true, keyTxt };
								hasNp = true;
							}
						}
					}
				}
				if (hasNp)
					S.pends.push_back(np);
			}

			bool hasRp = false;
			Pend rp{};
			for (int pj = (int)S.pends.size() - 1; pj >= 0; --pj)
			{
				Pend& p = S.pends[pj];
				if (p.dir != dr)
					continue;
				if (p.fresh)
				{
					p.fresh = false;
					if (p.wait <= 0)
					{
						rp = p; hasRp = true;
						S.pends.erase(S.pends.begin() + pj);
					}
				}
				else
				{
					bool holds = bull ? C > p.gTop : C < p.gBot;
					if (!holds)
						S.pends.erase(S.pends.begin() + pj);
					else
					{
						p.wait -= 1;
						if (p.wait <= 0)
						{
							bool moved = bull ? C > p.invClose : C < p.invClose;
							if (moved) { rp = p; hasRp = true; }
							S.pends.erase(S.pends.begin() + pj);
						}
					}
				}
			}

			if (hasRp)
			{
				std::string why;
				if (!(inWin && act)) why = "outside entry window";
				else if (in.maxDay > 0 && D.trades >= in.maxDay) why = "max trades a day";
				else if (openN >= in.maxOpen) why = "trade already open";
				else why = Gate(S, in, bull, rp.body, rp.rng, bias, atr15, atrV);
				double entry = C;
				double ext = bull ? D.rLo : D.rHi;
				double sl = bull ? ext - in.stopBuf * mintick : ext + in.stopBuf * mintick;
				double risk = bull ? entry - sl : sl - entry;
				if (why.empty() && risk < 2 * mintick) why = "stop too small";
				if (why.empty() && in.maxSl > 0 && risk > in.maxSl) why = "stop too wide";
				if (!why.empty())
				{
					S.blocked += 1;
					S.blockedTxt = std::string(bull ? "long" : "short") + DOT + why;
				}
				else
				{
					double tpPx, bePx; std::string tpN, beN;
					Targets(S, in, bull, entry, risk, tpPx, tpN, bePx, beN);
					int contracts = pointValue > 0 ? (int)std::floor(in.risk / (risk * pointValue)) : 0;

					// Pine f_openTrade
					Trade t;
					t.dir = bull ? 1 : -1;
					t.entry = entry; t.sl = sl; t.tp = tpPx; t.beTrig = bePx; t.risk = risk;
					t.t0 = time; t.holdT = S.holdT; t.contracts = contracts;
					t.x2 = time + 4 * barMs;
					std::string sig = bull ? "PB+" : "PB-";
					t.ln = true;
					if (in.inLabels)
					{
						t.tag = true;
						char money[32];
						snprintf(money, sizeof(money), "%lld", (long long)std::llround(contracts * risk * pointValue));
						t.tagTxt = sig + (in.sizing ? " " + std::to_string(contracts) + " contracts = $" + money : "");
					}
					if (in.inFvg)
					{
						t.gapBx = true;
						t.gT0 = rp.gT0; t.gTop = rp.gTop; t.gBot = rp.gBot;
						t.gX2 = time + in.fvgExt * barMs;
					}
					if (in.inLeg && full)
					{
						t.legLn = true;
						t.legT1 = bull ? D.hiBLT : D.loBHT; t.legP1 = bull ? D.hiBL : D.loBH;
						t.legT2 = bull ? D.rLoT : D.rHiT; t.legP2 = ext;
					}
					if (in.slOn)
					{
						t.slLn = true;
						if (in.riskText && in.inLabels)
						{
							t.slTag = true;
							t.slTxt = "SL" + (in.showPrices ? " " + price(sl) : "");
						}
					}
					if (in.tpOn)
					{
						t.tpLn = true;
						if (in.riskText && in.inLabels)
						{
							t.tpTag = true;
							t.tpTxt = "TP " + FmtNum(std::fabs(tpPx - entry) / risk, 1, false) + "R" + DOT + tpN + (in.showPrices ? " " + price(tpPx) : "");
						}
					}
					if (!naD(bePx))
					{
						t.beLn = true;
						if (in.riskText && in.inLabels)
						{
							t.beTag = true;
							t.beTxt = "BE at " + beN + (in.showPrices ? " " + price(bePx) : "");
						}
					}
					S.trades.push_back(t);
					openN += 1;
					D.trades += 1;
					longFire = bull;
					shortFire = !bull;
					alertMsg = std::string(bull ? "PB+ long " : "PB- short ") + sc.Symbol.GetChars() + " entry " + price(entry) + " stop " + price(sl) + " target " + price(tpPx) + DOT + CR;

					for (int k = (int)S.keys.size() - 1; k >= 0; --k)
					{
						if (S.keys[k].dir == dr)
						{
							int gid = S.keys[k].gapId;
							if (gid != 0)
								for (Gap& g : S.gaps)
									if (g.id == gid) g.used = true;
							S.keys.erase(S.keys.begin() + k);
						}
					}
					for (int k = (int)S.arms.size() - 1; k >= 0; --k)
						if (S.arms[k].dir == dr) S.arms.erase(S.arms.begin() + k);
					for (int k = (int)S.pends.size() - 1; k >= 0; --k)
						if (S.pends[k].dir == dr) S.pends.erase(S.pends.begin() + k);
					while ((int)S.trades.size() > tradesShown)
						S.trades.pop_front();
				}
			}
		}

		if ((longFire || shortFire) && alertsOn && i == lastClosed && !sc.IsFullRecalculation)
			sc.SetAlert(1, i, SCString(alertMsg.c_str()));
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

	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
	const double close = sc.Close[last];
	const Day& D = S.D;

	if (chartOk)
	{
		// ---- trades (persistent Pine objects) ----
		for (const Trade& t : S.trades)
		{
			COLORREF c = t.dir == 1 ? cLong : cShort;
			if (t.ln) lines.push_back(DLine{ t.t0, t.x2, t.entry, t.entry, t.gray ? gray : c, 0, 2 });
			if (t.tag) labels.push_back(DLabel{ t.x2, t.entry, t.tagTxt, t.gray ? gray : c, ST_LEFT });
			if (t.gapBx)
			{
				COLORREF fc = t.dir == 1 ? fvgLong : fvgShort;
				boxes.push_back(DBox{ t.gT0, t.gX2, t.gTop, t.gBot, fc, fvgTr, fvgBorder, fc, 0, fvgText ? "iFVG" : "", fc });
			}
			if (t.legLn) lines.push_back(DLine{ t.legT1, t.legT2, t.legP1, t.legP2, cInk, 2, 1 });
			if (t.slLn) lines.push_back(DLine{ t.t0, t.x2, t.sl, t.sl, cInk, 2, 1 });
			if (t.slTag) labels.push_back(DLabel{ t.x2, t.sl, t.slTxt, cInk, ST_LEFT });
			if (t.tpLn) lines.push_back(DLine{ t.t0, t.x2, t.tp, t.tp, cInk, 2, 1 });
			if (t.tpTag) labels.push_back(DLabel{ t.x2, t.tp, t.tpTxt, cInk, ST_LEFT });
			if (t.beLn) lines.push_back(DLine{ t.t0, t.x2, t.beTrig, t.beTrig, cBe, 2, 1 });
			if (t.beTag) labels.push_back(DLabel{ t.x2, t.beTrig, t.beHit ? std::string("BE hit") : t.beTxt, cBe, ST_LEFT });
		}

		// ---- context (Pine: if barstate.islast and chartOk) ----
		const int64_t rightT = time + 8 * barMs;
		const int64_t leftT = time - reach * barMs;
		const int nSide = full ? perSide + 3 : 1;
		const int nSideSw = full ? nSide : 1;
		const bool live = !naT(D.winEndT) && time < D.winEndT;
		const double minGap = (std::max)((naD(S.htf[1].atr) ? 0.0 : S.htf[1].atr) * 0.3, 8 * mintick);
		std::vector<double> usedY;
		for (const Trade& ts : S.trades)
		{
			if (ts.state == 0 || ts.state == 1)
			{
				usedY.push_back(ts.entry); usedY.push_back(ts.sl); usedY.push_back(ts.tp);
				if (!naD(ts.beTrig)) usedY.push_back(ts.beTrig);
			}
		}

		if (inPending && live)
		{
			for (int dr = 0; dr <= 1; ++dr)
			{
				const bool bullP = dr == 0;
				const COLORREF pc = bullP ? cLong : cShort;
				std::string kTxt, kFirst;
				int kCnt = 0;
				double kFirstPx = NA_D;
				int64_t kFirstT = NA_T;
				for (const Key& kp : S.keys)
				{
					if (kp.dir == dr)
					{
						kTxt += (kTxt.empty() ? "" : " + ") + kp.name;
						kCnt += 1;
						if (kCnt == 1) { kFirst = kp.name; kFirstPx = kp.px; kFirstT = kp.t; }
					}
				}
				if (kCnt > 0)
				{
					if (in.inLabels)
						labels.push_back(DLabel{ kFirstT, kFirstPx, std::string("PB") + (bullP ? "+" : "-") + "? " + kFirst + (kCnt > 1 ? " +" + std::to_string(kCnt - 1) : ""), pc, bullP ? ST_UP : ST_DOWN });
					double trig = NA_D;
					for (const Arm& ap : S.arms)
					{
						if (ap.dir == dr && !ap.used)
						{
							boxes.push_back(DBox{ (std::max)(ap.t0, leftT), rightT, ap.top, ap.bot, pc, 92, true, pc, 1, "", pc });
							double edge = bullP ? ap.top : ap.bot;
							if (naD(trig) || (bullP ? edge < trig : edge > trig))
								trig = edge;
						}
					}
					if (!naD(trig))
					{
						lines.push_back(DLine{ (std::max)(time - 30 * barMs, leftT), rightT, trig, trig, pc, 1, 2 });
						if (in.inLabels && Free(usedY, trig, minGap))
							labels.push_back(DLabel{ rightT, trig, std::string("PB") + (bullP ? "+" : "-") + "? close " + (bullP ? "above" : "below") + (in.showPrices ? " " + price(trig) : ""), pc, ST_LEFT });
					}
					if (in.inLeg && full && !naD(D.rLo))
						lines.push_back(DLine{ bullP ? D.hiBLT : D.loBHT, bullP ? D.rLoT : D.rHiT, bullP ? D.hiBL : D.loBH, bullP ? D.rLo : D.rHi, cInk, 1, 1 });
				}
			}
		}

		if (showCtx)
		{
			// Pine f_drawDay
			auto drawDay = [&](const Day& dd, bool cur) {
				if (!naD(dd.pmHi) && !naT(dd.pmT0) && inPmOn)
				{
					boxes.push_back(DBox{ dd.pmT0, dd.openT, dd.pmHi, dd.pmLo, cBox, (std::max)(boxTr, 90), boxBorder, cBox, 0, "", cBox });
					for (int q = 0; q <= 1; ++q)
					{
						double lp = q == 0 ? dd.pmHi : dd.pmLo;
						int64_t sw = q == 0 ? dd.swHiT : dd.swLoT;
						int64_t endX = naT(sw) ? dd.winEndT : sw;
						lines.push_back(DLine{ dd.pmT0, endX, lp, lp, cInk, 2, 1 });
						std::string pmL = full ? std::string(q == 0 ? "PM high" : "PM low") + (naT(sw) ? "" : " $$$") : std::string(q == 0 ? "PM" : "") + (naT(sw) ? "" : (q == 0 ? " $$$" : "$$$"));
						if (in.inLabels && !pmL.empty())
							labels.push_back(DLabel{ dd.pmT0, lp, pmL + (in.showPrices ? " " + price(lp) : ""), cInk, ST_RIGHT });
					}
				}
				if (!naD(dd.openPx) && inPmOn)
				{
					lines.push_back(DLine{ dd.openT, dd.winEndT, dd.openPx, dd.openPx, cInk, 2, 1 });
					if (in.inLabels && cur && full)
						labels.push_back(DLabel{ dd.winEndT, dd.openPx, "open", cInk, ST_LEFT });
				}
			};
			if (full)
				for (const Day& dd : S.days)
					drawDay(dd, false);
			drawDay(D, true);

			if (inGaps)
			{
				std::vector<int> picked;
				for (int side = 0; side <= 1; ++side)
				{
					for (int pass = 1; pass <= nSide; ++pass)
					{
						int best = -1;
						double bestD = NA_D;
						for (int k = 0; k < (int)S.gaps.size(); ++k)
						{
							const Gap& g2 = S.gaps[k];
							double mid2 = (g2.top + g2.bot) / 2;
							if ((mid2 > close) == (side == 1) && std::find(picked.begin(), picked.end(), k) == picked.end())
							{
								double dist = std::fabs(mid2 - close);
								if (naD(bestD) || dist < bestD) { bestD = dist; best = k; }
							}
						}
						if (best >= 0) picked.push_back(best);
					}
				}
				for (int ph = 0; ph <= 1; ++ph)
				{
					for (int k = 0; k < (int)S.gaps.size(); ++k)
					{
						const Gap& g3 = S.gaps[k];
						bool isKey = g3.keyed && !g3.used && live;
						bool isPicked = std::find(picked.begin(), picked.end(), k) != picked.end();
						if ((isKey == (ph == 0)) && (isKey || isPicked))
						{
							COLORREF gc = isKey ? (g3.bull ? cLong : cShort) : cBox;
							int64_t x0 = (std::max)(g3.t0, leftT);
							double mid3 = (g3.top + g3.bot) / 2;
							double edgeG = mid3 > close ? g3.bot : g3.top;
							double labY = isKey || full ? mid3 : edgeG;
							if (isKey || full)
							{
								boxes.push_back(DBox{ x0, rightT, g3.top, g3.bot, gc, isKey ? (std::max)(boxTr, 90) : boxTr, isKey || boxBorder, gc, 0, "", gc });
								lines.push_back(DLine{ x0, rightT, mid3, mid3, cInk, 2, 1 });
							}
							else
								lines.push_back(DLine{ x0, rightT, edgeG, edgeG, cInk, 2, 1 });
							if (in.inLabels && Free(usedY, labY, minGap))
								labels.push_back(DLabel{ rightT, labY, std::string(TfName(g3.tf)) + " FVG" + (isKey ? DOT + "tapped" : "") + (in.showPrices ? " " + price(g3.bot) + "-" + price(g3.top) : ""), isKey ? gc : cInk, ST_LEFT });
						}
					}
				}
			}

			if (inSw)
			{
				std::vector<int> pickedL;
				for (int side = 0; side <= 1; ++side)
				{
					for (int pass = 1; pass <= nSideSw; ++pass)
					{
						int bestL = -1;
						double bestLD = NA_D;
						for (int k = 0; k < (int)S.lvls.size(); ++k)
						{
							const Lvl& lv2 = S.lvls[k];
							if (lv2.isHigh == (side == 1) && std::find(pickedL.begin(), pickedL.end(), k) == pickedL.end())
							{
								double distL = std::fabs(lv2.px - close);
								if (naD(bestLD) || distL < bestLD) { bestLD = distL; bestL = k; }
							}
						}
						if (bestL >= 0) pickedL.push_back(bestL);
					}
				}
				for (int k = 0; k < (int)S.lvls.size(); ++k)
				{
					if (std::find(pickedL.begin(), pickedL.end(), k) == pickedL.end())
						continue;
					const Lvl& lv3 = S.lvls[k];
					lines.push_back(DLine{ (std::max)(lv3.t0, leftT), rightT, lv3.px, lv3.px, cInk, 2, 1 });
					if (in.inLabels && Free(usedY, lv3.px, minGap))
						labels.push_back(DLabel{ rightT, lv3.px, std::string(TfName(lv3.tf)) + (lv3.isHigh ? " high" : " low") + (in.showPrices ? " " + price(lv3.px) : ""), cInk, ST_LEFT });
				}
			}
		}
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	auto lineStyle = [](int st) { return st == 0 ? LINESTYLE_SOLID : st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };

	int usedLines = 0;
	for (int k = (std::max)(0, (int)lines.size() - MAX_LINES); k < (int)lines.size(); ++k)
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

	int usedBoxes = 0, usedBoxText = 0;
	for (int k = (std::max)(0, (int)boxes.size() - MAX_BOXES); k < (int)boxes.size(); ++k)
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
		t.Color = b.border ? b.borderC : b.fill;   // invisible Pine border: border takes the fill colour
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = b.border ? 1 : 0;
		t.LineStyle = (SubgraphLineStyles)(lineStyle(b.borderSt));
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
		if (!b.txt.empty())
		{
			// Pine box text (top left, tiny, monospace)
			s_UseTool x;
			x.Clear();
			x.ChartNumber = sc.ChartNumber;
			x.DrawingType = DRAWING_TEXT;
			x.LineNumber = lineBase + SLOT_BOX_TEXT + usedBoxText;
			x.AddMethod = UTAM_ADD_OR_ADJUST;
			x.AddAsUserDrawnDrawing = 0;
			x.Region = sc.GraphRegion;
			x.BeginDateTime = toChart(b.x1);
			x.BeginValue = b.top;
			x.Text = b.txt.c_str();
			x.Color = b.txtC;
			x.FontSize = 7;
			x.FontFace = "Consolas";
			x.TransparentLabelBackground = 1;
			x.TextAlignment = DT_LEFT | DT_TOP;
			sc.UseTool(x);
			++usedBoxText;
		}
	}

	int usedLabels = 0;
	for (int k = (std::max)(0, (int)labels.size() - MAX_LABELS); k < (int)labels.size(); ++k)
	{
		const DLabel& g = labels[k];
		if (naT(g.x) || naD(g.y))
			continue;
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
		t.Text = g.txt.c_str();
		t.Color = g.c;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;   // Pine label colour is 100% transparent
		t.TextAlignment = g.style == ST_LEFT ? (DT_LEFT | DT_VCENTER) : g.style == ST_RIGHT ? (DT_RIGHT | DT_VCENTER) : g.style == ST_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	std::string txt;
	auto row = [](const std::string& k, const std::string& v) -> std::string {
		std::string key = k;
		while (key.size() < 11) key += ' ';
		return key + v + "\n";
	};
	if (tableOn && showCtx && chartOk)
	{
		int kL = 0, kS = 0, aL = 0, aS = 0;
		std::vector<std::string> uN;
		std::vector<int> uC;
		for (const Key& kt : S.keys)
		{
			if (kt.dir == 0) kL += 1; else kS += 1;
			std::string kn = std::string(kt.dir == 0 ? "L " : "S ") + kt.name;
			auto it = std::find(uN.begin(), uN.end(), kn);
			if (it == uN.end()) { uN.push_back(kn); uC.push_back(1); }
			else uC[it - uN.begin()] += 1;
		}
		std::string keyList;
		for (size_t k = 0; k < uN.size(); ++k)
			keyList += (keyList.empty() ? "" : ", ") + uN[k] + (uC[k] > 1 ? " x" + std::to_string(uC[k]) : "");
		for (const Arm& ar2 : S.arms)
			if (!ar2.used) { if (ar2.dir == 0) aL += 1; else aS += 1; }
		int openTr = 0;
		for (const Trade& tt : S.trades)
			if (tt.state == 0 || tt.state == 1) openTr += 1;
		std::string stage;
		if (openTr > 0) stage = "in trade";
		else if (!naT(D.openT) && time < D.openT) stage = "before the open";
		else if (!naT(D.winEndT) && time >= D.winEndT) stage = "window closed";
		else
		{
			std::string sl1 = kL > 0 ? std::string("long ") + (aL > 0 ? "armed" : "tapped") : "";
			std::string ss1 = kS > 0 ? std::string("short ") + (aS > 0 ? "armed" : "tapped") : "";
			stage = !sl1.empty() && !ss1.empty() ? sl1 + DOT + ss1 : !sl1.empty() ? sl1 : !ss1.empty() ? ss1 : "waiting for a tap";
		}
		std::string pmTxt = naD(D.pmHi) ? std::string("none") : FmtNum(D.pmHi - D.pmLo, 1, false) + " pts" + (naT(D.swHiT) ? "" : DOT + "high swept") + (naT(D.swLoT) ? "" : DOT + "low swept");
		int doneN = S.wins + S.losses + S.bes;
		std::string recTxt = doneN > 0 ? std::to_string(S.wins) + "W " + std::to_string(S.losses) + "L " + std::to_string(S.bes) + "BE" + DOT + FmtNum(S.rSum / doneN, 2, true) + "R avg" : "none yet";
		// 1H bias as of the last closed bar (Pine reads it on the forming bar: differs only
		// while the forming bar is the first bar of a new hour)
		const Htf& h60 = S.htf[2];
		const double b1c = h60.done.empty() ? NA_D : h60.done.back().c;
		const int bias = b1c > h60.ema ? 1 : -1;
		const char* ks[7] = { "Setup", "Key level", "Today", "Premarket", "1H bias", "Record", "Blocked" };
		std::string vs[7] = {
			stage,
			keyList.empty() ? std::string("none yet") : keyList,
			std::to_string(D.trades) + (in.maxDay > 0 ? " / " + std::to_string(in.maxDay) : ""),
			pmTxt,
			std::string(bias == 1 ? "up" : "down") + (in.filt && in.fBias ? "" : " (not used)"),
			recTxt,
			std::to_string(S.blocked) + DOT + S.blockedTxt
		};
		txt = "PSwingPlus\n";
		int rows = compact ? 3 : 7;
		for (int k = 0; k < rows; ++k)
			txt += row(ks[k], vs[k]);
		txt += row("Credit", "free" + DOT + "@arleaynt on X");
	}
	else if (tableOn && !chartOk)
		txt = "PSwingPlus   use a chart from 15s to " + std::to_string(hideMin) + "m";

	if (!txt.empty())
	{
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = corner == 1 || corner == 3;
		const bool top = corner == 0 || corner == 1;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = 8;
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
	sweep(SLOT_BOX_TEXT, usedBoxText, r_UsedBoxText, MAX_BOXES);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedBoxText = usedBoxText;
	r_UsedPanel = usedPanel;
}
