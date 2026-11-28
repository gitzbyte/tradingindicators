#include "sierrachart.h"
SCDLLName("Developed Volume Profile Plus z1.0")

/*
  Developed Volume Profile Plus (DVP+)  -  Sierra Chart ACSIL port, version z1.0

  Original: "Developed Volume Profile Plus" Pine Script v6 indicator by arleay
            (X: @arleaynt).
  Source:   pinescript/developed-volume-profile-plus/developed-volume-profile-plus.pine
            in this repository.
  License:  the original carries the Mozilla Public License 2.0 notice
            (https://mozilla.org/MPL/2.0/) without a copyright line; credit to
            arleay (@arleaynt). This port is a derived work and is distributed
            under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - 1-minute bars feed the session store exactly as Pine f_minute(): sessions
      run 18:00 -> 17:00 New York, each bar's volume is spread over the
      accumulation rows its range overlaps, completed full sessions are archived
      (Pine f_complete), weekly / monthly groups are built on the week / month
      change (Pine f_group), and every profile goes through Pine f_store (rows,
      POC, value area, smoothed HVNs, per-family profile limits).
    - On a 1-minute chart the chart's own closed bars are the feed. On a higher
      intraday chart, set "1-minute source chart number" to a 1-minute chart of
      the same symbol (Pine request.security_lower_tf "1"); its bars are fed
      inside each closed chart bar.
    - Drawing follows Pine's last-bar block: histograms (row budget 440 divided
      by the visible histograms), POC / VAL / VAH lines with labels, HVN zones or
      midlines with labels, newest 500 boxes / 150 lines / 150 labels kept.

  Differences from the Pine version
    - Without a 1-minute source chart on a chart above 1 minute, each chart bar
      is fed as one block (its volume spread evenly over its range, its open time
      as the stamp); profiles are then approximate. A 1-minute chart, or a
      1-minute source chart, gives Pine's result.
    - The source chart must be a 1-minute chart in the same time zone; each of
      its bars is taken to close 60 seconds after it opens. The study waits for
      the source chart to reach each chart bar; recalculate the chart after the
      source chart has loaded more history.
    - Histogram visibility (Pine chart.left / right_visible_bar_time) is read
      when the study is calculated, so after scrolling it updates on the next
      chart update.
    - Pine weekofyear is taken as the ISO week number (assumption); the weekly
      key is calendar year * 100 + week, as in Pine.
    - Pine array.sort_indices tie order is not documented; equal smoothed rows
      keep their row order (stable sort, assumption).
    - Text transparency (HVN label colour at 20 %) and line transparency (HVN
      midline at 35 %) are blended toward the chart background colour.
    - The status panel is a fixed-position text drawing with a "Data status
      panel text color" input (Pine color.gray).
    - Pine's runtime error ("Increase Accumulation row ticks ...") stops the
      study: drawings are removed and the message is written to the message log.
*/

#include <deque>
#include <vector>
#include <map>
#include <string>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <numeric>

