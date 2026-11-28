#include "sierrachart.h"
SCDLLName("True FVG+ z1.1")

/*
  True FVG+  -  Sierra Chart ACSIL port, version z1.1

  Original: "True FVG+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/true-fvg-plus/true-fvg-plus.pine in this repository.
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
                       - On charts that use Sierra's evening session, the
                         session boundaries now start at the evening session
                         start, where Sierra begins the trading day. Charts
                         without an evening session are unchanged.

  How the port maps the Pine script
    - Everything inside Pine's `if barstate.isconfirmed` runs once per closed
      bar, in order, on a persistent state (profiles, live / ended gaps,
      stats). The `barstate.islast` drawing pass is rebuilt on every update.
    - Profiles (Pine Acc with map<int, float>) are hash maps keyed by row; the
      day / week / month roll swaps the current profile into the prior one,
      like the Pine reference assignment.
    - Aligned HTF mode: HTF candles (15m/30m/1H/4H from the session start,
      D = trading day, W = Monday week, M = calendar month of the trading day)
      are built from the chart's bars; the [1] / [3] values and the HTF ATR(14)
      change on the first chart bar of a new HTF candle, as with lookahead_on.

  Differences from the Pine version
    - "Build profile from 1m bars": Sierra cannot request 1 minute bars from a
      study on another timeframe. When on (and the chart is above 1 minute) the
      port uses Sierra's volume-at-price data of each chart bar instead (each
      traded price's volume goes into its row), and falls back to spreading the
      chart bar's volume over its range where that data is missing, as Pine
      falls back where 1m history ends. The panel says "VAP data" in place of
      "1m bars". sc.MaintainVolumeAtPriceData is enabled for this reason.
    - HTF data and the HTF ATR start with the chart's first (possibly partial)
      HTF candle; TradingView has the full HTF history.
    - Week / month boundaries use Sierra's trading-day date (chart session).
    - Tooltips are not available in Sierra; the gap and panel tooltips are not
      drawn.
    - Lines and text cannot be transparent: CE lines and tags of faded gaps are
      drawn at full colour; the profile row colour default is the Pine colour
      (black at 90% transparency) blended over a white background. Box fills
      keep their transparency.
    - The panel (Pine table) is one fixed-position monospace text drawing; its
      text colour is an input (Pine used the chart foreground colour) and the
      cell backgrounds are not drawn.
    - Alerts: each alertcondition is a Sierra alert fired when the bar closes,
      only on live updates.
    - The invisible zero-width watermark characters are not drawn.
*/

#include <deque>
#include <vector>
#include <string>
#include <unordered_map>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <climits>
#include <algorithm>
#include <limits>

namespace tfvg_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

inline int64_t UtcMs(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime FromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}
inline int64_t FloorDiv(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) --q; return q; }

struct Acc
{
	std::unordered_map<int, double> v;
	bool has = false;     // lo / hi set (Pine: not na(lo))
	int lo = 0, hi = 0;
	double tot = 0.0;
	int n = 0;
	int64_t startT = NA_T;
	double Get(int k) const { auto it = v.find(k); return it == v.end() ? 0.0 : it->second; }
};

struct Gap
{
	int dir = 0;
	double top = 0, bot = 0;
	int64_t t = 0, madeT = 0;
	double atr = NA_D;
	bool meas = false;
	int why = 0;
	bool ok = false;
	double rLoc = NA_D, rGlo = NA_D;
	int state = 0;
	int64_t endT = NA_T;
	bool touched = false;
	int outcome = 0;
	bool counted = false;
};

struct Candle { double h, l, c; int64_t t; };

struct Htf
{
	bool have = false;
	int64_t key = INT64_MIN;
	int64_t t = 0;
	double o = 0, h = 0, l = 0, c = 0;
	std::deque<Candle> closed;           // last closed HTF candles (newest at back)
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trCount = 0;   // HTF ta.atr(14)
	// values Pine gets from request.security(..., f_htf(), lookahead_on)
	int64_t hT = NA_T, hT3 = NA_T;
	double hH1 = NA_D, hL1 = NA_D, hC1 = NA_D, hH3 = NA_D, hL3 = NA_D, hAtr = NA_D;
};

struct State
{
	int lastDone = -1;
	double binSz = NA_D;
	Acc aD, aPD, aW, aPW, aM, aPM;
	std::deque<Gap> live, ended;
	int st[6] = { 0, 0, 0, 0, 0, 0 };
	// chart ta.atr(14)
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trCount = 0;
	// day / week / month of the trading day
	int prevDay = INT_MIN, prevWeek = INT_MIN, prevMonth = INT_MIN;
	Htf htf;
	void Reset() { *this = State(); }
};

struct Inputs
{
	int minTk; int end; int age;
	bool useLtf; int val; double valley, global, side; int binTicks;
	double react;
	bool htfMode;
	int pKind; bool two;
	double ageMs;
	int htfKind;     // 0 intraday minutes, 1 D, 2 W, 3 M
	int htfMin;
	std::string tfName;
	bool ltfOn;
};

