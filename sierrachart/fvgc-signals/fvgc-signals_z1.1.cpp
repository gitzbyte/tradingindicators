#include "sierrachart.h"
SCDLLName("FVGC Signals R+ z1.1")

/*
  FVGC Signals R+  -  Sierra Chart ACSIL port, version z1.1

  Original: "FVGC Signals R+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/fvgc-signals/fvgc-signals.pine in this repository.
  License:  No license notice in the original; credit to arleay (@arleaynt).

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
                       - Micro Russell (M2K) is now recognised as an index
                         future (the symbol parser read it as "M"), so the
                         Auto stop uses the structure stop as intended.
                       - On charts that use Sierra's evening session, the
                         session boundaries now start at the evening session
                         start, where Sierra begins the trading day. Charts
                         without an evening session are unchanged.

  How the port maps the Pine script
    - Pine runs this script on every bar and realtime tick. Closed bars are
      processed once (barstate.isconfirmed = true) into a persistent state; the
      forming bar is processed on a copy of that state on every update with
      barstate.isconfirmed = false, so "Wait for Close" and the intrabar tap /
      plan logic behave as in Pine. Drawings come from that copy.
    - FVG setups and trade plans are records; plan lines and labels are
      re-emitted from them on every update.
    - plotshape -> two subgraphs (triangle up below the bar, triangle down
      above it); bgcolor -> a background subgraph.
    - The gap target (request.security on the "Gap Target Timeframe", values
      [1] with lookahead_on) is rebuilt from the chart's bars: candles of that
      length start at the chart session start; the value changes on the first
      chart bar of each new candle.

  Differences from the Pine version
    - Sessions are pairs of hhmm inputs; time zone is a list (New York,
      Chicago, UTC). The gap target timeframe is an input in minutes; when it
      is not above the chart timeframe the chart's own bars are used ([1] =
      previous chart bar).
    - Market profile "Auto": Sierra has no syminfo.type. Gold = root GC/MGC or
      "XAU" in the symbol; forex = a symbol starting with two currency codes
      (e.g. EURUSD); index futures = root NQ/MNQ/ES/MES/YM/MYM/RTY/M2K. Cash
      indices are not recognised; pick the profile by hand if needed.
    - The "Signal Trade Note" (an invisible label that only carries a tooltip)
      is dropped: Sierra has no tooltips. Its input is not offered.
    - Plan labels use Pine label.style_none, drawn centred on their point.
    - The intensity background is a plain background subgraph; its two colours
      default to the Pine colours (orange 92% / blue 93% transparent) blended
      over a white background, as inputs.
    - Non-time-based charts (SecondsPerBar = 0) take Pine's na(timeframe)
      branches: distance cap = ATR x 1.5, no intensity, visuals only with
      "No Limit".
    - Arrow sizes map to subgraph widths; Pine's eight size-specific plotshape
      series become one subgraph per direction.
    - The last bar is always treated as the forming (unconfirmed) bar.
    - Alerts: the two alertconditions are Sierra alerts fired when the bar
      closes, only on live updates.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <climits>
#include <algorithm>
#include <limits>

namespace fvgc_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }
inline bool naT(int64_t t) { return t == NA_T; }

inline int64_t UtcMs(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline int64_t FloorDiv(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) --q; return q; }
inline bool InSess(int m, int s, int e)
{
	if (s == e) return true;
	return s < e ? (m >= s && m < e) : (m >= s || m < e);
}
inline int HhmmToMin(int v)
{
	int h = (std::min)(23, (std::max)(0, v / 100));
	int m = (std::min)(59, (std::max)(0, v % 100));
	return h * 60 + m;
}

struct Setup { int side; int formedBar; int64_t formedTime; double top, bottom; bool tapped; int tapBar; double tapExtreme; int entries; int64_t lastEntryTime; };

struct Plan
{
	bool hasT = false, hasS = false, hasBE = false;
	int side = 0;
	int createdBar = 0;
	int64_t createdTime = 0;
	double entry = 0, stop = 0, target = 0, beTrig = 0;
	bool beActive = false, closed = false;
	// drawing state (Pine line / label objects)
	int tX2 = 0, sX2 = 0, beX2 = 0, tLX = 0, sLX = 0, beLX = 0;
	std::string tText, sText, beText;
};

struct State
{
	int lastDone = -1;
	std::deque<Setup> setups;
	std::deque<Plan> plans;
	std::deque<double> priorOR;
	double orH = NA_D, orL = NA_D;
	int dailyIntensity = 0;
	bool prevOrWin = false;
	// chart ta.atr(14)
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trCount = 0;
	// gap target timeframe candles
	bool have = false; int64_t key = INT64_MIN; double gh = 0, gl = 0;
	std::deque<double> ch, cl;   // closed candles' high / low (newest at back)
	double vBear = NA_D, vBull = NA_D;   // ta.valuewhen(..., 0) through the last closed candle
	void Reset() { *this = State(); }
};

struct Inputs
{
	TimeZonesEnum tz;
	bool useW[3]; int wS[3], wE[3];
	bool intradayVisualsAllowed, intensityTimeframeAllowed;
	int lookback; int64_t lookbackMs;
	bool waitForClose;
	int model; int bosLookback; int oppLookback; bool useOpp, allowMid; int ftc; bool useDistCap, useVolOverride; double manualCap, atrDistMult; int minGapTicks;
	int setupWindow; bool oneAndDone; int maxEntries; int cooldown;
	bool showPlans, showTarget, showStop, showBE, showPts;
	int targetMode; int gapTfMin; bool gapFromHtf; double rr, fixedTarget;
	int stopModeResolved; double atrMult; double fixedStop; int bufTicks; double beAtR; int mgmtBars; int planLife; int maxPlans;
	bool showIntensity; int intensityDays;
	bool isNq;
	int chartSec;
};

struct BarOut { bool longSig = false, shortSig = false; COLORREF bg = 0; bool bgOn = false; };

static void StepAtr(State& S, double H, double L, double C)
{
	const double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
	S.prevClose = C;
	if (naD(S.atr))
	{
		S.trSum += tr; S.trCount += 1;
		if (S.trCount == 14) S.atr = S.trSum / 14.0;
	}
	else
		S.atr = (S.atr * 13.0 + tr) / 14.0;
}

static void ProcessBar(SCStudyInterfaceRef sc, State& S, const Inputs& in, int i, bool confirmed, int64_t lastBarTime, COLORREF cOrUp, COLORREF cOrDn, BarOut& out)
{
	const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
	const SCDateTime dt = sc.BaseDateTimeIn[i];
	const int64_t time = UtcMs(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));
	const SCDateTime zt = sc.ConvertDateTimeFromChartTimeZone(dt, in.tz);
	const int zm = zt.GetHour() * 60 + zt.GetMinute();
	const double tick = sc.TickSize;
	auto hi = [&](int k) -> double { return i - k >= 0 ? (double)sc.High[i - k] : NA_D; };
	auto lo = [&](int k) -> double { return i - k >= 0 ? (double)sc.Low[i - k] : NA_D; };

	const bool inLookback = in.lookback == 3 || time >= lastBarTime - in.lookbackMs;
	bool inTradingWindow = false;
	for (int q = 0; q < 3; ++q)
		if (in.useW[q] && InSess(zm, in.wS[q], in.wE[q])) inTradingWindow = true;
	const bool signalBarAllowed = !in.waitForClose || confirmed;
	StepAtr(S, H, L, C);
	const double safeAtr = naD(S.atr) ? tick * 10.0 : S.atr;
	const double cs = in.chartSec;
	const double autoCap = cs <= 0.0 ? safeAtr * 1.5 : cs <= 30.0 ? 20.0 : cs <= 60.0 ? 30.0 : cs <= 120.0 ? 45.0 : safeAtr * 2.0;
	const double effCap = in.useVolOverride ? (std::max)(autoCap, safeAtr * in.atrDistMult) : in.manualCap;

	// f_latestBearGap / f_latestBullGap over the opposing lookback
	double rBearTop = NA_D, rBearBot = NA_D, rBullTop = NA_D, rBullBot = NA_D;
	for (int k = 1; k <= in.oppLookback; ++k)
	{
		const double hk = hi(k), lk2 = lo(k + 2);
		if (naD(rBearTop) && !naD(hk) && !naD(lk2) && hk < lk2) { rBearTop = lk2; rBearBot = hk; }
	}
	for (int k = 1; k <= in.oppLookback; ++k)
	{
		const double lk = lo(k), hk2 = hi(k + 2);
		if (naD(rBullTop) && !naD(lk) && !naD(hk2) && lk > hk2) { rBullTop = lk; rBullBot = hk2; }
	}

	// gap target: valuewhen(high < low[2], high, 0)[1] / valuewhen(low > high[2], low, 0)[1]
	double tBearBottom, tBullTop;
	if (in.gapFromHtf)
	{
		const int day = sc.GetTradingDayDate(dt);
		double start = (double)day + (sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1) / 86400.0;
		if ((sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1) > sc.EndTime1) start -= 1.0;
		const int64_t secs = (int64_t)std::llround((dt.GetAsDouble() - start) * 86400.0);
		const int64_t per = (int64_t)in.gapTfMin * 60;
		const int64_t key = time - (secs - FloorDiv(secs, per) * per) * 1000;
		if (S.have && key != S.key)
		{
			S.ch.push_back(S.gh); S.cl.push_back(S.gl);
			while (S.ch.size() > 3) { S.ch.pop_front(); S.cl.pop_front(); }
			const int n = (int)S.ch.size();
			if (n >= 3)
			{
				if (S.ch[n - 1] < S.cl[n - 3]) S.vBear = S.ch[n - 1];
				if (S.cl[n - 1] > S.ch[n - 3]) S.vBull = S.cl[n - 1];
			}
			S.have = false;
		}
		if (!S.have) { S.have = true; S.key = key; S.gh = H; S.gl = L; }
		else { if (H > S.gh) S.gh = H; if (L < S.gl) S.gl = L; }
		tBearBottom = S.vBear;
		tBullTop = S.vBull;
	}
	else
	{
		// chart bars: value through the previous bar
		tBearBottom = S.vBear;
		tBullTop = S.vBull;
		if (!naD(hi(2)) && H < lo(2)) S.vBear = H;
		if (!naD(lo(2)) && L > hi(2)) S.vBull = L;
	}

	const double C1 = i >= 1 ? (double)sc.Close[i - 1] : NA_D;
	const double O1 = i >= 1 ? (double)sc.Open[i - 1] : NA_D;
	const bool bullEngulf = C > O && C1 < O1 && O <= C1 && C >= O1;
	const bool bearEngulf = C < O && C1 > O1 && O >= C1 && C <= O1;
	bool bullBos = false, bearBos = false;
	if (i - in.bosLookback >= 0)
	{
		double hh = sc.High[i - 1], ll = sc.Low[i - 1];
		for (int k = 2; k <= in.bosLookback; ++k)
		{
			if (sc.High[i - k] > hh) hh = sc.High[i - k];
			if (sc.Low[i - k] < ll) ll = sc.Low[i - k];
		}
		bullBos = C > hh;
		bearBos = C < ll;
	}
	const bool bullIfvg = !naD(rBearTop) && C > rBearTop && C1 <= rBearTop;
	const bool bearIfvg = !naD(rBullBot) && C < rBullBot && C1 >= rBullBot;
	const bool bullModel = in.model == 0 ? bullBos : in.model == 1 ? bullIfvg : in.model == 2 ? (bullBos || bullIfvg) : (bullBos && bullIfvg);
	const bool bearModel = in.model == 0 ? bearBos : in.model == 1 ? bearIfvg : in.model == 2 ? (bearBos || bearIfvg) : (bearBos && bearIfvg);

	const double bullOppMid = !naD(rBearTop) && !naD(rBearBot) ? (rBearTop + rBearBot) * 0.5 : NA_D;
	const double bearOppMid = !naD(rBullTop) && !naD(rBullBot) ? (rBullTop + rBullBot) * 0.5 : NA_D;
	const bool bullOppTouch = !naD(rBearTop) && H >= rBearBot && L <= rBearTop;
	const bool bearOppTouch = !naD(rBullTop) && H >= rBullBot && L <= rBullTop;
	const bool bullCloseInside = bullOppTouch && C >= rBearBot && C <= rBearTop;
	const bool bearCloseInside = bearOppTouch && C >= rBullBot && C <= rBullTop;
	const bool bullPassedMid = !naD(bullOppMid) && C > bullOppMid;
	const bool bearPassedMid = !naD(bearOppMid) && C < bearOppMid;
	const bool bullPassedFar = !naD(rBearTop) && C > rBearTop;
	const bool bearPassedFar = !naD(rBullBot) && C < rBullBot;
	const bool bullOppPass = !in.useOpp || !bullOppTouch || !bullCloseInside || (in.allowMid && bullPassedMid);
	const bool bearOppPass = !in.useOpp || !bearOppTouch || !bearCloseInside || (in.allowMid && bearPassedMid);
	const bool bullFtcPass = in.ftc == 0 || !bullOppTouch || (in.ftc == 1 && !bullCloseInside) || (in.ftc == 2 && bullPassedMid) || (in.ftc == 3 && bullPassedFar);
	const bool bearFtcPass = in.ftc == 0 || !bearOppTouch || (in.ftc == 1 && !bearCloseInside) || (in.ftc == 2 && bearPassedMid) || (in.ftc == 3 && bearPassedFar);

	// ---- FVG setups ----
	const double h2 = hi(2), l2 = lo(2);
	const bool bullFvg = !naD(h2) && L > h2 && L - h2 >= tick * in.minGapTicks;
	const bool bearFvg = !naD(l2) && H < l2 && l2 - H >= tick * in.minGapTicks;
	if (confirmed && inLookback && bullFvg)
		S.setups.push_back(Setup{ 1, i, time, L, h2, false, INT_MIN, NA_D, 0, NA_T });
	if (confirmed && inLookback && bearFvg)
		S.setups.push_back(Setup{ -1, i, time, l2, H, false, INT_MIN, NA_D, 0, NA_T });
	while (S.setups.size() > 200) S.setups.pop_front();

	bool longSignal = false, shortSignal = false;
	double longSeed = NA_D, shortSeed = NA_D;
	for (int k = (int)S.setups.size() - 1; k >= 0; --k)
	{
		Setup& s = S.setups[k];
		const bool tooOld = time - s.formedTime > (int64_t)in.setupWindow * 60 * 1000 || !inLookback;
		const bool tradedThrough = s.side == 1 ? L < s.bottom : H > s.top;
		const bool overlaps = H >= s.bottom && L <= s.top;
		bool shouldRemove = tooOld || tradedThrough;
		if (!shouldRemove)
		{
			if (!s.tapped && i > s.formedBar && overlaps && confirmed)
			{
				s.tapped = true;
				s.tapBar = i;
				s.tapExtreme = s.side == 1 ? L : H;
			}
			else if (s.tapped && i > s.tapBar && inTradingWindow && signalBarAllowed)
			{
				const double gapDist = s.side == 1 ? (std::max)(0.0, C - s.top) : (std::max)(0.0, s.bottom - C);
				const bool distPass = !in.useDistCap || gapDist <= effCap;
				const int entryLimit = in.oneAndDone ? 1 : in.maxEntries;
				const bool cooldownPass = naT(s.lastEntryTime) || time - s.lastEntryTime >= (int64_t)in.cooldown * 60 * 1000;
				const bool engulfPass = s.side == 1 ? bullEngulf : bearEngulf;
				const bool modelPass = s.side == 1 ? bullModel : bearModel;
				const bool oppPass = s.side == 1 ? bullOppPass : bearOppPass;
				const bool ftcPass = s.side == 1 ? bullFtcPass : bearFtcPass;
				const bool trigger = engulfPass && modelPass && oppPass && ftcPass && distPass && s.entries < entryLimit && cooldownPass;
				if (trigger)
				{
					if (s.side == 1 && !longSignal) { longSignal = true; longSeed = s.tapExtreme; }
					if (s.side == -1 && !shortSignal) { shortSignal = true; shortSeed = s.tapExtreme; }
					s.entries += 1;
					s.lastEntryTime = time;
					if (s.entries >= entryLimit) shouldRemove = true;
				}
			}
		}
		if (shouldRemove)
			S.setups.erase(S.setups.begin() + k);
	}

	// ---- opening range intensity ----
	const bool orWin = InSess(zm, 9 * 60 + 30, 9 * 60 + 35);
	const bool orEnded = !orWin && S.prevOrWin;
	if (orWin && !S.prevOrWin)
	{
		S.orH = H; S.orL = L;
		S.dailyIntensity = 0;
	}
	else if (orWin)
	{
		S.orH = naD(S.orH) ? NA_D : (std::max)(S.orH, H);
		S.orL = naD(S.orL) ? NA_D : (std::min)(S.orL, L);
	}
	if (orEnded && !naD(S.orH) && !naD(S.orL))
	{
		const double today = S.orH - S.orL;
		double avg = NA_D;
		if (!S.priorOR.empty())
		{
			double sum = 0.0;
			for (double r : S.priorOR) sum += r;
			avg = sum / S.priorOR.size();
		}
		const double ratio = !naD(avg) && avg > 0.0 ? today / avg : NA_D;
		S.dailyIntensity = naD(ratio) ? 0 : ratio >= 1.25 ? 1 : ratio <= 0.75 ? -1 : 0;
		S.priorOR.push_back(today);
		while ((int)S.priorOR.size() > in.intensityDays) S.priorOR.pop_front();
	}
	S.prevOrWin = orWin;
	out.bgOn = in.showIntensity && in.intradayVisualsAllowed && in.intensityTimeframeAllowed && in.isNq && inTradingWindow && S.dailyIntensity != 0;
	out.bg = S.dailyIntensity > 0 ? cOrUp : cOrDn;
	out.longSig = longSignal;
	out.shortSig = shortSignal;

	// ---- trade plan management ----
	auto ptsText = [&](double v) -> std::string { return std::string(sc.FormatGraphValue(v, sc.BaseGraphValueFormat).GetChars()); };
	for (int k = (int)S.plans.size() - 1; k >= 0; --k)
	{
		Plan& p = S.plans[k];
		if (p.closed) continue;
		if (i > p.createdBar)
		{
			const bool targetTouched = p.side == 1 ? H >= p.target : L <= p.target;
			const bool beWasActive = p.beActive;
			const double stopAtStart = beWasActive ? p.entry : p.stop;
			const bool stopTouched = p.side == 1 ? L <= stopAtStart : H >= stopAtStart;
			const bool beTouched = !beWasActive && (p.side == 1 ? C >= p.beTrig : C <= p.beTrig);
			const bool expired = time - p.createdTime >= (int64_t)in.planLife * 60 * 1000;
			if (beTouched && !stopTouched)
				p.beActive = true;   // BE line / label become visible
			if (stopTouched || targetTouched || expired)
			{
				p.closed = true;
				const std::string outcome = stopTouched && targetTouched ? "BOTH*" : targetTouched ? "TP" : stopTouched ? (beWasActive ? "BE" : "SL") : "EXP";
				p.tX2 = i; p.sX2 = i;
				if (p.beActive) p.beX2 = i;
				p.tLX = i;
				p.tText = in.showPts ? ptsText(std::fabs(p.target - p.entry)) + " pts \xC2\xB7 " + outcome : outcome;
				p.sLX = i;
				p.sText = in.showPts ? ptsText(std::fabs(p.entry - p.stop)) + " pts \xC2\xB7 " + outcome : outcome;
				if (p.beActive) { p.beLX = i; p.beText = "BE"; }
			}
		}
		if (!p.closed)
		{
			const int rightBar = i + in.mgmtBars;
			p.tX2 = p.sX2 = p.beX2 = rightBar;
			p.tLX = p.sLX = p.beLX = rightBar;
		}
	}

	if (longSignal || shortSignal)
	{
		const int side = longSignal ? 1 : -1;
		const double entry = C;
		const double seed = longSignal ? longSeed : shortSeed;
		// f_stopPrice
		const double structureStop = side == 1 ? (std::min)(seed, L) - tick * in.bufTicks : (std::max)(seed, H) + tick * in.bufTicks;
		const double atrStop = side == 1 ? entry - safeAtr * in.atrMult : entry + safeAtr * in.atrMult;
		const double fixedStop = side == 1 ? entry - in.fixedStop : entry + in.fixedStop;
		const double stop = in.stopModeResolved == 0 ? structureStop : in.stopModeResolved == 2 ? fixedStop : atrStop;
		const double risk = (std::max)(std::fabs(entry - stop), tick);
		// f_targetPrice (mode: 1 "2m Gap", 2 "R Multiple", 3 "Fixed Points")
		const int resolved = in.targetMode == 0 ? (in.isNq ? 1 : 2) : in.targetMode;
		double gapTarget = NA_D;
		if (side == 1 && !naD(tBearBottom) && tBearBottom > entry) gapTarget = tBearBottom;
		if (side == -1 && !naD(tBullTop) && tBullTop < entry) gapTarget = tBullTop;
		const double rrTarget = entry + side * risk * in.rr;
		const double fixedTarget = entry + side * in.fixedTarget;
		const double target = resolved == 3 ? fixedTarget : (resolved == 1 && !naD(gapTarget)) ? gapTarget : rrTarget;
		const bool usedGap = resolved == 1 && !naD(gapTarget);
		char rb[32];
		snprintf(rb, sizeof(rb), "%gR", in.rr);
		const std::string src = usedGap ? std::to_string(in.gapTfMin) + "m Gap" : resolved == 1 ? std::string("R fallback") : resolved == 3 ? std::string("Fixed") : std::string(rb);

		Plan p;
		const bool drawMgmt = in.showPlans && in.intradayVisualsAllowed;
		p.hasT = drawMgmt && in.showTarget;
		p.hasS = drawMgmt && in.showStop;
		p.hasBE = drawMgmt && in.showBE;
		p.side = side; p.createdBar = i; p.createdTime = time;
		p.entry = entry; p.stop = stop; p.target = target; p.beTrig = entry + side * risk * in.beAtR;
		const int planRight = i + in.mgmtBars;
		p.tX2 = p.sX2 = p.beX2 = p.tLX = p.sLX = p.beLX = planRight;
		p.tText = in.showPts ? ptsText(std::fabs(target - entry)) + " pts \xC2\xB7 " + src : src;
		p.sText = in.showPts ? ptsText(risk) + " pts" : std::string("SL");
		p.beText = "BE";
		S.plans.push_back(p);
		while ((int)S.plans.size() > in.maxPlans) S.plans.pop_front();
	}
}

static std::string RootOf(const std::string& s)
{
	std::string up;
	for (char ch : s) up += (char)((ch >= 'a' && ch <= 'z') ? ch - 32 : ch);
	if (up.compare(0, 5, "F.US.") == 0) up = up.substr(5);
	if (up.compare(0, 3, "M2K") == 0) return "M2K";   // the only listed root with a digit
	size_t n = 0;
	while (n < up.size() && up[n] >= 'A' && up[n] <= 'Z') ++n;
	std::string letters = up.substr(0, n);
	const bool digitNext = n < up.size() && up[n] >= '0' && up[n] <= '9';
	const std::string months = "FGHJKMNQUVXZ";
	if (digitNext && letters.size() >= 3 && months.find(letters.back()) != std::string::npos)
		letters.pop_back();
	return letters;
}

struct DLine { int x1, x2; double y; COLORREF c; int style; int width; };
struct DText { int x; double y; std::string s; COLORREF c; int size; };

} // namespace fvgc_z11

enum SubgraphIndex { SG_LONG = 0, SG_SHORT, SG_BG, SG_COUNT };
static_assert(SG_COUNT <= SC_SUBGRAPHS_AVAILABLE, "too many subgraphs");

enum InputIndex
{
	IN_PRESET = 0, IN_SHOW_LONG, IN_SHOW_SHORT, IN_ARROW_SIZE, IN_LONG_COL, IN_SHORT_COL,
	IN_TZ, IN_USE_W1, IN_W1_START, IN_W1_END, IN_USE_W2, IN_W2_START, IN_W2_END, IN_USE_W3, IN_W3_START, IN_W3_END,
	IN_TF_LIMIT, IN_LOOKBACK, IN_WAIT_CLOSE,
	IN_MODEL, IN_BOS_LB, IN_OPP_LB, IN_USE_OPP, IN_ALLOW_MID, IN_FTC, IN_USE_DIST_CAP, IN_USE_VOL_OVR, IN_MANUAL_CAP, IN_ATR_DIST_MULT, IN_MIN_GAP_TICKS,
	IN_SETUP_WIN, IN_ONE_DONE, IN_MAX_ENTRIES, IN_COOLDOWN,
	IN_SHOW_PLANS, IN_SHOW_TARGET, IN_SHOW_STOP, IN_SHOW_BE, IN_SHOW_PTS, IN_TARGET_MODE, IN_GAP_TF, IN_RR, IN_FIXED_TARGET,
	IN_MARKET, IN_STOP_MODE, IN_MANUAL_ATR_MULT, IN_FIXED_STOP, IN_BUF_TICKS, IN_BE_AT_R, IN_MGMT_BARS, IN_PLAN_LIFE, IN_MAX_PLANS,
	IN_T_STYLE, IN_T_WIDTH, IN_T_LSIZE, IN_T_COL,
	IN_S_STYLE, IN_S_WIDTH, IN_S_LSIZE, IN_S_COL,
	IN_B_STYLE, IN_B_WIDTH, IN_B_LSIZE, IN_B_COL,
	IN_SHOW_INTENSITY, IN_INTENSITY_DAYS, IN_OR_UP_COL, IN_OR_DN_COL,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_TOTAL = SLOT_LABELS + MAX_LABELS;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 33;

SCSFExport scsf_FVGCSignalsRPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace fvgc_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	void*& r_State = sc.GetPersistentPointer(1);

	SCSubgraphRef sgLong = sc.Subgraph[SG_LONG];
	SCSubgraphRef sgShort = sc.Subgraph[SG_SHORT];
	SCSubgraphRef sgBg = sc.Subgraph[SG_BG];

	if (sc.SetDefaults)
	{
		sc.GraphName = "FVGC Signals R+ z1.1";
		sc.StudyDescription = "Port of FVGC Signals R+ (Pine v6) by arleay (@arleaynt). FVG tap and engulf signals with trade plan lines.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sgLong.Name = "Long";
		sgLong.DrawStyle = DRAWSTYLE_TRIANGLE_UP;
		sgLong.PrimaryColor = RGB(47, 170, 98);
		sgLong.LineWidth = 8;
		sgLong.DrawZeros = 0;
		sgShort.Name = "Short";
		sgShort.DrawStyle = DRAWSTYLE_TRIANGLE_DOWN;
		sgShort.PrimaryColor = RGB(235, 60, 75);
		sgShort.LineWidth = 8;
		sgShort.DrawZeros = 0;
		sgBg.Name = "Opening Range Intensity";
		sgBg.DrawStyle = DRAWSTYLE_BACKGROUND;
		sgBg.PrimaryColor = RGB(255, 247, 235);
		sgBg.DrawZeros = 0;

		sc.Input[IN_PRESET].Name = "01 Preset";
		sc.Input[IN_PRESET].SetCustomInputStrings("Default;Clean");
		sc.Input[IN_PRESET].SetCustomInputIndex(0);
		sc.Input[IN_SHOW_LONG].Name = "01 Show Long Arrows";
		sc.Input[IN_SHOW_LONG].SetYesNo(1);
		sc.Input[IN_SHOW_SHORT].Name = "01 Show Short Arrows";
		sc.Input[IN_SHOW_SHORT].SetYesNo(1);
		sc.Input[IN_ARROW_SIZE].Name = "01 Arrow Size";
		sc.Input[IN_ARROW_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_ARROW_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_LONG_COL].Name = "01 Long Signal";
		sc.Input[IN_LONG_COL].SetColor(RGB(47, 170, 98));
		sc.Input[IN_SHORT_COL].Name = "01 Short Signal";
		sc.Input[IN_SHORT_COL].SetColor(RGB(235, 60, 75));

		sc.Input[IN_TZ].Name = "02 Timezone";
		sc.Input[IN_TZ].SetCustomInputStrings("America/New_York;America/Chicago;UTC");
		sc.Input[IN_TZ].SetCustomInputIndex(0);
		const int wS[3] = { 930, 1300, 1500 }, wE[3] = { 1130, 1500, 1600 }, wOn[3] = { 1, 0, 0 };
		for (int q = 0; q < 3; ++q)
		{
			char nm[64];
			snprintf(nm, sizeof(nm), "02 Window %d", q + 1);
			sc.Input[IN_USE_W1 + 3 * q].Name = nm;
			sc.Input[IN_USE_W1 + 3 * q].SetYesNo(wOn[q]);
			snprintf(nm, sizeof(nm), "02 Window %d start (hhmm)", q + 1);
			sc.Input[IN_W1_START + 3 * q].Name = nm;
			sc.Input[IN_W1_START + 3 * q].SetInt(wS[q]); sc.Input[IN_W1_START + 3 * q].SetIntLimits(0, 2359);
			snprintf(nm, sizeof(nm), "02 Window %d end (hhmm)", q + 1);
			sc.Input[IN_W1_END + 3 * q].Name = nm;
			sc.Input[IN_W1_END + 3 * q].SetInt(wE[q]); sc.Input[IN_W1_END + 3 * q].SetIntLimits(0, 2359);
		}
		sc.Input[IN_TF_LIMIT].Name = "02 Timeframe Limit";
		sc.Input[IN_TF_LIMIT].SetCustomInputStrings("No Limit;1 minute;2 minutes;5 minutes;15 minutes;30 minutes");
		sc.Input[IN_TF_LIMIT].SetCustomInputIndex(5);
		sc.Input[IN_LOOKBACK].Name = "02 Lookback Period";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(1);
		sc.Input[IN_WAIT_CLOSE].Name = "02 Wait for Close";
		sc.Input[IN_WAIT_CLOSE].SetYesNo(1);

		sc.Input[IN_MODEL].Name = "03 Confirmation Model";
		sc.Input[IN_MODEL].SetCustomInputStrings("BOS only;IFVG only;BOS or IFVG;BOS and IFVG");
		sc.Input[IN_MODEL].SetCustomInputIndex(0);
		sc.Input[IN_BOS_LB].Name = "03 BOS Lookback Bars";
		sc.Input[IN_BOS_LB].SetInt(3); sc.Input[IN_BOS_LB].SetIntLimits(1, 20);
		sc.Input[IN_OPP_LB].Name = "03 Opposing FVG Lookback";
		sc.Input[IN_OPP_LB].SetInt(30); sc.Input[IN_OPP_LB].SetIntLimits(3, 200);
		sc.Input[IN_USE_OPP].Name = "03 Opposing FVG Safety";
		sc.Input[IN_USE_OPP].SetYesNo(1);
		sc.Input[IN_ALLOW_MID].Name = "03 Allow 50% Midpoint Override";
		sc.Input[IN_ALLOW_MID].SetYesNo(1);
		sc.Input[IN_FTC].Name = "03 Fail-to-Close Guard";
		sc.Input[IN_FTC].SetCustomInputStrings("Off;Block inside;Midpoint clearance;Full clearance");
		sc.Input[IN_FTC].SetCustomInputIndex(2);
		sc.Input[IN_USE_DIST_CAP].Name = "03 Engulf Distance Cap";
		sc.Input[IN_USE_DIST_CAP].SetYesNo(1);
		sc.Input[IN_USE_VOL_OVR].Name = "03 Volatility Override";
		sc.Input[IN_USE_VOL_OVR].SetYesNo(1);
		sc.Input[IN_MANUAL_CAP].Name = "03 Manual Distance Cap (points)";
		sc.Input[IN_MANUAL_CAP].SetFloat(30.0); sc.Input[IN_MANUAL_CAP].SetFloatLimits(0.0, 1000000.0);
		sc.Input[IN_ATR_DIST_MULT].Name = "03 ATR Distance Multiple";
		sc.Input[IN_ATR_DIST_MULT].SetFloat(1.5); sc.Input[IN_ATR_DIST_MULT].SetFloatLimits(0.1, 10.0);
		sc.Input[IN_MIN_GAP_TICKS].Name = "03 Minimum FVG Size (ticks)";
		sc.Input[IN_MIN_GAP_TICKS].SetInt(1); sc.Input[IN_MIN_GAP_TICKS].SetIntLimits(0, 100);
		sc.Input[IN_SETUP_WIN].Name = "03 Setup Window (minutes)";
		sc.Input[IN_SETUP_WIN].SetInt(120); sc.Input[IN_SETUP_WIN].SetIntLimits(1, 1440);
		sc.Input[IN_ONE_DONE].Name = "03 One-and-Done Per FVG";
		sc.Input[IN_ONE_DONE].SetYesNo(1);
		sc.Input[IN_MAX_ENTRIES].Name = "03 Entries per FVG";
		sc.Input[IN_MAX_ENTRIES].SetInt(2); sc.Input[IN_MAX_ENTRIES].SetIntLimits(1, 10);
		sc.Input[IN_COOLDOWN].Name = "03 Entry Cooldown (minutes)";
		sc.Input[IN_COOLDOWN].SetInt(5); sc.Input[IN_COOLDOWN].SetIntLimits(0, 240);

		sc.Input[IN_SHOW_PLANS].Name = "04 Show Trade Plans";
		sc.Input[IN_SHOW_PLANS].SetYesNo(1);
		sc.Input[IN_SHOW_TARGET].Name = "04 Show Target";
		sc.Input[IN_SHOW_TARGET].SetYesNo(1);
		sc.Input[IN_SHOW_STOP].Name = "04 Show Stop";
		sc.Input[IN_SHOW_STOP].SetYesNo(1);
		sc.Input[IN_SHOW_BE].Name = "04 Show Break-Even";
		sc.Input[IN_SHOW_BE].SetYesNo(1);
		sc.Input[IN_SHOW_PTS].Name = "04 Show Point Labels";
		sc.Input[IN_SHOW_PTS].SetYesNo(1);
		sc.Input[IN_TARGET_MODE].Name = "04 Target Mode";
		sc.Input[IN_TARGET_MODE].SetCustomInputStrings("Auto;2m Gap;R Multiple;Fixed Points");
		sc.Input[IN_TARGET_MODE].SetCustomInputIndex(0);
		sc.Input[IN_GAP_TF].Name = "04 Gap Target Timeframe (min)";
		sc.Input[IN_GAP_TF].SetInt(2); sc.Input[IN_GAP_TF].SetIntLimits(1, 1440);
		sc.Input[IN_RR].Name = "04 Risk Multiple";
		sc.Input[IN_RR].SetFloat(1.5); sc.Input[IN_RR].SetFloatLimits(0.25, 10.0);
		sc.Input[IN_FIXED_TARGET].Name = "04 Fixed Target (points)";
		sc.Input[IN_FIXED_TARGET].SetFloat(20.0); sc.Input[IN_FIXED_TARGET].SetFloatLimits(0.25, 1000000.0);
		sc.Input[IN_MARKET].Name = "04 Market Profile";
		sc.Input[IN_MARKET].SetCustomInputStrings("Auto;Index Futures;Gold;Forex;Other");
		sc.Input[IN_MARKET].SetCustomInputIndex(0);
		sc.Input[IN_STOP_MODE].Name = "04 Stop Logic";
		sc.Input[IN_STOP_MODE].SetCustomInputStrings("Auto;Structure;ATR;Fixed");
		sc.Input[IN_STOP_MODE].SetCustomInputIndex(0);
		sc.Input[IN_MANUAL_ATR_MULT].Name = "04 Manual ATR Multiple";
		sc.Input[IN_MANUAL_ATR_MULT].SetFloat(1.25); sc.Input[IN_MANUAL_ATR_MULT].SetFloatLimits(0.1, 10.0);
		sc.Input[IN_FIXED_STOP].Name = "04 Fixed Stop (points)";
		sc.Input[IN_FIXED_STOP].SetFloat(15.0); sc.Input[IN_FIXED_STOP].SetFloatLimits(0.25, 1000000.0);
		sc.Input[IN_BUF_TICKS].Name = "04 Structure Buffer (ticks)";
		sc.Input[IN_BUF_TICKS].SetInt(2); sc.Input[IN_BUF_TICKS].SetIntLimits(0, 100);
		sc.Input[IN_BE_AT_R].Name = "04 Move to Break-Even at R";
		sc.Input[IN_BE_AT_R].SetFloat(1.0); sc.Input[IN_BE_AT_R].SetFloatLimits(0.25, 10.0);
		sc.Input[IN_MGMT_BARS].Name = "04 Line Length (bars)";
		sc.Input[IN_MGMT_BARS].SetInt(20); sc.Input[IN_MGMT_BARS].SetIntLimits(2, 200);
		sc.Input[IN_PLAN_LIFE].Name = "04 Plan Lifetime (minutes)";
		sc.Input[IN_PLAN_LIFE].SetInt(120); sc.Input[IN_PLAN_LIFE].SetIntLimits(1, 1440);
		sc.Input[IN_MAX_PLANS].Name = "04 Max Visible Plans";
		sc.Input[IN_MAX_PLANS].SetInt(5); sc.Input[IN_MAX_PLANS].SetIntLimits(1, 30);
		const char* who[3] = { "Target", "Stop", "Break-Even" };
		const int defSty[3] = { 2, 2, 1 };
		const COLORREF defCol[3] = { RGB(42, 173, 103), RGB(224, 65, 76), RGB(132, 104, 190) };
		for (int q = 0; q < 3; ++q)
		{
			char nm[64];
			snprintf(nm, sizeof(nm), "04 %s Style", who[q]);
			sc.Input[IN_T_STYLE + 4 * q].Name = nm;
			sc.Input[IN_T_STYLE + 4 * q].SetCustomInputStrings("Dotted;Dashed;Solid");
			sc.Input[IN_T_STYLE + 4 * q].SetCustomInputIndex(defSty[q]);
			snprintf(nm, sizeof(nm), "04 %s Width", who[q]);
			sc.Input[IN_T_WIDTH + 4 * q].Name = nm;
			sc.Input[IN_T_WIDTH + 4 * q].SetInt(1); sc.Input[IN_T_WIDTH + 4 * q].SetIntLimits(1, 4);
			snprintf(nm, sizeof(nm), "04 %s Label Size", who[q]);
			sc.Input[IN_T_LSIZE + 4 * q].Name = nm;
			sc.Input[IN_T_LSIZE + 4 * q].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
			sc.Input[IN_T_LSIZE + 4 * q].SetCustomInputIndex(1);
			snprintf(nm, sizeof(nm), "04 %s Color", who[q]);
			sc.Input[IN_T_COL + 4 * q].Name = nm;
			sc.Input[IN_T_COL + 4 * q].SetColor(defCol[q]);
		}

		sc.Input[IN_SHOW_INTENSITY].Name = "05 Show 09:30-11:30 Intensity";
		sc.Input[IN_SHOW_INTENSITY].SetYesNo(0);
		sc.Input[IN_INTENSITY_DAYS].Name = "05 Average Opening Ranges";
		sc.Input[IN_INTENSITY_DAYS].SetInt(20); sc.Input[IN_INTENSITY_DAYS].SetIntLimits(5, 60);
		sc.Input[IN_OR_UP_COL].Name = "05 Wide range background (Sierra only)";
		sc.Input[IN_OR_UP_COL].SetColor(RGB(255, 247, 235));
		sc.Input[IN_OR_DN_COL].Name = "05 Narrow range background (Sierra only)";
		sc.Input[IN_OR_DN_COL].SetColor(RGB(240, 248, 254));

		sc.Input[IN_ALERTS].Name = "06 Enable alerts (Sierra only)";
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
	const bool clean = (int)sc.Input[IN_PRESET].GetIndex() == 1;
	const bool showLong = sc.Input[IN_SHOW_LONG].GetYesNo() != 0;
	const bool showShort = sc.Input[IN_SHOW_SHORT].GetYesNo() != 0;
	static const int ARROW_W[] = { 6, 8, 10, 13 };
	const int arrowW = ARROW_W[(std::min)(3, (std::max)(0, (int)sc.Input[IN_ARROW_SIZE].GetIndex()))];
	const COLORREF cleanColor = RGB(0, 0, 0);
	const COLORREF longColor = clean ? cleanColor : sc.Input[IN_LONG_COL].GetColor();
	const COLORREF shortColor = clean ? cleanColor : sc.Input[IN_SHORT_COL].GetColor();
	const int tzIdx = (int)sc.Input[IN_TZ].GetIndex();
	in.tz = tzIdx == 1 ? TIMEZONE_CHICAGO : tzIdx == 2 ? TIMEZONE_UTC : TIMEZONE_NEW_YORK;
	for (int q = 0; q < 3; ++q)
	{
		in.useW[q] = sc.Input[IN_USE_W1 + 3 * q].GetYesNo() != 0;
		in.wS[q] = HhmmToMin(sc.Input[IN_W1_START + 3 * q].GetInt());
		in.wE[q] = HhmmToMin(sc.Input[IN_W1_END + 3 * q].GetInt());
	}
	const int tfLimit = (int)sc.Input[IN_TF_LIMIT].GetIndex();
	static const double MAX_SEC[] = { 0.0, 60.0, 120.0, 300.0, 900.0, 1800.0 };
	in.chartSec = sc.SecondsPerBar;
	in.intradayVisualsAllowed = tfLimit == 0 || (in.chartSec > 0 && in.chartSec <= MAX_SEC[(std::min)(5, (std::max)(0, tfLimit))]);
	in.intensityTimeframeAllowed = in.chartSec > 0 && in.chartSec <= 60;
	in.lookback = (int)sc.Input[IN_LOOKBACK].GetIndex();
	in.lookbackMs = in.lookback == 0 ? 86400000LL : in.lookback == 1 ? 604800000LL : in.lookback == 2 ? 2592000000LL : 0LL;
	in.waitForClose = sc.Input[IN_WAIT_CLOSE].GetYesNo() != 0;
	in.model = (int)sc.Input[IN_MODEL].GetIndex();
	in.bosLookback = sc.Input[IN_BOS_LB].GetInt();
	in.oppLookback = sc.Input[IN_OPP_LB].GetInt();
	in.useOpp = sc.Input[IN_USE_OPP].GetYesNo() != 0;
	in.allowMid = sc.Input[IN_ALLOW_MID].GetYesNo() != 0;
	in.ftc = (int)sc.Input[IN_FTC].GetIndex();
	in.useDistCap = sc.Input[IN_USE_DIST_CAP].GetYesNo() != 0;
	in.useVolOverride = sc.Input[IN_USE_VOL_OVR].GetYesNo() != 0;
	in.manualCap = sc.Input[IN_MANUAL_CAP].GetFloat();
	in.atrDistMult = sc.Input[IN_ATR_DIST_MULT].GetFloat();
	in.minGapTicks = sc.Input[IN_MIN_GAP_TICKS].GetInt();
	in.setupWindow = sc.Input[IN_SETUP_WIN].GetInt();
	in.oneAndDone = sc.Input[IN_ONE_DONE].GetYesNo() != 0;
	in.maxEntries = sc.Input[IN_MAX_ENTRIES].GetInt();
	in.cooldown = sc.Input[IN_COOLDOWN].GetInt();
	in.showPlans = sc.Input[IN_SHOW_PLANS].GetYesNo() != 0;
	in.showTarget = sc.Input[IN_SHOW_TARGET].GetYesNo() != 0;
	in.showStop = sc.Input[IN_SHOW_STOP].GetYesNo() != 0;
	in.showBE = sc.Input[IN_SHOW_BE].GetYesNo() != 0;
	in.showPts = sc.Input[IN_SHOW_PTS].GetYesNo() != 0;
	in.targetMode = (int)sc.Input[IN_TARGET_MODE].GetIndex();
	in.gapTfMin = sc.Input[IN_GAP_TF].GetInt();
	in.gapFromHtf = in.gapTfMin * 60 > in.chartSec;
	in.rr = sc.Input[IN_RR].GetFloat();
	in.fixedTarget = sc.Input[IN_FIXED_TARGET].GetFloat();
	const int market = (int)sc.Input[IN_MARKET].GetIndex();
	const int stopMode = (int)sc.Input[IN_STOP_MODE].GetIndex();
	const double manualAtrMult = sc.Input[IN_MANUAL_ATR_MULT].GetFloat();
	in.fixedStop = sc.Input[IN_FIXED_STOP].GetFloat();
	in.bufTicks = sc.Input[IN_BUF_TICKS].GetInt();
	in.beAtR = sc.Input[IN_BE_AT_R].GetFloat();
	in.mgmtBars = sc.Input[IN_MGMT_BARS].GetInt();
	in.planLife = sc.Input[IN_PLAN_LIFE].GetInt();
	in.maxPlans = sc.Input[IN_MAX_PLANS].GetInt();
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	int lStyle[3], lWidth[3], lSize[3];
	COLORREF lCol[3];
	for (int q = 0; q < 3; ++q)
	{
		const int s = (int)sc.Input[IN_T_STYLE + 4 * q].GetIndex();   // Dotted;Dashed;Solid
		lStyle[q] = s == 0 ? LINESTYLE_DOT : s == 1 ? LINESTYLE_DASH : LINESTYLE_SOLID;
		lWidth[q] = sc.Input[IN_T_WIDTH + 4 * q].GetInt();
		lSize[q] = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_T_LSIZE + 4 * q].GetIndex()))];
		lCol[q] = clean ? cleanColor : sc.Input[IN_T_COL + 4 * q].GetColor();
	}
	in.showIntensity = sc.Input[IN_SHOW_INTENSITY].GetYesNo() != 0 && !clean;
	in.intensityDays = sc.Input[IN_INTENSITY_DAYS].GetInt();
	const COLORREF cOrUp = sc.Input[IN_OR_UP_COL].GetColor();
	const COLORREF cOrDn = sc.Input[IN_OR_DN_COL].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	// symbol classification (Pine syminfo.root / syminfo.type)
	const std::string sym = sc.Symbol.GetChars();
	const std::string root = RootOf(sym);
	std::string symUp;
	for (char ch : sym) symUp += (char)((ch >= 'a' && ch <= 'z') ? ch - 32 : ch);
	const bool isGold = root == "GC" || root == "MGC" || symUp.find("XAU") != std::string::npos;
	bool isForex = false;
	{
		static const char* CCY[] = { "EUR", "USD", "GBP", "JPY", "AUD", "NZD", "CAD", "CHF" };
		auto isCcy = [&](const std::string& c3) { for (const char* c : CCY) if (c3 == c) return true; return false; };
		if (root.size() >= 6) isForex = isCcy(root.substr(0, 3)) && isCcy(root.substr(3, 3));
	}
	const bool isIndex = root == "NQ" || root == "MNQ" || root == "ES" || root == "MES" || root == "YM" || root == "MYM" || root == "RTY" || root == "M2K";
	in.isNq = root == "NQ" || root == "MNQ";
	// resolvedMarket: 1 Index Futures, 2 Gold, 3 Forex, 4 Other
	const int autoMarket = isGold ? 2 : isForex ? 3 : isIndex ? 1 : 4;
	const int resolvedMarket = market == 0 ? autoMarket : market;
	// resolved stop mode: 0 Structure, 1 ATR, 2 Fixed
	in.stopModeResolved = stopMode == 0 ? (resolvedMarket == 1 ? 0 : 1) : stopMode == 1 ? 0 : stopMode == 2 ? 1 : 2;
	in.atrMult = stopMode == 0 && resolvedMarket == 2 ? 1.5 : stopMode == 0 && resolvedMarket == 3 ? 1.0 : stopMode == 0 && resolvedMarket == 1 ? 1.25 : manualAtrMult;
	// Pine target mode indices: 0 Auto, 1 "2m Gap", 2 "R Multiple", 3 "Fixed Points"

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;
	const int64_t lastBarTime = UtcMs(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));

	auto writeBar = [&](int i, const BarOut& o) {
		sgLong[i] = (showLong && o.longSig) ? (float)sc.Low[i] : 0.0f;
		sgShort[i] = (showShort && o.shortSig) ? (float)sc.High[i] : 0.0f;
		sgLong.DataColor[i] = longColor;
		sgShort.DataColor[i] = shortColor;
		sgBg[i] = o.bgOn ? 1.0f : 0.0f;
		sgBg.DataColor[i] = o.bg;
	};
	sgLong.PrimaryColor = longColor;
	sgShort.PrimaryColor = shortColor;
	sgLong.LineWidth = arrowW;
	sgShort.LineWidth = arrowW;

	// ---- closed bars (barstate.isconfirmed), processed once ----
	const bool liveUpdate = !sc.IsFullRecalculation;
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		BarOut o;
		ProcessBar(sc, S, in, i, true, lastBarTime, cOrUp, cOrDn, o);
		writeBar(i, o);
		if (alertsOn && liveUpdate)
		{
			if (o.longSig) sc.SetAlert(1, i, "FVGC Signals+ bullish FVG tap and confirmation detected.");
			if (o.shortSig) sc.SetAlert(2, i, "FVGC Signals+ bearish FVG tap and confirmation detected.");
		}
	}

	// ---- forming bar on a copy (barstate.isconfirmed = false) ----
	State T = S;
	if (last > S.lastDone)
	{
		BarOut o;
		ProcessBar(sc, T, in, last, false, lastBarTime, cOrUp, cOrDn, o);
		writeBar(last, o);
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
		r_UsedLines = r_UsedLabels = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	// ---- collect plan drawings ----
	std::vector<DLine> lines;
	std::vector<DText> labels;
	for (const Plan& p : T.plans)
	{
		if (p.hasT)
		{
			lines.push_back(DLine{ p.createdBar, p.tX2, p.target, lCol[0], lStyle[0], lWidth[0] });
			labels.push_back(DText{ p.tLX, p.target, p.tText, lCol[0], lSize[0] });
		}
		if (p.hasS)
		{
			lines.push_back(DLine{ p.createdBar, p.sX2, p.stop, lCol[1], lStyle[1], lWidth[1] });
			labels.push_back(DText{ p.sLX, p.stop, p.sText, lCol[1], lSize[1] });
		}
		// Pine creates the BE line and label 100% transparent; they show once BE is active
		if (p.hasBE && p.beActive)
		{
			lines.push_back(DLine{ p.createdBar, p.beX2, p.entry, lCol[2], lStyle[2], lWidth[2] });
			labels.push_back(DText{ p.beLX, p.entry, p.beText, lCol[2], lSize[2] });
		}
	}

	const SCDateTime lastDT = sc.BaseDateTimeIn[last];
	auto idxTime = [&](int x) -> SCDateTime {
		if (x <= 0) return sc.BaseDateTimeIn[0];
		if (x <= last) return sc.BaseDateTimeIn[x];
		return SCDateTime(lastDT.GetAsDouble() + (double)(x - last) * sc.SecondsPerBar / 86400.0);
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
		t.BeginDateTime = idxTime(l.x1);
		t.EndDateTime = idxTime(l.x2);
		t.BeginValue = l.y;
		t.EndValue = l.y;
		t.Color = l.c;
		t.LineWidth = l.width;
		t.LineStyle = (SubgraphLineStyles)(l.style);
		sc.UseTool(t);
		++usedLines;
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
		t.BeginDateTime = idxTime(g.x);
		t.BeginValue = g.y;
		t.Text = g.s.c_str();
		t.Color = g.c;
		t.FontSize = g.size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = DT_CENTER | DT_VCENTER;   // label.style_none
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
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
}
