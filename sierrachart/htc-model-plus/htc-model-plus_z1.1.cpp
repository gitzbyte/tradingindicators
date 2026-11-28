#include "sierrachart.h"
SCDLLName("HTC Model+ z1.1")

/*
  HTC Model+  -  Sierra Chart ACSIL port, version z1.1

  Original: "HTC Model+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/htc-model-plus/htc-model-plus.pine in this repository.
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
    - Levels, the 3-stage sequence (reaction, displacement, retest) and trades
      are updated only on closed bars (Pine barstate.isconfirmed and chartOk),
      each closed bar once, in the Pine order.
    - Every request.security() call (structure, D, W, level timeframe, 4H,
      gap timeframe; all lookahead_on on completed values) is rebuilt from the
      chart's own bars: higher timeframe bars are aggregated in code and a value
      computed when an HTF bar completes is published from the first chart bar
      of the next HTF bar, which is what lookahead_on with [1] values gives.
    - Trade drawings are rebuilt from the trade list on every update (Pine kept
      the objects and changed or deleted them); the result is the same set of
      lines and labels. Level and sequence drawings follow the Pine
      barstate.islast blocks. If a pass exceeds the Pine limits (500 lines,
      500 labels) only the newest objects are drawn.

  Differences from the Pine version
    - Higher timeframe bars: daily = Sierra trading day (chart session
      settings), weekly = Monday-based weeks of trading days, intraday HTF
      (15/60/240) = buckets counted from the first chart bar of each trading
      day. TradingView uses the exchange session, so 4H boundaries can differ.
      The first HTF period on the chart has no values (no PDH/PDL on day one,
      no bias until enough structure bars). The previous-day open time (rOpen,
      start of the EQ line) is the first chart bar of the day.
    - ta.pivothigh / ta.pivotlow (chart and HTF): assumed "centre bar strictly
      higher (lower) than every other bar of the window"; to be checked.
    - Tooltips (trade notes, level notes) do not exist in Sierra and are
      dropped; the per-trade note is not built.
    - Line and text colours with alpha (protected level 40%, setup in progress
      30%) are drawn at full colour: Sierra drawings have no alpha.
    - Table: one fixed-position text drawing. One text colour only: the
      "Values" colour when custom table colours are on, otherwise the Sierra
      panel colour input (Pine used the chart foreground colour). Pine's
      separate title / label / fill colours are therefore not offered.
    - syminfo.pointvalue = sc.CurrencyValuePerTick / sc.TickSize; size is 0
      when the symbol settings carry no currency value per tick.
    - Alerts: the Pine alertcondition() pair and alert(fillMsg) fire on the
      same bar; the port raises one sc.SetAlert with the fill message (side,
      symbol, entry, SL, TP) on the closed bar that opens a trade, only for a
      newly closed bar (never on history), when the alert input is on.
    - input.session -> start / end time inputs (New York time).
*/

#include <deque>
#include <vector>
#include <string>
#include <memory>
#include <cmath>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <limits>

namespace htc_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t DAY_MS = 86400000;

struct HBar { int64_t t; double h, l; };

// Higher-timeframe bar builder. kind 0: intraday buckets of ms counted from
// the first chart bar of the trading day; 1: trading day; 2: Monday week.
struct Agg
{
	int kind = 0;
	int64_t ms = 3600000;
	bool has = false;
	long long key = 0;
	HBar cur{ 0, 0, 0 };
	std::deque<HBar> done;

	void Init(int k, int64_t m) { kind = k; ms = m; has = false; key = 0; cur = HBar{ 0, 0, 0 }; done.clear(); }
	// returns true when the previous HTF bar has just completed
	bool Feed(int64_t t, int day, int64_t dayAnchor, double H, double L)
	{
		long long k;
		if (kind == 1)
			k = day;
		else if (kind == 2)
		{
			int dow = SCDateTime((double)day).GetDayOfWeek();   // 0 = Sunday
			k = day - ((dow + 6) % 7);
		}
		else
			k = (long long)day * 100000 + (long long)((t - dayAnchor) / ms);
		bool completed = false;
		if (has && k != key)
		{
			done.push_back(cur);
			while (done.size() > 60) done.pop_front();
			completed = true;
		}
		if (!has || k != key)
		{
			key = k;
			cur = HBar{ t, H, L };
			has = true;
		}
		else
		{
			if (H > cur.h) cur.h = H;
			if (L < cur.l) cur.l = L;
		}
		return completed;
	}
};

// ta.pivothigh / ta.pivotlow on completed HTF bars (newest = done.back())
static double PivotOn(const std::deque<HBar>& d, int n, bool high)
{
	int sz = (int)d.size();
	if (sz < 2 * n + 1) return NA_D;
	int m = sz - 1 - n;
	double v = high ? d[m].h : d[m].l;
	for (int k = m - n; k <= m + n; ++k)
	{
		if (k == m) continue;
		double w = high ? d[k].h : d[k].l;
		if (high ? !(v > w) : !(v < w)) return NA_D;
	}
	return v;
}

struct Feeds
{
	Agg st, key, f4, gap, day, week;
	int structN = 2, keyN = 2;
	int curDay = INT_MIN;
	int64_t dayAnchor = 0;
	double hA = NA_D, hB = NA_D, lA = NA_D, lB = NA_D;
	// published values (lookahead_on)
	double sh1 = NA_D, sh2 = NA_D, sl1 = NA_D, sl2 = NA_D;
	double rHi = NA_D, rLo = NA_D; int64_t rOpen = NA_T;
	double wHi = NA_D, wLo = NA_D; int64_t wOpen = NA_T;
	double kPh = NA_D, kPl = NA_D; int64_t kPt = NA_T;
	double fPh = NA_D, fPl = NA_D; int64_t fPt = NA_T;
	bool gNew = false; int gDir = 0; double gTop = NA_D, gBot = NA_D;

	void Init(int structKind, int64_t structMs, int64_t keyMs, int64_t gapMs, int sN, int kN)
	{
		st.Init(structKind, structMs); key.Init(0, keyMs); f4.Init(0, 14400000); gap.Init(0, gapMs);
		day.Init(1, DAY_MS); week.Init(2, DAY_MS);
		structN = sN; keyN = kN;
		curDay = INT_MIN; dayAnchor = 0;
		hA = hB = lA = lB = NA_D;
		sh1 = sh2 = sl1 = sl2 = NA_D;
		rHi = rLo = NA_D; rOpen = NA_T;
		wHi = wLo = NA_D; wOpen = NA_T;
		kPh = kPl = NA_D; kPt = NA_T;
		fPh = fPl = NA_D; fPt = NA_T;
		gNew = false; gDir = 0; gTop = gBot = NA_D;
	}