inline double Tr(double h, double l, double pc) { return naD(pc) ? h - l : (std::max)(h - l, (std::max)(std::fabs(h - pc), std::fabs(l - pc))); }

// Pine ta.atr(14): RMA of true range seeded with the SMA of the first 14
inline void AtrStep(double tr, double& atr, double& sum, int& cnt)
{
	if (naD(atr))
	{
		sum += tr; cnt += 1;
		if (cnt == 14) atr = sum / 14.0;
	}
	else
		atr = (atr * 13.0 + tr) / 14.0;
}

static void Spread(Acc& a, double lo, double hi, double vv, double binSz)
{
	if (naD(lo) || naD(hi)) return;
	const int r0 = (int)std::floor(lo / binSz + 0.000001);
	const int r1 = (int)std::floor(hi / binSz + 0.000001);
	if (!a.has) { a.lo = r0; a.hi = r1; a.has = true; }
	else { a.lo = (std::min)(a.lo, r0); a.hi = (std::max)(a.hi, r1); }
	if (vv > 0)
	{
		const int cnt = r1 - r0 + 1;
		const int stp = (std::max)(1, (int)std::ceil(cnt / 300.0));
		const double share = vv * stp / cnt;
		for (int r = r0; r <= r1; r += stp)
			a.v[r] += share;
		a.tot += vv;
	}
}

static double Bv(const Acc& a1, const Acc& a2, bool two, int k) { return a1.Get(k) + (two ? a2.Get(k) : 0.0); }

static double RangeVol(const Acc& a1, const Acc& a2, bool two, double p0, double p1, double binSz)
{
	double s = 0.0;
	const int k0 = (int)std::floor(p0 / binSz);
	const int k1 = (int)std::floor(p1 / binSz);
	for (int k = k0; k <= k1; ++k)
	{
		const double ov = (std::min)((k + 1) * binSz, p1) - (std::max)(k * binSz, p0);
		if (ov > 0) s += Bv(a1, a2, two, k) * ov / binSz;
	}
	return s;
}

static double Peak(const Acc& a1, const Acc& a2, bool two, int k0, int k1, double binSz)
{
	double best = 0.0;
	for (int k = k0 + 1; k <= k1 - 1; ++k)
		best = (std::max)(best, (Bv(a1, a2, two, k - 1) + Bv(a1, a2, two, k) + Bv(a1, a2, two, k + 1)) / 3.0);
	return best / binSz;
}

static void Measure(Gap& g, const Acc& a1, const Acc& a2, const Inputs& in, double binSz)
{
	const bool two = in.two;
	const double h = g.top - g.bot;
	const double tot = a1.tot + (two ? a2.tot : 0.0);
	const int n = a1.n + (two ? a2.n : 0);
	bool hasLo; int lo, hi;
	if (two && a2.has) { hasLo = true; lo = a1.has ? (std::min)(a1.lo, a2.lo) : a2.lo; hi = a1.has ? (std::max)(a1.hi, a2.hi) : a2.hi; }
	else { hasLo = a1.has; lo = a1.lo; hi = a1.hi; }
	g.why = h < binSz ? 1 : (n < 10 || tot <= 0 || !hasLo) ? 2 : 0;
	if (g.why == 0)
	{
		const double gapD = RangeVol(a1, a2, two, g.bot, g.top, binSz) / h;
		const int nS = (std::max)(3, (int)std::ceil(in.side * h / binSz));
		const int kA0 = (int)std::floor(g.top / binSz) + 1;
		const int kB1 = (int)std::floor(g.bot / binSz) - 1;
		const double pA = Peak(a1, a2, two, kA0, kA0 + nS - 1, binSz);
		const double pB = Peak(a1, a2, two, kB1 - nS + 1, kB1, binSz);
		const double side = (std::min)(pA, pB);
		const double avgD = tot / ((hi - lo + 1) * binSz);
		g.rLoc = side > 0 ? gapD / side : NA_D;
		g.rGlo = avgD > 0 ? gapD / avgD : NA_D;
		const bool okL = !naD(g.rLoc) && g.rLoc <= in.valley;
		const bool okG = !naD(g.rGlo) && g.rGlo <= in.global;
		g.meas = true;
		g.ok = in.val == 1 ? okL : in.val == 2 ? okG : (okL && okG);
	}
}

static void Count(State& S, Gap& g)
{
	if (g.meas && !g.counted && g.outcome != 0)
	{
		g.counted = true;
		const int b = g.ok ? 2 : 4;
		S.st[b] += 1;
		if (g.outcome == 1) S.st[b + 1] += 1;
	}
}

struct Events { bool bull = false, bear = false, touch = false; };