namespace dvp_z10 {

inline int64_t ToSec(const SCDateTime& d) { return (int64_t)std::llround(d.GetAsDouble() * 86400.0); }
inline SCDateTime FromSec(int64_t s) { return SCDateTime((double)s / 86400.0); }

struct Session
{
	int64_t keyNY = 0;      // NY local seconds of the 17:00 session end
	int week = 0, month = 0;
	int64_t first = 0;      // chart-time seconds of the first bar
	int64_t finish = 0;     // chart-time seconds of the 17:00 NY session end
	bool full = false;
	std::map<int64_t, double> bins;
	bool closed = false;
};

struct Profile
{
	std::string family;
	int64_t first = 0, finish = 0;   // chart-time seconds
	double bottom = 0, step = 0;
	std::vector<double> rows;
	int poc = 0, val = 0, vah = 0;
	std::vector<double> nodeLo, nodeHi;
};

struct Settings
{
	bool iD, iW, iM, i5, iLong;
	int longDays, days, weeks, archive, rows, nodes;
	double binSize, va, nodeRatio, nodeEdge;
};

struct State
{
	bool hasDay = false;
	Session day;
	bool hasSeen = false; int64_t seen = 0;
	bool hasWeek = false; int week = 0;
	bool hasMonth = false; int month = 0;
	bool weekKnown = false, monthKnown = false;
	std::deque<Session> sessions;
	std::vector<Profile> profiles;
	int lastDone = -1;
	int srcIndex = 0;
	bool error = false;
	int version = 0;
	void Reset() { *this = State(); }
};

static COLORREF Fade(COLORREF c, COLORREF bg, int transp)
{
	const double a = 1.0 - transp / 100.0;
	auto mix = [&](int x, int y) { return (int)std::lround(x * a + y * (1.0 - a)); };
	return RGB(mix(GetRValue(c), GetRValue(bg)), mix(GetGValue(c), GetGValue(bg)), mix(GetBValue(c), GetBValue(bg)));
}

// ISO week number of a calendar date (Pine weekofyear, assumption)
static int IsoWeek(int y, int m, int d, int isoDow /*1 = Monday .. 7 = Sunday*/)
{
	static const int CUM[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
	auto leap = [](int yy) { return (yy % 4 == 0 && yy % 100 != 0) || yy % 400 == 0; };
	const int doy = CUM[m - 1] + d + (m > 2 && leap(y) ? 1 : 0);
	int week = (doy - isoDow + 10) / 7;
	auto weeksIn = [&](int yy) {
		// a year has 53 weeks when Jan 1 is a Thursday, or a Wednesday in a leap year
		const int64_t a = yy - 1;
		const int jan1 = (int)((1 + 5 * (a % 4) + 4 * (a % 100) + 6 * (a % 400)) % 7);   // 0 = Sunday
		return (jan1 == 4 || (jan1 == 3 && leap(yy))) ? 53 : 52;
	};
	if (week < 1) week = weeksIn(y - 1);
	else if (week > weeksIn(y)) week = 1;
	return week;
}

// Pine f_store()
static void Store(State& S, const Settings& c, const std::string& family, int firstIndex, int lastIndex)
{
	std::map<int64_t, double> combined;
	for (int idx = firstIndex; idx <= lastIndex; ++idx)
		for (const auto& kv : S.sessions[idx].bins)
			combined[kv.first] += kv.second;
	if (combined.empty())
		return;
	const int64_t minimum = combined.begin()->first;
	const int64_t maximum = combined.rbegin()->first;
	const int calcRows = (int)(std::min)((int64_t)c.rows, maximum - minimum + 1);
	const double bottom = minimum * c.binSize;
	const double step = (std::max)(c.binSize, (double)(maximum - minimum + 1) * c.binSize / calcRows);
	std::vector<double> raw(calcRows, 0.0);
	for (const auto& kv : combined)
	{
		const int row = (int)(std::min)((double)(calcRows - 1), std::floor(((kv.first + 0.5) * c.binSize - bottom) / step));
		raw[row] += kv.second;
	}
	double total = 0;
	for (double v : raw) total += v;
	if (!(total > 0))
		return;
	const int poc = (int)(std::max_element(raw.begin(), raw.end()) - raw.begin());   // first maximum
	int lo = poc, hi = poc;
	double value = raw[poc];
	while (value < total * c.va / 100 && (lo > 0 || hi < calcRows - 1))
	{
		const double below = lo > 0 ? raw[lo - 1] : -1;
		const double above = hi < calcRows - 1 ? raw[hi + 1] : -1;
		if (above >= below && hi < calcRows - 1) { hi += 1; value += raw[hi]; }
		else { lo -= 1; value += raw[lo]; }
	}
	std::vector<double> smooth(calcRows, 0.0);
	for (int n = 0; n < calcRows; ++n)
		smooth[n] = (raw[(std::max)(0, n - 1)] + 2 * raw[n] + raw[(std::min)(calcRows - 1, n + 1)]) / 4;
	std::vector<int> ranked(calcRows);
	std::iota(ranked.begin(), ranked.end(), 0);
	std::stable_sort(ranked.begin(), ranked.end(), [&](int a, int b) { return smooth[a] > smooth[b]; });
	Profile p;
	for (int n : ranked)
	{
		const double peak = smooth[n];
		const bool localPeak = n > 0 && n < calcRows - 1 && peak >= smooth[n - 1] && peak >= smooth[n + 1];
		if (localPeak && peak >= total / calcRows * c.nodeRatio && (int)p.nodeLo.size() < c.nodes)
		{
			int a = n, b = n;
			while (a > 0 && smooth[a - 1] >= peak * c.nodeEdge) a -= 1;
			while (b < calcRows - 1 && smooth[b + 1] >= peak * c.nodeEdge) b += 1;
			const double lower = bottom + a * step;
			const double upper = bottom + (b + 1) * step;
			bool duplicate = false;
			for (size_t j = 0; j < p.nodeLo.size(); ++j)
				if (lower <= p.nodeHi[j] && upper >= p.nodeLo[j])
					duplicate = true;
			if (!duplicate) { p.nodeLo.push_back(lower); p.nodeHi.push_back(upper); }
		}
	}
	const Session& firstDay = S.sessions[firstIndex];
	const Session& lastDay = S.sessions[lastIndex];
	for (int n = (int)S.profiles.size() - 1; n >= 0; --n)
		if (S.profiles[n].family == family && S.profiles[n].finish == lastDay.finish)
			S.profiles.erase(S.profiles.begin() + n);
	p.family = family;
	p.first = firstDay.first;
	p.finish = lastDay.finish;
	p.bottom = bottom;
	p.step = step;
	p.rows = std::move(raw);
	p.poc = poc; p.val = lo; p.vah = hi;
	S.profiles.push_back(std::move(p));
	const int limit = family == "PD" ? c.days : family == "PW" ? c.weeks : 1;
	int count = 0;
	for (const Profile& q : S.profiles) if (q.family == family) ++count;
	while (count > limit)
	{
		size_t idx = 0;
		while (S.profiles[idx].family != family) ++idx;
		S.profiles.erase(S.profiles.begin() + idx);
		--count;
	}
	S.version += 1;
}

// Pine f_group()
static void Group(State& S, const Settings& c, bool monthly, int key, const std::string& name)
{
	int first = -1, last = -1;
	for (int n = 0; n < (int)S.sessions.size(); ++n)
		if ((monthly ? S.sessions[n].month : S.sessions[n].week) == key)
		{
			if (first < 0) first = n;
			last = n;
		}
	if (first >= 0 && (first > 0 || (int)S.sessions.size() < c.archive))
		Store(S, c, name, first, last);
}

// Pine f_complete()
static void Complete(State& S, const Settings& c, Session& d, int keyDow)
{
	if (d.closed)
		return;
	d.closed = true;
	if (!(d.full && !d.bins.empty()))
		return;
	S.sessions.push_back(d);
	while ((int)S.sessions.size() > c.archive)
		S.sessions.pop_front();
	S.version += 1;
	const int last = (int)S.sessions.size() - 1;
	if (c.iD)
		Store(S, c, "PD", last, last);
	if (c.i5 && S.sessions.size() >= 5)
		Store(S, c, "5D", last - 4, last);
	if (c.iLong && (int)S.sessions.size() >= c.longDays)
		Store(S, c, std::to_string(c.longDays) + "D", last - c.longDays + 1, last);
	if (c.iW && S.weekKnown && keyDow == 5)   // dayofweek(d.key, NY) == friday
		Group(S, c, false, d.week, "PW");
}

} // namespace dvp_z10

enum InputIndex
{
	IN_D = 0, IN_W, IN_M, IN_5, IN_LONG, IN_LONG_DAYS,
	IN_DAYS, IN_WEEKS, IN_EXTEND_HISTORY, IN_ARCHIVE,
	IN_TICKS, IN_ROWS, IN_VA, IN_NODE_RATIO, IN_NODE_EDGE, IN_NODES,
	IN_DH, IN_DL, IN_DN, IN_WH, IN_WL, IN_WN, IN_MH, IN_ML, IN_MN, IN_5H, IN_5L, IN_5N, IN_LH, IN_LL, IN_LN,
	IN_WIDTH, IN_ROW_GAP, IN_AHEAD, IN_NODE_SIZE, IN_NODE_SHAPE,
	IN_LABELS, IN_PRICES, IN_TEXT, IN_FILL, IN_ZONE, IN_DC, IN_WC, IN_MC, IN_5C, IN_LC, IN_PANEL, IN_PANEL_TEXT,
	IN_SOURCE_CHART,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

const int MAX_BOXES = 500;
const int MAX_LINES = 150;
const int MAX_LABELS = 150;
const int SLOT_BOXES = 0;
const int SLOT_LINES = SLOT_BOXES + MAX_BOXES;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_PANEL = SLOT_LABELS + MAX_LABELS;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slots");

SCSFExport scsf_DevelopedVolumeProfilePlus_z10(SCStudyInterfaceRef sc)
{
	using namespace dvp_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedBoxes = sc.GetPersistentInt(2);
	int& r_UsedLines = sc.GetPersistentInt(3);
	int& r_UsedLabels = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	int& r_SigVersion = sc.GetPersistentInt(6);
	int& r_SigLast = sc.GetPersistentInt(7);
	int& r_SigFirstVis = sc.GetPersistentInt(8);
	int& r_SigLastVis = sc.GetPersistentInt(9);
	int& r_ErrorLogged = sc.GetPersistentInt(10);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "Developed Volume Profile Plus z1.0";
		sc.StudyDescription = "Port of Developed Volume Profile Plus (DVP+, Pine v6) by arleay (@arleaynt). Completed day / week / month / rolling session volume profiles with POC, value area and HVNs.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_D].Name = "01 Periods: Previous day";
		sc.Input[IN_D].SetYesNo(1);
		sc.Input[IN_W].Name = "01 Periods: Previous week";
		sc.Input[IN_W].SetYesNo(0);
		sc.Input[IN_M].Name = "01 Periods: Previous month";
		sc.Input[IN_M].SetYesNo(0);
		sc.Input[IN_5].Name = "01 Periods: 5 completed sessions";
		sc.Input[IN_5].SetYesNo(1);
		sc.Input[IN_LONG].Name = "01 Periods: 20 / 30 completed sessions";
		sc.Input[IN_LONG].SetYesNo(0);
		sc.Input[IN_LONG_DAYS].Name = "01 Periods: Long rolling window";
		sc.Input[IN_LONG_DAYS].SetCustomInputStrings("20;30");
		sc.Input[IN_LONG_DAYS].SetCustomInputIndex(0);

		sc.Input[IN_DAYS].Name = "02 History: Daily profiles kept";
		sc.Input[IN_DAYS].SetInt(1); sc.Input[IN_DAYS].SetIntLimits(1, 5);
		sc.Input[IN_WEEKS].Name = "02 History: Weekly profiles kept";
		sc.Input[IN_WEEKS].SetInt(1); sc.Input[IN_WEEKS].SetIntLimits(1, 3);
		sc.Input[IN_EXTEND_HISTORY].Name = "02 History: Extend older daily / weekly levels";
		sc.Input[IN_EXTEND_HISTORY].SetYesNo(0);
		sc.Input[IN_ARCHIVE].Name = "02 History: Completed sessions stored";
		sc.Input[IN_ARCHIVE].SetInt(55); sc.Input[IN_ARCHIVE].SetIntLimits(35, 65);

		sc.Input[IN_TICKS].Name = "03 Calculation: Accumulation row (ticks)";
		sc.Input[IN_TICKS].SetInt(4); sc.Input[IN_TICKS].SetIntLimits(1, 1000);
		sc.Input[IN_ROWS].Name = "03 Calculation: Profile rows";
		sc.Input[IN_ROWS].SetInt(300); sc.Input[IN_ROWS].SetIntLimits(32, 500);
		sc.Input[IN_VA].Name = "03 Calculation: Value area (%)";
		sc.Input[IN_VA].SetFloat(70); sc.Input[IN_VA].SetFloatLimits(50, 95);
		sc.Input[IN_NODE_RATIO].Name = "03 Calculation: HVN minimum / average volume";
		sc.Input[IN_NODE_RATIO].SetFloat(1.35f); sc.Input[IN_NODE_RATIO].SetFloatLimits(1, 1000);
		sc.Input[IN_NODE_EDGE].Name = "03 Calculation: HVN shoulder fraction";
		sc.Input[IN_NODE_EDGE].SetFloat(0.85f); sc.Input[IN_NODE_EDGE].SetFloatLimits(0.1f, 0.95f);
		sc.Input[IN_NODES].Name = "03 Calculation: HVNs per profile";
		sc.Input[IN_NODES].SetInt(3); sc.Input[IN_NODES].SetIntLimits(1, 5);

		const char* comp[15] = {
			"Day histogram", "Day POC / VA levels", "Day HVNs",
			"Week histogram", "Week POC / VA levels", "Week HVNs",
			"Month histogram", "Month POC / VA levels", "Month HVNs",
			"5-day histogram", "5-day POC / VA levels", "5-day HVNs",
			"Long rolling histogram", "Long rolling POC / VA levels", "Long rolling HVNs" };
		static std::string compNames[15];
		for (int k = 0; k < 15; ++k)
		{
			compNames[k] = std::string("04 Components: ") + comp[k];
			sc.Input[IN_DH + k].Name = compNames[k].c_str();
			sc.Input[IN_DH + k].SetYesNo(1);
		}

		sc.Input[IN_WIDTH].Name = "05 Layout: Histogram width (% of profile period)";
		sc.Input[IN_WIDTH].SetFloat(25); sc.Input[IN_WIDTH].SetFloatLimits(1, 100);
		sc.Input[IN_ROW_GAP].Name = "05 Layout: Histogram row gap (%)";
		sc.Input[IN_ROW_GAP].SetFloat(8); sc.Input[IN_ROW_GAP].SetFloatLimits(0, 50);
		sc.Input[IN_AHEAD].Name = "05 Layout: Right endpoint ahead (chart bars)";
		sc.Input[IN_AHEAD].SetInt(8); sc.Input[IN_AHEAD].SetIntLimits(0, 50);
		sc.Input[IN_NODE_SIZE].Name = "05 Layout: HVN height multiplier";
		sc.Input[IN_NODE_SIZE].SetFloat(1); sc.Input[IN_NODE_SIZE].SetFloatLimits(0.1f, 3);
		sc.Input[IN_NODE_SHAPE].Name = "05 Layout: HVN shape";
		sc.Input[IN_NODE_SHAPE].SetCustomInputStrings("Zone;Midline");
		sc.Input[IN_NODE_SHAPE].SetCustomInputIndex(0);

		sc.Input[IN_LABELS].Name = "06 Style: Labels";
		sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_PRICES].Name = "06 Style: Price text";
		sc.Input[IN_PRICES].SetYesNo(0);
		sc.Input[IN_TEXT].Name = "06 Style: Label size";
		sc.Input[IN_TEXT].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_TEXT].SetCustomInputIndex(1);
		sc.Input[IN_FILL].Name = "06 Style: Value histogram transparency";
		sc.Input[IN_FILL].SetInt(45); sc.Input[IN_FILL].SetIntLimits(0, 95);
		sc.Input[IN_ZONE].Name = "06 Style: HVN transparency";
		sc.Input[IN_ZONE].SetInt(88); sc.Input[IN_ZONE].SetIntLimits(0, 98);
		sc.Input[IN_DC].Name = "06 Style: Day";
		sc.Input[IN_DC].SetColor(RGB(0x56, 0x8A, 0xA9));
		sc.Input[IN_WC].Name = "06 Style: Week";
		sc.Input[IN_WC].SetColor(RGB(0xA7, 0x84, 0x5B));
		sc.Input[IN_MC].Name = "06 Style: Month";
		sc.Input[IN_MC].SetColor(RGB(0x9A, 0x6B, 0x9C));
		sc.Input[IN_5C].Name = "06 Style: 5-day";
		sc.Input[IN_5C].SetColor(RGB(0x4F, 0x85, 0x80));
		sc.Input[IN_LC].Name = "06 Style: 20 / 30-day";
		sc.Input[IN_LC].SetColor(RGB(0x8B, 0x80, 0x59));
		sc.Input[IN_PANEL].Name = "06 Style: Data status panel";
		sc.Input[IN_PANEL].SetYesNo(0);
		sc.Input[IN_PANEL_TEXT].Name = "06 Style: Data status panel text color";
		sc.Input[IN_PANEL_TEXT].SetColor(RGB(0x78, 0x7B, 0x86));