	void Bar(int64_t t, int tday, double H, double L)
	{
		if (tday != curDay) { curDay = tday; dayAnchor = t; }
		// Pine structFeed(): [hA[1], hB[1], lA[1], lB[1]]
		if (st.Feed(t, tday, dayAnchor, H, L))
		{
			double ph = PivotOn(st.done, structN, true);
			double pl = PivotOn(st.done, structN, false);
			if (!naD(ph)) { hB = hA; hA = ph; }
			if (!naD(pl)) { lB = lA; lA = pl; }
			sh1 = hA; sh2 = hB; sl1 = lA; sl2 = lB;
		}
		// Pine D / W: [high[1], low[1], time]
		if (day.Feed(t, tday, dayAnchor, H, L))
		{
			rHi = day.done.back().h; rLo = day.done.back().l; rOpen = t;
		}
		if (week.Feed(t, tday, dayAnchor, H, L))
		{
			wHi = week.done.back().h; wLo = week.done.back().l; wOpen = t;
		}
		// Pine swingFeed(n): [ph[1], pl[1], time[n + 1]]
		if (key.Feed(t, tday, dayAnchor, H, L))
		{
			kPh = PivotOn(key.done, keyN, true);
			kPl = PivotOn(key.done, keyN, false);
			int m = (int)key.done.size() - 1 - keyN;
			kPt = m >= 0 ? key.done[m].t : NA_T;
		}
		if (f4.Feed(t, tday, dayAnchor, H, L))
		{
			fPh = PivotOn(f4.done, keyN, true);
			fPl = PivotOn(f4.done, keyN, false);
			int m = (int)f4.done.size() - 1 - keyN;
			fPt = m >= 0 ? f4.done[m].t : NA_T;
		}
		// Pine gapFeed(): low[1] > high[3] / high[1] < low[3]; gNew on a new HTF bar
		gNew = gap.Feed(t, tday, dayAnchor, H, L);
		if (gNew)
		{
			int n = (int)gap.done.size();
			gDir = 0; gTop = NA_D; gBot = NA_D;
			if (n >= 3)
			{
				const HBar& b1 = gap.done[n - 1];
				const HBar& b3 = gap.done[n - 3];
				bool bu = b1.l > b3.h;
				bool be = b1.h < b3.l;
				gDir = bu ? 1 : be ? -1 : 0;
				gTop = bu ? b1.l : be ? b3.l : NA_D;
				gBot = bu ? b3.h : be ? b1.h : NA_D;
			}
		}
	}
	int StructBias() const
	{
		if (naD(sh1) || naD(sh2) || naD(sl1) || naD(sl2)) return 0;
		return sh1 > sh2 && sl1 > sl2 ? 1 : sh1 < sh2 && sl1 < sl2 ? -1 : 0;
	}
};

struct Level
{
	std::string name;
	double p = NA_D;
	int side = 0;
	int kind = 0;
	int64_t born = 0;
	int64_t endT = 0;
	int state = 0;
	bool used = false;
};
typedef std::shared_ptr<Level> LevelP;

struct Sess { std::string name; bool on = false; double hi = NA_D, lo = NA_D; int64_t born = 0; };
struct Gap { int dir; double top; double bot; };

struct Seq
{
	int dir = 0;
	int stage = 1;
	LevelP lv;
	double rej = NA_D;
	int64_t rejT = 0;
	int rejBar = 0;
	double leg = NA_D;
	int legBar = 0;
	int dispBar = 0;
	int retBar = 0;
	std::string why;
	int64_t endT = 0;
};

struct Trade
{
	int dir = 0;
	int state = 2;
	double entry = NA_D, stop = NA_D, stop0 = NA_D, tp = NA_D, intLvl = NA_D;
	bool armed = false;
	int64_t t0 = 0;
	int bar0 = 0;
	int qty = 0;
	double riskUsd = 0;
	std::string drawName;
	std::string result;
	bool bagCleaned = false;   // Pine t.bag.clean() after a stop with "hide stopped out trades"
	bool lossColor = false;    // Pine line/label set to the stopped-out colour
};
typedef std::shared_ptr<Trade> TradeP;

struct State
{
	int lastDone = -1;
	Feeds F;
	std::deque<LevelP> levels;
	std::deque<TradeP> trades;
	Sess sessions[2];
	std::deque<Gap> gaps;
	std::deque<Seq> drops;
	std::string blocked = "-";
	TradeP last;
	bool hasSeq = false;
	Seq seq;
	int64_t lastDay = NA_T, lastWeek = NA_T;
	int64_t lastKPh = NA_T, lastKPl = NA_T, lastFPh = NA_T, lastFPl = NA_T;
	double prevClose = NA_D, atr = NA_D, trSum = 0;
	int trCount = 0;
	std::vector<double> cumBody, cumVol;
	double runBody = 0, runVol = 0;

	void Reset(int structKind, int64_t structMs, int64_t keyMs, int64_t gapMs, int sN, int kN)
	{
		lastDone = -1;
		F.Init(structKind, structMs, keyMs, gapMs, sN, kN);
		levels.clear(); trades.clear(); gaps.clear(); drops.clear();
		sessions[0] = Sess(); sessions[0].name = "AS";
		sessions[1] = Sess(); sessions[1].name = "LDN";
		blocked = "-"; last.reset();
		hasSeq = false; seq = Seq();
		lastDay = lastWeek = NA_T;
		lastKPh = lastKPl = lastFPh = lastFPl = NA_T;
		prevClose = NA_D; atr = NA_D; trSum = 0; trCount = 0;
		cumBody.clear(); cumVol.clear(); runBody = 0; runVol = 0;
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
	std::string digits = std::to_string(neg ? -n : n);
	std::string out;
	int cnt = 0;
	for (int k = (int)digits.size() - 1; k >= 0; --k)
	{
		out.insert(out.begin(), digits[k]);
		if (++cnt % 3 == 0 && k > 0) out.insert(out.begin(), ',');
	}
	return neg ? "-" + out : out;
}

static const char* BiasWord(int b) { return b == 1 ? "bullish" : b == -1 ? "bearish" : "range"; }
// structure tf index: 0 = 60, 1 = 240, 2 = D; level / gap tf index: 0 = 15, 1 = 60, 2 = 240
static const char* StructName(int k) { return k == 0 ? "1H" : k == 1 ? "4H" : "1D"; }
static const char* KeyName(int k) { return k == 0 ? "15m" : k == 1 ? "1H" : "4H"; }

struct DLine { int64_t x1, x2; double y; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string text; COLORREF c; };

} // namespace htc_z11