static bool LtfOk(SCStudyInterfaceRef sc, const Inputs& in, int i)
{
	return in.ltfOn && sc.VolumeAtPriceForBars != nullptr && sc.VolumeAtPriceForBars->GetSizeAtBarIndex((unsigned int)i) > 0;
}

static void AddBar(SCStudyInterfaceRef sc, Acc& a, int i, int64_t time, bool ltfOk, double binSz)
{
	a.n += 1;
	if (a.startT == NA_T) a.startT = time;
	if (ltfOk)
	{
		const int cnt = (int)sc.VolumeAtPriceForBars->GetSizeAtBarIndex((unsigned int)i);
		for (int j = 0; j < cnt; ++j)
		{
			s_VolumeAtPriceV2* p = nullptr;
			if (!sc.VolumeAtPriceForBars->GetVAPElementAtIndex((unsigned int)i, j, &p) || p == nullptr)
				break;
			const double px = p->PriceInTicks * sc.TickSize;
			Spread(a, px, px, (double)p->Volume, binSz);
		}
	}
	else
		Spread(a, sc.Low[i], sc.High[i], (double)sc.Volume[i], binSz);
}

static void ProcessBar(SCStudyInterfaceRef sc, State& S, const Inputs& in, int i, Events& ev)
{
	const double H = sc.High[i], L = sc.Low[i], C = sc.Close[i], O = sc.Open[i];
	const SCDateTime dt = sc.BaseDateTimeIn[i];
	const int64_t time = UtcMs(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));

	if (naD(S.binSz))
		S.binSz = in.binTicks > 0 ? in.binTicks * sc.TickSize : (std::max)((double)sc.TickSize, std::floor(C * 0.00005 / sc.TickSize + 0.5) * sc.TickSize);
	const double binSz = S.binSz;

	// chart ATR(14)
	AtrStep(Tr(H, L, S.prevClose), S.atr, S.trSum, S.trCount);
	S.prevClose = C;
	const double atrV = S.atr;

	// trading day / week / month
	const int day = sc.GetTradingDayDate(dt);
	const SCDateTime dayDT((double)day);
	const int week = day - ((dayDT.GetDayOfWeek() + 6) % 7);
	const int month = dayDT.GetYear() * 12 + dayDT.GetMonth();
	const bool newDay = i == 0 || day != S.prevDay;
	const bool newWk = S.prevWeek != INT_MIN && week != S.prevWeek;
	const bool newMo = S.prevMonth != INT_MIN && month != S.prevMonth;
	S.prevDay = day; S.prevWeek = week; S.prevMonth = month;

	// aligned HTF (request.security with lookahead_on, values from closed HTF candles)
	bool hNew = false;
	if (in.htfMode)
	{
		Htf& X = S.htf;
		int64_t key;
		if (in.htfKind == 0)
		{
			double start = (double)day + (sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1) / 86400.0;
			if ((sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1) > sc.EndTime1) start -= 1.0;
			const int64_t secs = (int64_t)std::llround((dt.GetAsDouble() - start) * 86400.0);
			const int64_t per = (int64_t)in.htfMin * 60;
			const int64_t k = FloorDiv(secs, per);
			key = time - (secs - k * per) * 1000;
		}
		else
			key = in.htfKind == 1 ? day : in.htfKind == 2 ? week : month;
		if (X.have && key != X.key)
		{
			X.closed.push_back(Candle{ X.h, X.l, X.c, X.t });
			while (X.closed.size() > 4) X.closed.pop_front();
			AtrStep(Tr(X.h, X.l, X.prevClose), X.atr, X.trSum, X.trCount);
			X.prevClose = X.c;
			const int n = (int)X.closed.size();
			X.hT = X.closed[n - 1].t; X.hH1 = X.closed[n - 1].h; X.hL1 = X.closed[n - 1].l; X.hC1 = X.closed[n - 1].c;
			if (n >= 3) { X.hH3 = X.closed[n - 3].h; X.hL3 = X.closed[n - 3].l; X.hT3 = X.closed[n - 3].t; }
			X.hAtr = X.atr;
			hNew = true;
			X.have = false;
		}
		if (!X.have)
		{
			X.have = true; X.key = key;
			X.t = in.htfKind == 0 ? key : time;
			X.o = O; X.h = H; X.l = L; X.c = C;
		}
		else
		{
			if (H > X.h) X.h = H;
			if (L < X.l) X.l = L;
			X.c = C;
		}
	}

	// ---- Pine: if barstate.isconfirmed ----
	if (in.pKind <= 1 && newDay && S.aD.n > 0) { S.aPD = std::move(S.aD); S.aD = Acc(); }
	if (in.pKind == 2 && newWk && S.aW.n > 0) { S.aPW = std::move(S.aW); S.aW = Acc(); }
	if (in.pKind == 3 && newMo && S.aM.n > 0) { S.aPM = std::move(S.aM); S.aM = Acc(); }
	Acc& a1 = in.pKind == 3 ? S.aM : in.pKind == 2 ? S.aW : S.aD;
	Acc& a2 = in.pKind == 3 ? S.aPM : in.pKind == 2 ? S.aPW : S.aPD;
	AddBar(sc, a1, i, time, LtfOk(sc, in, i), binSz);

	if (!S.live.empty())
	{
		for (int k = (int)S.live.size() - 1; k >= 0; --k)
		{
			Gap& g = S.live[k];
			const int d = g.dir;
			const double mid = (g.top + g.bot) / 2;
			const bool touchNow = d == 1 ? L <= g.top : H >= g.bot;
			if (!g.touched && touchNow)
			{
				g.touched = true;
				if (g.ok) ev.touch = true;
			}
			else if (g.touched && g.outcome == 0 && (d == 1 ? H >= g.top + in.react * g.atr : L <= g.bot - in.react * g.atr))
			{
				g.outcome = 1;
				Count(S, g);
			}
			const double cx = in.htfMode ? S.htf.hC1 : C;
			const bool closeChk = !in.htfMode || hNew;
			const bool mit = in.end == 1 ? (d == 1 ? L < g.bot : H > g.top) : closeChk && (in.end == 0 ? (d == 1 ? cx < g.bot : cx > g.top) : (d == 1 ? cx < mid : cx > mid));
			const bool old = (double)(time - g.madeT) > in.ageMs;
			if (mit || old)
			{
				g.state = mit ? 1 : 2;
				g.endT = time;
				if (mit && g.outcome == 0)
				{
					g.touched = true;
					g.outcome = -1;
					Count(S, g);
				}
				const Gap copy = g;
				S.live.erase(S.live.begin() + k);
				if (copy.ok) S.ended.push_back(copy);
			}
		}
		while (S.ended.size() > 250) S.ended.pop_front();
	}

	const double minG = in.minTk * sc.TickSize;
	const double hi2 = i >= 2 ? (double)sc.High[i - 2] : NA_D;
	const double lo2 = i >= 2 ? (double)sc.Low[i - 2] : NA_D;
	const double cH1 = in.htfMode ? S.htf.hH1 : H;
	const double cL1 = in.htfMode ? S.htf.hL1 : L;
	const double cH3 = in.htfMode ? S.htf.hH3 : hi2;
	const double cL3 = in.htfMode ? S.htf.hL3 : lo2;
	const bool ready = in.htfMode ? (hNew && !naD(cH3)) : true;
	const bool bullG = ready && cL1 > cH3 && cL1 - cH3 >= minG;
	const bool bearG = ready && cH1 < cL3 && cL3 - cH1 >= minG;
	if (bullG || bearG)
	{
		const int d = bullG ? 1 : -1;
		Gap g;
		g.dir = d;
		g.top = d == 1 ? cL1 : cL3;
		g.bot = d == 1 ? cH3 : cH1;
		int64_t t2 = NA_T;
		if (!in.htfMode && i >= 2)
			t2 = UtcMs(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i - 2], TIMEZONE_UTC));
		g.t = in.htfMode ? S.htf.hT3 : t2;
		g.madeT = time;
		g.atr = in.htfMode ? S.htf.hAtr : atrV;
		Measure(g, a1, a2, in, binSz);
		if (g.meas) S.st[g.ok ? 0 : 1] += 1;
		if (g.ok)
		{
			ev.bull = d == 1;
			ev.bear = d == -1;
		}
		S.live.push_back(g);
	}
	while (S.live.size() > 200) S.live.pop_front();
}