		sc.Input[IN_SOURCE_CHART].Name = "07 1-minute source chart number (0 = this chart's bars)";
		sc.Input[IN_SOURCE_CHART].SetInt(0); sc.Input[IN_SOURCE_CHART].SetIntLimits(0, 1000);
		return;
	}

	if (sc.LastCallToFunction)
	{
		if (r_State != nullptr) { delete static_cast<State*>(r_State); r_State = nullptr; }
		return;
	}

	// ---- inputs ----
	Settings cfg;
	cfg.iD = sc.Input[IN_D].GetYesNo() != 0;
	cfg.iW = sc.Input[IN_W].GetYesNo() != 0;
	cfg.iM = sc.Input[IN_M].GetYesNo() != 0;
	cfg.i5 = sc.Input[IN_5].GetYesNo() != 0;
	cfg.iLong = sc.Input[IN_LONG].GetYesNo() != 0;
	cfg.longDays = (int)sc.Input[IN_LONG_DAYS].GetIndex() == 1 ? 30 : 20;
	cfg.days = sc.Input[IN_DAYS].GetInt();
	cfg.weeks = sc.Input[IN_WEEKS].GetInt();
	const bool extendHistory = sc.Input[IN_EXTEND_HISTORY].GetYesNo() != 0;
	cfg.archive = sc.Input[IN_ARCHIVE].GetInt();
	const int ticks = sc.Input[IN_TICKS].GetInt();
	cfg.rows = sc.Input[IN_ROWS].GetInt();
	cfg.va = sc.Input[IN_VA].GetFloat();
	cfg.nodeRatio = sc.Input[IN_NODE_RATIO].GetFloat();
	cfg.nodeEdge = sc.Input[IN_NODE_EDGE].GetFloat();
	cfg.nodes = sc.Input[IN_NODES].GetInt();
	bool comp[15];
	for (int k = 0; k < 15; ++k) comp[k] = sc.Input[IN_DH + k].GetYesNo() != 0;
	const double widthPct = sc.Input[IN_WIDTH].GetFloat();
	const double rowGap = sc.Input[IN_ROW_GAP].GetFloat();
	const int ahead = sc.Input[IN_AHEAD].GetInt();
	const double nodeSize = sc.Input[IN_NODE_SIZE].GetFloat();
	const bool zoneShape = (int)sc.Input[IN_NODE_SHAPE].GetIndex() == 0;
	const bool showLabels = sc.Input[IN_LABELS].GetYesNo() != 0;
	const bool showPrices = sc.Input[IN_PRICES].GetYesNo() != 0;
	static const int TEXT_SIZE[5] = { 7, 9, 11, 14, 20 };
	const int fontSize = TEXT_SIZE[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TEXT].GetIndex()))];
	const int fillTransp = sc.Input[IN_FILL].GetInt();
	const int zoneTransp = sc.Input[IN_ZONE].GetInt();
	const COLORREF famColor[5] = { sc.Input[IN_DC].GetColor(), sc.Input[IN_WC].GetColor(), sc.Input[IN_MC].GetColor(), sc.Input[IN_5C].GetColor(), sc.Input[IN_LC].GetColor() };
	const bool showPanel = sc.Input[IN_PANEL].GetYesNo() != 0;
	const COLORREF panelText = sc.Input[IN_PANEL_TEXT].GetColor();
	const int sourceChart = sc.Input[IN_SOURCE_CHART].GetInt();

	cfg.binSize = sc.TickSize * ticks;
	const int chartSeconds = sc.SecondsPerBar;
	const bool chartOK = chartSeconds >= 60 && chartSeconds < 86400;   // timeframe.isintraday and >= 1 minute
	const bool useSource = chartOK && chartSeconds != 60 && sourceChart > 0;

	if (r_State == nullptr) r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
	{
		S.Reset();
		r_ErrorLogged = 0;
	}

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;
	const int lineBase = 75000000 + 12 * 1000000 + sc.StudyGraphInstanceID * 10000;
	auto deleteAll = [&]() {
		for (int k = 0; k < SLOT_TOTAL; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		r_UsedBoxes = r_UsedLines = r_UsedLabels = r_UsedPanel = 0;
	};

	// ---- Pine f_minute() ----
	auto feed = [&](const SCDateTime& stampDT, const SCDateTime& finishDT, double highPrice, double lowPrice, double vol) {
		if (S.error) return;
		const int64_t stamp = ToSec(stampDT);
		if (S.hasSeen && stamp <= S.seen) return;
		const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(stampDT, TIMEZONE_NEW_YORK);
		const int nyHour = ny.GetHour(), nyMinute = ny.GetMinute();
		const int keyDate = ny.GetDate() + (nyHour >= 17 ? 1 : 0);
		const SCDateTime keyNYDT((double)keyDate + 17.0 / 24.0);
		const int64_t keyNY = ToSec(keyNYDT);
		const SCDateTime keyDay((double)keyDate);
		const int y = keyDay.GetYear(), mo = keyDay.GetMonth(), dd = keyDay.GetDay();
		const int dow = keyDay.GetDayOfWeek();   // 0 = Sunday
		const int wk = y * 100 + IsoWeek(y, mo, dd, dow == 0 ? 7 : dow);
		const int mon = y * 100 + mo;
		if (!S.hasDay || S.day.keyNY != keyNY)
		{
			const bool hadDay = S.hasDay;
			if (hadDay)
			{
				const int prevDow = SCDateTime((double)(S.day.keyNY / 86400)).GetDayOfWeek();
				Complete(S, cfg, S.day, prevDow);
			}
			if (S.hasWeek && wk != S.week)
			{
				if (cfg.iW && S.weekKnown)
					Group(S, cfg, false, S.week, "PW");
				S.weekKnown = true;
			}
			if (S.hasMonth && mon != S.month)
			{
				if (cfg.iM && S.monthKnown)
					Group(S, cfg, true, S.month, "M");
				S.monthKnown = true;
			}
			S.week = wk; S.hasWeek = true;
			S.month = mon; S.hasMonth = true;
			Session d;
			d.keyNY = keyNY;
			d.week = wk;
			d.month = mon;
			d.first = stamp;
			d.finish = ToSec(sc.ConvertDateTimeToChartTimeZone(keyNYDT, TIMEZONE_NEW_YORK));
			d.full = hadDay || (nyHour == 18 && nyMinute == 0);
			S.day = std::move(d);
			S.hasDay = true;
		}
		if (!S.day.closed && vol > 0 && cfg.binSize > 0)
		{
			const int64_t first = (int64_t)std::floor(lowPrice / cfg.binSize);
			const int64_t lastRow = (int64_t)std::floor(highPrice / cfg.binSize);
			if (lastRow - first > 5000 || S.day.bins.size() > 20000)
			{
				S.error = true;   // Pine runtime.error
				return;
			}
			const double span = highPrice - lowPrice;
			for (int64_t row = first; row <= lastRow; ++row)
			{
				const double overlap = span > 0 ? (std::max)(0.0, (std::min)(highPrice, (row + 1) * cfg.binSize) - (std::max)(lowPrice, row * cfg.binSize)) / span : 1.0;
				S.day.bins[row] += vol * overlap;
			}
		}
		const SCDateTime finishNY = sc.ConvertDateTimeFromChartTimeZone(finishDT, TIMEZONE_NEW_YORK);
		if (ToSec(finishNY) >= S.day.keyNY)
		{
			const int keyDow = SCDateTime((double)(S.day.keyNY / 86400)).GetDayOfWeek();
			Complete(S, cfg, S.day, keyDow);
		}
		S.seen = stamp; S.hasSeen = true;
	};

	// ---- closed bars ----
	SCGraphData srcData;
	SCDateTimeArray srcDT;
	int srcSize = 0;
	if (useSource)
	{
		sc.GetChartBaseData(sourceChart, srcData);
		sc.GetChartDateTimeArray(sourceChart, srcDT);
		srcSize = (std::min)(srcData[SC_HIGH].GetArraySize(), srcDT.GetArraySize());
	}
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed && !S.error; ++i)
	{
		if (chartOK && !useSource)
		{
			const SCDateTime t = sc.BaseDateTimeIn[i];
			feed(t, SCDateTime(t.GetAsDouble() + chartSeconds / 86400.0), sc.High[i], sc.Low[i], sc.Volume[i]);
		}
		else if (useSource)
		{
			// Pine request.security_lower_tf("1"): the 1-minute bars inside chart bar i
			const SCDateTime barStart = sc.BaseDateTimeIn[i];
			const SCDateTime barEnd = sc.BaseDateTimeIn[i + 1];
			if (srcSize <= 0 || srcDT[srcSize - 1] < barEnd)
				break;   // source chart has not reached this bar yet
			while (S.srcIndex < srcSize && srcDT[S.srcIndex] < barEnd)
			{
				const int j = S.srcIndex++;
				if (srcDT[j] < barStart)
					continue;
				feed(srcDT[j], SCDateTime(srcDT[j].GetAsDouble() + 60.0 / 86400.0), srcData[SC_HIGH][j], srcData[SC_LOW][j], srcData[SC_VOLUME][j]);
			}
		}
		S.lastDone = i;
	}

	if (S.error)
	{
		if (!r_ErrorLogged)
		{
			sc.AddMessageToLog("Developed Volume Profile Plus z1.0: Increase Accumulation row ticks: source range exceeds the storage limit.", 1);
			r_ErrorLogged = 1;
			deleteAll();
		}
		return;
	}

	// ---- HideStudy ----
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
			deleteAll();
		r_PreviousHideState = 1;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	// ---- redraw only when something it depends on changed (Pine barstate.islast block) ----
	const int firstVis = sc.IndexOfFirstVisibleBar;
	const int lastVis = sc.IndexOfLastVisibleBar;
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	if (!fullSweep && r_SigVersion == S.version && r_SigLast == last && r_SigFirstVis == firstVis && r_SigLastVis == lastVis)
		return;
	r_SigVersion = S.version;
	r_SigLast = last;
	r_SigFirstVis = firstVis;
	r_SigLastVis = lastVis;

	const COLORREF bg = [&]() { uint32_t c = 0, w = 0; SubgraphLineStyles ls = LINESTYLE_SOLID; sc.GetGraphicsSetting(sc.ChartNumber, n_ACSIL::GRAPHICS_SETTING_CHART_BACKGROUND, c, w, ls); return (COLORREF)c; }();
	const bool visKnown = lastVis > firstVis && lastVis <= last && firstVis >= 0;
	const int64_t leftVisible = visKnown ? ToSec(sc.BaseDateTimeIn[firstVis]) : INT64_MIN;
	const int64_t rightVisible = visKnown ? ToSec(sc.BaseDateTimeIn[lastVis]) : INT64_MAX;
	const int64_t timeNow = ToSec(sc.BaseDateTimeIn[last]);

	auto famIndex = [](const std::string& f) { return f == "PD" ? 0 : f == "PW" ? 1 : f == "M" ? 2 : f == "5D" ? 3 : 4; };

	struct BoxSpec { int64_t x1, x2; double top, bot; COLORREF col; int transp; };
	struct LineSpec { int64_t x1, x2; double y; COLORREF col; int width; };
	struct LabelSpec { int64_t x; double y; std::string text; COLORREF col; bool left; };
	std::vector<BoxSpec> boxes;
	std::vector<LineSpec> lines;
	std::vector<LabelSpec> labels;

	int visibleHistograms = 0;
	for (const Profile& p : S.profiles)
	{
		const int f = famIndex(p.family);
		const int64_t histEnd = p.first + (int64_t)((p.finish - p.first) * widthPct / 100);
		if (comp[f * 3] && histEnd >= leftVisible && p.first <= rightVisible)
			visibleHistograms += 1;
	}
	const int rowBudget = (int)(440 / (std::max)(1, visibleHistograms));

	auto level = [&](double price, const std::string& caption, int64_t left, int64_t right, COLORREF ink, int width) {
		lines.push_back(LineSpec{ left, right, price, ink, width });
		if (showLabels)
		{
			std::string txt = caption;
			if (showPrices) txt += std::string(" ") + sc.FormatGraphValue(price, sc.BaseGraphValueFormat).GetChars();
			labels.push_back(LabelSpec{ right, price, txt, ink, true });
		}
	};

	for (const Profile& p : S.profiles)
	{
		const int f = famIndex(p.family);
		const COLORREF ink = famColor[f];
		const bool hist = comp[f * 3], levels = comp[f * 3 + 1], nodes = comp[f * 3 + 2];
		bool latest = true;
		for (const Profile& o : S.profiles)
			if (o.family == p.family && o.finish > p.finish)
				latest = false;
		const int64_t right = latest || extendHistory ? timeNow + (int64_t)ahead * chartSeconds : p.finish;
		const int64_t width = (int64_t)((p.finish - p.first) * widthPct / 100);
		const int calcRows = (int)p.rows.size();
		const int renderRows = (std::min)(calcRows, rowBudget);
		const bool histVisible = p.first + width >= leftVisible && p.first <= rightVisible;
		if (hist && histVisible && renderRows > 0)
		{
			std::vector<double> drawVol(renderRows, 0.0);
			for (int n = 0; n < calcRows; ++n)
			{
				const int row = (std::min)(renderRows - 1, (int)((int64_t)n * renderRows / calcRows));
				drawVol[row] += p.rows[n];
			}
			const double biggest = *std::max_element(drawVol.begin(), drawVol.end());
			for (int row = 0; row < renderRows; ++row)
			{
				const double lower = p.bottom + row * p.step * calcRows / renderRows;
				const double upper = p.bottom + (row + 1) * p.step * calcRows / renderRows;
				const double mid = (lower + upper) / 2;
				const bool value = mid >= p.bottom + p.val * p.step && mid <= p.bottom + (p.vah + 1) * p.step;
				const int64_t endTime = p.first + (biggest > 0 ? (int64_t)(width * drawVol[row] / biggest) : 0);
				boxes.push_back(BoxSpec{ p.first, endTime, upper - (upper - lower) * rowGap / 200, lower + (upper - lower) * rowGap / 200, ink, value ? fillTransp : (std::min)(95, fillTransp + 30) });
			}
		}
		if (levels)
		{
			level(p.bottom + (p.poc + 0.5) * p.step, p.family + " POC", p.first, right, ink, 2);
			level(p.bottom + p.val * p.step, p.family + " VAL", p.first, right, ink, 1);
			level(p.bottom + (p.vah + 1) * p.step, p.family + " VAH", p.first, right, ink, 1);
		}
		if (nodes)
		{
			for (size_t n = 0; n < p.nodeLo.size(); ++n)
			{
				const double mid = (p.nodeLo[n] + p.nodeHi[n]) / 2;
				const double half = (p.nodeHi[n] - p.nodeLo[n]) * 0.5 * nodeSize;
				if (zoneShape)
					boxes.push_back(BoxSpec{ p.first, right, mid + half, mid - half, ink, zoneTransp });
				else
					lines.push_back(LineSpec{ p.first, right, mid, Fade(ink, bg, 35), 1 });
				if (showLabels)
				{
					const std::string tag = (f == 0 ? std::string("D") : f == 1 ? std::string("W") : p.family) + " HVN";
					labels.push_back(LabelSpec{ right, mid, tag, Fade(ink, bg, 20), false });
				}
			}
		}
	}

	// emit the newest N of each kind (Pine max_*_count drops the oldest)
	int usedBoxes = 0, usedLines = 0, usedLabels = 0;
	for (size_t k = boxes.size() > (size_t)MAX_BOXES ? boxes.size() - MAX_BOXES : 0; k < boxes.size(); ++k)
	{
		const BoxSpec& b = boxes[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = FromSec(b.x1);
		t.EndDateTime = FromSec(b.x2);
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.col;            // Pine border_color = na
		t.SecondaryColor = b.col;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	}
	for (size_t k = lines.size() > (size_t)MAX_LINES ? lines.size() - MAX_LINES : 0; k < lines.size(); ++k)
	{
		const LineSpec& l = lines[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_LINE;
		t.LineNumber = lineBase + SLOT_LINES + usedLines;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = FromSec(l.x1);
		t.EndDateTime = FromSec(l.x2);
		t.BeginValue = l.y;
		t.EndValue = l.y;
		t.Color = l.col;
		t.LineWidth = l.width;
		t.LineStyle = LINESTYLE_SOLID;
		sc.UseTool(t);
		++usedLines;
	}
	for (size_t k = labels.size() > (size_t)MAX_LABELS ? labels.size() - MAX_LABELS : 0; k < labels.size(); ++k)
	{
		const LabelSpec& l = labels[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = FromSec(l.x);
		t.BeginValue = l.y;
		t.Text = l.text.c_str();
		t.Color = l.col;
		t.TransparentLabelBackground = 1;   // Pine color.new(ink, 100)
		t.FontSize = fontSize;
		t.FontFace = "Consolas";            // font.family_monospace
		t.TextAlignment = (l.left ? DT_LEFT : DT_RIGHT) | DT_VCENTER;   // label.style_label_left / _right
		sc.UseTool(t);
		++usedLabels;
	}

	int usedPanel = 0;
	if (showPanel)
	{
		std::string txt = chartOK ? "COMPLETED PROFILES ONLY" : "use 1m or higher intraday";
		txt += "\nStored sessions: " + std::to_string(S.sessions.size()) + " \xC2\xB7 draw rows: " + std::to_string((std::min)(cfg.rows, rowBudget));
		txt += "\nfree \xC2\xB7 @arleaynt";
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		t.BeginDateTime = 98.0;
		t.BeginValue = 98.0;
		t.TextAlignment = DT_RIGHT | DT_TOP;
		t.Text = txt.c_str();
		t.Color = panelText;
		t.TransparentLabelBackground = 1;
		t.FontSize = 7;   // size.tiny
		t.FontFace = "Consolas";
		sc.UseTool(t);
		usedPanel = 1;
	}

	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		const int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_LINES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_LABELS);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedBoxes = usedBoxes;
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedPanel = usedPanel;
}