enum InputIndex
{
	IN_BIAS = 0, IN_STRUCT_TF, IN_STRUCT_N, IN_KEY_TF, IN_KEY_N, IN_USE4H, IN_LEVEL_DAYS, IN_APPROACH, IN_WICK, IN_CONS,
	IN_DISP, IN_BRK, IN_RETEST, IN_FLIP_WIN, IN_FLIP_RATIO, IN_USE_VOL, IN_SEQ_BARS, IN_PREM, IN_GAP_GATE, IN_GAP_TF,
	IN_TARGET_MODE, IN_TARGET_R, IN_MIN_RR, IN_STOP_MODE, IN_MANAGE, IN_TRAIL_N, IN_RISK,
	IN_SESS_ON, IN_ASIA_START, IN_ASIA_END, IN_LDN_START, IN_LDN_END,
	IN_VIEW, IN_SHOW_LEVELS, IN_SHOW_PENDING, IN_SHOW_PRICES, IN_SHOW_LABELS, IN_SHOW_SIZING, IN_HIDE_LOSSES,
	IN_LEVELS_PER_SIDE, IN_MAX_TRADES, IN_TEXT_SIZE, IN_SHOW_TABLE, IN_TABLE_SPOT,
	IN_LONG_COL, IN_SHORT_COL, IN_SL_COL, IN_LOSS_COL, IN_LVL_COL, IN_SWING_COL, IN_EQ_COL, IN_GUARD_COL, IN_DROP_COL,
	IN_TBL_CUSTOM, IN_TBL_VAL_COL, IN_PEND_LONG, IN_PEND_SHORT, IN_PANEL_COLOR,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500 (no boxes are used)
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_PANEL = SLOT_LABELS + MAX_LABELS;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slots must stay below 10000");
const int SITE_INDEX = 17;

SCSFExport scsf_HTCModelPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace htc_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedPanel = sc.GetPersistentInt(4);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "HTC Model+ z1.1";
		sc.StudyDescription = "Port of HTC Model+ (Pine v6) by arleay (@arleaynt). Higher timeframe bias, protected levels, reaction / displacement / retest entries.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_BIAS].Name = "01 Bias";
		sc.Input[IN_BIAS].SetCustomInputStrings("Structure;Long;Short");
		sc.Input[IN_BIAS].SetCustomInputIndex(0);
		sc.Input[IN_STRUCT_TF].Name = "01 Structure timeframe";
		sc.Input[IN_STRUCT_TF].SetCustomInputStrings("60;240;D");
		sc.Input[IN_STRUCT_TF].SetCustomInputIndex(1);
		sc.Input[IN_STRUCT_N].Name = "01 Structure swing bars";
		sc.Input[IN_STRUCT_N].SetInt(2); sc.Input[IN_STRUCT_N].SetIntLimits(1, 5);
		sc.Input[IN_KEY_TF].Name = "01 Level timeframe";
		sc.Input[IN_KEY_TF].SetCustomInputStrings("15;60;240");
		sc.Input[IN_KEY_TF].SetCustomInputIndex(1);
		sc.Input[IN_KEY_N].Name = "01 Level swing bars";
		sc.Input[IN_KEY_N].SetInt(2); sc.Input[IN_KEY_N].SetIntLimits(1, 5);
		sc.Input[IN_USE4H].Name = "01 4H swing levels";
		sc.Input[IN_USE4H].SetYesNo(1);
		sc.Input[IN_LEVEL_DAYS].Name = "01 Level age (days)";
		sc.Input[IN_LEVEL_DAYS].SetInt(5); sc.Input[IN_LEVEL_DAYS].SetIntLimits(1, 30);
		sc.Input[IN_APPROACH].Name = "01 Approach (ATR)";
		sc.Input[IN_APPROACH].SetFloat(1.5); sc.Input[IN_APPROACH].SetFloatLimits(0.1, 1000);
		sc.Input[IN_WICK].Name = "01 Rejection wick %";
		sc.Input[IN_WICK].SetInt(30); sc.Input[IN_WICK].SetIntLimits(10, 90);
		sc.Input[IN_CONS].Name = "01 Consolidation bars";
		sc.Input[IN_CONS].SetInt(3); sc.Input[IN_CONS].SetIntLimits(2, 10);
		sc.Input[IN_DISP].Name = "01 Displacement body (ATR)";
		sc.Input[IN_DISP].SetFloat(0.6); sc.Input[IN_DISP].SetFloatLimits(0.2, 1000);
		sc.Input[IN_BRK].Name = "01 Close beyond last bars";
		sc.Input[IN_BRK].SetInt(2); sc.Input[IN_BRK].SetIntLimits(1, 10);
		sc.Input[IN_RETEST].Name = "01 Retest depth %";
		sc.Input[IN_RETEST].SetInt(65); sc.Input[IN_RETEST].SetIntLimits(50, 100);
		sc.Input[IN_FLIP_WIN].Name = "01 Entry window (bars)";
		sc.Input[IN_FLIP_WIN].SetInt(12); sc.Input[IN_FLIP_WIN].SetIntLimits(1, 50);
		sc.Input[IN_FLIP_RATIO].Name = "01 Entry body vs retrace";
		sc.Input[IN_FLIP_RATIO].SetFloat(0.8); sc.Input[IN_FLIP_RATIO].SetFloatLimits(0.1, 1000);
		sc.Input[IN_USE_VOL].Name = "01 Entry volume above retrace";
		sc.Input[IN_USE_VOL].SetYesNo(0);
		sc.Input[IN_SEQ_BARS].Name = "01 Sequence expiry (bars)";
		sc.Input[IN_SEQ_BARS].SetInt(100); sc.Input[IN_SEQ_BARS].SetIntLimits(10, 500);
		sc.Input[IN_PREM].Name = "01 Premium / discount gate";
		sc.Input[IN_PREM].SetYesNo(1);
		sc.Input[IN_GAP_GATE].Name = "01 Block on a gap in the way";
		sc.Input[IN_GAP_GATE].SetYesNo(0);
		sc.Input[IN_GAP_TF].Name = "01 Gap timeframe";
		sc.Input[IN_GAP_TF].SetCustomInputStrings("15;60;240");
		sc.Input[IN_GAP_TF].SetCustomInputIndex(1);
		sc.Input[IN_TARGET_MODE].Name = "01 Target";
		sc.Input[IN_TARGET_MODE].SetCustomInputStrings("R multiple;Draw");
		sc.Input[IN_TARGET_MODE].SetCustomInputIndex(0);
		sc.Input[IN_TARGET_R].Name = "01 Target R";
		sc.Input[IN_TARGET_R].SetFloat(4.0); sc.Input[IN_TARGET_R].SetFloatLimits(1.0, 1000);
		sc.Input[IN_MIN_RR].Name = "01 Min R to the draw";
		sc.Input[IN_MIN_RR].SetFloat(1.0); sc.Input[IN_MIN_RR].SetFloatLimits(0.5, 1000);
		sc.Input[IN_STOP_MODE].Name = "01 Stop";
		sc.Input[IN_STOP_MODE].SetCustomInputStrings("Rejection high;Protected level");
		sc.Input[IN_STOP_MODE].SetCustomInputIndex(0);
		sc.Input[IN_MANAGE].Name = "01 Management";
		sc.Input[IN_MANAGE].SetCustomInputStrings("Trail;Break even;None");
		sc.Input[IN_MANAGE].SetCustomInputIndex(0);
		sc.Input[IN_TRAIL_N].Name = "01 Trail swing bars";
		sc.Input[IN_TRAIL_N].SetInt(2); sc.Input[IN_TRAIL_N].SetIntLimits(1, 5);
		sc.Input[IN_RISK].Name = "01 Risk per trade $";
		sc.Input[IN_RISK].SetFloat(300); sc.Input[IN_RISK].SetFloatLimits(1, 100000000);