std::string Pct(double r)
{
	if (naD(r)) return "n/a";
	char b[32];
	snprintf(b, sizeof(b), "%.0f%%", std::floor(r * 100 + 0.5));
	return b;
}

struct DLine { int64_t x1, x2; double y; COLORREF c; int style; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; };
struct DText { int64_t x; double y; std::string s; COLORREF c; };

} // namespace tfvg_z11

enum InputIndex
{
	IN_MIN_TK = 0, IN_END, IN_AGE,
	IN_PROF, IN_USE_LTF, IN_VAL, IN_VALLEY, IN_GLOBAL, IN_SIDE, IN_BIN_TICKS,
	IN_REACT,
	IN_MODE, IN_LIVE_N, IN_OTHER_N, IN_END_N, IN_CE, IN_TAGS, IN_TAG_PCT,
	IN_C_BULL, IN_C_BEAR, IN_C_OTHER, IN_TR, IN_C_LINE, IN_T_SZ,
	IN_INFO, IN_COMPACT, IN_INFO_POS,
	IN_HIST, IN_HIST_N,
	IN_TF_MODE, IN_HTF_PROF,
	IN_VP, IN_C_VP, IN_VP_ROWS, IN_VP_W,
	IN_PANEL_COLOR,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_boxes_count = max_lines_count = max_labels_count = 500
const int MAX_LINES = 500;
const int MAX_BOXES = 500;
const int MAX_LABELS = 500;
const int SLOT_LINES = 0;
const int SLOT_BOXES = SLOT_LINES + MAX_LINES;
const int SLOT_LABELS = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_LABELS + MAX_LABELS;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 3;

SCSFExport scsf_TrueFVGPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace tfvg_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedBoxes = sc.GetPersistentInt(3);
	int& r_UsedLabels = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "True FVG+ z1.1";
		sc.StudyDescription = "Port of True FVG+ (Pine v6) by arleay (@arleaynt). Fair value gaps validated against a volume profile (low volume nodes).";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;
		sc.MaintainVolumeAtPriceData = 1;

