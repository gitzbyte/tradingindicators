#include "sierrachart.h"
SCDLLName("OHLC Stat Map z1.1")

/*
  OHLC Stat Map  -  Sierra Chart ACSIL port, version z1.1

  Original: "OHLC Stat Map" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/ohlc-stat-map/ohlc-stat-map.pine in this repository.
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
                       - Alerts now pass the bar index to sc.SetAlert, so
                         they fire on the bar that triggered them (the study
                         loops over bars itself, and the short form uses
                         sc.Index).
                       - On charts that use Sierra's evening session, the
                         timeframe candles (intraday, daily, weekly,
                         monthly) now start at the evening session start,
                         where Sierra begins the trading day. Charts without
                         an evening session are unchanged.

  How the port maps the Pine script
    - Timeframe slots: Pine time(tf) / time_close(tf) and request.security(tf,
      f_tfStats(), lookahead_on) are rebuilt from the chart's own bars. Each
      timeframe candle gets its official open / close time from the chart
      session (intraday candles aligned to the session start, D = trading day,
      W = Monday-Friday trading days, M = calendar month). On the first chart
      bar of a candle the manipulation / distribution statistics of the
      completed candles are computed with the same code as f_tfStats().
    - Session slots, weekdays, the midnight open and time labels use the
      selected time zone through Sierra's time zone conversion.
    - Slots, snapshots, pools and the midnight open are updated once per closed
      bar (Pine barstate.isconfirmed). Drawings and the table are rebuilt on
      every update of the last bar (Pine barstate.islast), keeping the newest
      objects if a Pine limit (500 lines, 500 labels, 200 boxes) is exceeded.

  Differences from the Pine version (Sierra has no direct equivalent)
    - Timeframe statistics only use candles inside the loaded chart history
      (TradingView reads up to "Sample size" candles of that timeframe from the
      server); the first, usually partial, candle is in the sample. Candle
      boundaries follow the chart's session times (sc.StartTime1 / EndTime1,
      or the evening start time when the evening session is used) instead of
      the exchange session.
    - Previous day / week liquidity (Pine request.security "D" / "W") is built
      from chart bars by trading-day date and Monday weeks; the first loaded
      day (week) has no level.
    - Timeframes are minute inputs: >= 43200 = monthly, >= 10080 = weekly,
      >= 1440 = daily, otherwise intraday minutes. Sessions are start / end
      hhmm inputs. "Europe/Berlin" uses Sierra's Brussels zone (same rules),
      "Exchange" uses the chart time zone.
    - "Line transparency" is not ported: Sierra line and text drawings have no
      alpha. The liquidity match boxes keep their 88% transparency.
    - The table is one fixed-position monospace text drawing: a hit quarter is
      shown as "#", a quarter without a hit as a middle dot; text colour is an
      input (Pine used the chart foreground colour). Tooltips are dropped; the
      invisible watermark characters are omitted, the credit row is kept.
    - Chart check: Pine chart.is_standard becomes "the chart is time based".
    - ta.pivothigh / ta.pivotlow (assumption): the centre bar must be strictly
      higher (lower) than every other bar in the window.
    - Level touch alerts (Pine alert(), once per bar close) call sc.SetAlert on
      the bar that just closed, only in real time, never on history.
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

namespace osm_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t DAY_MS = 86400000;

// Pine label styles
enum { AL_LEFT = 0, AL_RIGHT, AL_CENTER, AL_UP };

struct Slot
{
	std::string name;
	int kind = 0;                 // 0 timeframe, 1 session
	bool on = false;
	int sStart = 0, sEnd = 0;     // session minutes of day (kind 1)
	COLORREF col = 0;
	int64_t durMs = DAY_MS;
	bool live = false;
	int64_t tOpen = NA_T, tEnd = NA_T;
	double cOpen = NA_D, openP = NA_D, lastClose = NA_D, hi = NA_D, lo = NA_D;
	int64_t hiT = NA_T, loT = NA_T;
	bool fromStart = false;
	double manP = NA_D, disP = NA_D, tMan = NA_D, tDis = NA_D;
	int n = 0, nT = 0;
	std::deque<double> sMan, sDis, sTm, sTd;
	std::deque<int> sWd;
	bool hit[20] = {};
	bool touched[5] = {};
	// session time cache
	int64_t cacheKey = INT64_MIN;
	int64_t cSt = NA_T, cEn = NA_T;
	int cStWd = 0;
};

struct Snap
{
	int slotIdx; std::string name; int64_t tOpen, tEnd;
	double openP, manP, disP, tMan, tDis; int nT;
};

struct Pool { std::string name; double price; int64_t t; bool highSide; int64_t raidT; };

// timeframe candle builder + Pine f_tfStats()
struct TfAgg
{
	int kind = 0;       // 0 intraday, 1 D, 2 W, 3 M
	int sec = 86400;
	bool has = false;
	int64_t key = 0;
	int64_t tOpen = NA_T, tClose = NA_T;
	int wd = 0;         // weekday of tOpen (chart / exchange time zone)
	double o = 0, h = 0, l = 0, c = 0;
	std::deque<double> mA, dA;
	std::deque<int> wA;
	double sm = NA_D, sd = NA_D, cnt = 0, open = NA_D;
};

struct State
{
	Slot sl[6];
	TfAgg agg[3];
	std::deque<Snap> snaps;
	std::deque<Pool> pools;
	double moP = NA_D;
	int64_t moT = NA_T;
	int prevDom = -1;
	// previous day / week from chart bars
	int curDay = INT_MIN, curWeek = INT_MIN;
	double dH = NA_D, dL = NA_D, wH = NA_D, wL = NA_D;
	double pdh = NA_D, pdl = NA_D, pwh = NA_D, pwl = NA_D;
	double prevPdh = NA_D, prevPdl = NA_D, prevPwh = NA_D, prevPwl = NA_D;
	int lastDone = -1;
};

struct Inputs
{
	int mode; int tz; bool median; bool percent; int samples; bool wdOn; int minT;
	bool showO, showM, showD, extend, showT, showTL, mid, midP, hist; int histN; bool histLbl;
	bool lblFull; int lblPos; int gap;
	bool lqSwing; int lqLen; bool lqPd, lqPw; int lqMax; double lqSp; int lqWin;
	bool lqBefore, lqRange, lqRaid, lqLbl, lqBox; double lqThr; int ext;
	int lvSt, lvW, opSt; COLORREF cOpen; int tmSt; int lqSt, lqW; COLORREF cBsl, cSsl;
	bool alert;
};

// ---------- date / time helpers ----------

static void CivilFromSerial(int serial, int& y, int& m, int& d)
{
	int64_t z = (int64_t)serial - 25569 + 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const int64_t doe = z - era * 146097;
	const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const int64_t mp = (5 * doy + 2) / 153;
	d = (int)(doy - (153 * mp + 2) / 5 + 1);
	m = (int)(mp < 10 ? mp + 3 : mp - 9);
	y = (int)(yoe + era * 400 + (m <= 2 ? 1 : 0));
}

static int SerialFromCivil(int y, int m, int d)
{
	y -= m <= 2 ? 1 : 0;
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const int64_t yoe = y - era * 400;
	const int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
	const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return (int)(era * 146097 + doe - 719468 + 25569);
}

inline int DayOfWeekSun0(int serial) { return (int)(((int64_t)serial % 7 + 7 + 6) % 7); }

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

static const TimeZonesEnum TZ_LIST[] = { TIMEZONE_NEW_YORK, TIMEZONE_CHICAGO, TIMEZONE_UTC, TIMEZONE_LONDON, TIMEZONE_BRUSSELS, TIMEZONE_DUBAI, TIMEZONE_TOKYO, TIMEZONE_SYDNEY };
const int TZ_EXCHANGE = 8;

// Pine str.tostring(x, "#.##") (f_px)
static std::string Px(double x)
{
	if (naD(x)) return "-";
	char buf[64];
	snprintf(buf, sizeof(buf), "%.2f", x);
	std::string s = buf;
	if (s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s;
}

static std::string TfName(int minutes)
{
	if (minutes >= 43200) return "1M";
	if (minutes >= 10080) return "1W";
	if (minutes >= 1440) return "1D";
	return minutes % 60 == 0 ? std::to_string(minutes / 60) + "H" : std::to_string(minutes) + "m";
}

static double Avg(const std::vector<double>& v)
{
	double s = 0;
	for (double x : v) s += x;
	return s / (double)v.size();
}
static double Median(std::vector<double> v)
{
	std::sort(v.begin(), v.end());
	size_t n = v.size();
	return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

// Pine f_stat()
static double Stat(const std::deque<double>& a, const std::deque<int>& wd, int key, bool useWd, bool median)
{
	std::vector<double> f;
	for (size_t i = 0; i < a.size(); ++i)
		if (!useWd || wd[i] == key)
			f.push_back(a[i]);
	if (f.empty()) return NA_D;
	return median ? Median(f) : Avg(f);
}

// Pine f_cnt()
static int Cnt(const std::deque<int>& wd, int key, bool useWd)
{
	if (!useWd) return (int)wd.size();
	int c = 0;
	for (int w : wd) if (w == key) c += 1;
	return c;
}

inline const char* LvName(int i) { return i == 0 ? "+DIS" : i == 1 ? "-MAN" : i == 2 ? "OPEN" : i == 3 ? "+MAN" : "-DIS"; }
inline double Pr(double base, double manP, double disP, int i) { return i == 0 ? base + disP : i == 1 ? base + manP : i == 2 ? base : i == 3 ? base - manP : base - disP; }

static int Utf8Len(const std::string& s)
{
	int n = 0;
	for (unsigned char ch : s)
		if ((ch & 0xC0) != 0x80) ++n;
	return n;
}
static std::string PadR(const std::string& s, int w) { int n = Utf8Len(s); return n >= w ? s : s + std::string(w - n, ' '); }
static std::string PadC(const std::string& s, int w)
{
	int n = Utf8Len(s);
	if (n >= w) return s;
	int l = (w - n) / 2;
	return std::string(l, ' ') + s + std::string(w - n - l, ' ');
}

// ---------- drawing collection ----------

struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string tx; COLORREF c; int al; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; };

} // namespace osm_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_MODE = 0, IN_TZ, IN_METHOD, IN_UNIT, IN_SAMPLES, IN_WD, IN_MIN_T,
	IN_ON1, IN_TF1, IN_COL1, IN_ON2, IN_TF2, IN_COL2, IN_ON3, IN_TF3, IN_COL3,
	IN_S1_ON, IN_S1_NAME, IN_S1_START, IN_S1_END, IN_S1_COL,
	IN_S2_ON, IN_S2_NAME, IN_S2_START, IN_S2_END, IN_S2_COL,
	IN_S3_ON, IN_S3_NAME, IN_S3_START, IN_S3_END, IN_S3_COL,
	IN_SHOW_O, IN_SHOW_M, IN_SHOW_D, IN_EXTEND, IN_SHOW_T, IN_SHOW_TL, IN_MID, IN_MIDP, IN_HIST, IN_HIST_N, IN_HIST_LBL,
	IN_LBL_STYLE, IN_LBL_POS, IN_GAP, IN_LBL_SZ,
	IN_TAB, IN_TAB_POS, IN_TAB_SZ,
	IN_LQ_SWING, IN_LQ_LEN, IN_LQ_PD, IN_LQ_PW, IN_LQ_MAX, IN_LQ_SP, IN_LQ_WIN, IN_LQ_BEFORE, IN_LQ_RANGE,
	IN_LQ_RAID, IN_LQ_LBL, IN_LQ_BOX, IN_LQ_THR, IN_EXT,
	IN_LV_ST, IN_LV_W, IN_OP_ST, IN_C_OPEN, IN_TM_ST, IN_LQ_ST, IN_LQ_W, IN_C_BSL, IN_C_SSL,
	IN_ALERT,
	IN_TAB_COLOR,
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
const int SITE_INDEX = 38;

SCSFExport scsf_OHLCStatMap_z11(SCStudyInterfaceRef sc)
{
	using namespace osm_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	static const char* STYLE_STRINGS = "Solid;Dashed;Dotted";

	if (sc.SetDefaults)
	{
		sc.GraphName = "OHLC Stat Map z1.1";
		sc.StudyDescription = "Port of OHLC Stat Map (Pine v6) by arleay (@arleaynt). Average manipulation, distribution and timing of timeframe and session candles.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_MODE].Name = "01 Display mode";
		sc.Input[IN_MODE].SetCustomInputStrings("StatMap Levels;Liquidity Levels;Both");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_TZ].Name = "01 Timezone";
		sc.Input[IN_TZ].SetCustomInputStrings("America/New_York;America/Chicago;UTC;Europe/London;Europe/Berlin;Asia/Dubai;Asia/Tokyo;Australia/Sydney;Exchange");
		sc.Input[IN_TZ].SetCustomInputIndex(0);
		sc.Input[IN_METHOD].Name = "01 Method";
		sc.Input[IN_METHOD].SetCustomInputStrings("Mean;Median");
		sc.Input[IN_METHOD].SetCustomInputIndex(0);
		sc.Input[IN_UNIT].Name = "01 Unit";
		sc.Input[IN_UNIT].SetCustomInputStrings("Points;Percent");
		sc.Input[IN_UNIT].SetCustomInputIndex(0);
		sc.Input[IN_SAMPLES].Name = "01 Sample size (candles)";
		sc.Input[IN_SAMPLES].SetInt(500); sc.Input[IN_SAMPLES].SetIntLimits(10, 5000);
		sc.Input[IN_WD].Name = "01 Statistics by weekday (intraday)";
		sc.Input[IN_WD].SetYesNo(0);
		sc.Input[IN_MIN_T].Name = "01 Min candles for time lines";
		sc.Input[IN_MIN_T].SetInt(3); sc.Input[IN_MIN_T].SetIntLimits(1, 100);

		const int tfDef[3] = { 1440, 10080, 240 };
		for (int k = 0; k < 3; ++k)
		{
			const int base = IN_ON1 + k * 3;
			char nm[80];
			snprintf(nm, sizeof(nm), "02 Timeframe %d", k + 1);
			sc.Input[base].Name = nm;
			sc.Input[base].SetYesNo(k == 0 ? 1 : 0);
			snprintf(nm, sizeof(nm), "02 Timeframe %d (min, 1440 D, 10080 W, 43200 M)", k + 1);
			sc.Input[base + 1].Name = nm;
			sc.Input[base + 1].SetInt(tfDef[k]); sc.Input[base + 1].SetIntLimits(1, 43200);
			snprintf(nm, sizeof(nm), "02 Timeframe %d color", k + 1);
			sc.Input[base + 2].Name = nm;
			sc.Input[base + 2].SetColor(RGB(0, 0, 0));
		}
		const char* sName[3] = { "NY", "LDN", "ASIA" };
		const int sStart[3] = { 930, 800, 2000 };
		const int sEnd[3] = { 1600, 1200, 0 };
		for (int k = 0; k < 3; ++k)
		{
			const int base = IN_S1_ON + k * 5;
			char nm[80];
			snprintf(nm, sizeof(nm), "03 Session %d", k + 1);
			sc.Input[base].Name = nm;
			sc.Input[base].SetYesNo(0);
			snprintf(nm, sizeof(nm), "03 Session %d name", k + 1);
			sc.Input[base + 1].Name = nm;
			sc.Input[base + 1].SetString(sName[k]);
			snprintf(nm, sizeof(nm), "03 Session %d start (hhmm)", k + 1);
			sc.Input[base + 2].Name = nm;
			sc.Input[base + 2].SetInt(sStart[k]); sc.Input[base + 2].SetIntLimits(0, 2359);
			snprintf(nm, sizeof(nm), "03 Session %d end (hhmm)", k + 1);
			sc.Input[base + 3].Name = nm;
			sc.Input[base + 3].SetInt(sEnd[k]); sc.Input[base + 3].SetIntLimits(0, 2359);
			snprintf(nm, sizeof(nm), "03 Session %d color", k + 1);
			sc.Input[base + 4].Name = nm;
			sc.Input[base + 4].SetColor(RGB(0, 0, 0));
		}

		sc.Input[IN_SHOW_O].Name = "04 Open";
		sc.Input[IN_SHOW_O].SetYesNo(1);
		sc.Input[IN_SHOW_M].Name = "04 Manipulation";
		sc.Input[IN_SHOW_M].SetYesNo(1);
		sc.Input[IN_SHOW_D].Name = "04 Distribution";
		sc.Input[IN_SHOW_D].SetYesNo(1);
		sc.Input[IN_EXTEND].Name = "04 Extend lines to the candle close";
		sc.Input[IN_EXTEND].SetYesNo(1);
		sc.Input[IN_SHOW_T].Name = "04 Time lines";
		sc.Input[IN_SHOW_T].SetYesNo(1);
		sc.Input[IN_SHOW_TL].Name = "04 Time labels";
		sc.Input[IN_SHOW_TL].SetYesNo(1);
		sc.Input[IN_MID].Name = "04 Midnight open";
		sc.Input[IN_MID].SetYesNo(0);
		sc.Input[IN_MIDP].Name = "04 Midnight projections";
		sc.Input[IN_MIDP].SetYesNo(0);
		sc.Input[IN_HIST].Name = "04 Historical mapping";
		sc.Input[IN_HIST].SetYesNo(0);
		sc.Input[IN_HIST_N].Name = "04 Past candles per slot";
		sc.Input[IN_HIST_N].SetInt(3); sc.Input[IN_HIST_N].SetIntLimits(1, 20);
		sc.Input[IN_HIST_LBL].Name = "04 Historical labels";
		sc.Input[IN_HIST_LBL].SetYesNo(0);

		sc.Input[IN_LBL_STYLE].Name = "05 Label style";
		sc.Input[IN_LBL_STYLE].SetCustomInputStrings("Full;Short");
		sc.Input[IN_LBL_STYLE].SetCustomInputIndex(0);
		sc.Input[IN_LBL_POS].Name = "05 Label position";
		sc.Input[IN_LBL_POS].SetCustomInputStrings("Right;Left;Middle");
		sc.Input[IN_LBL_POS].SetCustomInputIndex(0);
		sc.Input[IN_GAP].Name = "05 Label gap (bars)";
		sc.Input[IN_GAP].SetInt(2); sc.Input[IN_GAP].SetIntLimits(0, 30);
		sc.Input[IN_LBL_SZ].Name = "05 Label size";
		sc.Input[IN_LBL_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_LBL_SZ].SetCustomInputIndex(0);

		sc.Input[IN_TAB].Name = "06 Show table";
		sc.Input[IN_TAB].SetYesNo(1);
		sc.Input[IN_TAB_POS].Name = "06 Position";
		sc.Input[IN_TAB_POS].SetCustomInputStrings("Top Left;Top Center;Top Right;Middle Left;Middle Center;Middle Right;Bottom Left;Bottom Center;Bottom Right");
		sc.Input[IN_TAB_POS].SetCustomInputIndex(8);
		sc.Input[IN_TAB_SZ].Name = "06 Text size";
		sc.Input[IN_TAB_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_TAB_SZ].SetCustomInputIndex(0);

		sc.Input[IN_LQ_SWING].Name = "07 Swing highs / lows";
		sc.Input[IN_LQ_SWING].SetYesNo(1);
		sc.Input[IN_LQ_LEN].Name = "07 Swing length";
		sc.Input[IN_LQ_LEN].SetInt(10); sc.Input[IN_LQ_LEN].SetIntLimits(1, 30);
		sc.Input[IN_LQ_PD].Name = "07 Previous day";
		sc.Input[IN_LQ_PD].SetYesNo(1);
		sc.Input[IN_LQ_PW].Name = "07 Previous week";
		sc.Input[IN_LQ_PW].SetYesNo(0);
		sc.Input[IN_LQ_MAX].Name = "07 Pools per side";
		sc.Input[IN_LQ_MAX].SetInt(3); sc.Input[IN_LQ_MAX].SetIntLimits(1, 20);
		sc.Input[IN_LQ_SP].Name = "07 Min spacing (% of distribution)";
		sc.Input[IN_LQ_SP].SetFloat(15.0); sc.Input[IN_LQ_SP].SetFloatLimits(0, 100);
		sc.Input[IN_LQ_WIN].Name = "07 Recent window (hours)";
		sc.Input[IN_LQ_WIN].SetInt(48); sc.Input[IN_LQ_WIN].SetIntLimits(1, 720);
		sc.Input[IN_LQ_BEFORE].Name = "07 Only liquidity from before the candle";
		sc.Input[IN_LQ_BEFORE].SetYesNo(1);
		sc.Input[IN_LQ_RANGE].Name = "07 Only inside the distribution range";
		sc.Input[IN_LQ_RANGE].SetYesNo(1);
		sc.Input[IN_LQ_RAID].Name = "07 Mark raids";
		sc.Input[IN_LQ_RAID].SetYesNo(1);
		sc.Input[IN_LQ_LBL].Name = "07 Liquidity labels";
		sc.Input[IN_LQ_LBL].SetYesNo(0);
		sc.Input[IN_LQ_BOX].Name = "07 Match boxes";
		sc.Input[IN_LQ_BOX].SetYesNo(0);
		sc.Input[IN_LQ_THR].Name = "07 Match window %";
		sc.Input[IN_LQ_THR].SetFloat(10.0); sc.Input[IN_LQ_THR].SetFloatLimits(1, 100);
		sc.Input[IN_EXT].Name = "07 Right margin (bars)";
		sc.Input[IN_EXT].SetInt(6); sc.Input[IN_EXT].SetIntLimits(1, 60);

		sc.Input[IN_LV_ST].Name = "08 Level lines";
		sc.Input[IN_LV_ST].SetCustomInputStrings(STYLE_STRINGS);
		sc.Input[IN_LV_ST].SetCustomInputIndex(2);
		sc.Input[IN_LV_W].Name = "08 Level line width";
		sc.Input[IN_LV_W].SetInt(1); sc.Input[IN_LV_W].SetIntLimits(1, 4);
		sc.Input[IN_OP_ST].Name = "08 Open line";
		sc.Input[IN_OP_ST].SetCustomInputStrings(STYLE_STRINGS);
		sc.Input[IN_OP_ST].SetCustomInputIndex(2);
		sc.Input[IN_C_OPEN].Name = "08 Open line color";
		sc.Input[IN_C_OPEN].SetColor(RGB(0, 0, 0));
		sc.Input[IN_TM_ST].Name = "08 Time lines";
		sc.Input[IN_TM_ST].SetCustomInputStrings(STYLE_STRINGS);
		sc.Input[IN_TM_ST].SetCustomInputIndex(2);
		sc.Input[IN_LQ_ST].Name = "08 Liquidity lines";
		sc.Input[IN_LQ_ST].SetCustomInputStrings(STYLE_STRINGS);
		sc.Input[IN_LQ_ST].SetCustomInputIndex(0);
		sc.Input[IN_LQ_W].Name = "08 Liquidity line width";
		sc.Input[IN_LQ_W].SetInt(1); sc.Input[IN_LQ_W].SetIntLimits(1, 4);
		sc.Input[IN_C_BSL].Name = "08 Buy-side liquidity";
		sc.Input[IN_C_BSL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_C_SSL].Name = "08 Sell-side liquidity";
		sc.Input[IN_C_SSL].SetColor(RGB(0, 0, 0));

		sc.Input[IN_ALERT].Name = "09 Level touch alerts";
		sc.Input[IN_ALERT].SetYesNo(0);

		sc.Input[IN_TAB_COLOR].Name = "10 Table text color (Sierra only)";
		sc.Input[IN_TAB_COLOR].SetColor(RGB(0x78, 0x7B, 0x86));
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
	in.mode = (int)sc.Input[IN_MODE].GetIndex();
	in.tz = (std::min)(TZ_EXCHANGE, (std::max)(0, (int)sc.Input[IN_TZ].GetIndex()));
	in.median = (int)sc.Input[IN_METHOD].GetIndex() == 1;
	in.percent = (int)sc.Input[IN_UNIT].GetIndex() == 1;
	in.samples = sc.Input[IN_SAMPLES].GetInt();
	in.wdOn = sc.Input[IN_WD].GetYesNo() != 0;
	in.minT = sc.Input[IN_MIN_T].GetInt();
	in.showO = sc.Input[IN_SHOW_O].GetYesNo() != 0;
	in.showM = sc.Input[IN_SHOW_M].GetYesNo() != 0;
	in.showD = sc.Input[IN_SHOW_D].GetYesNo() != 0;
	in.extend = sc.Input[IN_EXTEND].GetYesNo() != 0;
	in.showT = sc.Input[IN_SHOW_T].GetYesNo() != 0;
	in.showTL = sc.Input[IN_SHOW_TL].GetYesNo() != 0;
	in.mid = sc.Input[IN_MID].GetYesNo() != 0;
	in.midP = sc.Input[IN_MIDP].GetYesNo() != 0;
	in.hist = sc.Input[IN_HIST].GetYesNo() != 0;
	in.histN = sc.Input[IN_HIST_N].GetInt();
	in.histLbl = sc.Input[IN_HIST_LBL].GetYesNo() != 0;
	in.lblFull = (int)sc.Input[IN_LBL_STYLE].GetIndex() == 0;
	in.lblPos = (int)sc.Input[IN_LBL_POS].GetIndex();
	in.gap = sc.Input[IN_GAP].GetInt();
	const int lblFont = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_LBL_SZ].GetIndex()))];
	const bool tabOn = sc.Input[IN_TAB].GetYesNo() != 0;
	const int tabPos = (std::min)(8, (std::max)(0, (int)sc.Input[IN_TAB_POS].GetIndex()));
	const int tabFont = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_TAB_SZ].GetIndex()))];
	in.lqSwing = sc.Input[IN_LQ_SWING].GetYesNo() != 0;
	in.lqLen = sc.Input[IN_LQ_LEN].GetInt();
	in.lqPd = sc.Input[IN_LQ_PD].GetYesNo() != 0;
	in.lqPw = sc.Input[IN_LQ_PW].GetYesNo() != 0;
	in.lqMax = sc.Input[IN_LQ_MAX].GetInt();
	in.lqSp = sc.Input[IN_LQ_SP].GetFloat();
	in.lqWin = sc.Input[IN_LQ_WIN].GetInt();
	in.lqBefore = sc.Input[IN_LQ_BEFORE].GetYesNo() != 0;
	in.lqRange = sc.Input[IN_LQ_RANGE].GetYesNo() != 0;
	in.lqRaid = sc.Input[IN_LQ_RAID].GetYesNo() != 0;
	in.lqLbl = sc.Input[IN_LQ_LBL].GetYesNo() != 0;
	in.lqBox = sc.Input[IN_LQ_BOX].GetYesNo() != 0;
	in.lqThr = sc.Input[IN_LQ_THR].GetFloat();
	in.ext = sc.Input[IN_EXT].GetInt();
	in.lvSt = (int)sc.Input[IN_LV_ST].GetIndex();
	in.lvW = sc.Input[IN_LV_W].GetInt();
	in.opSt = (int)sc.Input[IN_OP_ST].GetIndex();
	in.cOpen = sc.Input[IN_C_OPEN].GetColor();
	in.tmSt = (int)sc.Input[IN_TM_ST].GetIndex();
	in.lqSt = (int)sc.Input[IN_LQ_ST].GetIndex();
	in.lqW = sc.Input[IN_LQ_W].GetInt();
	in.cBsl = sc.Input[IN_C_BSL].GetColor();
	in.cSsl = sc.Input[IN_C_SSL].GetColor();
	in.alert = sc.Input[IN_ALERT].GetYesNo() != 0;
	const COLORREF tabColor = sc.Input[IN_TAB_COLOR].GetColor();

	const int chartSeconds = sc.SecondsPerBar;
	const int64_t tfMs = (int64_t)chartSeconds * 1000;
	const int64_t startTol = (std::max)(tfMs * 2, (int64_t)120000);
	const bool chartOk = chartSeconds > 0;
	const int sStartSec = sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1;   // evening session starts the trading day
	const int sEndSec = sc.EndTime1;
	const bool overnightSession = sStartSec > sEndSec;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
	{
		S = State();
		for (int k = 0; k < 3; ++k)
		{
			const int base = IN_ON1 + k * 3;
			const int mins = sc.Input[base + 1].GetInt();
			TfAgg& a = S.agg[k];
			a.kind = mins >= 43200 ? 3 : mins >= 10080 ? 2 : mins >= 1440 ? 1 : 0;
			a.sec = a.kind == 3 ? 2628003 : a.kind == 2 ? 604800 : a.kind == 1 ? 86400 : mins * 60;
			Slot& s = S.sl[k];
			s.name = TfName(mins);
			s.kind = 0;
			s.on = sc.Input[base].GetYesNo() != 0 && a.sec >= chartSeconds;
			s.col = sc.Input[base + 2].GetColor();
			s.durMs = (int64_t)a.sec * 1000;
		}
		for (int k = 0; k < 3; ++k)
		{
			const int base = IN_S1_ON + k * 5;
			Slot& s = S.sl[3 + k];
			s.name = sc.Input[base + 1].GetString();
			s.kind = 1;
			s.on = sc.Input[base].GetYesNo() != 0;
			const int st = sc.Input[base + 2].GetInt(), en = sc.Input[base + 3].GetInt();
			s.sStart = (st / 100) * 60 + (std::min)(59, st % 100);
			s.sEnd = (en / 100) * 60 + (std::min)(59, en % 100);
			s.col = sc.Input[base + 4].GetColor();
			s.durMs = DAY_MS;
		}
	}

	// ---- time zone helpers ----
	auto toTz = [&](const SCDateTime& chartDT) -> SCDateTime { return in.tz == TZ_EXCHANGE ? chartDT : sc.ConvertDateTimeFromChartTimeZone(chartDT, TZ_LIST[in.tz]); };
	auto fromTz = [&](const SCDateTime& local) -> SCDateTime { return in.tz == TZ_EXCHANGE ? local : sc.ConvertDateTimeToChartTimeZone(local, TZ_LIST[in.tz]); };
	auto chartToMs = [&](const SCDateTime& chartDT) -> int64_t { return UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(chartDT, TIMEZONE_UTC)); };
	auto msToChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	auto wdInTz = [&](int64_t ms) -> int { return DayOfWeekSun0(toTz(msToChart(ms)).GetDate()); };
	// chart session start / end of a trading day, chart time zone
	auto sessStartOf = [&](int day) -> double { return (double)(overnightSession ? day - 1 : day) + sStartSec / 86400.0; };
	auto sessEndOf = [&](int day) -> double { return (double)day + (sEndSec + 1) / 86400.0; };

	const int lastClosed = sc.ArraySize - 2;
	const bool liveAlerts = in.alert && sc.UpdateStartIndex > 0 && !sc.IsFullRecalculation;

	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const SCDateTime dt = sc.BaseDateTimeIn[i];
		const int64_t time = chartToMs(dt);
		const int day = sc.GetTradingDayDate(dt);
		const SCDateTime loc = toTz(dt);
		const int locDate = loc.GetDate();
		const int clockNow = loc.GetTimeInSeconds() / 60;

		// ---- timeframe candles + f_tfStats (request.security(tf, ..., lookahead_on)) ----
		for (int k = 0; k < 3; ++k)
		{
			TfAgg& a = S.agg[k];
			int64_t key;
			if (a.kind == 0)
			{
				const int since = ((dt.GetTimeInSeconds() - sStartSec) % 86400 + 86400) % 86400;
				key = (int64_t)day * 100000 + since / (std::max)(1, a.sec);
			}
			else if (a.kind == 1)
				key = day;
			else if (a.kind == 2)
				key = day - (DayOfWeekSun0(day) + 6) % 7;
			else
			{
				int y, m, d;
				CivilFromSerial(day, y, m, d);
				key = (int64_t)y * 12 + m;
			}
			if (!a.has || key != a.key)
			{
				const int cap = sc.Input[IN_ON1 + k * 3].GetYesNo() ? in.samples : 1;   // Pine: iOn ? iSamples : 1
				if (a.has && a.c != a.o && a.o > 0)
				{
					const bool up = a.c > a.o;
					double mm = up ? a.o - a.l : a.h - a.o;
					double dd = up ? a.h - a.o : a.o - a.l;
					if (in.percent)
					{
						mm = mm / a.o * 100.0;
						dd = dd / a.o * 100.0;
					}
					a.mA.push_back(mm);
					a.dA.push_back(dd);
					a.wA.push_back(a.wd);
					while ((int)a.mA.size() > cap)
					{
						a.mA.pop_front(); a.dA.pop_front(); a.wA.pop_front();
					}
				}
				// official open / close of the new candle
				double openD, closeD;
				if (a.kind == 0)
				{
					const int since = ((dt.GetTimeInSeconds() - sStartSec) % 86400 + 86400) % 86400;
					const int idx = since / (std::max)(1, a.sec);
					openD = sessStartOf(day) + (double)idx * a.sec / 86400.0;
					closeD = openD + a.sec / 86400.0;
				}
				else if (a.kind == 1)
				{
					openD = sessStartOf(day);
					closeD = sessEndOf(day);
				}
				else if (a.kind == 2)
				{
					openD = sessStartOf((int)key);
					closeD = sessEndOf((int)key + 4);
				}
				else
				{
					int y, m, d;
					CivilFromSerial(day, y, m, d);
					const int first = SerialFromCivil(y, m, 1);
					const int next = m == 12 ? SerialFromCivil(y + 1, 1, 1) : SerialFromCivil(y, m + 1, 1);
					openD = sessStartOf(first);
					closeD = sessEndOf(next - 1);
				}
				a.has = true;
				a.key = key;
				a.tOpen = chartToMs(SCDateTime(openD));
				a.tClose = chartToMs(SCDateTime(closeD));
				a.wd = DayOfWeekSun0(SCDateTime(openD).GetDate());   // dayofweek(time): exchange (chart) time zone
				a.o = O; a.h = H; a.l = L; a.c = C;
				const bool useWd = in.wdOn && a.sec < 86400;
				const int n = (int)a.mA.size();
				a.sm = NA_D; a.sd = NA_D; a.cnt = 0;
				if (n > 0)
				{
					a.sm = Stat(a.mA, a.wA, a.wd, useWd, in.median);
					a.sd = Stat(a.dA, a.wA, a.wd, useWd, in.median);
					a.cnt = Cnt(a.wA, a.wd, useWd);
				}
				a.open = O;
			}
			else
			{
				if (H > a.h) a.h = H;
				if (L < a.l) a.l = L;
				a.c = C;
			}
		}

		// ---- sessions (f_sessStart / f_sessEnd / f_inSess) ----
		int64_t sSt[3], sEn[3]; bool sIn[3]; int sWdKey[3];
		for (int k = 0; k < 3; ++k)
		{
			Slot& s = S.sl[3 + k];
			sSt[k] = NA_T; sEn[k] = NA_T; sIn[k] = false; sWdKey[k] = 0;
			if (!s.on) continue;
			const bool overnight = s.sEnd <= s.sStart;
			const int dayOffset = overnight && clockNow < s.sEnd ? -1 : 0;
			const int64_t ck = (int64_t)locDate * 2 + (dayOffset != 0 ? 1 : 0);
			if (ck != s.cacheKey)
			{
				const int startDate = locDate + dayOffset;
				s.cSt = chartToMs(fromTz(SCDateTime((double)startDate + s.sStart / 1440.0)));
				s.cEn = chartToMs(fromTz(SCDateTime((double)startDate + (overnight ? 1 : 0) + s.sEnd / 1440.0)));
				s.cStWd = DayOfWeekSun0(startDate);
				s.cacheKey = ck;
			}
			sSt[k] = s.cSt;
			sEn[k] = s.cEn;
			sIn[k] = time >= s.cSt && time < s.cEn;
			sWdKey[k] = s.cStWd;
		}

		// ---- previous day / week (request.security "D" / "W", [1], lookahead_on) ----
		{
			const int dow = DayOfWeekSun0(day);
			const int week = day - ((dow + 6) % 7);
			if (day != S.curDay)
			{
				if (S.curDay != INT_MIN) { S.pdh = S.dH; S.pdl = S.dL; }
				S.curDay = day; S.dH = H; S.dL = L;
			}
			else
			{
				if (H > S.dH) S.dH = H;
				if (L < S.dL) S.dL = L;
			}
			if (week != S.curWeek)
			{
				if (S.curWeek != INT_MIN) { S.pwh = S.wH; S.pwl = S.wL; }
				S.curWeek = week; S.wH = H; S.wL = L;
			}
			else
			{
				if (H > S.wH) S.wH = H;
				if (L < S.wL) S.wL = L;
			}
		}

		// ---- swing pivots ----
		double lqPh = NA_D, lqPl = NA_D;
		const int ll = in.lqLen;
		if (i >= 2 * ll)
		{
			const int c = i - ll;
			bool isH = true, isL = true;
			for (int k = c - ll; k <= c + ll; ++k)
			{
				if (k == c) continue;
				if (!(sc.High[c] > sc.High[k])) isH = false;
				if (!(sc.Low[c] < sc.Low[k])) isL = false;
			}
			if (isH) lqPh = sc.High[c];
			if (isL) lqPl = sc.Low[c];
		}

		// ---- slot stepping (barstate.isconfirmed) ----
		auto hits = [&](Slot& s) {
			if (!naD(s.openP) && !naD(s.manP) && !naD(s.disP) && !naT(s.tOpen))
			{
				int q = (int)(std::min)(3.0, std::floor((double)(time - s.tOpen) / (s.durMs / 4.0)));
				if (q < 0) q = 0;
				for (int lv = 0; lv <= 4; ++lv)
				{
					const double p = Pr(s.openP, s.manP, s.disP, lv);
					if (L <= p && H >= p)
					{
						s.hit[lv * 4 + q] = true;
						if (!s.touched[lv])
						{
							s.touched[lv] = true;
							if (lv != 2 && in.alert && liveAlerts && i == lastClosed)
							{
								const std::string msg = s.name + " " + LvName(lv) + " " + Px(p) + " touched \xC2\xB7 free script by @arleaynt \xC2\xB7 if you paid for this, you were scammed :(";
								sc.SetAlert(1, i, SCString(msg.c_str()));
							}
						}
					}
				}
			}
		};
		auto begin = [&](Slot& s, int64_t tOpenNow, int64_t tEndNow, double secOpen, double secMan, double secDis, double secN, int wdKey) {
			s.live = true;
			s.tOpen = tOpenNow;
			s.tEnd = tEndNow;
			s.fromStart = time - tOpenNow <= startTol;
			s.cOpen = O;
			s.openP = naD(secOpen) ? O : secOpen;
			s.hi = H; s.lo = L;
			s.hiT = time; s.loT = time;
			s.lastClose = C;
			if (s.kind == 1 && !naT(tEndNow))
				s.durMs = (std::max)((int64_t)1, tEndNow - tOpenNow);
			for (bool& b : s.hit) b = false;
			for (bool& b : s.touched) b = false;
			const bool wdOn = in.wdOn && s.durMs < DAY_MS;
			const int key = wdKey;
			double mRaw, dRaw; int cnt;
			if (s.kind == 0 && !naD(secMan) && !naD(secDis))
			{
				mRaw = secMan; dRaw = secDis;
				cnt = naD(secN) ? 0 : (int)secN;
			}
			else
			{
				mRaw = Stat(s.sMan, s.sWd, key, wdOn, in.median);
				dRaw = Stat(s.sDis, s.sWd, key, wdOn, in.median);
				cnt = Cnt(s.sWd, key, wdOn);
			}
			s.manP = naD(mRaw) ? NA_D : (in.percent ? s.openP * mRaw / 100.0 : mRaw);
			s.disP = naD(dRaw) ? NA_D : (in.percent ? s.openP * dRaw / 100.0 : dRaw);
			s.n = cnt;
			s.tMan = Stat(s.sTm, s.sWd, key, wdOn, in.median);
			s.tDis = Stat(s.sTd, s.sWd, key, wdOn, in.median);
			s.nT = Cnt(s.sWd, key, wdOn);
		};
		auto finish = [&](Slot& s, int idx) {
			if (s.fromStart && !naD(s.cOpen) && s.cOpen > 0 && !naD(s.lastClose) && s.lastClose != s.cOpen)
			{
				const bool up = s.lastClose > s.cOpen;
				double mm = up ? s.cOpen - s.lo : s.hi - s.cOpen;
				double dd = up ? s.hi - s.cOpen : s.cOpen - s.lo;
				const int64_t tm = up ? s.loT : s.hiT;
				const int64_t td = up ? s.hiT : s.loT;
				if (in.percent)
				{
					mm = mm / s.cOpen * 100.0;
					dd = dd / s.cOpen * 100.0;
				}
				s.sMan.push_back(mm);
				s.sDis.push_back(dd);
				s.sTm.push_back((double)(tm - s.tOpen));
				s.sTd.push_back((double)(td - s.tOpen));
				s.sWd.push_back(wdInTz(s.tOpen));
				while ((int)s.sMan.size() > in.samples)
				{
					s.sMan.pop_front(); s.sDis.pop_front(); s.sTm.pop_front(); s.sTd.pop_front(); s.sWd.pop_front();
				}
			}
			if (!naD(s.manP) && !naD(s.disP) && !naT(s.tOpen) && !naD(s.openP))
			{
				S.snaps.push_back(Snap{ idx, s.name, s.tOpen, naT(s.tEnd) ? time : s.tEnd, s.openP, s.manP, s.disP, s.tMan, s.tDis, s.nT });
				if (S.snaps.size() > 120)
					S.snaps.pop_front();
			}
		};
		auto stepSlot = [&](Slot& s, int idx, int64_t tOpenNow, int64_t tEndNow, double secOpen, double secMan, double secDis, double secN, int wdKey) {
			if (!s.on) return;
			if (naT(tOpenNow))
			{
				if (s.live)
				{
					finish(s, idx);
					s.live = false;
				}
			}
			else
			{
				if (!s.live || tOpenNow != s.tOpen)
				{
					if (s.live)
						finish(s, idx);
					begin(s, tOpenNow, tEndNow, secOpen, secMan, secDis, secN, wdKey);
				}
				else
				{
					if (H > s.hi) { s.hi = H; s.hiT = time; }
					if (L < s.lo) { s.lo = L; s.loT = time; }
					s.lastClose = C;
				}
				if (!naT(tEndNow))
					s.tEnd = tEndNow;
				hits(s);
			}
		};

		for (int k = 0; k < 3; ++k)
		{
			const TfAgg& a = S.agg[k];
			const int wdKey = S.sl[k].on ? wdInTz(a.tOpen) : 0;
			stepSlot(S.sl[k], k, a.tOpen, a.tClose, a.open, a.sm, a.sd, a.cnt, wdKey);
		}
		for (int k = 0; k < 3; ++k)
			stepSlot(S.sl[3 + k], 3 + k, sIn[k] ? sSt[k] : NA_T, sEn[k], NA_D, NA_D, NA_D, NA_D, sWdKey[k]);

		// midnight open (first bar of a new day in the selected time zone)
		{
			int y, m, d;
			CivilFromSerial(locDate, y, m, d);
			if (naT(S.moT) || d != S.prevDom)
			{
				S.moP = O;
				S.moT = time;
			}
			S.prevDom = d;
		}

		// ---- liquidity pools ----
		if (in.lqSwing && !naD(lqPh))
			S.pools.push_back(Pool{ "BSL", lqPh, chartToMs(sc.BaseDateTimeIn[i - ll]), true, NA_T });
		if (in.lqSwing && !naD(lqPl))
			S.pools.push_back(Pool{ "SSL", lqPl, chartToMs(sc.BaseDateTimeIn[i - ll]), false, NA_T });
		auto nz0 = [](double v) { return naD(v) ? 0.0 : v; };
		if (in.lqPd && !naD(S.pdh) && S.pdh != nz0(S.prevPdh))
			S.pools.push_back(Pool{ "PDH", S.pdh, time, true, NA_T });
		if (in.lqPd && !naD(S.pdl) && S.pdl != nz0(S.prevPdl))
			S.pools.push_back(Pool{ "PDL", S.pdl, time, false, NA_T });
		if (in.lqPw && !naD(S.pwh) && S.pwh != nz0(S.prevPwh))
			S.pools.push_back(Pool{ "PWH", S.pwh, time, true, NA_T });
		if (in.lqPw && !naD(S.pwl) && S.pwl != nz0(S.prevPwl))
			S.pools.push_back(Pool{ "PWL", S.pwl, time, false, NA_T });
		S.prevPdh = S.pdh; S.prevPdl = S.pdl; S.prevPwh = S.pwh; S.prevPwl = S.pwl;
		while (S.pools.size() > 200)
			S.pools.pop_front();
		for (Pool& pl : S.pools)
			if (naT(pl.raidT) && (pl.highSide ? H > pl.price : L < pl.price))
				pl.raidT = time;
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
	const int64_t lastBarTime = chartToMs(sc.BaseDateTimeIn[last]);

	// ---- drawing pass (Pine: if barstate.islast) ----
	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;

	auto lblTxt = [&](const std::string& nm, int i) -> std::string {
		const char* full = i == 0 ? "+ Distribution" : i == 1 ? "\xE2\x88\x92 Manipulation" : i == 2 ? "Open" : i == 3 ? "+ Manipulation" : "\xE2\x88\x92 Distribution";
		const char* shrt = i == 0 ? "+ D" : i == 1 ? "\xE2\x88\x92 M" : i == 2 ? "O" : i == 3 ? "+ M" : "\xE2\x88\x92 D";
		return in.lblFull ? nm + "\n" + full : nm + " " + shrt;
	};
	auto ln = [&](int64_t x1, double y1, int64_t x2, double y2, COLORREF c, int st, int w) {
		lines.push_back(DLine{ x1, (std::max)(x1, x2), y1, y2, c, st, w });
	};
	auto drawLv = [&](const std::string& nm, COLORREF col, double base, double manP, double disP, int64_t x0, int64_t x1, bool lbl, bool skipOpen) {
		for (int i = 0; i <= 4; ++i)
		{
			const bool vis = i == 2 ? (in.showO && !skipOpen) : (i == 1 || i == 3) ? in.showM : in.showD;
			if (!vis) continue;
			const double p = Pr(base, manP, disP, i);
			const COLORREF c = i == 2 ? in.cOpen : col;
			ln(x0, p, x1, p, c, i == 2 ? in.opSt : in.lvSt, in.lvW);
			if (lbl)
			{
				const int64_t lx = in.lblPos == 1 ? x0 : in.lblPos == 2 ? x0 + (x1 - x0) / 2 : x1 + in.gap * tfMs;
				const int al = in.lblPos == 1 ? AL_RIGHT : in.lblPos == 2 ? AL_CENTER : AL_LEFT;
				labels.push_back(DLabel{ lx, p, lblTxt(nm, i), c, al });
			}
		}
	};
	auto hhmm = [&](int64_t ms) -> std::string {
		const SCDateTime l = toTz(msToChart(ms));
		const int secs = l.GetTimeInSeconds();
		char buf[16];
		snprintf(buf, sizeof(buf), "%02d:%02d", (secs / 3600) % 24, (secs / 60) % 60);
		return buf;
	};
	auto drawTime = [&](COLORREF col, int64_t tOpen, double base, double manP, double disP, double tMan, double tDis, int nT) {
		if (in.showT && nT >= in.minT)
		{
			if (!naD(tMan))
			{
				const int64_t xm = tOpen + (int64_t)tMan;
				ln(xm, base + manP, xm, base - manP, col, in.tmSt, 1);
				if (in.showTL)
					labels.push_back(DLabel{ xm, base - manP, hhmm(xm), col, AL_UP });
			}
			if (!naD(tDis))
			{
				const int64_t xd = tOpen + (int64_t)tDis;
				ln(xd, base + disP, xd, base - disP, col, in.tmSt, 1);
				if (in.showTL)
					labels.push_back(DLabel{ xd, base - disP, hhmm(xd), col, AL_UP });
			}
		}
	};
	auto drawLiq = [&](int64_t xr) {
		int cntH = 0, cntL = 0;
		std::vector<double> drawnH, drawnL;
		for (int k = (int)S.pools.size() - 1; k >= 0; --k)
		{
			const Pool& q = S.pools[k];
			const bool recent = lastBarTime - q.t <= (int64_t)in.lqWin * 3600000;
			const bool room = q.highSide ? cntH < in.lqMax : cntL < in.lqMax;
			if (!(recent && room)) continue;
			bool ok = false;
			std::string tagTxt;
			double thrP = NA_D, refDis = NA_D;
			for (const Slot& s : S.sl)
			{
				if (s.on && !naT(s.tOpen) && !naD(s.manP) && !naD(s.disP))
				{
					const bool inRange = !in.lqRange || (q.price <= s.openP + s.disP && q.price >= s.openP - s.disP);
					const bool before = !in.lqBefore || q.t < s.tOpen;
					if (inRange && before)
					{
						ok = true;
						if (naD(refDis))
							refDis = s.disP;
						if (tagTxt.empty())
						{
							for (int i = 0; i <= 4; ++i)
							{
								const double lv = Pr(s.openP, s.manP, s.disP, i);
								if (tagTxt.empty() && i != 2 && std::fabs(q.price - lv) <= in.lqThr / 100.0 * s.disP)
								{
									tagTxt = " \xE2\x89\x88 " + s.name + " " + LvName(i);
									thrP = in.lqThr / 100.0 * s.disP;
								}
							}
						}
					}
				}
			}
			if (!ok) continue;
			std::vector<double>& seen = q.highSide ? drawnH : drawnL;
			bool crowded = false;
			for (double v : seen)
				if (std::fabs(v - q.price) < in.lqSp / 100.0 * refDis)
					crowded = true;
			if (crowded) continue;
			seen.push_back(q.price);
			if (q.highSide) cntH += 1; else cntL += 1;
			const int64_t xe = naT(q.raidT) ? xr : q.raidT;
			const COLORREF c = q.highSide ? in.cBsl : in.cSsl;
			ln(q.t, q.price, xe, q.price, c, in.lqSt, in.lqW);
			if (in.lqLbl)
				labels.push_back(DLabel{ xe, q.price, q.name + tagTxt, c, AL_LEFT });
			if (in.lqBox && !naD(thrP))
				boxes.push_back(DBox{ q.t, (std::max)(q.t, xe), q.price + thrP, q.price - thrP, c, 88 });
			if (in.lqRaid && !naT(q.raidT))
				labels.push_back(DLabel{ xe, q.price, "x", c, AL_CENTER });
		}
	};

	auto slotReady = [](const Slot& s) { return s.on && !naT(s.tOpen) && !naD(s.manP) && !naD(s.disP) && !naD(s.openP); };

	const bool lvOn = in.mode != 1;
	const bool lqOn = in.mode != 0;
	const int64_t xr = lastBarTime + in.ext * tfMs;
	if (chartOk)
	{
		for (int si = 0; si < 6; ++si)
		{
			const Slot& s = S.sl[si];
			if (!slotReady(s)) continue;
			const int64_t xEnd = s.live ? (in.extend && !naT(s.tEnd) ? (std::max)(s.tEnd, lastBarTime) : lastBarTime + tfMs) : (naT(s.tEnd) ? lastBarTime + tfMs : s.tEnd);
			if (lvOn)
			{
				drawLv(s.name, s.col, s.openP, s.manP, s.disP, s.tOpen, xEnd, true, false);
				drawTime(s.col, s.tOpen, s.openP, s.manP, s.disP, s.tMan, s.tDis, s.nT);
				if (in.hist)
				{
					int cnt = 0;
					for (int k = (int)S.snaps.size() - 1; k >= 0; --k)
					{
						const Snap& sn = S.snaps[k];
						if (sn.slotIdx == si && cnt < in.histN && sn.tOpen != s.tOpen)
						{
							cnt += 1;
							drawLv(sn.name, s.col, sn.openP, sn.manP, sn.disP, sn.tOpen, sn.tEnd, in.histLbl, false);
							drawTime(s.col, sn.tOpen, sn.openP, sn.manP, sn.disP, sn.tMan, sn.tDis, sn.nT);
						}
					}
				}
			}
		}
		if (lvOn && in.mid && !naD(S.moP))
		{
			ln(S.moT, S.moP, xr, S.moP, in.cOpen, in.opSt, in.lvW);
			labels.push_back(DLabel{ xr, S.moP, "MO", in.cOpen, AL_LEFT });
			if (in.midP)
			{
				bool drawn = false;
				for (const Slot& s : S.sl)
				{
					if (!drawn && s.kind == 0 && s.on && s.durMs >= DAY_MS && !naD(s.manP) && !naD(s.disP))
					{
						drawn = true;
						drawLv(s.name + " MO", s.col, S.moP, s.manP, s.disP, S.moT, xr, true, true);
					}
				}
			}
		}
		if (lqOn)
			drawLiq(xr);
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto lineStyle = [](int st) { return st == 0 ? LINESTYLE_SOLID : st == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };

	const int lineFirst = (std::max)(0, (int)lines.size() - MAX_LINES);
	int usedLines = 0;
	for (int k = lineFirst; k < (int)lines.size(); ++k)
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
		t.BeginDateTime = msToChart(l.x1);
		t.EndDateTime = msToChart(l.x2);
		t.BeginValue = l.y1;
		t.EndValue = l.y2;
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
		t.BeginDateTime = msToChart(b.x1);
		t.EndDateTime = msToChart(b.x2);
		t.BeginValue = (std::max)(b.top, b.bot);
		t.EndValue = (std::min)(b.top, b.bot);
		t.Color = b.fill;   // Pine border is fully transparent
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
		t.BeginDateTime = msToChart(g.x);
		t.BeginValue = g.y;
		t.Text = g.tx.c_str();
		t.Color = g.c;
		t.FontSize = lblFont;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = g.al == AL_LEFT ? (DT_LEFT | DT_VCENTER) : g.al == AL_RIGHT ? (DT_RIGHT | DT_VCENTER) : g.al == AL_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_VCENTER);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- table ----
	int usedPanel = 0;
	int blocks = 0;
	for (const Slot& s : S.sl)
		if (slotReady(s)) blocks += 1;
	if (tabOn && chartOk && blocks > 0)
	{
		// one column group per slot: level | price | 4 quarter cells
		std::vector<std::vector<std::string>> groups;
		for (const Slot& s : S.sl)
		{
			if (!slotReady(s)) continue;
			std::vector<std::string> rowsTxt(6);
			int wPrice = 0;
			for (int i = 0; i <= 4; ++i)
				wPrice = (std::max)(wPrice, Utf8Len(Px(Pr(s.openP, s.manP, s.disP, i))));
			for (int i = 0; i <= 4; ++i)
			{
				std::string cells;
				for (int q = 0; q < 4; ++q)
					cells += s.hit[i * 4 + q] ? " #" : " \xC2\xB7";
				rowsTxt[i + 1] = PadR(LvName(i), 5) + PadC(Px(Pr(s.openP, s.manP, s.disP, i)), wPrice + 2) + cells;
			}
			int w = 0;
			for (int r = 1; r <= 5; ++r) w = (std::max)(w, Utf8Len(rowsTxt[r]));
			w = (std::max)(w, Utf8Len(s.name));
			rowsTxt[0] = PadC(s.name, w);
			for (int r = 1; r <= 5; ++r) rowsTxt[r] = PadR(rowsTxt[r], w);
			groups.push_back(rowsTxt);
		}
		std::string txt;
		int total = 0;
		for (int r = 0; r <= 5; ++r)
		{
			std::string line;
			for (size_t g = 0; g < groups.size(); ++g)
			{
				if (g > 0) line += " | ";
				line += groups[g][r];
			}
			total = (std::max)(total, Utf8Len(line));
			txt += line + "\n";
		}
		txt += PadC("free \xC2\xB7 @arleaynt on X", total);

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const int col = tabPos % 3;   // 0 left, 1 center, 2 right
		const int row = tabPos / 3;   // 0 top, 1 middle, 2 bottom
		t.BeginDateTime = col == 0 ? 2.0 : col == 1 ? 50.0 : 98.0;   // horizontal position in % of the chart width
		t.BeginValue = row == 0 ? 98.0 : row == 1 ? 50.0 : 2.0;      // vertical position in % of the region height
		t.TextAlignment = (col == 0 ? DT_LEFT : col == 1 ? DT_CENTER : DT_RIGHT) | (row == 0 ? DT_TOP : row == 1 ? DT_VCENTER : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = tabColor;
		t.FontSize = tabFont;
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