		sc.Input[IN_SESS_ON].Name = "02 Session levels";
		sc.Input[IN_SESS_ON].SetYesNo(1);
		sc.Input[IN_ASIA_START].Name = "02 Asia start (NY)";
		sc.Input[IN_ASIA_START].SetTime(((20) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_ASIA_END].Name = "02 Asia end (NY)";
		sc.Input[IN_ASIA_END].SetTime(((0) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_LDN_START].Name = "02 London start (NY)";
		sc.Input[IN_LDN_START].SetTime(((2) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_LDN_END].Name = "02 London end (NY)";
		sc.Input[IN_LDN_END].SetTime(((5) * 3600 + ( 0) * 60 + ( 0)));

		sc.Input[IN_VIEW].Name = "03 View";
		sc.Input[IN_VIEW].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_VIEW].SetCustomInputIndex(0);
		sc.Input[IN_SHOW_LEVELS].Name = "03 Levels";
		sc.Input[IN_SHOW_LEVELS].SetYesNo(1);
		sc.Input[IN_SHOW_PENDING].Name = "03 Setup in progress";
		sc.Input[IN_SHOW_PENDING].SetYesNo(1);
		sc.Input[IN_SHOW_PRICES].Name = "03 Prices";
		sc.Input[IN_SHOW_PRICES].SetYesNo(0);
		sc.Input[IN_SHOW_LABELS].Name = "03 Labels";
		sc.Input[IN_SHOW_LABELS].SetYesNo(1);
		sc.Input[IN_SHOW_SIZING].Name = "03 Sizing on entry label";
		sc.Input[IN_SHOW_SIZING].SetYesNo(0);
		sc.Input[IN_HIDE_LOSSES].Name = "03 Hide stopped out trades";
		sc.Input[IN_HIDE_LOSSES].SetYesNo(0);
		sc.Input[IN_LEVELS_PER_SIDE].Name = "03 Levels per side";
		sc.Input[IN_LEVELS_PER_SIDE].SetInt(3); sc.Input[IN_LEVELS_PER_SIDE].SetIntLimits(1, 10);
		sc.Input[IN_MAX_TRADES].Name = "03 Trades kept";
		sc.Input[IN_MAX_TRADES].SetInt(3); sc.Input[IN_MAX_TRADES].SetIntLimits(1, 20);
		sc.Input[IN_TEXT_SIZE].Name = "03 Text";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_SHOW_TABLE].Name = "03 Table";
		sc.Input[IN_SHOW_TABLE].SetYesNo(1);
		sc.Input[IN_TABLE_SPOT].Name = "03 Table position";
		sc.Input[IN_TABLE_SPOT].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_TABLE_SPOT].SetCustomInputIndex(0);