		sc.Input[IN_MIN_TK].Name = "01 Min gap (ticks)";
		sc.Input[IN_MIN_TK].SetInt(2); sc.Input[IN_MIN_TK].SetIntLimits(1, 100000);
		sc.Input[IN_END].Name = "01 Gap ends on";
		sc.Input[IN_END].SetCustomInputStrings("Close through;Wick through;Close past CE");
		sc.Input[IN_END].SetCustomInputIndex(0);
		sc.Input[IN_AGE].Name = "01 Max age (hours)";
		sc.Input[IN_AGE].SetInt(48); sc.Input[IN_AGE].SetIntLimits(1, 500);

		sc.Input[IN_PROF].Name = "02 Profile";
		sc.Input[IN_PROF].SetCustomInputStrings("Day + prior day;Day;Week + prior week");
		sc.Input[IN_PROF].SetCustomInputIndex(0);
		sc.Input[IN_USE_LTF].Name = "02 Build profile from finer data (Sierra: volume at price)";
		sc.Input[IN_USE_LTF].SetYesNo(1);
		sc.Input[IN_VAL].Name = "02 Validate with";
		sc.Input[IN_VAL].SetCustomInputStrings("Both;Local;Overall");
		sc.Input[IN_VAL].SetCustomInputIndex(0);
		sc.Input[IN_VALLEY].Name = "02 Local limit (x thinner side)";
		sc.Input[IN_VALLEY].SetFloat(0.5); sc.Input[IN_VALLEY].SetFloatLimits(0.1, 1.0);
		sc.Input[IN_GLOBAL].Name = "02 Overall limit (x profile average)";
		sc.Input[IN_GLOBAL].SetFloat(0.5); sc.Input[IN_GLOBAL].SetFloatLimits(0.1, 1.5);
		sc.Input[IN_SIDE].Name = "02 Side window (x gap height)";
		sc.Input[IN_SIDE].SetFloat(2.0); sc.Input[IN_SIDE].SetFloatLimits(0.5, 6.0);
		sc.Input[IN_BIN_TICKS].Name = "02 Row size (ticks, 0 = auto)";
		sc.Input[IN_BIN_TICKS].SetInt(0); sc.Input[IN_BIN_TICKS].SetIntLimits(0, 100000);

		sc.Input[IN_REACT].Name = "03 Held after (x ATR)";
		sc.Input[IN_REACT].SetFloat(1.0); sc.Input[IN_REACT].SetFloatLimits(0.25, 5.0);

