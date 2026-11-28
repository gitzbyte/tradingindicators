#include "sierrachart.h"
SCDLLName("Yellow Box Range z1.1")

/*
  Yellow Box Range  -  Sierra Chart ACSIL port, version z1.1

  Original: "Yellow Box Range" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/yellow-box-range/yellow-box-range.pine in this repository.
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

  How the port maps the Pine script
    - Pine f_lv() runs on 60 minute candles through request.security(..., "60",
      lookahead_on). The port builds those hourly candles from the chart's own
      bars and runs the same code: anchor, percentile levels, per-session sample
      trimming. A new session starts on the first hour whose Sierra trading-day
      date differs from the previous hour. Because of lookahead_on the new
      session levels apply from the first chart bar of that hour, as in Pine.
    - The Day / event logic runs once per closed bar (Pine barstate.isconfirmed).
      A session started by the still-forming bar is shown from a copy of the
      state, so nothing is committed before the bar closes (Pine re-runs the
      forming bar on every tick and rolls back its `var` changes).
    - Drawings are rebuilt on every update of the last bar (Pine barstate.islast)
      with the Pine limits (500 lines, 500 labels, 200 boxes): when a pass makes
      more, only the newest objects of that pass are kept, like Pine's drawing
      garbage collection.

  Differences from the Pine version (Sierra has no direct equivalent)
    - Hourly candles are built from the chart bars and start on the clock hour
      (UTC hour boundaries). TradingView builds them on the server, aligned to
      the exchange session (instruments whose session opens on a half hour get
      9:30-10:30 style candles there). The sample therefore only covers the
      loaded chart history, and the first (partial) session is in the sample.
      Session boundaries follow the chart's session times (trading-day date).
    - Assumption: on the very first hourly candle Pine's ta.change(time("D")) is
      na, taken as "no new session", so sampling starts at the first session
      change seen on the chart.
    - Line colours with transparency (box edges 30%, anchor 60%, max trend 55%)
      and label text with transparency (anchor 50%, max trend 40%) are drawn at
      full colour: Sierra line and text drawings have no alpha. Box fills keep
      their transparency through the transparency inputs.
    - Label tooltips do not exist in Sierra and are dropped.
    - The panel (Pine table) is one fixed-position text drawing in a monospace
      font with a panel text colour input (Pine used the chart foreground
      colour and a background). The invisible zero-width watermark characters
      are omitted; the credit row is kept.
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

namespace ybr_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t HR_MS = 3600000;
const int MAX_DAYS = 60;
const int MAX_EV = 80;

// Pine label styles
enum { AL_LEFT = 0, AL_UP, AL_DOWN };

struct Day
{
	int64_t t0, t1;
	double anc, yT, yB, aT, aB, mT, mB, tT, tB, hi, lo, cl;
};

struct Ev
{
	int64_t t;
	double y;
	std::string tx;
	int dir;
};

// Pine f_lv() state, run on hourly candles built from chart bars
struct Hourly
{
	std::deque<double> up, dn;
	std::deque<int> per;
	double anc = NA_D;
	int64_t sT = NA_T;
	double uB = NA_D, dB = NA_D, uA = NA_D, dA = NA_D, uM = NA_D, dM = NA_D, uT = NA_D, dT = NA_D;
	// hourly candle being built
	bool has = false;
	int64_t key = 0;
	int day = INT_MIN;
	double h = 0, l = 0, c = 0;
	double prevClose = NA_D;   // close[1] of the hourly series
};

struct State
{
	Hourly H;
	std::deque<Day> days;   // newest first (Pine unshift)
	std::deque<Ev> evs;     // newest first
	int zone = 0;
	bool rejU = false, rejD = false, rtU = false, rtD = false;
	int nDays = 0, hYT = 0, hYB = 0, hAT = 0, hAB = 0, hMT = 0, hMB = 0, hIn = 0;
	int64_t prevST = NA_T;   // sT[1] on the chart series
	int lastDone = -1;

	void Reset() { *this = State(); }
};

struct Inputs
{
	int days; bool priorClose; double pctBox, pctMax;
	bool closeBreak, marks; int maxEv;
	bool full; int show; bool zones, maxT, labels, px;
};

// Pine array.percentile_nearest_rank
static double PercentileNearestRank(const std::deque<double>& a, double pct)
{
	if (a.empty()) return NA_D;
	std::vector<double> v(a.begin(), a.end());
	std::sort(v.begin(), v.end());
	int n = (int)v.size();
	int rank = (int)std::ceil(pct / 100.0 * n);
	if (rank < 1) rank = 1;
	if (rank > n) rank = n;
	return v[rank - 1];
}

// Pine array.median
static double Median(std::vector<double> v)
{
	if (v.empty()) return NA_D;
	std::sort(v.begin(), v.end());
	size_t n = v.size();
	return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

static double MaxOf(const std::deque<double>& a)
{
	if (a.empty()) return NA_D;
	double m = a[0];
	for (double x : a) if (x > m) m = x;
	return m;
}

static void TrimSessions(Hourly& H, int maxDays)
{
	while ((int)H.per.size() > maxDays)
	{
		int k = H.per.front();
		H.per.pop_front();
		for (int j = 1; j <= k; ++j)
		{
			if (!H.up.empty())
			{
				H.up.pop_front();
				H.dn.pop_front();
			}
		}
	}
}

// End of an hourly candle: the "if not na(anc)" sampling part of f_lv()
static void CloseHour(Hourly& H, const Inputs& in)
{
	if (!naD(H.anc))
	{
		H.up.push_back((std::max)(0.0, H.h - H.anc));
		H.dn.push_back((std::max)(0.0, H.anc - H.l));
		if (!H.per.empty())
			H.per.back() += 1;
		TrimSessions(H, in.days);
	}
	H.prevClose = H.c;
}

// Start of an hourly candle: the "if ns" part of f_lv()
static void OpenHour(Hourly& H, const Inputs& in, int64_t hourStart, int day, double O)
{
	// Assumption: ta.change(time("D")) on the first hourly candle is na -> no new session
	const bool ns = H.day != INT_MIN && day != H.day;
	if (ns)
	{
		H.anc = in.priorClose ? (naD(H.prevClose) ? O : H.prevClose) : O;
		H.sT = hourStart;
		if (H.per.size() >= 5)
		{
			H.uB = PercentileNearestRank(H.up, in.pctBox);
			H.dB = PercentileNearestRank(H.dn, in.pctBox);
			std::vector<double> ou, od;
			for (double v : H.up) if (v > H.uB) ou.push_back(v);
			for (double v : H.dn) if (v > H.dB) od.push_back(v);
			H.uA = !ou.empty() ? Median(ou) : H.uB;
			H.dA = !od.empty() ? Median(od) : H.dB;
			H.uM = PercentileNearestRank(H.up, in.pctMax);
			H.dM = PercentileNearestRank(H.dn, in.pctMax);
			H.uT = MaxOf(H.up);
			H.dT = MaxOf(H.dn);
		}
		H.per.push_back(0);
		// Pine trims in the same pass (only front sessions can go, never the new one)
		TrimSessions(H, in.days);
	}
	H.day = day;
}

static void AddEvent(State& S, int64_t t, double y, const std::string& tx, int d)
{
	S.evs.push_front(Ev{ t, y, tx, d });
	while ((int)S.evs.size() > MAX_EV)
		S.evs.pop_back();
}

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

// One chart bar. confirmed = false for the forming bar (only the part of the
// Pine script that runs on every tick).
static void ProcessBar(SCStudyInterfaceRef sc, State& S, const Inputs& in, int i, bool confirmed)
{
	const double O = sc.Open[i], Hh = sc.High[i], L = sc.Low[i], C = sc.Close[i];
	const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));
	const int day = sc.GetTradingDayDate(sc.BaseDateTimeIn[i]);

	// ---- hourly series (request.security "60", lookahead_on) ----
	Hourly& H = S.H;
	const int64_t hk = time >= 0 ? time / HR_MS : (time - HR_MS + 1) / HR_MS;
	if (!H.has || hk != H.key)
	{
		if (H.has)
			CloseHour(H, in);
		OpenHour(H, in, hk * HR_MS, day, O);
		H.has = true;
		H.key = hk;
		H.h = Hh; H.l = L; H.c = C;
	}
	else
	{
		if (Hh > H.h) H.h = Hh;
		if (L < H.l) H.l = L;
		H.c = C;
	}
	const double anc = H.anc;
	const int64_t sT = H.sT;

	// ---- chart series ----
	const bool newS = !naT(sT) && sT != S.prevST;
	S.prevST = sT;
	const bool ready = !naD(H.uB) && !naD(anc);

	if (newS && ready)
	{
		if (!S.days.empty())
		{
			Day& p = S.days.front();
			p.t1 = time;
			if (!naD(p.hi))
			{
				S.nDays += 1;
				S.hYT += p.hi >= p.yT ? 1 : 0;
				S.hYB += p.lo <= p.yB ? 1 : 0;
				S.hAT += p.hi >= p.aT ? 1 : 0;
				S.hAB += p.lo <= p.aB ? 1 : 0;
				S.hMT += p.hi >= p.mT ? 1 : 0;
				S.hMB += p.lo <= p.mB ? 1 : 0;
				S.hIn += p.cl <= p.yT && p.cl >= p.yB ? 1 : 0;
			}
		}
		S.days.push_front(Day{ time, NA_T, anc, anc + H.uB, anc - H.dB, anc + H.uA, anc - H.dA, anc + H.uM, anc - H.dM, anc + H.uT, anc - H.dT, NA_D, NA_D, NA_D });
		while ((int)S.days.size() > MAX_DAYS)
			S.days.pop_back();
		S.zone = 0;
		S.rejU = S.rejD = S.rtU = S.rtD = false;
	}

	if (!S.days.empty() && confirmed)
	{
		Day& d = S.days.front();
		d.hi = naD(d.hi) ? Hh : (std::max)(d.hi, Hh);
		d.lo = naD(d.lo) ? L : (std::min)(d.lo, L);
		d.cl = C;
		const double upX = in.closeBreak ? C : Hh;
		const double dnX = in.closeBreak ? C : L;
		const int z = upX > d.mT ? 3 : upX > d.aT ? 2 : upX > d.yT ? 1 : dnX < d.mB ? -3 : dnX < d.aB ? -2 : dnX < d.yB ? -1 : 0;
		if (z > 0 && z > S.zone && S.zone >= 0)
			AddEvent(S, time, Hh, z == 1 ? "YB\xE2\x96\xB2" : z == 2 ? "AVG\xE2\x96\xB2" : "MAX R\xE2\x96\xB2", 1);
		if (z < 0 && z < S.zone && S.zone <= 0)
			AddEvent(S, time, L, z == -1 ? "YB\xE2\x96\xBC" : z == -2 ? "AVG\xE2\x96\xBC" : "MAX R\xE2\x96\xBC", -1);
		if (!S.rejU && Hh >= d.aT && C < d.aT && C < O)
		{
			S.rejU = true;
			AddEvent(S, time, Hh, "AVG \xE2\x9C\x95", -1);
		}
		if (!S.rejD && L <= d.aB && C > d.aB && C > O)
		{
			S.rejD = true;
			AddEvent(S, time, L, "AVG \xE2\x9C\x95", 1);
		}
		if (z == 0 && S.zone != 0)
			AddEvent(S, time, C, "back in", 0);
		if (S.zone >= 1 && z >= 1 && !S.rtU && L <= d.yT && C > d.yT)
		{
			S.rtU = true;
			AddEvent(S, time, L, "RETEST", 1);
		}
		if (S.zone <= -1 && z <= -1 && !S.rtD && Hh >= d.yB && C < d.yB)
		{
			S.rtD = true;
			AddEvent(S, time, Hh, "RETEST", -1);
		}
		S.zone = z;
	}
}

// ---------- drawing collection ----------

struct DLine { int64_t x1, x2; double y; COLORREF c; int st; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; };
struct DLabel { int64_t x; double y; std::string tx; COLORREF c; int al; };

static int Utf8Len(const std::string& s)
{
	int n = 0;
	for (unsigned char ch : s)
		if ((ch & 0xC0) != 0x80) ++n;
	return n;
}

} // namespace ybr_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_DAYS = 0, IN_ANCHOR, IN_PCT_BOX, IN_PCT_MAX,
	IN_CLOSE, IN_MARKS, IN_MAX_EV,
	IN_VIEW, IN_SHOW, IN_ZONES, IN_MAXT, IN_LABELS, IN_PX,
	IN_BOX_COL, IN_BOX_TR, IN_UPZ_COL, IN_UPZ_TR, IN_DNZ_COL, IN_DNZ_TR, IN_INK, IN_TEXT_SIZE,
	IN_PANEL, IN_PANEL_POS, IN_PANEL_SIZE, IN_PANEL_COLOR,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500, max_boxes_count = 200
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 200;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_BOXES + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 2;

SCSFExport scsf_YellowBoxRange_z11(SCStudyInterfaceRef sc)
{
	using namespace ybr_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "Yellow Box Range z1.1";
		sc.StudyDescription = "Port of Yellow Box Range (Pine v6) by arleay (@arleaynt). Session box, average and max range levels measured from hourly stretches.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_DAYS].Name = "01 Days of hourly data";
		sc.Input[IN_DAYS].SetInt(50); sc.Input[IN_DAYS].SetIntLimits(10, 250);
		sc.Input[IN_ANCHOR].Name = "01 Anchor";
		sc.Input[IN_ANCHOR].SetCustomInputStrings("Prior close;Session open");
		sc.Input[IN_ANCHOR].SetCustomInputIndex(0);
		sc.Input[IN_PCT_BOX].Name = "01 Box holds (%)";
		sc.Input[IN_PCT_BOX].SetFloat(70); sc.Input[IN_PCT_BOX].SetFloatLimits(50, 95);
		sc.Input[IN_PCT_MAX].Name = "01 Max range (%)";
		sc.Input[IN_PCT_MAX].SetFloat(95); sc.Input[IN_PCT_MAX].SetFloatLimits(80, 99.5);

		sc.Input[IN_CLOSE].Name = "02 Break needs a close beyond";
		sc.Input[IN_CLOSE].SetYesNo(1);
		sc.Input[IN_MARKS].Name = "02 Mark breaks and rejections";
		sc.Input[IN_MARKS].SetYesNo(0);
		sc.Input[IN_MAX_EV].Name = "02 Max marks";
		sc.Input[IN_MAX_EV].SetInt(12); sc.Input[IN_MAX_EV].SetIntLimits(0, 60);

		sc.Input[IN_VIEW].Name = "03 View";
		sc.Input[IN_VIEW].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_VIEW].SetCustomInputIndex(0);
		sc.Input[IN_SHOW].Name = "03 Sessions shown in full view";
		sc.Input[IN_SHOW].SetInt(5); sc.Input[IN_SHOW].SetIntLimits(1, MAX_DAYS);
		sc.Input[IN_ZONES].Name = "03 Shade average range zones";
		sc.Input[IN_ZONES].SetYesNo(1);
		sc.Input[IN_MAXT].Name = "03 Show max trend lines";
		sc.Input[IN_MAXT].SetYesNo(1);
		sc.Input[IN_LABELS].Name = "03 Show labels";
		sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_PX].Name = "03 Show prices";
		sc.Input[IN_PX].SetYesNo(1);

		sc.Input[IN_BOX_COL].Name = "04 Yellow box";
		sc.Input[IN_BOX_COL].SetColor(RGB(0xFF, 0xD6, 0x00));
		sc.Input[IN_BOX_TR].Name = "04 Yellow box transparency (0-100)";
		sc.Input[IN_BOX_TR].SetInt(78); sc.Input[IN_BOX_TR].SetIntLimits(0, 100);
		sc.Input[IN_UPZ_COL].Name = "04 Zone above";
		sc.Input[IN_UPZ_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_UPZ_TR].Name = "04 Zone above transparency (0-100)";
		sc.Input[IN_UPZ_TR].SetInt(88); sc.Input[IN_UPZ_TR].SetIntLimits(0, 100);
		sc.Input[IN_DNZ_COL].Name = "04 Zone below";
		sc.Input[IN_DNZ_COL].SetColor(RGB(0x08, 0x99, 0x81));
		sc.Input[IN_DNZ_TR].Name = "04 Zone below transparency (0-100)";
		sc.Input[IN_DNZ_TR].SetInt(88); sc.Input[IN_DNZ_TR].SetIntLimits(0, 100);
		sc.Input[IN_INK].Name = "04 Lines and labels";
		sc.Input[IN_INK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_TEXT_SIZE].Name = "04 Text size";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(0);

		sc.Input[IN_PANEL].Name = "05 Show panel";
		sc.Input[IN_PANEL].SetYesNo(1);
		sc.Input[IN_PANEL_POS].Name = "05 Panel position";
		sc.Input[IN_PANEL_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_PANEL_POS].SetCustomInputIndex(0);
		sc.Input[IN_PANEL_SIZE].Name = "05 Panel text size";
		sc.Input[IN_PANEL_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_PANEL_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_PANEL_COLOR].Name = "05 Panel text color (Sierra only)";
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
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	Inputs in;
	in.days = sc.Input[IN_DAYS].GetInt();
	in.priorClose = (int)sc.Input[IN_ANCHOR].GetIndex() == 0;
	in.pctBox = sc.Input[IN_PCT_BOX].GetFloat();
	in.pctMax = sc.Input[IN_PCT_MAX].GetFloat();
	in.closeBreak = sc.Input[IN_CLOSE].GetYesNo() != 0;
	in.marks = sc.Input[IN_MARKS].GetYesNo() != 0;
	in.maxEv = sc.Input[IN_MAX_EV].GetInt();
	in.full = (int)sc.Input[IN_VIEW].GetIndex() == 1;
	in.show = sc.Input[IN_SHOW].GetInt();
	in.zones = sc.Input[IN_ZONES].GetYesNo() != 0;
	in.maxT = sc.Input[IN_MAXT].GetYesNo() != 0;
	in.labels = sc.Input[IN_LABELS].GetYesNo() != 0;
	in.px = sc.Input[IN_PX].GetYesNo() != 0;
	const COLORREF cBox = sc.Input[IN_BOX_COL].GetColor();
	const int trBox = sc.Input[IN_BOX_TR].GetInt();
	const COLORREF cUpZ = sc.Input[IN_UPZ_COL].GetColor();
	const int trUpZ = sc.Input[IN_UPZ_TR].GetInt();
	const COLORREF cDnZ = sc.Input[IN_DNZ_COL].GetColor();
	const int trDnZ = sc.Input[IN_DNZ_TR].GetInt();
	const COLORREF cInk = sc.Input[IN_INK].GetColor();
	const int fontSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	const bool panelOn = sc.Input[IN_PANEL].GetYesNo() != 0;
	const int panelPos = (int)sc.Input[IN_PANEL_POS].GetIndex();
	const int panelFont = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_PANEL_SIZE].GetIndex()))];
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();

	const int64_t tfMs = (int64_t)sc.SecondsPerBar * 1000;
	const bool tfOk = sc.SecondsPerBar <= 3600;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	// ---- closed bars, once each ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		ProcessBar(sc, S, in, i, true);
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

	const int64_t lastTime = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));

	// ---- forming bar: a new hour can start a session; apply it on a copy ----
	const State* view = &S;
	State formingCopy;
	if (last > S.lastDone)
	{
		const int64_t hk = lastTime >= 0 ? lastTime / HR_MS : (lastTime - HR_MS + 1) / HR_MS;
		if (!S.H.has || hk != S.H.key)
		{
			formingCopy = S;
			ProcessBar(sc, formingCopy, in, last, false);
			view = &formingCopy;
		}
	}
	const State& V = *view;

	auto price = [&](double p) -> std::string {
		if (naD(p)) return "-";
		return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars());
	};

	// ---- drawing pass (Pine: if barstate.islast) ----
	std::vector<DLine> lines;
	std::vector<DBox> boxes;
	std::vector<DLabel> labels;

	auto ln = [&](int64_t x1, double y, int64_t x2, int st, COLORREF c) { lines.push_back(DLine{ x1, x2, y, c, st }); };
	auto bx = [&](int64_t x1, double t, int64_t x2, double b, COLORREF c, int tr) { boxes.push_back(DBox{ x1, x2, t, b, c, tr }); };
	auto tag = [&](int64_t x, double y, const std::string& tx, COLORREF c, bool now) {
		if (in.labels)
			labels.push_back(DLabel{ x, y, tx + (in.px && now ? " " + price(y) : ""), c, AL_LEFT });
	};

	if (tfOk && !V.days.empty())
	{
		const int64_t xr = lastTime + 10 * tfMs;
		const int nShow = in.full ? (std::min)(in.show, (int)V.days.size()) : 1;
		for (int i = 0; i < nShow; ++i)
		{
			const Day& d = V.days[i];
			const bool now = i == 0;
			const int64_t x2 = now ? xr : d.t1;
			bx(d.t0, d.yT, x2, d.yB, cBox, trBox);
			ln(d.t0, d.yT, x2, 0, cInk);   // Pine color.new(cInk, 30): no line alpha in Sierra
			ln(d.t0, d.yB, x2, 0, cInk);
			if (in.zones)
			{
				bx(d.t0, d.aT, x2, d.yT, cUpZ, trUpZ);
				bx(d.t0, d.yB, x2, d.aB, cDnZ, trDnZ);
			}
			ln(d.t0, d.aT, x2, 1, cInk);
			ln(d.t0, d.aB, x2, 1, cInk);
			ln(d.t0, d.mT, x2, 2, cInk);
			ln(d.t0, d.mB, x2, 2, cInk);
			ln(d.t0, d.anc, x2, 2, cInk);
			if (in.maxT)
			{
				ln(d.t0, d.tT, x2, 2, cInk);
				ln(d.t0, d.tB, x2, 2, cInk);
			}
			if (now)
			{
				tag(x2, d.yT, "YB", cInk, now);
				tag(x2, d.yB, "YB", cInk, now);
				tag(x2, d.aT, "AVG", cInk, now);
				tag(x2, d.aB, "AVG", cInk, now);
				tag(x2, d.mT, "MAX R", cInk, now);
				tag(x2, d.mB, "MAX R", cInk, now);
				tag(x2, d.anc, "ANCHOR", cInk, now);
				if (in.maxT)
				{
					tag(x2, d.tT, "MAX T", cInk, now);
					tag(x2, d.tB, "MAX T", cInk, now);
				}
			}
		}
		if (in.marks && in.maxEv > 0)
		{
			const int64_t t0 = V.days[nShow - 1].t0;
			int n = 0;
			for (const Ev& e : V.evs)
			{
				if (e.t >= t0 && n < in.maxEv)
				{
					n += 1;
					const bool under = (e.tx == "AVG \xE2\x9C\x95" || e.tx == "RETEST") ? e.dir == 1 : e.dir == -1;
					const int al = e.dir == 0 ? AL_LEFT : under ? AL_UP : AL_DOWN;
					labels.push_back(DLabel{ e.t, e.y, e.tx, cInk, al });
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
		t.BeginValue = l.y;
		t.EndValue = l.y;
		t.Color = l.c;
		t.LineWidth = 1;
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
		// Pine border is the fill colour at 100% transparency: no visible border
		t.Color = b.fill;
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	}

	const int labFirst = (std::max)(0, (int)labels.size() - MAX_LABELS);
	int usedLabels = 0;
	for (int k = labFirst; k < (int)labels.size(); ++k)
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
		t.Text = g.tx.c_str();
		t.Color = g.c;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = g.al == AL_LEFT ? (DT_LEFT | DT_VCENTER) : g.al == AL_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (panelOn)
	{
		auto pct = [](int a, int n) -> std::string {
			if (n <= 0) return "-";
			char buf[16];
			snprintf(buf, sizeof(buf), "%d%%", (int)std::floor(100.0 * a / n + 0.5));
			return buf;
		};
		std::vector<std::pair<std::string, std::string>> rows;
		rows.push_back({ "Yellow Box Range", std::to_string((int)V.H.per.size()) + " sessions of 60m" });
		if (!tfOk)
			rows.push_back({ "Note", "use a chart of 60m or lower" });
		else if (!V.days.empty())
		{
			const Day& d = V.days.front();
			const int zn = V.zone;
			std::string zTx = zn == 0 ? "inside the yellow box" : zn == 1 ? "above the box \xE2\x86\x92 AVG " + price(d.aT) : zn == 2 ? "above AVG, decision zone" : zn == 3 ? "above MAX R, trend" : zn == -1 ? "below the box \xE2\x86\x92 AVG " + price(d.aB) : zn == -2 ? "below AVG, decision zone" : "below MAX R, trend";
			rows.push_back({ "Now", zTx });
			rows.push_back({ "Box", price(d.yB) + " - " + price(d.yT) });
			rows.push_back({ "Average", price(d.aB) + " / " + price(d.aT) });
			rows.push_back({ "Max range", price(d.mB) + " / " + price(d.mT) });
			rows.push_back({ "Reached", "box " + pct(V.hYT, V.nDays) + " / " + pct(V.hYB, V.nDays) + " \xC2\xB7 avg " + pct(V.hAT, V.nDays) + " / " + pct(V.hAB, V.nDays) });
			rows.push_back({ "Max hit", pct(V.hMT, V.nDays) + " / " + pct(V.hMB, V.nDays) + " \xC2\xB7 n " + std::to_string(V.nDays) });
			rows.push_back({ "Closed in", pct(V.hIn, V.nDays) + " of sessions" });
		}
		rows.push_back({ "Credit", "free \xC2\xB7 @arleaynt on X" });

		int w0 = 0, w1 = 0;
		for (const auto& r : rows)
		{
			w0 = (std::max)(w0, Utf8Len(r.first));
			w1 = (std::max)(w1, Utf8Len(r.second));
		}
		std::string txt;
		for (const auto& r : rows)
		{
			std::string a = r.first, b = r.second;
			a.append(w0 - Utf8Len(a) + 2, ' ');
			b.insert(0, std::string(w1 - Utf8Len(b), ' '));   // column 1 is right-aligned in Pine
			txt += a + b + "\n";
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
		const bool right = panelPos == 0 || panelPos == 1;
		const bool top = panelPos == 0 || panelPos == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = panelFont;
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