		sc.Input[IN_LONG_COL].Name = "04 Long";
		sc.Input[IN_LONG_COL].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_SHORT_COL].Name = "04 Short";
		sc.Input[IN_SHORT_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_SL_COL].Name = "04 SL / TP";
		sc.Input[IN_SL_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_LOSS_COL].Name = "04 Stopped out";
		sc.Input[IN_LOSS_COL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_LVL_COL].Name = "04 Prior day / week";
		sc.Input[IN_LVL_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_SWING_COL].Name = "04 Swings / sessions";
		sc.Input[IN_SWING_COL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_EQ_COL].Name = "04 EQ";
		sc.Input[IN_EQ_COL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_GUARD_COL].Name = "04 Protected level";
		sc.Input[IN_GUARD_COL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_DROP_COL].Name = "04 Dropped setup";
		sc.Input[IN_DROP_COL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_TBL_CUSTOM].Name = "04 Custom table colors";
		sc.Input[IN_TBL_CUSTOM].SetYesNo(0);
		sc.Input[IN_TBL_VAL_COL].Name = "04 Table values";
		sc.Input[IN_TBL_VAL_COL].SetColor(RGB(0xD1, 0xD4, 0xDC));
		sc.Input[IN_PEND_LONG].Name = "04 In progress long";
		sc.Input[IN_PEND_LONG].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_PEND_SHORT].Name = "04 In progress short";
		sc.Input[IN_PEND_SHORT].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_PANEL_COLOR].Name = "04 Table text color when not custom (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0xB2, 0xB5, 0xBE));

		sc.Input[IN_ALERTS].Name = "05 Entry alerts (Sierra only)";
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
	const int biasMode = (int)sc.Input[IN_BIAS].GetIndex();
	const int structTf = (std::min)(2, (std::max)(0, (int)sc.Input[IN_STRUCT_TF].GetIndex()));
	const int structN = sc.Input[IN_STRUCT_N].GetInt();
	const int keyTf = (std::min)(2, (std::max)(0, (int)sc.Input[IN_KEY_TF].GetIndex()));
	const int keyN = sc.Input[IN_KEY_N].GetInt();
	const bool use4h = sc.Input[IN_USE4H].GetYesNo() != 0;
	const int levelDays = sc.Input[IN_LEVEL_DAYS].GetInt();
	const double approachAtr = sc.Input[IN_APPROACH].GetFloat();
	const int wickPct = sc.Input[IN_WICK].GetInt();
	const int consBars = sc.Input[IN_CONS].GetInt();
	const double dispAtr = sc.Input[IN_DISP].GetFloat();
	const int brkBars = sc.Input[IN_BRK].GetInt();
	const int retestPct = sc.Input[IN_RETEST].GetInt();
	const int flipWin = sc.Input[IN_FLIP_WIN].GetInt();
	const double flipRatio = sc.Input[IN_FLIP_RATIO].GetFloat();
	const bool useVol = sc.Input[IN_USE_VOL].GetYesNo() != 0;
	const int seqBars = sc.Input[IN_SEQ_BARS].GetInt();
	const bool premGate = sc.Input[IN_PREM].GetYesNo() != 0;
	const bool gapGate = sc.Input[IN_GAP_GATE].GetYesNo() != 0;
	const int gapTf = (std::min)(2, (std::max)(0, (int)sc.Input[IN_GAP_TF].GetIndex()));
	const bool drawTarget = (int)sc.Input[IN_TARGET_MODE].GetIndex() == 1;
	const double targetR = sc.Input[IN_TARGET_R].GetFloat();
	const double minRR = sc.Input[IN_MIN_RR].GetFloat();
	const bool stopProtected = (int)sc.Input[IN_STOP_MODE].GetIndex() == 1;
	const int manageMode = (int)sc.Input[IN_MANAGE].GetIndex();   // 0 trail, 1 break even, 2 none
	const int trailN = sc.Input[IN_TRAIL_N].GetInt();
	const double riskPerTrade = sc.Input[IN_RISK].GetFloat();
	const bool sessOn = sc.Input[IN_SESS_ON].GetYesNo() != 0;
	const int asiaStart = sc.Input[IN_ASIA_START].GetTime();
	const int asiaEnd = sc.Input[IN_ASIA_END].GetTime();
	const int ldnStart = sc.Input[IN_LDN_START].GetTime();
	const int ldnEnd = sc.Input[IN_LDN_END].GetTime();
	const bool full = (int)sc.Input[IN_VIEW].GetIndex() == 1;
	const bool showLevels = sc.Input[IN_SHOW_LEVELS].GetYesNo() != 0;
	const bool showPending = sc.Input[IN_SHOW_PENDING].GetYesNo() != 0;
	const bool showPrices = sc.Input[IN_SHOW_PRICES].GetYesNo() != 0;
	const bool showLabels = sc.Input[IN_SHOW_LABELS].GetYesNo() != 0;
	const bool showSizing = sc.Input[IN_SHOW_SIZING].GetYesNo() != 0;
	const bool hideLosses = sc.Input[IN_HIDE_LOSSES].GetYesNo() != 0;
	const int levelsPerSide = sc.Input[IN_LEVELS_PER_SIDE].GetInt();
	const int maxTrades = sc.Input[IN_MAX_TRADES].GetInt();
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	const int fontSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	const bool showTable = sc.Input[IN_SHOW_TABLE].GetYesNo() != 0;
	const int tableSpot = (int)sc.Input[IN_TABLE_SPOT].GetIndex();
	const COLORREF longCol = sc.Input[IN_LONG_COL].GetColor();
	const COLORREF shortCol = sc.Input[IN_SHORT_COL].GetColor();
	const COLORREF slCol = sc.Input[IN_SL_COL].GetColor();
	const COLORREF lossCol = sc.Input[IN_LOSS_COL].GetColor();
	const COLORREF lvlCol = sc.Input[IN_LVL_COL].GetColor();
	const COLORREF swingCol = sc.Input[IN_SWING_COL].GetColor();
	const COLORREF eqCol = sc.Input[IN_EQ_COL].GetColor();
	const COLORREF guardCol = sc.Input[IN_GUARD_COL].GetColor();
	const COLORREF dropCol = sc.Input[IN_DROP_COL].GetColor();
	const bool tblCustom = sc.Input[IN_TBL_CUSTOM].GetYesNo() != 0;
	const COLORREF tblValCol = sc.Input[IN_TBL_VAL_COL].GetColor();
	const COLORREF pendLong = sc.Input[IN_PEND_LONG].GetColor();
	const COLORREF pendShort = sc.Input[IN_PEND_SHORT].GetColor();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	static const int STRUCT_SEC[] = { 3600, 14400, 86400 };
	static const int KEY_SEC[] = { 900, 3600, 14400 };
	const int chartSec = sc.SecondsPerBar;
	const int64_t barMs = (int64_t)(chartSec > 0 ? chartSec : 60) * 1000;
	const int64_t ageMs = levelDays * DAY_MS;
	const bool chartOk = chartSec >= 300 && chartSec < STRUCT_SEC[structTf] && chartSec <= KEY_SEC[keyTf];
	const bool use4 = use4h && keyTf != 2 && chartSec < 14400;
	const double pointValue = sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 0.0;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	const bool fullRecalc = sc.IsFullRecalculation || sc.UpdateStartIndex == 0;
	if (sc.UpdateStartIndex == 0)
		S.Reset(structTf == 2 ? 1 : 0, (int64_t)STRUCT_SEC[structTf] * 1000, (int64_t)KEY_SEC[keyTf] * 1000, (int64_t)KEY_SEC[gapTf] * 1000, structN, keyN);
	if ((int)S.cumBody.size() < sc.ArraySize)
	{
		S.cumBody.resize(sc.ArraySize, 0.0);
		S.cumVol.resize(sc.ArraySize, 0.0);
	}

	auto lowestOf = [&](SCFloatArrayRef a, int end, int n) -> double {
		if (end - n + 1 < 0) return NA_D;
		double v = a[end];
		for (int k = end - n + 1; k < end; ++k) if (a[k] < v) v = a[k];
		return v;
	};
	auto highestOf = [&](SCFloatArrayRef a, int end, int n) -> double {
		if (end - n + 1 < 0) return NA_D;
		double v = a[end];
		for (int k = end - n + 1; k < end; ++k) if (a[k] > v) v = a[k];
		return v;
	};
	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };

	// ---- closed-bar processing (Pine: if barstate.isconfirmed and chartOk) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const double V = sc.Volume[i];
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));
		const int64_t timeClose = time + barMs;
		const int tday = sc.GetTradingDayDate(sc.BaseDateTimeIn[i]);
		S.F.Bar(time, tday, H, L);
		const Feeds& F = S.F;

		// series computed on every bar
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
			S.runBody += std::fabs(C - O);
			S.runVol += V;
			S.cumBody[i] = S.runBody;
			S.cumVol[i] = S.runVol;
		}
		if (!chartOk)
			continue;

		const double atrV = S.atr;
		const int structBias = F.StructBias();
		const int bias = biasMode == 1 ? 1 : biasMode == 2 ? -1 : structBias;
		const double pdEq = (F.rHi + F.rLo) / 2;
		const double loBrk = lowestOf(sc.Low, i - 1, brkBars);
		const double hiBrk = highestOf(sc.High, i - 1, brkBars);
		double trailHi = NA_D, trailLo = NA_D;
		if (i >= 2 * trailN)
		{
			const int c = i - trailN;
			bool hi = true, lo = true;
			for (int k = c - trailN; k <= c + trailN; ++k)
			{
				if (k == c) continue;
				if (!(sc.High[c] > sc.High[k])) hi = false;
				if (!(sc.Low[c] < sc.Low[k])) lo = false;
			}
			if (hi) trailHi = sc.High[c];
			if (lo) trailLo = sc.Low[c];
		}
		const double minHighN = lowestOf(sc.High, i, consBars);
		const double maxLowN = highestOf(sc.Low, i, consBars);
		const double maxCloseN = highestOf(sc.Close, i, consBars);
		const double minCloseN = lowestOf(sc.Close, i, consBars);
		const int tod = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK).GetTimeInSeconds();
		const bool inAsia = InSess(tod, asiaStart, asiaEnd);
		const bool inLdn = InSess(tod, ldnStart, ldnEnd);

		auto addLevel = [&](const std::string& name, double p, int side, int kind, int64_t born) {
			LevelP lv = std::make_shared<Level>();
			lv->name = name; lv->p = p; lv->side = side; lv->kind = kind; lv->born = born;
			S.levels.push_back(lv);
		};
		auto noteDrop = [&](Seq s, const std::string& why) {
			s.why = why;
			s.endT = timeClose;
			if (why == "expired" && s.lv)
				s.lv->used = true;
			S.drops.push_back(s);
			if (S.drops.size() > 8)
				S.drops.pop_front();
		};
		auto finish = [&](const TradeP& t, const std::string& how, double exitPx) {
			t->state = 3;
			double pts = std::fabs(t->entry - t->stop0);
			double r = pts > 0 ? (exitPx - t->entry) * t->dir / pts : 0.0;
			t->result = how + " " + (r >= 0 ? "+" : "") + Hash2(r) + "R";
			// SL / TP tags are deleted (drawn only while state != 3)
			if (how == "SL")
			{
				if (hideLosses) t->bagCleaned = true;
				else t->lossColor = true;
			}
		};

		bool longEntry = false, shortEntry = false;
		std::string fillMsg;

		const bool newDay = !naT(F.rOpen) && (naT(S.lastDay) || F.rOpen != S.lastDay);
		if (newDay)
		{
			S.lastDay = F.rOpen;
			for (const LevelP& lv : S.levels)
				if (lv->state == 0 && (lv->name == "PDH" || lv->name == "PDL"))
				{
					lv->state = 2;
					lv->endT = F.rOpen;
				}
			if (!naD(F.rHi) && !naD(F.rLo))
			{
				addLevel("PDH", F.rHi, 1, 0, F.rOpen);
				addLevel("PDL", F.rLo, -1, 0, F.rOpen);
			}
		}
		const bool newWeek = !naT(F.wOpen) && (naT(S.lastWeek) || F.wOpen != S.lastWeek);
		if (newWeek)
		{
			S.lastWeek = F.wOpen;
			for (const LevelP& lv : S.levels)
				if (lv->state == 0 && (lv->name == "PWH" || lv->name == "PWL"))
				{
					lv->state = 2;
					lv->endT = F.wOpen;
				}
			if (!naD(F.wHi) && !naD(F.wLo))
			{
				addLevel("PWH", F.wHi, 1, 0, F.wOpen);
				addLevel("PWL", F.wLo, -1, 0, F.wOpen);
			}
		}

		for (int q = 0; q < 2; ++q)
		{
			Sess& s = S.sessions[q];
			bool flag = q == 0 ? inAsia : inLdn;
			if (flag)
			{
				if (!s.on)
				{
					s.on = true;
					s.hi = H;
					s.lo = L;
					s.born = time;
				}
				else
				{
					s.hi = (std::max)(s.hi, H);
					s.lo = (std::min)(s.lo, L);
				}
			}
			else if (s.on)
			{
				s.on = false;
				if (sessOn)
				{
					addLevel(s.name + ".H", s.hi, 1, 1, s.born);
					addLevel(s.name + ".L", s.lo, -1, 1, s.born);
				}
			}
		}

		if (!naD(F.kPh) && (naT(S.lastKPh) || F.kPt != S.lastKPh))
		{
			S.lastKPh = F.kPt;
			if (!naT(F.kPt) && time - F.kPt <= ageMs)
				addLevel(std::string(KeyName(keyTf)) + " H", F.kPh, 1, 2, F.kPt);
		}
		if (!naD(F.kPl) && (naT(S.lastKPl) || F.kPt != S.lastKPl))
		{
			S.lastKPl = F.kPt;
			if (!naT(F.kPt) && time - F.kPt <= ageMs)
				addLevel(std::string(KeyName(keyTf)) + " L", F.kPl, -1, 2, F.kPt);
		}
		if (use4)
		{
			if (!naD(F.fPh) && (naT(S.lastFPh) || F.fPt != S.lastFPh))
			{
				S.lastFPh = F.fPt;
				if (!naT(F.fPt) && time - F.fPt <= ageMs)
					addLevel("4H H", F.fPh, 1, 2, F.fPt);
			}
			if (!naD(F.fPl) && (naT(S.lastFPl) || F.fPt != S.lastFPl))
			{
				S.lastFPl = F.fPt;
				if (!naT(F.fPt) && time - F.fPt <= ageMs)
					addLevel("4H L", F.fPl, -1, 2, F.fPt);
			}
		}
		while (S.levels.size() > 150)
			S.levels.pop_front();

		if (F.gNew && F.gDir != 0 && !naD(F.gTop) && !naD(F.gBot))
		{
			S.gaps.push_back(Gap{ F.gDir, F.gTop, F.gBot });
			if (S.gaps.size() > 60)
				S.gaps.pop_front();
		}
		for (int g = (int)S.gaps.size() - 1; g >= 0; --g)
		{
			const Gap& gp = S.gaps[g];
			bool dies = gp.dir == 1 ? C < gp.bot : C > gp.top;
			if (dies)
				S.gaps.erase(S.gaps.begin() + g);
		}

		for (const TradeP& t : S.trades)
		{
			if (t->state == 2 && time >= t->t0 && i > t->bar0)
			{
				bool stopTouched = t->dir == 1 ? L <= t->stop : H >= t->stop;
				bool tpTouched = t->dir == 1 ? H >= t->tp : L <= t->tp;
				if (stopTouched)
					finish(t, t->stop == t->stop0 ? "SL" : t->stop == t->entry ? "BE" : "TRAIL", t->stop);
				else if (tpTouched)
					finish(t, "TP", t->tp);
				else
				{
					if (!t->armed && (t->dir == 1 ? C > t->intLvl : C < t->intLvl))
					{
						t->armed = true;
						if (manageMode == 1)
							t->stop = t->entry;
					}
					if (t->armed && manageMode == 0)
					{
						if (t->dir == -1 && !naD(trailHi) && i - trailN > t->bar0 && trailHi < t->stop && trailHi > C)
							t->stop = trailHi;
						if (t->dir == 1 && !naD(trailLo) && i - trailN > t->bar0 && trailLo > t->stop && trailLo < C)
							t->stop = trailLo;
					}
				}
			}
		}

		if (S.hasSeq && S.seq.dir != bias)
		{
			noteDrop(S.seq, "bias changed");
			S.hasSeq = false;
		}

		if (!S.hasSeq && bias != 0)
		{
			int u = -bias;
			LevelP pick;
			double pd = NA_D;
			for (const LevelP& lv : S.levels)
			{
				if (lv->state == 0 && !lv->used && lv->side == u && u * (lv->p - C) > 0)
				{
					double ext = u == 1 ? H : L;
					bool nearLv = u * (ext - lv->p) >= -approachAtr * atrV;
					bool held = u * (C - lv->p) < 0;
					if (nearLv && held)
					{
						double rng = H - L;
						double wk = u == 1 ? H - (std::max)(O, C) : (std::min)(O, C) - L;
						bool wickRej = rng > 0 && wk / rng * 100 >= wickPct;
						bool cons = u == 1 ? (minHighN >= lv->p - approachAtr * atrV && maxCloseN < lv->p) : (maxLowN <= lv->p + approachAtr * atrV && minCloseN > lv->p);
						if (wickRej || cons)
						{
							double dd = std::fabs(lv->p - C);
							if (naD(pd) || dd < pd)
							{
								pd = dd;
								pick = lv;
							}
						}
					}
				}
			}
			if (pick)
			{
				S.seq = Seq();
				S.seq.dir = bias;
				S.seq.lv = pick;
				S.seq.rej = u == 1 ? H : L;
				S.seq.rejT = time;
				S.seq.rejBar = i;
				S.hasSeq = true;
			}
		}

		if (S.hasSeq)
		{
			Seq& seq = S.seq;
			int u = -seq.dir;
			double ext = u == 1 ? H : L;
			double aw = u == 1 ? L : H;
			bool isNew = seq.rejBar == i;
			std::string why;
			if (u * (C - seq.lv->p) > 0)
				why = "level retaken";
			else if (i - seq.rejBar > seqBars)
				why = "expired";
			else if (!isNew && u * (C - seq.rej) > 0)
				why = "high retaken";
			if (!why.empty())
			{
				noteDrop(seq, why);
				S.hasSeq = false;
			}
			else
			{
				if (!isNew && u * (ext - seq.rej) > 0)
					seq.rej = ext;
				if (seq.stage == 1)
				{
					bool candle = seq.dir == -1 ? C < O : C > O;
					bool brk = seq.dir == -1 ? C < loBrk : C > hiBrk;
					if (candle && brk && std::fabs(C - O) >= dispAtr * atrV)
					{
						seq.stage = 2;
						seq.dispBar = i;
						seq.leg = aw;
						seq.legBar = i;
					}
				}
				if (seq.stage >= 2 && i > seq.dispBar)
				{
					if (u * (aw - seq.leg) < 0)
					{
						seq.leg = aw;
						seq.legBar = i;
					}
					bool deep = u * (ext - seq.leg) >= retestPct / 100.0 * u * (seq.rej - seq.leg);
					if (deep && u * (seq.rej - seq.leg) >= dispAtr * atrV)
					{
						seq.stage = 3;
						seq.retBar = i;
					}
					else if (seq.stage == 3 && i - seq.retBar > flipWin)
						seq.stage = 2;
				}
				if (seq.stage == 3)
				{
					double body = std::fabs(C - O);
					bool candle = seq.dir == -1 ? C < O : C > O;
					bool brk = seq.dir == -1 ? C < loBrk : C > hiBrk;
					double sumB = 0.0, sumV = 0.0;
					int cnt = 0;
					int span = (std::min)(i - seq.legBar - 1, 50);
					if (span > 0)
					{
						// Pine cumBody[1] - cumBody[span + 1] (na before the first bar)
						bool okIdx = i - span - 1 >= 0;
						sumB = okIdx ? S.cumBody[i - 1] - S.cumBody[i - span - 1] : NA_D;
						sumV = okIdx ? S.cumVol[i - 1] - S.cumVol[i - span - 1] : NA_D;
						cnt = span;
					}
					bool bodyOk = cnt == 0 || body >= flipRatio * sumB / cnt;
					bool volOk = !useVol || cnt == 0 || V >= sumV / cnt;
					bool held2 = u * (C - seq.lv->p) < 0 && u * (C - seq.rej) <= 0;
					if (candle && brk && bodyOk && volOk && held2 && body >= dispAtr * atrV)
					{
						double entry = C;
						double guardPx = u == 1 ? (std::max)(seq.lv->p, seq.rej) : (std::min)(seq.lv->p, seq.rej);
						double stopPx = stopProtected ? guardPx : u == 1 ? (std::max)(seq.rej, H) : (std::min)(seq.rej, L);
						double rsk = std::fabs(entry - stopPx);
						bool premOk = !premGate || naD(pdEq) || (seq.dir == -1 ? entry > pdEq : entry < pdEq);
						// Pine findDraw()
						double dTp = NA_D;
						std::string dNm;
						for (const LevelP& lv : S.levels)
						{
							if (lv->state == 0 && lv->side == seq.dir && (lv->p - entry) * seq.dir >= minRR * rsk)
							{
								if (naD(dTp) || (lv->p - dTp) * seq.dir < 0)
								{
									dTp = lv->p;
									dNm = lv->name;
								}
							}
						}
						double tp = drawTarget ? dTp : entry + seq.dir * targetR * rsk;
						std::string dn = drawTarget ? dNm : Hash2(targetR) + "R";
						auto gapBlocked = [&](int dir, double e, double t2) {
							bool hit = false;
							for (const Gap& gp : S.gaps)
								if (gp.dir == -dir && gp.top > (std::min)(e, t2) && gp.bot < (std::max)(e, t2))
									hit = true;
							return hit;
						};
						std::string blk;
						if (rsk <= 0)
							blk = "no stop distance";
						else if (!premOk)
							blk = seq.dir == -1 ? "discount, not a short" : "premium, not a long";
						else if (drawTarget && naD(tp))
							blk = "no draw ahead";
						else if (gapGate && gapBlocked(seq.dir, entry, naD(dTp) ? tp : dTp))
							blk = "gap in the way";
						if (blk.empty())
						{
							seq.lv->used = true;
							// Pine openTrade()
							TradeP t = std::make_shared<Trade>();
							t->dir = seq.dir;
							t->entry = entry;
							t->stop = stopPx;
							t->stop0 = stopPx;
							t->tp = tp;
							t->intLvl = seq.leg;
							t->t0 = timeClose;
							t->bar0 = i;
							double pts = std::fabs(entry - stopPx);
							t->qty = pts > 0 && pointValue > 0 ? (int)std::floor(riskPerTrade / (pts * pointValue)) : 0;
							t->riskUsd = t->qty * pts * pointValue;
							t->drawName = dn;
							S.trades.push_back(t);
							S.last = t;
							S.blocked = "-";
							// Pine pruneTrades()
							if (hideLosses && !S.trades.empty())
							{
								for (int k = (int)S.trades.size() - 1; k >= 0; --k)
								{
									const TradeP& h = S.trades[k];
									if (h->state == 3 && h->result.compare(0, 2, "SL") == 0)
										S.trades.erase(S.trades.begin() + k);
								}
							}
							if ((int)S.trades.size() > maxTrades)
							{
								for (int k = 0; k < (int)S.trades.size(); ++k)
								{
									if (S.trades[k]->state == 3)
									{
										S.trades.erase(S.trades.begin() + k);
										break;
									}
								}
							}
							longEntry = seq.dir == 1;
							shortEntry = seq.dir == -1;
							fillMsg = std::string("HTC Model+ ") + (seq.dir == 1 ? "long " : "short ") + sc.Symbol.GetChars() + " @ " + price(t->entry) + " SL " + price(t->stop0) + " TP " + price(t->tp);
							S.hasSeq = false;
						}
						else
							S.blocked = blk;
					}
				}
			}
		}

		for (const LevelP& lv : S.levels)
		{
			if (lv->state == 0)
			{
				bool crossed = lv->side == 1 ? H > lv->p : L < lv->p;
				if (crossed)
				{
					lv->state = 1;
					lv->endT = timeClose;
				}
				else if (lv->kind != 0 && time - lv->born > ageMs)
				{
					lv->state = 2;
					lv->endT = timeClose;
				}
			}
		}

		if (alertsOn && !fullRecalc && i == lastClosed && !fillMsg.empty())
			sc.SetAlert(longEntry ? 1 : shortEntry ? 2 : 3, i, SCString(fillMsg.c_str()));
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
		r_UsedLines = r_UsedLabels = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	// ---- values of the forming bar (Pine barstate.islast) ----
	// The HTF feeds are advanced on a copy so the last bar sees the values Pine
	// would give it without committing state.
	const int64_t lastTime = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
	const int64_t nowClose = lastTime + barMs;
	Feeds LF = S.F;
	if (last > S.lastDone)
		LF.Bar(lastTime, sc.GetTradingDayDate(sc.BaseDateTimeIn[last]), sc.High[last], sc.Low[last]);
	const int lastBias = biasMode == 1 ? 1 : biasMode == 2 ? -1 : LF.StructBias();
	const double lastPdEq = (LF.rHi + LF.rLo) / 2;
	const int64_t lastROpen = LF.rOpen;
	const double close = sc.Close[last];
	const double gapPx = last >= 299 ? (highestOf(sc.High, last, 300) - lowestOf(sc.Low, last, 300)) / 40 : NA_D;

	auto pr = [&](double p) -> std::string { return showPrices ? " " + price(p) : std::string(); };
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	auto rightTag = [&](int64_t x, double y, const std::string& s, COLORREF c) {
		if (showLabels && !s.empty()) labels.push_back(DLabel{ x, y, s, c });
	};

	// trades (Pine drawTrade objects, kept and edited by finish())
	for (const TradeP& tp : S.trades)
	{
		const Trade& t = *tp;
		if (t.bagCleaned)
			continue;
		COLORREF c = t.dir == 1 ? longCol : shortCol;
		COLORREF ec = t.lossColor ? lossCol : c;
		int64_t x2 = t.t0 + 12 * barMs;
		lines.push_back(DLine{ t.t0, x2, t.entry, ec, 0, 2 });
		rightTag(x2, t.entry, std::string(t.dir == 1 ? "HTC+" : "HTC-") + (showSizing ? " " + std::to_string(t.qty) + " contracts = $" + Thousands(t.riskUsd) : std::string()), ec);
		lines.push_back(DLine{ t.t0, x2, t.stop0, slCol, 2, 1 });
		if (t.state != 3)
			rightTag(x2, t.stop0, "SL" + pr(t.stop0), slCol);
		lines.push_back(DLine{ t.t0, x2, t.tp, slCol, 2, 1 });
		if (t.state != 3)
			rightTag(x2, t.tp, "TP " + t.drawName + pr(t.tp), slCol);
	}

	// levels (Pine drawLevels; not gated by chartOk in Pine either)
	if (showLevels)
	{
		std::vector<double> used;
		if (!naD(lastPdEq) && !naT(lastROpen))
		{
			lines.push_back(DLine{ lastROpen, nowClose, lastPdEq, eqCol, 1, 1 });
			rightTag(nowClose, lastPdEq, "EQ" + pr(lastPdEq), eqCol);
			used.push_back(lastPdEq);
		}
		std::vector<char> pick(S.levels.size(), 0);
		if (full)
		{
			const int sides[2] = { 1, -1 };
			for (int s : sides)
			{
				for (int k = 1; k <= levelsPerSide; ++k)
				{
					int best = -1;
					double bd = NA_D;
					for (int q = 0; q < (int)S.levels.size(); ++q)
					{
						const Level& lv = *S.levels[q];
						if (lv.state == 0 && lv.kind != 0 && lv.side == s && !pick[q])
						{
							double d = std::fabs(lv.p - close);
							if (naD(bd) || d < bd) { bd = d; best = q; }
						}
					}
					if (best >= 0)
						pick[best] = 1;
				}
			}
		}
		for (int q = 0; q < (int)S.levels.size(); ++q)
		{
			const Level& lv = *S.levels[q];
			if (lv.state == 0 && (lv.kind == 0 || pick[q]))
			{
				COLORREF c = lv.kind == 0 ? lvlCol : swingCol;
				lines.push_back(DLine{ lv.born, nowClose, lv.p, c, lv.kind == 0 ? 0 : 2, 1 });
				bool crowded = false;
				for (double u : used)
					if (std::fabs(u - lv.p) < gapPx)
						crowded = true;
				if (!crowded)
				{
					used.push_back(lv.p);
					rightTag(nowClose, lv.p, lv.name + pr(lv.p), c);
				}
			}
		}
	}
	// sequence in progress and dropped setups (Pine drawSeq)
	{
		if (showPending && S.hasSeq)
		{
			const Seq& q = S.seq;
			COLORREF c = q.dir == 1 ? pendLong : pendShort;   // Pine 30% alpha: no alpha in Sierra
			const char* stageName = q.stage == 1 ? "reaction" : q.stage == 2 ? "displacement" : "retest";
			lines.push_back(DLine{ q.lv->born, nowClose, q.lv->p, guardCol, 2, 1 });
			lines.push_back(DLine{ q.rejT, nowClose, q.rej, c, 1, 1 });
			rightTag(nowClose, q.rej, "HTC " + std::to_string(q.stage) + "/3 " + stageName + pr(q.rej), c);
		}
		if (full)
			for (const Seq& d : S.drops)
				rightTag(d.endT, d.rej, "\xC3\x97 " + d.why, dropCol);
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
		t.BeginValue = l.y;
		t.EndValue = l.y;
		t.Color = l.c;
		t.LineWidth = l.w;
		t.LineStyle = (SubgraphLineStyles)(l.st == 0 ? LINESTYLE_SOLID : l.st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
		++usedLines;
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
		t.TextAlignment = DT_LEFT | DT_VCENTER;   // Pine label.style_label_left
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (showTable)
	{
		const std::string DOT = " \xC2\xB7 ";
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 9) key += ' ';
			return key + v + "\n";
		};
		std::string biasText = chartOk ? std::string(BiasWord(lastBias)) + (lastBias == 0 ? DOT + "no trade" : std::string()) + DOT + StructName(structTf)
		                               : std::string("chart must be 5m or higher and below ") + StructName(structTf);
		std::string zoneText = naD(lastPdEq) ? std::string("-") : std::string(close > lastPdEq ? "premium" : "discount") + DOT + "EQ " + price(lastPdEq);
		std::string drawText = "-";
		double dBest = NA_D;
		if (lastBias != 0)
		{
			for (const LevelP& lv : S.levels)
			{
				if (lv->state == 0 && lv->side == lastBias && (lv->p - close) * lastBias > 0)
				{
					double dd2 = (lv->p - close) * lastBias;
					if (naD(dBest) || dd2 < dBest)
					{
						dBest = dd2;
						drawText = lv->name + " " + price(lv->p);
					}
				}
			}
		}
		std::string setupText = "waiting for a reaction";
		if (S.hasSeq)
		{
			const char* nm = S.seq.stage == 1 ? "reaction" : S.seq.stage == 2 ? "displacement" : "retest";
			setupText = "stage " + std::to_string(S.seq.stage) + "/3 " + nm + DOT + S.seq.lv->name + " " + price(S.seq.lv->p);
		}
		for (const TradeP& t : S.trades)
			if (t->state == 2)
				setupText = std::string(t->dir == 1 ? "HTC+" : "HTC-") + " in at " + price(t->entry) + DOT + "SL " + price(t->stop) + DOT + "TP " + price(t->tp);
		std::string lastText = "-";
		if (S.last)
			lastText = std::string(S.last->dir == 1 ? "HTC+" : "HTC-") + " " + (!S.last->result.empty() ? S.last->result : std::string("open"));

		std::string txt = "HTC+\n";
		txt += row("Bias", biasText);
		txt += row("Zone", zoneText);
		txt += row("Draw", drawText);
		txt += row("Setup", setupText);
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
		const bool right = tableSpot == 0 || tableSpot == 1;
		const bool top = tableSpot == 0 || tableSpot == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = tblCustom ? tblValCol : panelColor;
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
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedPanel = usedPanel;
}