		sc.Input[IN_MODE].Name = "04 View";
		sc.Input[IN_MODE].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_LIVE_N].Name = "04 Live LVN gaps per side";
		sc.Input[IN_LIVE_N].SetInt(4); sc.Input[IN_LIVE_N].SetIntLimits(1, 20);
		sc.Input[IN_OTHER_N].Name = "04 Other gaps per side (Full)";
		sc.Input[IN_OTHER_N].SetInt(3); sc.Input[IN_OTHER_N].SetIntLimits(0, 20);
		sc.Input[IN_END_N].Name = "04 Ended LVN gaps per side (Full)";
		sc.Input[IN_END_N].SetInt(2); sc.Input[IN_END_N].SetIntLimits(0, 20);
		sc.Input[IN_CE].Name = "04 CE line";
		sc.Input[IN_CE].SetYesNo(1);
		sc.Input[IN_TAGS].Name = "04 Tags";
		sc.Input[IN_TAGS].SetYesNo(1);
		sc.Input[IN_TAG_PCT].Name = "04 Ratio in tag";
		sc.Input[IN_TAG_PCT].SetYesNo(0);

		sc.Input[IN_C_BULL].Name = "05 Bull";
		sc.Input[IN_C_BULL].SetColor(RGB(0x1B, 0x9E, 0x86));
		sc.Input[IN_C_BEAR].Name = "05 Bear";
		sc.Input[IN_C_BEAR].SetColor(RGB(0xDA, 0x59, 0x7D));
		sc.Input[IN_C_OTHER].Name = "05 Other";
		sc.Input[IN_C_OTHER].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_TR].Name = "05 Box transparency";
		sc.Input[IN_TR].SetInt(88); sc.Input[IN_TR].SetIntLimits(50, 98);
		sc.Input[IN_C_LINE].Name = "05 Lines and labels";
		sc.Input[IN_C_LINE].SetColor(RGB(0, 0, 0));
		sc.Input[IN_T_SZ].Name = "05 Label size";
		sc.Input[IN_T_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_T_SZ].SetCustomInputIndex(0);

		sc.Input[IN_INFO].Name = "06 Show panel";
		sc.Input[IN_INFO].SetYesNo(1);
		sc.Input[IN_COMPACT].Name = "06 Compact";
		sc.Input[IN_COMPACT].SetYesNo(0);
		sc.Input[IN_INFO_POS].Name = "06 Position";
		sc.Input[IN_INFO_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_INFO_POS].SetCustomInputIndex(0);

		sc.Input[IN_HIST].Name = "04 Show historical LVN gaps";
		sc.Input[IN_HIST].SetYesNo(0);
		sc.Input[IN_HIST_N].Name = "04 Historical LVN gaps per side";
		sc.Input[IN_HIST_N].SetInt(20); sc.Input[IN_HIST_N].SetIntLimits(1, 100);
		sc.Input[IN_TF_MODE].Name = "01 Gap timeframe";
		sc.Input[IN_TF_MODE].SetCustomInputStrings("Chart;Aligned HTF");
		sc.Input[IN_TF_MODE].SetCustomInputIndex(0);
		sc.Input[IN_HTF_PROF].Name = "02 Aligned profile";
		sc.Input[IN_HTF_PROF].SetCustomInputStrings("Auto;Use Profile setting");
		sc.Input[IN_HTF_PROF].SetCustomInputIndex(0);

		sc.Input[IN_VP].Name = "07 Show profile";
		sc.Input[IN_VP].SetYesNo(0);
		sc.Input[IN_C_VP].Name = "07 Rows color";
		sc.Input[IN_C_VP].SetColor(RGB(0xE6, 0xE6, 0xE6));
		sc.Input[IN_VP_ROWS].Name = "07 Rows";
		sc.Input[IN_VP_ROWS].SetInt(200); sc.Input[IN_VP_ROWS].SetIntLimits(20, 250);
		sc.Input[IN_VP_W].Name = "07 Width (% of profile period)";
		sc.Input[IN_VP_W].SetInt(25); sc.Input[IN_VP_W].SetIntLimits(5, 100);

		sc.Input[IN_PANEL_COLOR].Name = "08 Panel text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0x78, 0x7B, 0x86));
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
	in.minTk = sc.Input[IN_MIN_TK].GetInt();
	in.end = (int)sc.Input[IN_END].GetIndex();
	in.age = sc.Input[IN_AGE].GetInt();
	const int iProf = (int)sc.Input[IN_PROF].GetIndex();
	in.useLtf = sc.Input[IN_USE_LTF].GetYesNo() != 0;
	in.val = (int)sc.Input[IN_VAL].GetIndex();
	in.valley = sc.Input[IN_VALLEY].GetFloat();
	in.global = sc.Input[IN_GLOBAL].GetFloat();
	in.side = sc.Input[IN_SIDE].GetFloat();
	in.binTicks = sc.Input[IN_BIN_TICKS].GetInt();
	in.react = sc.Input[IN_REACT].GetFloat();
	const bool full = (int)sc.Input[IN_MODE].GetIndex() == 1;
	const int iLiveN = sc.Input[IN_LIVE_N].GetInt();
	const int iOtherN = sc.Input[IN_OTHER_N].GetInt();
	const int iEndN = sc.Input[IN_END_N].GetInt();
	const bool iCE = sc.Input[IN_CE].GetYesNo() != 0;
	const bool iTags = sc.Input[IN_TAGS].GetYesNo() != 0;
	const bool iTagPct = sc.Input[IN_TAG_PCT].GetYesNo() != 0;
	const COLORREF cBull = sc.Input[IN_C_BULL].GetColor();
	const COLORREF cBear = sc.Input[IN_C_BEAR].GetColor();
	const COLORREF cOther = sc.Input[IN_C_OTHER].GetColor();
	const int iTr = sc.Input[IN_TR].GetInt();
	const COLORREF cLine = sc.Input[IN_C_LINE].GetColor();
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	const int fontSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_T_SZ].GetIndex()))];
	const bool iInfo = sc.Input[IN_INFO].GetYesNo() != 0;
	const bool iCompact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	const int iInfoPos = (int)sc.Input[IN_INFO_POS].GetIndex();
	const bool iHist = sc.Input[IN_HIST].GetYesNo() != 0;
	const int iHistN = sc.Input[IN_HIST_N].GetInt();
	in.htfMode = (int)sc.Input[IN_TF_MODE].GetIndex() == 1;
	const bool htfProfAuto = (int)sc.Input[IN_HTF_PROF].GetIndex() == 0;
	const bool iVp = sc.Input[IN_VP].GetYesNo() != 0;
	const COLORREF cVp = sc.Input[IN_C_VP].GetColor();
	const int iVpRows = sc.Input[IN_VP_ROWS].GetInt();
	const int iVpW = sc.Input[IN_VP_W].GetInt();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();

	const int chSec = sc.SecondsPerBar;
	// Pine htf map: 1m -> 15, 3m -> 30, 5m -> 60, 15m -> 240, 1H -> D, 4H -> W, else M
	in.htfKind = chSec <= 900 ? 0 : chSec <= 3600 ? 1 : chSec <= 14400 ? 2 : 3;
	in.htfMin = chSec <= 60 ? 15 : chSec <= 180 ? 30 : chSec <= 300 ? 60 : 240;
	const int64_t htfSec = in.htfKind == 0 ? (int64_t)in.htfMin * 60 : in.htfKind == 1 ? 86400 : in.htfKind == 2 ? 604800 : 2628003;
	in.tfName = !in.htfMode ? std::string("") : htfSec < 3600 ? std::to_string(htfSec / 60) + "m" : htfSec < 86400 ? std::to_string(htfSec / 3600) + "H" : in.htfKind == 1 ? std::string("D") : in.htfKind == 2 ? std::string("W") : std::string("M");
	in.pKind = in.htfMode && htfProfAuto ? (htfSec <= 3600 ? 1 : htfSec <= 14400 ? 2 : 3) : iProf == 1 ? 0 : iProf == 0 ? 1 : 2;
	in.two = in.pKind != 0;
	in.ageMs = in.age * 3600000.0 * (in.htfMode ? (std::max)(1.0, htfSec / 3600.0) : 1.0);
	in.ltfOn = in.useLtf && chSec > 60;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	// ---- closed bars (Pine barstate.isconfirmed), processed once ----
	const bool liveUpdate = !sc.IsFullRecalculation;
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		Events ev;
		ProcessBar(sc, S, in, i, ev);
		if (liveUpdate)
		{
			const std::string tail = std::string(" on ") + sc.Symbol.GetChars() + " at " + sc.FormatGraphValue(sc.Close[i], sc.BaseGraphValueFormat).GetChars() + " \xC2\xB7 free script by @arleaynt";
			if (ev.bull) sc.SetAlert(1, i, SCString(("Bullish FVG formed in a low volume node" + tail).c_str()));
			if (ev.bear) sc.SetAlert(2, i, SCString(("Bearish FVG formed in a low volume node" + tail).c_str()));
			if (ev.touch) sc.SetAlert(3, i, SCString(("Price traded into a live LVN FVG" + tail).c_str()));
		}
	}

	// ---- HideStudy ----
	const int lineBase = 75000000 + SITE_INDEX * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
		{
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		}
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedBoxes = r_UsedLabels = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0 || naD(S.binSz))
		return;

	// ---- Pine: if barstate.islast (drawing pass) ----
	const int64_t time = UtcMs(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
	const double binSz = S.binSz;
	std::vector<DLine> lines;
	std::vector<DBox> boxes;
	std::vector<DText> labels;

	if (iVp)
	{
		const Acc& p1 = in.pKind == 3 ? S.aM : in.pKind == 2 ? S.aW : S.aD;
		const Acc& p2 = in.pKind == 3 ? S.aPM : in.pKind == 2 ? S.aPW : S.aPD;
		const bool use2 = in.two && p2.n > 0;
		bool has; int lo, hi;
		if (use2 && p2.has) { has = true; lo = p1.has ? (std::min)(p1.lo, p2.lo) : p2.lo; hi = p1.has ? (std::max)(p1.hi, p2.hi) : p2.hi; }
		else { has = p1.has; lo = p1.lo; hi = p1.hi; }
		const int64_t x0 = use2 ? p2.startT : p1.startT;
		if (has && hi > lo && x0 != NA_T)
		{
			const int nb = hi - lo + 1;
			const int grp = (std::max)(1, (int)std::ceil(nb * 1.0 / iVpRows));
			const int rows = (int)std::ceil(nb * 1.0 / grp);
			std::vector<double> v(rows, 0.0);
			auto addMap = [&](const Acc& a) {
				for (const auto& kv : a.v)
				{
					int r = (std::max)(0, (std::min)(rows - 1, (int)std::floor((kv.first - lo) * 1.0 / grp)));
					v[r] += kv.second;
				}
			};
			addMap(p1);
			if (use2) addMap(p2);
			double mx = 0.0;
			for (double x : v) if (x > mx) mx = x;
			const double w = (std::max)((double)(time - x0), 20.0 * chSec * 1000.0) * iVpW / 100.0;
			if (mx > 0)
			{
				for (int r = 0; r < rows; ++r)
				{
					const double vv = v[r];
					if (vv > 0)
					{
						const double y = (lo + (r + 0.5) * grp) * binSz;
						lines.push_back(DLine{ x0, x0 + (int64_t)(w * vv / mx), y, cVp, 0 });
					}
				}
			}
		}
	}

	auto tagOf = [&](const Gap& g) -> std::string {
		const double r = in.val == 2 ? g.rGlo : g.rLoc;
		return (in.tfName.empty() ? std::string("") : in.tfName + " ") + (g.ok ? "LVN" : "fvg") + (iTagPct && g.meas ? " " + Pct(r) : std::string(""));
	};
	auto drawGap = [&](const Gap& g, int64_t x2, bool faded) {
		const COLORREF c = g.ok ? (g.dir == 1 ? cBull : cBear) : cOther;
		const double mid = (g.top + g.bot) / 2;
		boxes.push_back(DBox{ g.t, x2, g.top, g.bot, c, faded ? (std::min)(98, iTr + 6) : iTr });
		if (iCE && g.ok)
			lines.push_back(DLine{ g.t, x2, mid, cLine, 2 });   // Pine fades to 60%: full colour
		if (iTags)
			labels.push_back(DText{ x2, mid, tagOf(g), cLine });   // Pine fades to 55%: full colour
	};

	int nUp = 0, nDn = 0, nOt = 0;
	const int dirs[2] = { 1, -1 };
	for (int d : dirs)
	{
		int nV = 0, nO = 0;
		for (int k = (int)S.live.size() - 1; k >= 0; --k)
		{
			const Gap& g = S.live[k];
			if (g.dir != d) continue;
			if (g.ok)
			{
				if (d == 1) nUp += 1; else nDn += 1;
				if (nV < iLiveN) { drawGap(g, time, false); nV += 1; }
			}
			else
			{
				nOt += 1;
				if (full && nO < iOtherN) { drawGap(g, time, true); nO += 1; }
			}
		}
		const int endMax = (std::max)(iHist ? iHistN : 0, full ? iEndN : 0);
		if (endMax > 0 && !S.ended.empty())
		{
			int nE = 0;
			for (int k = (int)S.ended.size() - 1; k >= 0; --k)
			{
				const Gap& g = S.ended[k];
				if (g.dir == d && g.ok && nE < endMax)
				{
					drawGap(g, g.endT, true);
					nE += 1;
				}
			}
		}
	}

	// ---- emit drawings (newest kept when a Pine limit is exceeded) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(FromUtcMs(ms), TIMEZONE_UTC); };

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
		t.LineWidth = 1;
		t.LineStyle = (SubgraphLineStyles)(l.style == 0 ? LINESTYLE_SOLID : l.style == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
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
		t.BeginDateTime = toChart(b.x1);
		t.EndDateTime = toChart(b.x2);
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.fill;             // Pine border is 100% transparent
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	}

	int usedLabels = 0;
	for (int k = (std::max)(0, (int)labels.size() - MAX_LABELS); k < (int)labels.size(); ++k)
	{
		const DText& g = labels[k];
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
		t.Text = g.s.c_str();
		t.Color = g.c;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = DT_LEFT | DT_VCENTER;   // label_style_label_left
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (iInfo)
	{
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 12) key += ' ';
			return key + v + "\n";
		};
		auto held = [](int tt, int hh) -> std::string {
			if (tt <= 0) return "no touches yet";
			char b[64];
			snprintf(b, sizeof(b), "%.0f%% of %d", std::floor(100.0 * hh / tt + 0.5), tt);
			return b;
		};
		const bool ltfOkLast = LtfOk(sc, in, last);
		const std::string srcTxt = std::string(in.pKind == 3 ? "month + prior month" : in.pKind == 2 ? "week + prior week" : in.pKind == 1 ? "day + prior day" : "day") + ", " + (ltfOkLast ? "VAP data" : "chart bars");
		const std::string DOT = " \xC2\xB7 ";
		std::string txt = "True FVG+\n";
		const int made = S.st[0] + S.st[1];
		if (!iCompact)
		{
			txt += row("Profile", srcTxt);
			txt += row("Live", (in.htfMode ? in.tfName + DOT : std::string("")) + "LVN \xE2\x86\x91" + std::to_string(nUp) + " \xE2\x86\x93" + std::to_string(nDn) + DOT + "other " + std::to_string(nOt));
			std::string mk = std::to_string(S.st[0]) + " LVN of " + std::to_string(made);
			if (made > 0)
			{
				char b[32];
				snprintf(b, sizeof(b), " (%.0f%%)", std::floor(100.0 * S.st[0] / made + 0.5));
				mk += b;
			}
			txt += row("Made", mk);
		}
		txt += row("LVN held", held(S.st[2], S.st[3]));
		txt += row("Other held", held(S.st[4], S.st[5]));
		txt += "free" + DOT + "@arleaynt on X\n";

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = iInfoPos == 0 || iInfoPos == 1;
		const bool top = iInfoPos == 0 || iInfoPos == 2;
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

	// ---- incremental deletion of slots no longer used ----
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_LINES);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_LABELS);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedBoxes = usedBoxes;
	r_UsedLabels = usedLabels;
	r_UsedPanel = usedPanel;
}
