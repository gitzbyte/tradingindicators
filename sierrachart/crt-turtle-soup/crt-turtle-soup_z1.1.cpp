#include "sierrachart.h"
SCDLLName("CRT Turtle Soup+ z1.1")

/*
  CRT Turtle Soup+  -  Sierra Chart ACSIL port, version z1.1

  Original: "CRT Turtle Soup+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/crt-turtle-soup/crt-turtle-soup.pine in this repository.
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
    - All state (CRT range, sweep extremes, CISD levels, trades) is updated only
      on closed bars, like the Pine `barstate.isconfirmed` block. Closed bars are
      processed once, in order; a full recalculation rebuilds from the first bar.
    - Each trade keeps its own line / label records (Pine `ext` / `fixed` arrays);
      stretching, the BE hand-over and deletions change those records, and the
      drawing pass emits them on every update. The live CRT lines (Pine
      `barstate.islast` block) are rebuilt from the state on every update.
    - Times are UTC milliseconds like Pine `time`; `time_close` = time + bar length.

  Differences from the Pine version
    - The CRT candle (Pine request.security on the CRT timeframe) and the previous
      day high / low are built from the chart's own bars. Intraday CRT candles are
      aligned to the start of Sierra's trading day (chart session times); D / W / M
      use Sierra's trading-day date. The HTF candle time is the time of its first
      chart bar. The first CRT candle (and day) on the chart has no previous one.
    - "CRT timeframe" is a list input (Pine input.timeframe). The window session is
      two time inputs (New York time).
    - Contract sizing uses the symbol's Currency Value per Tick / Tick Size as the
      point value (Pine syminfo.pointvalue). A Sierra-only input can override it.
    - Label tooltips do not exist in Sierra and are dropped (the entry note).
    - Colours with transparency on lines (CRT 50% at 50%, pending at 60%) are drawn
      at full colour: Sierra line drawings have no alpha.
    - Pine alert() / alertcondition(): one sc.SetAlert per signal on the bar that
      just closed (never on historical bars), switched by an input. Alert number 1.
    - Pine stops with a runtime error when the chart timeframe is not below the CRT
      timeframe; the port shows that message on the chart instead. The chart must
      be time based.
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

namespace crt_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

// Timeframe list used for the Pine input.timeframe
static const char* TF_LIST = "1m;3m;5m;10m;15m;30m;45m;1H;2H;3H;4H;D;W;M";
static const int TF_SEC[] = { 60, 180, 300, 600, 900, 1800, 2700, 3600, 7200, 10800, 14400, 86400, 604800, 2628003 };
const int TF_COUNT = 14;

enum { ST_LEFT = 0, ST_RIGHT, ST_UP, ST_DOWN };

struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string txt; COLORREF c; int style; int size; };

struct Trade
{
	bool lng = false;
	double entry = NA_D, stop = NA_D, tp1 = NA_D, tp2 = NA_D;
	bool hit1 = false, live = true, out = false;
	std::deque<DLine> ext;
	std::deque<DLabel> extL;
	std::vector<DLine> fixed;
	std::vector<DLabel> fixedL;
};

struct HBar { double h, l; int64_t t; };

// HTF candle built from chart bars (Pine request.security, lookahead on, [1])
struct Htf
{
	int64_t id = INT64_MIN;
	bool open = false;
	HBar cur{ 0, 0, 0 };
	bool hasPrev = false;
	HBar prev{ 0, 0, 0 };
	// returns true on the first chart bar of a new HTF candle
	bool Feed(int64_t pid, double H, double L, int64_t t)
	{
		if (!open || pid != id)
		{
			if (open) { prev = cur; hasPrev = true; }
			cur = HBar{ H, L, t };
			id = pid;
			open = true;
			return true;
		}
		if (H > cur.h) cur.h = H;
		if (L < cur.l) cur.l = L;
		return false;
	}
};

struct State
{
	std::deque<Trade> trades;
	double rH = NA_D, rL = NA_D;
	int64_t rT = NA_T;
	double upOpen = NA_D, dnOpen = NA_D;
	double exH = NA_D, exL = NA_D;
	int64_t exHT = NA_T, exLT = NA_T;
	double cisdS = NA_D, cisdL = NA_D;
	bool usedS = false, usedL = false;
	int dayCount = 0;
	Htf crt, day;
	int lastTd = INT_MIN;
	int64_t dayStart = 0;
	int lastDone = -1;

	void Reset() { *this = State(); }
};

inline int64_t Secs(const SCDateTime& d) { return (int64_t)d.GetDate() * 86400 + d.GetTimeInSeconds(); }
inline int64_t UtcMsFromSC(const SCDateTime& utc) { return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000; }
inline SCDateTime SCFromUtcMs(int64_t ms) { return SCDateTime(25569.0 + (double)ms / 86400000.0); }

// Period id of the HTF candle that contains the bar (see header: Sierra trading day based)
static int64_t PeriodId(SCStudyInterfaceRef sc, State& S, const SCDateTime& dt, int td, int sec)
{
	if (sec == 86400) return td;
	if (sec == 604800) { int dow = SCDateTime((double)td).GetDayOfWeek(); return td - ((dow + 6) % 7); }
	if (sec > 604800) { SCDateTime d((double)td); return (int64_t)d.GetYear() * 12 + d.GetMonth(); }
	if (td != S.lastTd)
	{
		S.lastTd = td;
		S.dayStart = Secs(sc.GetStartDateTimeForTradingDate(td));
	}
	int64_t off = Secs(dt) - S.dayStart;
	if (off < 0) off = 0;
	return (int64_t)td * 1000000 + off / sec;
}

inline bool InSession(int sec, int st, int en)
{
	if (st == en) return true;
	if (st < en) return sec >= st && sec < en;
	return sec >= st || sec < en;
}

// Pine str.tostring(x, "#")
static std::string Fmt0(double v)
{
	char b[32];
	snprintf(b, sizeof(b), "%lld", (long long)std::llround(v));
	return b;
}

} // namespace crt_z11

enum InputIndex
{
	IN_CRT_TF = 0, IN_LONG, IN_SHORT,
	IN_BUF, IN_MAX_STOP, IN_MIN_RR, IN_RISK, IN_MAX_TRADES, IN_BE_AFTER, IN_DEL_OUT,
	IN_LIMIT_WIN, IN_WIN_START, IN_WIN_END,
	IN_DISP, IN_SHOW_PEND, IN_A_MARK, IN_MAX_VIS, IN_EXT_MIN,
	IN_C_LONG, IN_C_SHORT, IN_C_BE, IN_E_WIDTH, IN_E_SIZE,
	IN_C_INK, IN_LV_STYLE, IN_LV_W, IN_LV_SIZE,
	IN_POINT_VALUE, IN_ALERTS, IN_MSG_COLOR,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_MSG = SLOT_LABELS + MAX_LABELS;
const int SLOT_TOTAL = SLOT_MSG + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 28;

SCSFExport scsf_CRTTurtleSoupPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace crt_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedMsg = sc.GetPersistentInt(4);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "CRT Turtle Soup+ z1.1";
		sc.StudyDescription = "Port of CRT Turtle Soup+ (Pine v6) by arleay (@arleaynt). Sweep of the previous CRT candle high or low, CISD entry, SL / TP levels.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_CRT_TF].Name = "01 CRT timeframe";
		sc.Input[IN_CRT_TF].SetCustomInputStrings(TF_LIST);
		sc.Input[IN_CRT_TF].SetCustomInputIndex(7);
		sc.Input[IN_LONG].Name = "01 Longs";
		sc.Input[IN_LONG].SetYesNo(1);
		sc.Input[IN_SHORT].Name = "01 Shorts";
		sc.Input[IN_SHORT].SetYesNo(1);

		sc.Input[IN_BUF].Name = "02 Stop buffer (ticks)";
		sc.Input[IN_BUF].SetInt(2); sc.Input[IN_BUF].SetIntLimits(0, 10000);
		sc.Input[IN_MAX_STOP].Name = "02 Max stop (points, 0 = no limit)";
		sc.Input[IN_MAX_STOP].SetFloat(0); sc.Input[IN_MAX_STOP].SetFloatLimits(0, 1000000);
		sc.Input[IN_MIN_RR].Name = "02 Min R to far side";
		sc.Input[IN_MIN_RR].SetFloat(1.5); sc.Input[IN_MIN_RR].SetFloatLimits(0.5, 1000);
		sc.Input[IN_RISK].Name = "02 Risk ($)";
		sc.Input[IN_RISK].SetFloat(350); sc.Input[IN_RISK].SetFloatLimits(1, 100000000);
		sc.Input[IN_MAX_TRADES].Name = "02 Max trades per day";
		sc.Input[IN_MAX_TRADES].SetInt(3); sc.Input[IN_MAX_TRADES].SetIntLimits(1, 10);
		sc.Input[IN_BE_AFTER].Name = "02 Move stop to BE once TP1 hits";
		sc.Input[IN_BE_AFTER].SetYesNo(1);
		sc.Input[IN_DEL_OUT].Name = "02 Delete stopped-out setups";
		sc.Input[IN_DEL_OUT].SetYesNo(1);

		sc.Input[IN_LIMIT_WIN].Name = "03 Limit to window";
		sc.Input[IN_LIMIT_WIN].SetYesNo(0);
		sc.Input[IN_WIN_START].Name = "03 Window start (New York)";
		sc.Input[IN_WIN_START].SetTime(((2) * 3600 + ( 0) * 60 + ( 0)));
		sc.Input[IN_WIN_END].Name = "03 Window end (New York)";
		sc.Input[IN_WIN_END].SetTime(((16) * 3600 + ( 0) * 60 + ( 0)));

		sc.Input[IN_DISP].Name = "04 Display";
		sc.Input[IN_DISP].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_DISP].SetCustomInputIndex(0);
		sc.Input[IN_SHOW_PEND].Name = "04 Pending setup preview";
		sc.Input[IN_SHOW_PEND].SetYesNo(0);
		sc.Input[IN_A_MARK].Name = "04 Mark A-grade";
		sc.Input[IN_A_MARK].SetYesNo(1);
		sc.Input[IN_MAX_VIS].Name = "04 Max visible";
		sc.Input[IN_MAX_VIS].SetInt(10); sc.Input[IN_MAX_VIS].SetIntLimits(1, 50);
		sc.Input[IN_EXT_MIN].Name = "04 Entry extension (minutes)";
		sc.Input[IN_EXT_MIN].SetInt(15); sc.Input[IN_EXT_MIN].SetIntLimits(0, 120);

		sc.Input[IN_C_LONG].Name = "05 Long";
		sc.Input[IN_C_LONG].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_C_SHORT].Name = "05 Short";
		sc.Input[IN_C_SHORT].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_C_BE].Name = "05 BE";
		sc.Input[IN_C_BE].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_E_WIDTH].Name = "05 Width";
		sc.Input[IN_E_WIDTH].SetInt(2); sc.Input[IN_E_WIDTH].SetIntLimits(1, 4);
		sc.Input[IN_E_SIZE].Name = "05 Label size";
		sc.Input[IN_E_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_E_SIZE].SetCustomInputIndex(0);

		sc.Input[IN_C_INK].Name = "06 Level color";
		sc.Input[IN_C_INK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_LV_STYLE].Name = "06 Level style";
		sc.Input[IN_LV_STYLE].SetCustomInputStrings("Dotted;Dashed;Solid");
		sc.Input[IN_LV_STYLE].SetCustomInputIndex(0);
		sc.Input[IN_LV_W].Name = "06 Level width";
		sc.Input[IN_LV_W].SetInt(1); sc.Input[IN_LV_W].SetIntLimits(1, 4);
		sc.Input[IN_LV_SIZE].Name = "06 Level label size";
		sc.Input[IN_LV_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_LV_SIZE].SetCustomInputIndex(0);

		sc.Input[IN_POINT_VALUE].Name = "07 Point value $ (0 = symbol settings, Sierra only)";
		sc.Input[IN_POINT_VALUE].SetFloat(0); sc.Input[IN_POINT_VALUE].SetFloatLimits(0, 1000000);
		sc.Input[IN_ALERTS].Name = "07 Alerts on entries (Sierra only)";
		sc.Input[IN_ALERTS].SetYesNo(1);
		sc.Input[IN_MSG_COLOR].Name = "07 Message text color (Sierra only)";
		sc.Input[IN_MSG_COLOR].SetColor(RGB(0xF2, 0x36, 0x45));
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
	const int crtSec = TF_SEC[(std::min)(TF_COUNT - 1, (std::max)(0, (int)sc.Input[IN_CRT_TF].GetIndex()))];
	const bool useLong = sc.Input[IN_LONG].GetYesNo() != 0;
	const bool useShort = sc.Input[IN_SHORT].GetYesNo() != 0;
	const int bufTicks = sc.Input[IN_BUF].GetInt();
	const double maxStop = sc.Input[IN_MAX_STOP].GetFloat();
	const double minRR = sc.Input[IN_MIN_RR].GetFloat();
	const double riskUsd = sc.Input[IN_RISK].GetFloat();
	const int maxTrades = sc.Input[IN_MAX_TRADES].GetInt();
	const bool beAfter = sc.Input[IN_BE_AFTER].GetYesNo() != 0;
	const bool delOut = sc.Input[IN_DEL_OUT].GetYesNo() != 0;
	const bool limitWin = sc.Input[IN_LIMIT_WIN].GetYesNo() != 0;
	const int winSt = sc.Input[IN_WIN_START].GetTime();
	const int winEn = sc.Input[IN_WIN_END].GetTime();
	const bool full = (int)sc.Input[IN_DISP].GetIndex() == 1;
	const bool showPend = sc.Input[IN_SHOW_PEND].GetYesNo() != 0;
	const bool aMark = sc.Input[IN_A_MARK].GetYesNo() != 0;
	const int maxVis = sc.Input[IN_MAX_VIS].GetInt();
	const int extMin = sc.Input[IN_EXT_MIN].GetInt();
	const COLORREF cLong = sc.Input[IN_C_LONG].GetColor();
	const COLORREF cShort = sc.Input[IN_C_SHORT].GetColor();
	const COLORREF cBe = sc.Input[IN_C_BE].GetColor();
	const int eWidth = sc.Input[IN_E_WIDTH].GetInt();
	const int eSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_E_SIZE].GetIndex()))];
	const COLORREF ink = sc.Input[IN_C_INK].GetColor();
	const int lvIdx = (int)sc.Input[IN_LV_STYLE].GetIndex();
	const int lvStyle = lvIdx == 0 ? 2 : lvIdx == 1 ? 1 : 0;   // 0 solid, 1 dashed, 2 dotted
	const int lvW = sc.Input[IN_LV_W].GetInt();
	const int lvSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_LV_SIZE].GetIndex()))];
	const double pvInput = sc.Input[IN_POINT_VALUE].GetFloat();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;
	const COLORREF msgColor = sc.Input[IN_MSG_COLOR].GetColor();

	const double tick = sc.TickSize;
	const double pointValue = pvInput > 0 ? pvInput : (sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 0.0);
	const int chartSec = sc.SecondsPerBar;
	const bool chartOk = chartSec > 0 && chartSec < crtSec;
	const int64_t barMs = (int64_t)chartSec * 1000;
	const int64_t extMs = (int64_t)extMin * 60000;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };

	// ---- closed-bar processing (Pine: if barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed && chartOk; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const SCDateTime dt = sc.BaseDateTimeIn[i];
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));
		const int64_t timeClose = time + barMs;
		const int nySec = sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_NEW_YORK).GetTimeInSeconds();
		const int td = sc.GetTradingDayDate(dt);

		// HTF series: [pH, pL, pT, cT] on the CRT timeframe, [pdh, pdl] daily
		const bool newHtf = S.crt.Feed(PeriodId(sc, S, dt, td, crtSec), H, L, time);
		const double pH = S.crt.hasPrev ? S.crt.prev.h : NA_D;
		const double pL = S.crt.hasPrev ? S.crt.prev.l : NA_D;
		const int64_t pT = S.crt.hasPrev ? S.crt.prev.t : NA_T;
		const bool newDay = S.day.Feed(td, H, L, time);
		const double pdh = S.day.hasPrev ? S.day.prev.h : NA_D;
		const double pdl = S.day.hasPrev ? S.day.prev.l : NA_D;
		const bool inWin = !limitWin || InSession(nySec, winSt, winEn);

		auto fLvl = [&](Trade& tr, double y, const std::string& txt, COLORREF c) {
			tr.ext.push_back(DLine{ time, timeClose, y, y, c, lvStyle, lvW });
			tr.extL.push_back(DLabel{ timeClose, y, txt, c, ST_LEFT, lvSize });
		};

		auto fOpen = [&](bool lng, double stop, double tp1, double tp2, bool aGrade, double swept, int64_t tRange, int64_t tSweep) -> Trade {
			Trade tr;
			tr.lng = lng; tr.entry = C; tr.stop = stop; tr.tp1 = tp1; tr.tp2 = tp2;
			double risk = std::fabs(C - stop);
			double per = risk * pointValue;
			int n = per > 0 ? (std::max)(1, (int)std::floor(riskUsd / per)) : 1;
			COLORREF c = lng ? cLong : cShort;
			std::string tag = lng ? "CRT+" : "CRT-";
			std::string txt = tag + " " + std::to_string(n) + (n == 1 ? " contract" : " contracts") + " = $" + Fmt0(n * per) + (aGrade ? " \xE2\x97\x8F" : "");
			int64_t right = timeClose + extMs;
			tr.fixed.push_back(DLine{ time, right, C, C, c, 0, eWidth });
			tr.fixedL.push_back(DLabel{ right, C, txt, c, ST_LEFT, eSize });
			tr.fixed.push_back(DLine{ tRange, tSweep, swept, swept, ink, lvStyle, lvW });
			tr.fixedL.push_back(DLabel{ (int64_t)(tRange + (tSweep - tRange) / 2), swept, "$$$", ink, lng ? ST_UP : ST_DOWN, lvSize });
			fLvl(tr, stop, "SL", ink);
			if (!naD(tp1))
				fLvl(tr, tp1, "TP1", ink);
			fLvl(tr, tp2, "TP2", ink);
			return tr;
		};

		if (newDay)
			S.dayCount = 0;

		bool busy = false;
		for (Trade& tr : S.trades)
		{
			if (!tr.live)
				continue;
			bool endIt = newDay;
			if (!endIt)
			{
				if (tr.lng)
				{
					if (L <= tr.stop) { endIt = true; tr.out = !tr.hit1; }
					else
					{
						if (!tr.hit1 && !naD(tr.tp1) && H >= tr.tp1)
						{
							tr.hit1 = true;
							if (beAfter)
							{
								tr.stop = tr.entry;
								tr.fixed.push_back(tr.ext.front()); tr.ext.pop_front();
								tr.fixedL.push_back(tr.extL.front()); tr.extL.pop_front();
								fLvl(tr, tr.entry, "BE", cBe);
							}
						}
						if (H >= tr.tp2) endIt = true;
					}
				}
				else
				{
					if (H >= tr.stop) { endIt = true; tr.out = !tr.hit1; }
					else
					{
						if (!tr.hit1 && !naD(tr.tp1) && L <= tr.tp1)
						{
							tr.hit1 = true;
							if (beAfter)
							{
								tr.stop = tr.entry;
								tr.fixed.push_back(tr.ext.front()); tr.ext.pop_front();
								tr.fixedL.push_back(tr.extL.front()); tr.extL.pop_front();
								fLvl(tr, tr.entry, "BE", cBe);
							}
						}
						if (L <= tr.tp2) endIt = true;
					}
				}
			}
			// Pine tr.stretch(time_close)
			for (DLine& l : tr.ext) l.x2 = timeClose;
			for (DLabel& b : tr.extL) b.x = timeClose;
			if (endIt) tr.live = false;
			else busy = true;
		}

		if (delOut && !S.trades.empty())
		{
			for (int k = (int)S.trades.size() - 1; k >= 0; --k)
				if (S.trades[k].out)
					S.trades.erase(S.trades.begin() + k);
		}

		if (newHtf)
		{
			S.rH = pH; S.rL = pL; S.rT = pT;
			S.exH = NA_D; S.exL = NA_D;
			S.cisdS = NA_D; S.cisdL = NA_D;
			S.usedS = false; S.usedL = false;
		}

		// close[1] > open[1] is false on the first bar (na), so "not" makes it true
		const bool prevUp = i > 0 && sc.Close[i - 1] > sc.Open[i - 1];
		const bool prevDn = i > 0 && sc.Close[i - 1] < sc.Open[i - 1];
		if (C > O && !prevUp) S.upOpen = O;
		if (C < O && !prevDn) S.dnOpen = O;

		if (!naD(S.rH) && H > S.rH && (naD(S.exH) || H > S.exH))
		{
			S.exH = H; S.exHT = time;
			S.cisdS = naD(S.upOpen) ? O : S.upOpen;
		}
		if (!naD(S.rL) && L < S.rL && (naD(S.exL) || L < S.exL))
		{
			S.exL = L; S.exLT = time;
			S.cisdL = naD(S.dnOpen) ? O : S.dnOpen;
		}

		const bool fireBar = i == lastClosed && !sc.IsFullRecalculation && alertsOn;

		if (useShort && !S.usedS && !naD(S.cisdS) && C < S.cisdS && C < S.rH && C > S.rL)
		{
			double stp = S.exH + bufTicks * tick;
			double risk = stp - C;
			double mid = (S.rH + S.rL) / 2;
			bool ok = risk > 0 && (C - S.rL) / risk >= minRR && (maxStop == 0 || risk <= maxStop) && inWin && S.dayCount < maxTrades && !busy;
			if (ok)
			{
				// na PDH (first day) gives no A-grade, as the Pine comparison with na
				S.trades.push_back(fOpen(false, stp, mid < C - tick ? mid : NA_D, S.rL, aMark && S.exH > pdh && C < pdh, S.rH, S.rT, S.exHT));
				S.usedS = true;
				busy = true;
				S.dayCount += 1;
				if (fireBar)
				{
					SCString msg;
					msg.Format("CRT Turtle Soup+ - Short %s @ %s", sc.Symbol.GetChars(), price(C).c_str());
					sc.SetAlert(1, i, msg);
				}
			}
			S.cisdS = NA_D;
		}

		if (useLong && !S.usedL && !naD(S.cisdL) && C > S.cisdL && C > S.rL && C < S.rH)
		{
			double stp = S.exL - bufTicks * tick;
			double risk = C - stp;
			double mid = (S.rH + S.rL) / 2;
			bool ok = risk > 0 && (S.rH - C) / risk >= minRR && (maxStop == 0 || risk <= maxStop) && inWin && S.dayCount < maxTrades && !busy;
			if (ok)
			{
				S.trades.push_back(fOpen(true, stp, mid > C + tick ? mid : NA_D, S.rH, aMark && S.exL < pdl && C > pdl, S.rL, S.rT, S.exLT));
				S.usedL = true;
				busy = true;
				S.dayCount += 1;
				if (fireBar)
				{
					SCString msg;
					msg.Format("CRT Turtle Soup+ - Long %s @ %s", sc.Symbol.GetChars(), price(C).c_str());
					sc.SetAlert(1, i, msg);
				}
			}
			S.cisdL = NA_D;
		}

		while ((int)S.trades.size() > maxVis)
			S.trades.pop_front();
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
		r_UsedLines = r_UsedLabels = r_UsedMsg = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	// ---- collect the drawings ----
	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	if (chartOk)
	{
		for (const Trade& tr : S.trades)
		{
			lines.insert(lines.end(), tr.fixed.begin(), tr.fixed.end());
			lines.insert(lines.end(), tr.ext.begin(), tr.ext.end());
			labels.insert(labels.end(), tr.fixedL.begin(), tr.fixedL.end());
			labels.insert(labels.end(), tr.extL.begin(), tr.extL.end());
		}

		// Pine barstate.islast block (live CRT range, CISD, pending preview)
		const int64_t lastTime = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
		const int64_t t2 = lastTime + barMs + extMs;
		auto fLive = [&](int64_t t1, double y, const std::string& txt, COLORREF c, int sty) {
			lines.push_back(DLine{ t1, t2, y, y, c, sty, lvW });
			labels.push_back(DLabel{ t2, y, txt, c, ST_LEFT, lvSize });
		};
		if (full && !naD(S.rH))
		{
			fLive(S.rT, S.rH, "CRT H", ink, lvStyle);
			fLive(S.rT, S.rL, "CRT L", ink, lvStyle);
			fLive(S.rT, (S.rH + S.rL) / 2, "CRT 50%", ink, lvStyle);   // Pine 50% transparency: full colour
			if (!naD(S.cisdS) && !S.usedS)
				fLive(S.exHT, S.cisdS, "CISD", ink, lvStyle);
			if (!naD(S.cisdL) && !S.usedL)
				fLive(S.exLT, S.cisdL, "CISD", ink, lvStyle);
		}
		if (showPend)
		{
			if (useShort && !naD(S.cisdS) && !S.usedS && S.cisdS < S.rH && S.cisdS > S.rL)
			{
				double r = S.exH + bufTicks * tick - S.cisdS;
				if (r > 0 && (S.cisdS - S.rL) / r >= minRR && (maxStop == 0 || r <= maxStop))
					fLive(S.exHT, S.cisdS, "CRT- pending", cShort, 0);
			}
			if (useLong && !naD(S.cisdL) && !S.usedL && S.cisdL > S.rL && S.cisdL < S.rH)
			{
				double r = S.cisdL - S.exL + bufTicks * tick;
				if (r > 0 && (S.rH - S.cisdL) / r >= minRR && (maxStop == 0 || r <= maxStop))
					fLive(S.exLT, S.cisdL, "CRT+ pending", cLong, 0);
			}
		}
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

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
		t.LineStyle = (SubgraphLineStyles)(l.st == 0 ? LINESTYLE_SOLID : l.st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
		++usedLines;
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
		t.FontSize = g.size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;   // Pine label colour is 100% transparent
		t.TextAlignment = g.style == ST_LEFT ? (DT_LEFT | DT_VCENTER) : g.style == ST_RIGHT ? (DT_RIGHT | DT_VCENTER) : g.style == ST_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// Pine runtime.error replacement
	int usedMsg = 0;
	if (!chartOk)
	{
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_MSG;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		t.BeginDateTime = 50.0;
		t.BeginValue = 50.0;
		t.TextAlignment = DT_CENTER | DT_VCENTER;
		t.Text = chartSec > 0 ? "CRT Turtle Soup+: chart timeframe must be below the CRT timeframe." : "CRT Turtle Soup+: use a time-based chart.";
		t.Color = msgColor;
		t.FontSize = 11;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedMsg = 1;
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
	sweep(SLOT_MSG, usedMsg, r_UsedMsg, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedMsg = usedMsg;
}
