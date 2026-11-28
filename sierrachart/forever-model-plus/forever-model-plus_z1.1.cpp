#include "sierrachart.h"
SCDLLName("Forever Model+ z1.1")

/*
  Forever Model+  -  Sierra Chart ACSIL port, version z1.1

  Original: "Forever Model+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/forever-model-plus/forever-model-plus.pine in this repository.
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
                         intraday gap-timeframe candles (and the FVGs and
                         ERL swings built from them) now start at the
                         evening session start, where Sierra begins the
                         trading day. Charts without an evening session are
                         unchanged.

  How the port maps the Pine script
    - Gap-timeframe candles (Pine request.security(htfTf, ..., lookahead_on))
      are built from the chart's own bars. Intraday gap timeframes are aligned
      to the chart session start, D uses Sierra's trading-day date, W Monday
      weeks of trading days, M calendar months of trading days. On the first
      chart bar of each new gap-timeframe candle the three completed candles
      give the FVG and the completed candles give the ERL swings, as in Pine.
    - SMT: Sierra studies cannot request another symbol. Each SMT pair is read
      from another chart of the same chartbook (sc.GetChartBaseData), set by a
      chart number input (0 = off), with the bar matched by time
      (sc.GetContainingIndexForDateTimeIndex). That chart must use the same bar
      period. Its highest/lowest of the last N bars use its own bars, like Pine.
    - Gaps, models, ERL swings and AMD cycles are updated once per closed bar
      (Pine barstate.isconfirmed). Drawings and the table are rebuilt on every
      update of the last bar (Pine barstate.islast), keeping the newest objects
      when a Pine limit (500 lines / labels / boxes) is exceeded.

  Differences from the Pine version (Sierra has no direct equivalent)
    - "SMT pair: Auto" (symbol root mapping, e.g. NQ -> ES) is not possible:
      the pair charts are always chosen by chart number. The table shows the
      symbols of those charts.
    - Gap-timeframe candles cover only the loaded chart history (the first one
      is usually partial) and follow the chart's session settings, not the
      exchange session TradingView uses. Their time is the time of the first
      chart bar inside them.
    - Timeframes are minute inputs: custom gap timeframe >= 43200 = monthly,
      >= 10080 = weekly, >= 1440 = daily.
    - Time filter blocks: sessions are start / end hhmm inputs; the time zone is
      picked from a list (Pine accepted any zone name). Europe/Berlin uses
      Sierra's Brussels zone (same offsets and DST rules).
    - Pine yloc.abovebar / belowbar markers are placed at the bar high / low.
    - Box text is a separate text drawing at the box edge. Box fills keep their
      transparency through transparency inputs. The table fill has no alpha in
      Sierra (drawn opaque). Tooltips are dropped.
    - ta.pivothigh / ta.pivotlow on the gap timeframe (assumption): the centre
      candle must be strictly higher (lower) than every other in the window.
    - Alerts: the four Pine alertconditions call sc.SetAlert on the bar that
      just closed, only in real time, when "Alerts" is enabled.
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

namespace fmp_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

// Pine label styles / placements
enum { AL_LEFT = 0, AL_UP, AL_DOWN, AL_ABOVE, AL_BELOW };

struct Gap
{
	int dir;
	double top, bot;
	int64_t t0;
	bool dead = false, smt = false, spent = false;
	int64_t endT = NA_T;
};
typedef std::shared_ptr<Gap> GapPtr;

struct Mark { int64_t t; int k; double hi, lo; };

struct Model
{
	int dir = 0;
	int state = 1;
	GapPtr g;
	int64_t tagT = NA_T; int tagBar = 0;
	int64_t smtT = NA_T; int smtBar = 0;
	double swPx = NA_D, exPx = NA_D;
	int64_t refT = NA_T; double refPx = NA_D;
	double pad = NA_D;
	int pIdx = 0; double pRef = NA_D; std::string pNm;
	int64_t obT = NA_T; int obBar = 0;
	double obLvl = NA_D, obHi = NA_D, obLo = NA_D, obBody = NA_D;
	double erl = NA_D; int64_t erlT = NA_T;
	bool rev = false;
	int64_t endT = NA_T;
	std::string why;
	std::vector<double> projPx;
	std::vector<bool> projHit;
	std::vector<Mark> marks;
};

struct HtfBar { int64_t t; double h, l; };

struct State
{
	std::deque<GapPtr> gaps;
	std::deque<Model> models;
	std::deque<double> eHiPx, eLoPx;
	std::deque<int64_t> eHiT, eLoT;
	std::deque<int64_t> amT; std::deque<int> amP; std::deque<double> amH, amL;
	double dnOpen = NA_D, upOpen = NA_D;
	// gap-timeframe candles built from chart bars
	bool hHas = false; int64_t hKey = 0; HtfBar hCur{ 0, 0, 0 };
	std::deque<HtfBar> hDone;
	// SMT history (Pine pSwLo[1] / pSwHi[1])
	bool prevSwLo1 = false, prevSwHi1 = false, prevSwLo2 = false, prevSwHi2 = false;
	// ATR(14)
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trCount = 0;
	int lastDone = -1;

	void Reset() { *this = State(); }
};

struct Inputs
{
	int bias; int sweepLen; double cisdBody; int modelBars, cisdBars, liveBars, erlLen;
	std::vector<double> projK;
	int pair1, pair2; bool inv1, inv2;
	bool useTime; bool bOn[4]; int bStart[4], bEnd[4]; int bTz[4];
	int history; bool full; int64_t lbMs;
	bool showFvg, showCe, fvgSmt, showSmt, showSweep, showOb, showProj, showErl, showMarks, showLabels;
	int fvgKept, extBars;
	bool showAmd; int amdMin; int amdKept;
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
inline int DayOfWeekSun0(int serial) { return (int)(((int64_t)serial % 7 + 7 + 6) % 7); }

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

// Pine timeframe.in_seconds for the gap timeframe kinds
enum { HK_INTRA = 0, HK_D, HK_W, HK_M };
struct TfSpec { int kind; int sec; };
static TfSpec TfFromMinutes(int m)
{
	if (m >= 43200) return TfSpec{ HK_M, 2628003 };
	if (m >= 10080) return TfSpec{ HK_W, 604800 };
	if (m >= 1440) return TfSpec{ HK_D, 86400 };
	return TfSpec{ HK_INTRA, m * 60 };
}

// Pine tfName()
static std::string TfName(int sec)
{
	if (sec < 3600 || (sec < 86400 && sec % 3600 != 0)) return std::to_string(sec / 60) + "m";
	if (sec < 86400) return std::to_string(sec / 3600) + "H";
	if (sec < 604800) return std::to_string(sec / 86400) + "D";
	if (sec < 2592000) return std::to_string(sec / 604800) + "W";
	return "1M";
}

static std::string Hash2(double x)
{
	char buf[64];
	snprintf(buf, sizeof(buf), "%.2f", x);
	std::string s = buf;
	if (s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	return s;
}

static std::vector<double> ParseProj(const std::string& s)
{
	std::vector<double> out;
	size_t p = 0;
	while (p <= s.size())
	{
		size_t q = s.find(',', p);
		if (q == std::string::npos) q = s.size();
		std::string part = s.substr(p, q - p);
		while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) part.erase(part.begin());
		while (!part.empty() && (part.back() == ' ' || part.back() == '\t')) part.pop_back();
		if (!part.empty())
		{
			char* end = nullptr;
			double v = std::strtod(part.c_str(), &end);
			if (end != nullptr && *end == '\0' && v > 0 && out.size() < 4)
				out.push_back(v);
		}
		p = q + 1;
	}
	if (out.empty())
		out.push_back(2.0);
	return out;
}

static const TimeZonesEnum TZ_LIST[] = { TIMEZONE_NEW_YORK, TIMEZONE_CHICAGO, TIMEZONE_UTC, TIMEZONE_LONDON, TIMEZONE_BRUSSELS, TIMEZONE_DUBAI, TIMEZONE_TOKYO, TIMEZONE_SYDNEY };
const int TZ_CHART = 8;   // last list entry: chart time zone, no conversion

static int Utf8Len(const std::string& s)
{
	int n = 0;
	for (unsigned char ch : s)
		if ((ch & 0xC0) != 0x80) ++n;
	return n;
}

// ---------- drawing collection ----------

struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t x; double y; std::string tx; COLORREF c; int al; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; std::string tx; COLORREF tc; int ha; int va; };

} // namespace fmp_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_BIAS = 0, IN_TF_PICK, IN_LTF_CUSTOM, IN_HTF_CUSTOM, IN_SWEEP_LEN, IN_CISD_BODY, IN_MODEL_BARS, IN_CISD_BARS,
	IN_LIVE_BARS, IN_ERL_LEN, IN_PROJ_STR,
	IN_PAIR1, IN_INV1, IN_PAIR2, IN_INV2,
	IN_USE_TIME,
	IN_B1_ON, IN_B1_START, IN_B1_END, IN_B1_TZ,
	IN_B2_ON, IN_B2_START, IN_B2_END, IN_B2_TZ,
	IN_B3_ON, IN_B3_START, IN_B3_END, IN_B3_TZ,
	IN_B4_ON, IN_B4_START, IN_B4_END, IN_B4_TZ,
	IN_HISTORY, IN_VIEW, IN_LOOKBACK, IN_SHOW_FVG, IN_SHOW_CE, IN_FVG_SMT, IN_SHOW_SMT, IN_SHOW_SWEEP,
	IN_SHOW_OB, IN_SHOW_PROJ, IN_SHOW_ERL, IN_SHOW_MARKS, IN_SHOW_LABELS, IN_FVG_KEPT, IN_EXT_BARS,
	IN_TEXT_SIZE, IN_TABLE, IN_TABLE_POS,
	IN_AMD, IN_AMD_MODE, IN_AMD_KEPT, IN_AMD_A, IN_AMD_A_TR, IN_AMD_M, IN_AMD_M_TR, IN_AMD_D, IN_AMD_D_TR,
	IN_LONG_COL, IN_SHORT_COL, IN_INK_COL, IN_GAP_FILL, IN_GAP_FILL_TR, IN_GAP_TXT, IN_MK_HIT, IN_MK_RUN, IN_MK_BAD,
	IN_TBL_TEXT, IN_TBL_FILL,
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
const int SLOT_BOXTEXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_BOXTEXT + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 18;

SCSFExport scsf_ForeverModelPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace fmp_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxText = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	static const char* TZ_STRINGS = "America/New_York;America/Chicago;UTC;Europe/London;Europe/Berlin;Asia/Dubai;Asia/Tokyo;Australia/Sydney;Chart time zone";

	if (sc.SetDefaults)
	{
		sc.GraphName = "Forever Model+ z1.1";
		sc.StudyDescription = "Port of Forever Model+ (Pine v6) by arleay (@arleaynt). Higher timeframe FVG, SMT divergence, CISD order block, projections and ERL.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_BIAS].Name = "01 Bias";
		sc.Input[IN_BIAS].SetCustomInputStrings("Both;Bullish;Bearish");
		sc.Input[IN_BIAS].SetCustomInputIndex(0);
		sc.Input[IN_TF_PICK].Name = "01 Timeframe alignment";
		sc.Input[IN_TF_PICK].SetCustomInputStrings("Automatic;1m-15m;5m-1H;15m-4H;1H-1D;4H-1W;Custom");
		sc.Input[IN_TF_PICK].SetCustomInputIndex(0);
		sc.Input[IN_LTF_CUSTOM].Name = "01 Custom: chart (min)";
		sc.Input[IN_LTF_CUSTOM].SetInt(15); sc.Input[IN_LTF_CUSTOM].SetIntLimits(1, 43200);
		sc.Input[IN_HTF_CUSTOM].Name = "01 Custom: gaps (min, 1440 D, 10080 W, 43200 M)";
		sc.Input[IN_HTF_CUSTOM].SetInt(240); sc.Input[IN_HTF_CUSTOM].SetIntLimits(1, 43200);
		sc.Input[IN_SWEEP_LEN].Name = "01 Sweep lookback (bars)";
		sc.Input[IN_SWEEP_LEN].SetInt(20); sc.Input[IN_SWEEP_LEN].SetIntLimits(3, 100);
		sc.Input[IN_CISD_BODY].Name = "01 CISD min body (ATR)";
		sc.Input[IN_CISD_BODY].SetFloat(0.5); sc.Input[IN_CISD_BODY].SetFloatLimits(0.0, 1000);
		sc.Input[IN_MODEL_BARS].Name = "01 Gap to divergence (bars)";
		sc.Input[IN_MODEL_BARS].SetInt(30); sc.Input[IN_MODEL_BARS].SetIntLimits(1, 300);
		sc.Input[IN_CISD_BARS].Name = "01 Divergence to close (bars)";
		sc.Input[IN_CISD_BARS].SetInt(10); sc.Input[IN_CISD_BARS].SetIntLimits(1, 100);
		sc.Input[IN_LIVE_BARS].Name = "01 Expiry (bars)";
		sc.Input[IN_LIVE_BARS].SetInt(150); sc.Input[IN_LIVE_BARS].SetIntLimits(10, 1000);
		sc.Input[IN_ERL_LEN].Name = "01 ERL swing bars";
		sc.Input[IN_ERL_LEN].SetInt(2); sc.Input[IN_ERL_LEN].SetIntLimits(1, 10);
		sc.Input[IN_PROJ_STR].Name = "01 OB projections (comma separated, up to 4)";
		sc.Input[IN_PROJ_STR].SetString("2");

		sc.Input[IN_PAIR1].Name = "02 SMT pair chart number (0 = off)";
		sc.Input[IN_PAIR1].SetInt(0); sc.Input[IN_PAIR1].SetIntLimits(0, 10000);
		sc.Input[IN_INV1].Name = "02 SMT pair inverse";
		sc.Input[IN_INV1].SetYesNo(0);
		sc.Input[IN_PAIR2].Name = "02 Second pair chart number (0 = off)";
		sc.Input[IN_PAIR2].SetInt(0); sc.Input[IN_PAIR2].SetIntLimits(0, 10000);
		sc.Input[IN_INV2].Name = "02 Second pair inverse";
		sc.Input[IN_INV2].SetYesNo(0);

		sc.Input[IN_USE_TIME].Name = "03 Time filter";
		sc.Input[IN_USE_TIME].SetYesNo(0);
		const int bStart[4] = { 200, 800, 1330, 2000 };
		const int bEnd[4] = { 500, 1200, 1615, 2300 };
		for (int b = 0; b < 4; ++b)
		{
			const int base = IN_B1_ON + b * 4;
			char nm[64];
			snprintf(nm, sizeof(nm), "03 Block %d on", b + 1);
			sc.Input[base].Name = nm;
			sc.Input[base].SetYesNo(1);
			snprintf(nm, sizeof(nm), "03 Block %d start (hhmm)", b + 1);
			sc.Input[base + 1].Name = nm;
			sc.Input[base + 1].SetInt(bStart[b]); sc.Input[base + 1].SetIntLimits(0, 2359);
			snprintf(nm, sizeof(nm), "03 Block %d end (hhmm)", b + 1);
			sc.Input[base + 2].Name = nm;
			sc.Input[base + 2].SetInt(bEnd[b]); sc.Input[base + 2].SetIntLimits(0, 2359);
			snprintf(nm, sizeof(nm), "03 Block %d time zone", b + 1);
			sc.Input[base + 3].Name = nm;
			sc.Input[base + 3].SetCustomInputStrings(TZ_STRINGS);
			sc.Input[base + 3].SetCustomInputIndex(0);
		}

		sc.Input[IN_HISTORY].Name = "04 Model history";
		sc.Input[IN_HISTORY].SetInt(5); sc.Input[IN_HISTORY].SetIntLimits(0, 40);
		sc.Input[IN_VIEW].Name = "04 View";
		sc.Input[IN_VIEW].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_VIEW].SetCustomInputIndex(0);
		sc.Input[IN_LOOKBACK].Name = "04 Lookback";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(2);
		sc.Input[IN_SHOW_FVG].Name = "04 FVG";
		sc.Input[IN_SHOW_FVG].SetYesNo(1);
		sc.Input[IN_SHOW_CE].Name = "04 CE";
		sc.Input[IN_SHOW_CE].SetYesNo(1);
		sc.Input[IN_FVG_SMT].Name = "04 Only FVG with SMT";
		sc.Input[IN_FVG_SMT].SetYesNo(0);
		sc.Input[IN_SHOW_SMT].Name = "04 SMT lines";
		sc.Input[IN_SHOW_SMT].SetYesNo(1);
		sc.Input[IN_SHOW_SWEEP].Name = "04 Liquidity sweep";
		sc.Input[IN_SHOW_SWEEP].SetYesNo(0);
		sc.Input[IN_SHOW_OB].Name = "04 Order block";
		sc.Input[IN_SHOW_OB].SetYesNo(1);
		sc.Input[IN_SHOW_PROJ].Name = "04 Projections";
		sc.Input[IN_SHOW_PROJ].SetYesNo(1);
		sc.Input[IN_SHOW_ERL].Name = "04 ERL";
		sc.Input[IN_SHOW_ERL].SetYesNo(1);
		sc.Input[IN_SHOW_MARKS].Name = "04 Markers";
		sc.Input[IN_SHOW_MARKS].SetYesNo(1);
		sc.Input[IN_SHOW_LABELS].Name = "04 Labels";
		sc.Input[IN_SHOW_LABELS].SetYesNo(1);
		sc.Input[IN_FVG_KEPT].Name = "04 FVG kept";
		sc.Input[IN_FVG_KEPT].SetInt(6); sc.Input[IN_FVG_KEPT].SetIntLimits(1, 30);
		sc.Input[IN_EXT_BARS].Name = "04 Right extension (bars)";
		sc.Input[IN_EXT_BARS].SetInt(5); sc.Input[IN_EXT_BARS].SetIntLimits(1, 100);
		sc.Input[IN_TEXT_SIZE].Name = "04 Text";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_TABLE].Name = "04 Table";
		sc.Input[IN_TABLE].SetYesNo(1);
		sc.Input[IN_TABLE_POS].Name = "04 Table position";
		sc.Input[IN_TABLE_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_TABLE_POS].SetCustomInputIndex(0);

		sc.Input[IN_AMD].Name = "05 AMD boxes";
		sc.Input[IN_AMD].SetYesNo(0);
		sc.Input[IN_AMD_MODE].Name = "05 Cycle";
		sc.Input[IN_AMD_MODE].SetCustomInputStrings("90m;6H");
		sc.Input[IN_AMD_MODE].SetCustomInputIndex(0);
		sc.Input[IN_AMD_KEPT].Name = "05 Cycles kept";
		sc.Input[IN_AMD_KEPT].SetInt(2); sc.Input[IN_AMD_KEPT].SetIntLimits(1, 8);
		sc.Input[IN_AMD_A].Name = "05 Accumulation";
		sc.Input[IN_AMD_A].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_AMD_A_TR].Name = "05 Accumulation transparency (0-100)";
		sc.Input[IN_AMD_A_TR].SetInt(88); sc.Input[IN_AMD_A_TR].SetIntLimits(0, 100);
		sc.Input[IN_AMD_M].Name = "05 Manipulation";
		sc.Input[IN_AMD_M].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_AMD_M_TR].Name = "05 Manipulation transparency (0-100)";
		sc.Input[IN_AMD_M_TR].SetInt(88); sc.Input[IN_AMD_M_TR].SetIntLimits(0, 100);
		sc.Input[IN_AMD_D].Name = "05 Distribution";
		sc.Input[IN_AMD_D].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_AMD_D_TR].Name = "05 Distribution transparency (0-100)";
		sc.Input[IN_AMD_D_TR].SetInt(88); sc.Input[IN_AMD_D_TR].SetIntLimits(0, 100);

		sc.Input[IN_LONG_COL].Name = "06 Bullish";
		sc.Input[IN_LONG_COL].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_SHORT_COL].Name = "06 Bearish";
		sc.Input[IN_SHORT_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_INK_COL].Name = "06 Lines";
		sc.Input[IN_INK_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_GAP_FILL].Name = "06 FVG";
		sc.Input[IN_GAP_FILL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_GAP_FILL_TR].Name = "06 FVG transparency (0-100)";
		sc.Input[IN_GAP_FILL_TR].SetInt(82); sc.Input[IN_GAP_FILL_TR].SetIntLimits(0, 100);
		sc.Input[IN_GAP_TXT].Name = "06 FVG text";
		sc.Input[IN_GAP_TXT].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_MK_HIT].Name = "06 Revisited";
		sc.Input[IN_MK_HIT].SetColor(RGB(0x08, 0x99, 0x81));
		sc.Input[IN_MK_RUN].Name = "06 No revisit";
		sc.Input[IN_MK_RUN].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_MK_BAD].Name = "06 Invalidated";
		sc.Input[IN_MK_BAD].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_TBL_TEXT].Name = "06 Table text";
		sc.Input[IN_TBL_TEXT].SetColor(RGB(0, 0, 0));
		sc.Input[IN_TBL_FILL].Name = "06 Table fill (opaque in Sierra)";
		sc.Input[IN_TBL_FILL].SetColor(RGB(0xFF, 0xFF, 0xFF));

		sc.Input[IN_ALERTS].Name = "07 Alerts (Sierra only)";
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
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	Inputs in;
	in.bias = (int)sc.Input[IN_BIAS].GetIndex();
	const int tfPick = (int)sc.Input[IN_TF_PICK].GetIndex();
	const int ltfCustom = sc.Input[IN_LTF_CUSTOM].GetInt();
	const int htfCustom = sc.Input[IN_HTF_CUSTOM].GetInt();
	in.sweepLen = sc.Input[IN_SWEEP_LEN].GetInt();
	in.cisdBody = sc.Input[IN_CISD_BODY].GetFloat();
	in.modelBars = sc.Input[IN_MODEL_BARS].GetInt();
	in.cisdBars = sc.Input[IN_CISD_BARS].GetInt();
	in.liveBars = sc.Input[IN_LIVE_BARS].GetInt();
	in.erlLen = sc.Input[IN_ERL_LEN].GetInt();
	in.projK = ParseProj(sc.Input[IN_PROJ_STR].GetString());
	in.pair1 = sc.Input[IN_PAIR1].GetInt();
	in.inv1 = sc.Input[IN_INV1].GetYesNo() != 0;
	in.pair2 = sc.Input[IN_PAIR2].GetInt();
	in.inv2 = sc.Input[IN_INV2].GetYesNo() != 0;
	in.useTime = sc.Input[IN_USE_TIME].GetYesNo() != 0;
	for (int b = 0; b < 4; ++b)
	{
		const int base = IN_B1_ON + b * 4;
		in.bOn[b] = sc.Input[base].GetYesNo() != 0;
		const int s = sc.Input[base + 1].GetInt(), e = sc.Input[base + 2].GetInt();
		in.bStart[b] = (s / 100) * 60 + (std::min)(59, s % 100);
		in.bEnd[b] = (e / 100) * 60 + (std::min)(59, e % 100);
		in.bTz[b] = (std::min)(TZ_CHART, (std::max)(0, (int)sc.Input[base + 3].GetIndex()));
	}
	in.history = sc.Input[IN_HISTORY].GetInt();
	in.full = (int)sc.Input[IN_VIEW].GetIndex() == 1;
	const int lbIdx = (int)sc.Input[IN_LOOKBACK].GetIndex();
	in.lbMs = lbIdx == 0 ? 86400000LL : lbIdx == 1 ? 604800000LL : lbIdx == 2 ? 2592000000LL : 0;
	in.showFvg = sc.Input[IN_SHOW_FVG].GetYesNo() != 0;
	in.showCe = sc.Input[IN_SHOW_CE].GetYesNo() != 0;
	in.fvgSmt = sc.Input[IN_FVG_SMT].GetYesNo() != 0;
	in.showSmt = sc.Input[IN_SHOW_SMT].GetYesNo() != 0;
	in.showSweep = sc.Input[IN_SHOW_SWEEP].GetYesNo() != 0;
	in.showOb = sc.Input[IN_SHOW_OB].GetYesNo() != 0;
	in.showProj = sc.Input[IN_SHOW_PROJ].GetYesNo() != 0;
	in.showErl = sc.Input[IN_SHOW_ERL].GetYesNo() != 0;
	in.showMarks = sc.Input[IN_SHOW_MARKS].GetYesNo() != 0;
	in.showLabels = sc.Input[IN_SHOW_LABELS].GetYesNo() != 0;
	in.fvgKept = sc.Input[IN_FVG_KEPT].GetInt();
	in.extBars = sc.Input[IN_EXT_BARS].GetInt();
	const int fontSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	const bool showTable = sc.Input[IN_TABLE].GetYesNo() != 0;
	const int tablePos = (int)sc.Input[IN_TABLE_POS].GetIndex();
	in.showAmd = sc.Input[IN_AMD].GetYesNo() != 0;
	in.amdMin = (int)sc.Input[IN_AMD_MODE].GetIndex() == 0 ? 90 : 360;
	in.amdKept = sc.Input[IN_AMD_KEPT].GetInt();
	const COLORREF amdA = sc.Input[IN_AMD_A].GetColor();
	const int amdATr = sc.Input[IN_AMD_A_TR].GetInt();
	const COLORREF amdM = sc.Input[IN_AMD_M].GetColor();
	const int amdMTr = sc.Input[IN_AMD_M_TR].GetInt();
	const COLORREF amdD = sc.Input[IN_AMD_D].GetColor();
	const int amdDTr = sc.Input[IN_AMD_D_TR].GetInt();
	const COLORREF longCol = sc.Input[IN_LONG_COL].GetColor();
	const COLORREF shortCol = sc.Input[IN_SHORT_COL].GetColor();
	const COLORREF inkCol = sc.Input[IN_INK_COL].GetColor();
	const COLORREF gapFill = sc.Input[IN_GAP_FILL].GetColor();
	const int gapFillTr = sc.Input[IN_GAP_FILL_TR].GetInt();
	const COLORREF gapTxt = sc.Input[IN_GAP_TXT].GetColor();
	const COLORREF mkHit = sc.Input[IN_MK_HIT].GetColor();
	const COLORREF mkRun = sc.Input[IN_MK_RUN].GetColor();
	const COLORREF mkBad = sc.Input[IN_MK_BAD].GetColor();
	const COLORREF tblText = sc.Input[IN_TBL_TEXT].GetColor();
	const COLORREF tblFill = sc.Input[IN_TBL_FILL].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	// ---- timeframe alignment ----
	const int chartSec = sc.SecondsPerBar;
	const int64_t barMs = (int64_t)chartSec * 1000;
	const TfSpec autoHtf = chartSec <= 60 ? TfFromMinutes(15) : chartSec <= 300 ? TfFromMinutes(60) : chartSec <= 900 ? TfFromMinutes(240) : chartSec <= 3600 ? TfFromMinutes(1440) : chartSec <= 14400 ? TfFromMinutes(10080) : TfFromMinutes(43200);
	static const int LTF_MIN[] = { 0, 1, 5, 15, 60, 240 };
	static const int HTF_MIN[] = { 0, 15, 60, 240, 1440, 10080 };
	const int ltfSec = tfPick == 0 ? chartSec : tfPick == 6 ? ltfCustom * 60 : LTF_MIN[(std::min)(5, (std::max)(0, tfPick))] * 60;
	const TfSpec htf = tfPick == 0 ? autoHtf : tfPick == 6 ? TfFromMinutes(htfCustom) : TfFromMinutes(HTF_MIN[(std::min)(5, (std::max)(1, tfPick))]);
	const bool tfOk = chartSec > 0 && ltfSec == chartSec && htf.sec > chartSec;

	// ---- SMT pair charts ----
	const bool p1Ok = in.pair1 > 0 && in.pair1 != sc.ChartNumber;
	const bool p2Ok = in.pair2 > 0 && in.pair2 != sc.ChartNumber;
	SCGraphData pd1, pd2;
	if (p1Ok) sc.GetChartBaseData(in.pair1, pd1);
	if (p2Ok) sc.GetChartBaseData(in.pair2, pd2);
	const std::string p1Nm = p1Ok ? std::string(sc.GetChartSymbol(in.pair1).GetChars()) : std::string();
	const std::string p2Nm = p2Ok ? std::string(sc.GetChartSymbol(in.pair2).GetChars()) : std::string();

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	auto utcMs = [&](int idx) -> int64_t { return UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[idx], TIMEZONE_UTC)); };

	// Pine request.security(pair, timeframe.period, [high, low, ta.highest(high, n)[1], ta.lowest(low, n)[1]])
	struct PairVals { double h, l, hx, lx; };
	auto pairAt = [&](SCGraphData& pd, int chartNum, int i) -> PairVals {
		PairVals v{ NA_D, NA_D, NA_D, NA_D };
		const int size = pd[SC_HIGH].GetArraySize();
		if (size <= 0) return v;
		const int j = sc.GetContainingIndexForDateTimeIndex(chartNum, i);
		if (j < 0 || j >= size) return v;
		v.h = pd[SC_HIGH][j];
		v.l = pd[SC_LOW][j];
		const int n = in.sweepLen;
		if (j >= n)
		{
			double hx = pd[SC_HIGH][j - n], lx = pd[SC_LOW][j - n];
			for (int k = j - n + 1; k <= j - 1; ++k)
			{
				if (pd[SC_HIGH][k] > hx) hx = pd[SC_HIGH][k];
				if (pd[SC_LOW][k] < lx) lx = pd[SC_LOW][k];
			}
			v.hx = hx; v.lx = lx;
		}
		return v;
	};

	const int lastClosed = sc.ArraySize - 2;
	const bool liveAlerts = alertsOn && sc.UpdateStartIndex > 0 && !sc.IsFullRecalculation;
	const int sStartSec = sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1;   // evening session starts the trading day

	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const SCDateTime dt = sc.BaseDateTimeIn[i];
		const int64_t time = utcMs(i);

		// ATR(14) on every bar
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
		}
		const double atrV = S.atr;

		// ---- gap-timeframe candles (request.security(htfTf, f_htf(erlLen), lookahead_on)) ----
		bool hNew = false;
		int gDir = 0; double gTop = NA_D, gBot = NA_D; int64_t gT0 = NA_T;
		double hPh = NA_D, hPl = NA_D; int64_t hPt = NA_T;
		{
			const int day = sc.GetTradingDayDate(dt);
			int64_t key;
			if (htf.kind == HK_INTRA)
			{
				const int since = ((dt.GetTimeInSeconds() - sStartSec) % 86400 + 86400) % 86400;
				key = (int64_t)day * 100000 + since / (std::max)(1, htf.sec);
			}
			else if (htf.kind == HK_D)
				key = day;
			else if (htf.kind == HK_W)
				key = day - (DayOfWeekSun0(day) + 6) % 7;
			else
			{
				int y, m, d;
				CivilFromSerial(day, y, m, d);
				key = (int64_t)y * 12 + m;
			}
			if (!S.hHas || key != S.hKey)
			{
				if (S.hHas)
				{
					S.hDone.push_back(S.hCur);
					while (S.hDone.size() > 40) S.hDone.pop_front();
				}
				S.hHas = true;
				S.hKey = key;
				S.hCur = HtfBar{ time, H, L };
				hNew = tfOk;
				const int n = (int)S.hDone.size();
				if (n >= 3)
				{
					const HtfBar& b1 = S.hDone[n - 1];
					const HtfBar& b2 = S.hDone[n - 2];
					const HtfBar& b3 = S.hDone[n - 3];
					const bool bu = b1.l > b3.h;
					const bool be = b1.h < b3.l;
					gDir = bu ? 1 : be ? -1 : 0;
					gTop = bu ? b1.l : be ? b3.l : NA_D;
					gBot = bu ? b3.h : be ? b1.h : NA_D;
					gT0 = b2.t;
				}
				const int e = in.erlLen;
				if (n >= 2 * e + 1)
				{
					const int c = n - 1 - e;
					bool isH = true, isL = true;
					for (int k = c - e; k <= c + e; ++k)
					{
						if (k == c) continue;
						if (!(S.hDone[c].h > S.hDone[k].h)) isH = false;
						if (!(S.hDone[c].l < S.hDone[k].l)) isL = false;
					}
					if (isH) hPh = S.hDone[c].h;
					if (isL) hPl = S.hDone[c].l;
					hPt = S.hDone[c].t;
				}
			}
			else
			{
				if (H > S.hCur.h) S.hCur.h = H;
				if (L < S.hCur.l) S.hCur.l = L;
			}
		}

		// ---- chart sweep and SMT ----
		double hiN = NA_D, loN = NA_D;
		if (i >= in.sweepLen)
		{
			hiN = sc.High[i - in.sweepLen]; loN = sc.Low[i - in.sweepLen];
			for (int k = i - in.sweepLen + 1; k <= i - 1; ++k)
			{
				if (sc.High[k] > hiN) hiN = sc.High[k];
				if (sc.Low[k] < loN) loN = sc.Low[k];
			}
		}
		const bool cSweepHi = !naD(hiN) && H > hiN;
		const bool cSweepLo = !naD(loN) && L < loN;
		const PairVals o1 = p1Ok ? pairAt(pd1, in.pair1, i) : PairVals{ NA_D, NA_D, NA_D, NA_D };
		const PairVals o2 = p2Ok ? pairAt(pd2, in.pair2, i) : PairVals{ NA_D, NA_D, NA_D, NA_D };
		// na comparisons are false, like Pine
		const bool pSwLo1 = o1.l < o1.lx, pSwHi1 = o1.h > o1.hx;
		const bool pSwLo2 = o2.l < o2.lx, pSwHi2 = o2.h > o2.hx;
		const bool pLoNear1 = pSwLo1 || S.prevSwLo1, pHiNear1 = pSwHi1 || S.prevSwHi1;
		const bool pLoNear2 = pSwLo2 || S.prevSwLo2, pHiNear2 = pSwHi2 || S.prevSwHi2;
		S.prevSwLo1 = pSwLo1; S.prevSwHi1 = pSwHi1; S.prevSwLo2 = pSwLo2; S.prevSwHi2 = pSwHi2;
		const bool smtBull1 = p1Ok && cSweepLo && !(in.inv1 ? pHiNear1 : pLoNear1);
		const bool smtBear1 = p1Ok && cSweepHi && !(in.inv1 ? pLoNear1 : pHiNear1);
		const bool smtBull2 = p2Ok && cSweepLo && !(in.inv2 ? pHiNear2 : pLoNear2);
		const bool smtBear2 = p2Ok && cSweepHi && !(in.inv2 ? pLoNear2 : pHiNear2);

		// ---- time filter (Pine time(timeframe.period, session, tz)) ----
		bool anyBlk = false, inAny = false;
		for (int b = 0; b < 4; ++b)
		{
			if (!in.bOn[b]) continue;
			anyBlk = true;
			const SCDateTime loc = in.bTz[b] == TZ_CHART ? dt : sc.ConvertDateTimeFromChartTimeZone(dt, TZ_LIST[in.bTz[b]]);
			const int tod = loc.GetTimeInSeconds() / 60;
			const bool inside = in.bStart[b] < in.bEnd[b] ? (tod >= in.bStart[b] && tod < in.bEnd[b]) : (tod >= in.bStart[b] || tod < in.bEnd[b]);
			if (inside) inAny = true;
		}
		const bool inSess = !in.useTime || !anyBlk || inAny;

		bool evTag = false, evActive = false, evProj = false, evErl = false;

		if (tfOk)
		{
			if (hNew)
			{
				if (gDir != 0 && !naD(gTop) && !naD(gBot) && (in.bias == 0 || (in.bias == 1 && gDir == 1) || (in.bias == 2 && gDir == -1)))
				{
					GapPtr g = std::make_shared<Gap>();
					g->dir = gDir; g->top = gTop; g->bot = gBot; g->t0 = gT0;
					S.gaps.push_back(g);
					if (S.gaps.size() > 150) S.gaps.pop_front();
				}
				if (!naD(hPh))
				{
					S.eHiPx.push_back(hPh); S.eHiT.push_back(hPt);
					if (S.eHiPx.size() > 40) { S.eHiPx.pop_front(); S.eHiT.pop_front(); }
				}
				if (!naD(hPl))
				{
					S.eLoPx.push_back(hPl); S.eLoT.push_back(hPt);
					if (S.eLoPx.size() > 40) { S.eLoPx.pop_front(); S.eLoT.pop_front(); }
				}
			}

			for (int k = (int)S.eHiPx.size() - 1; k >= 0; --k)
				if (H > S.eHiPx[k]) { S.eHiPx.erase(S.eHiPx.begin() + k); S.eHiT.erase(S.eHiT.begin() + k); }
			for (int k = (int)S.eLoPx.size() - 1; k >= 0; --k)
				if (L < S.eLoPx[k]) { S.eLoPx.erase(S.eLoPx.begin() + k); S.eLoT.erase(S.eLoT.begin() + k); }

			for (int k = (int)S.gaps.size() - 1; k >= 0; --k)
			{
				Gap& g = *S.gaps[k];
				const bool dies = g.dir == 1 ? C < g.bot : C > g.top;
				if (dies)
				{
					g.dead = true;
					g.endT = time;
					S.gaps.erase(S.gaps.begin() + k);
				}
			}

			auto pendingOf = [&](int d) {
				bool r = false;
				for (const Model& m : S.models)
					if (m.dir == d && (m.state == 1 || m.state == 2)) r = true;
				return r;
			};
			for (size_t k = 0; k < S.gaps.size(); ++k)
			{
				Gap& g = *S.gaps[k];
				if (!g.spent && time > g.t0 && L <= g.top && H >= g.bot && !pendingOf(g.dir))
				{
					g.spent = true;
					Model m;
					m.dir = g.dir; m.g = S.gaps[k]; m.tagT = time; m.tagBar = i;
					S.models.push_back(m);
				}
			}

			for (Model& m : S.models)
			{
				const int d = m.dir;
				if (m.state == 1)
				{
					if (m.g->dead)
						{ m.state = 0; m.why = "gap closed"; m.endT = time; }
					else if (i - m.tagBar > in.modelBars)
						{ m.state = 0; m.why = "no divergence"; m.endT = time; }
					else
					{
						const bool hit1 = d == 1 ? smtBull1 : smtBear1;
						const bool hit2 = d == 1 ? smtBull2 : smtBear2;
						if ((hit1 || hit2) && L <= m.g->top && H >= m.g->bot)
						{
							// stageSmt()
							const int idx = hit1 ? 1 : 2;
							m.state = 2;
							m.smtT = time;
							m.smtBar = i;
							m.swPx = d == 1 ? L : H;
							m.exPx = m.swPx;
							m.pIdx = idx;
							m.pNm = idx == 1 ? p1Nm : p2Nm;
							const bool iv = idx == 1 ? in.inv1 : in.inv2;
							const double hx = idx == 1 ? o1.hx : o2.hx;
							const double lx = idx == 1 ? o1.lx : o2.lx;
							m.pRef = d == 1 ? (iv ? hx : lx) : (iv ? lx : hx);
							m.pad = 0.25 * atrV;
							double ex = NA_D; int64_t exT = NA_T;
							for (int k = 1; k <= in.sweepLen && i - k >= 0; ++k)
							{
								const double v = d == 1 ? sc.Low[i - k] : sc.High[i - k];
								if (!naD(v) && (naD(ex) || (d == 1 ? v < ex : v > ex)))
								{
									ex = v;
									exT = utcMs(i - k);
								}
							}
							m.refPx = ex;
							m.refT = exT;
							m.g->smt = true;
							evTag = true;
						}
					}
				}
				if (m.state == 2)
				{
					const bool iv = m.pIdx == 1 ? in.inv1 : in.inv2;
					const double pH = m.pIdx == 1 ? o1.h : o2.h;
					const double pL = m.pIdx == 1 ? o1.l : o2.l;
					const bool resolved = i > m.smtBar && (d == 1 ? (iv ? pH > m.pRef : pL < m.pRef) : (iv ? pL < m.pRef : pH > m.pRef));
					if (m.g->dead)
						{ m.state = 0; m.why = "gap closed"; m.endT = time; }
					else if (resolved)
						{ m.state = 0; m.why = "pair swept too"; m.endT = time; }
					else if (i - m.smtBar > in.cisdBars)
						{ m.state = 0; m.why = "no close"; m.endT = time; }
					else
					{
						m.exPx = d == 1 ? (std::min)(m.exPx, L) : (std::max)(m.exPx, H);
						const bool strong = d == 1 ? (C > O && C - O >= in.cisdBody * atrV) : (C < O && O - C >= in.cisdBody * atrV);
						const bool engulf = d == 1 ? C > S.dnOpen : C < S.upOpen;   // na -> false
						if (strong && engulf)
						{
							if (inSess)
							{
								// stageOb()
								m.state = 3;
								m.obT = time;
								m.obBar = i;
								m.obLvl = O;
								m.obHi = H;
								m.obLo = L;
								m.obBody = std::fabs(C - O);
								double best = NA_D; int64_t bestT = NA_T;
								if (d == 1)
								{
									for (size_t j = 0; j < S.eHiPx.size(); ++j)
										if (S.eHiPx[j] > C && (naD(best) || S.eHiPx[j] < best)) { best = S.eHiPx[j]; bestT = S.eHiT[j]; }
								}
								else
								{
									for (size_t j = 0; j < S.eLoPx.size(); ++j)
										if (S.eLoPx[j] < C && (naD(best) || S.eLoPx[j] > best)) { best = S.eLoPx[j]; bestT = S.eLoT[j]; }
								}
								m.erl = best;
								m.erlT = bestT;
								for (double k : in.projK)
								{
									m.projPx.push_back(m.obLvl + m.dir * k * m.obBody);
									m.projHit.push_back(false);
								}
								evActive = true;
							}
							else
								{ m.state = 0; m.why = "outside session"; m.endT = time; }
						}
					}
				}
				if (m.state == 3 && i > m.obBar)
				{
					const bool rv = d == 1 ? L <= m.obLvl : H >= m.obLvl;
					if (rv)
						m.rev = true;
					for (size_t j = 0; j < m.projPx.size(); ++j)
					{
						if (!m.projHit[j] && (d == 1 ? H >= m.projPx[j] : L <= m.projPx[j]))
						{
							m.projHit[j] = true;
							m.marks.push_back(Mark{ time, m.rev ? 1 : 3, H, L });
							evProj = true;
						}
					}
					const bool erlHit = !naD(m.erl) && (d == 1 ? H >= m.erl : L <= m.erl);
					const bool bad = d == 1 ? C < m.obLo : C > m.obHi;
					if (erlHit)
					{
						m.marks.push_back(Mark{ time, m.rev ? 2 : 4, H, L });
						m.state = 4;
						m.endT = time;
						evErl = true;
					}
					else if (bad)
					{
						m.marks.push_back(Mark{ time, 5, H, L });
						m.state = 5;
						m.endT = time;
					}
					else if (i - m.obBar > in.liveBars)
					{
						m.state = 4;
						m.endT = time;
					}
				}
			}

			int nFin = 0, nDrop = 0;
			for (int k = (int)S.models.size() - 1; k >= 0; --k)
			{
				const int s = S.models[k].state;
				if (s == 4 || s == 5)
				{
					nFin += 1;
					if (nFin > 40) S.models.erase(S.models.begin() + k);
				}
				else if (s == 0)
				{
					nDrop += 1;
					if (nDrop > 20) S.models.erase(S.models.begin() + k);
				}
			}

			if (C < O) S.dnOpen = O;
			if (C > O) S.upOpen = O;
		}

		// ---- AMD cycles (New York clock from 18:00) ----
		const bool amOk = in.showAmd && chartSec <= in.amdMin * 20;
		if (amOk)
		{
			const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_NEW_YORK);
			const int nySec = ny.GetTimeInSeconds();
			const double amPh = in.amdMin / 3.0;
			const int amSince = ((nySec / 60 - 1080 + 1440) % 1440) % in.amdMin;
			const int amIdx = (int)std::floor(amSince / amPh);
			const int64_t amStart = time - (int64_t)((amSince - amIdx * amPh) * 60000) - (int64_t)(nySec % 60) * 1000;
			if (S.amT.empty() || S.amT.back() != amStart)
			{
				S.amT.push_back(amStart); S.amP.push_back(amIdx); S.amH.push_back(H); S.amL.push_back(L);
				if (S.amT.size() > 24) { S.amT.pop_front(); S.amP.pop_front(); S.amH.pop_front(); S.amL.pop_front(); }
			}
			else
			{
				S.amH.back() = (std::max)(S.amH.back(), H);
				S.amL.back() = (std::min)(S.amL.back(), L);
			}
		}

		if (liveAlerts && i == lastClosed)
		{
			const char* sym = sc.Symbol.GetChars();
			char buf[256];
			if (evTag) { snprintf(buf, sizeof(buf), "Forever Model+: SMT at an FVG on %s at %s", sym, sc.FormatGraphValue(C, sc.BaseGraphValueFormat).GetChars()); sc.SetAlert(1, i, buf); }
			if (evActive) { snprintf(buf, sizeof(buf), "Forever Model+: model active on %s at %s", sym, sc.FormatGraphValue(C, sc.BaseGraphValueFormat).GetChars()); sc.SetAlert(1, i, buf); }
			if (evProj) { snprintf(buf, sizeof(buf), "Forever Model+: OB projection hit on %s at %s", sym, sc.FormatGraphValue(C, sc.BaseGraphValueFormat).GetChars()); sc.SetAlert(1, i, buf); }
			if (evErl) { snprintf(buf, sizeof(buf), "Forever Model+: ERL hit on %s at %s", sym, sc.FormatGraphValue(C, sc.BaseGraphValueFormat).GetChars()); sc.SetAlert(1, i, buf); }
		}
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
	const int64_t lastTime = utcMs(last);

	// ---- drawing pass (Pine: if barstate.islast) ----
	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;

	auto drawGap = [&](const Gap& g, int64_t rt) {
		boxes.push_back(DBox{ g.t0, rt, g.top, g.bot, gapFill, gapFillTr, in.showLabels ? (g.dir == 1 ? "+FVG" : "-FVG") : "", gapTxt, 1, g.dir == 1 ? 2 : 0 });
		if (in.showCe)
		{
			const double mid = (g.top + g.bot) / 2;
			lines.push_back(DLine{ g.t0, rt, mid, mid, gapTxt, 2, 1 });
		}
	};

	auto drawModel = [&](const Model& m, int64_t xEnd) {
		const int d = m.dir;
		const COLORREF c = d == 1 ? longCol : shortCol;
		const std::string sg = d == 1 ? "+" : "-";
		const bool comps = m.state != 5;
		if (comps && in.showFvg && m.g->dead && (!in.fvgSmt || m.g->smt))
			drawGap(*m.g, m.g->endT);
		if (comps && in.showSmt && !naT(m.refT))
		{
			const double edge = d == 1 ? (std::min)(m.refPx, m.swPx) - m.pad : (std::max)(m.refPx, m.swPx) + m.pad;
			lines.push_back(DLine{ m.refT, m.refT, m.refPx, edge, inkCol, 0, 1 });
			lines.push_back(DLine{ m.refT, m.smtT, edge, edge, inkCol, 0, 1 });
			lines.push_back(DLine{ m.smtT, m.smtT, edge, m.swPx, inkCol, 0, 1 });
			if (in.showLabels)
				labels.push_back(DLabel{ m.refT + (m.smtT - m.refT) / 2, edge, m.pNm, inkCol, d == 1 ? AL_UP : AL_DOWN });
		}
		if (comps && in.showSweep && !naT(m.refT))
			lines.push_back(DLine{ m.refT, m.smtT, m.refPx, m.refPx, inkCol, 2, 1 });
		if (comps && m.state >= 3 && in.showOb)
		{
			lines.push_back(DLine{ m.obT, xEnd, m.obLvl, m.obLvl, c, 0, 2 });
			if (in.showLabels)
				labels.push_back(DLabel{ xEnd, m.obLvl, sg + "OB", c, AL_LEFT });
		}
		if (comps && m.state >= 3 && in.showProj)
		{
			for (size_t j = 0; j < m.projPx.size(); ++j)
			{
				const double px = m.projPx[j];
				lines.push_back(DLine{ m.obT - barMs, m.obT + barMs, px, px, c, 0, 1 });
				if (in.showLabels)
					labels.push_back(DLabel{ m.obT, px, sg + Hash2(in.projK[(std::min)(j, in.projK.size() - 1)]), c, d == 1 ? AL_DOWN : AL_UP });
			}
		}
		if (comps && m.state >= 3 && in.showErl && !naD(m.erl))
		{
			lines.push_back(DLine{ m.erlT, xEnd, m.erl, m.erl, inkCol, 0, 1 });
			if (in.showLabels)
				labels.push_back(DLabel{ m.erlT, m.erl, "ERL", inkCol, d == 1 ? AL_DOWN : AL_UP });
		}
		if (in.showMarks)
		{
			for (const Mark& mk : m.marks)
			{
				const int k = mk.k;
				const COLORREF mc = k == 5 ? mkBad : (k == 1 || k == 2) ? mkHit : mkRun;
				const char* mt = k == 5 ? "\xC3\x97" : (k == 2 || k == 4) ? "\xE2\x97\x86" : "\xE2\x97\x8F";
				const bool above = k == 5 ? d == -1 : d == 1;
				labels.push_back(DLabel{ mk.t, above ? mk.hi : mk.lo, mt, mc, above ? AL_ABOVE : AL_BELOW });
			}
		}
	};

	const int64_t rightT = lastTime + in.extBars * barMs;
	if (tfOk)
	{
		int shown = 0;
		if (in.showFvg)
		{
			for (int k = (int)S.gaps.size() - 1; k >= 0; --k)
			{
				const Gap& g = *S.gaps[k];
				const bool inLb = in.lbMs == 0 || g.t0 >= lastTime - in.lbMs;
				if (shown < in.fvgKept && inLb && (!in.fvgSmt || g.smt))
				{
					drawGap(g, rightT);
					shown += 1;
				}
			}
		}
		int nShown = 0;
		for (int k = (int)S.models.size() - 1; k >= 0; --k)
		{
			const Model& m = S.models[k];
			const bool inLb = in.lbMs == 0 || m.tagT >= lastTime - in.lbMs;
			if (!inLb) continue;
			if (m.state == 2 || m.state == 3)
				drawModel(m, rightT);
			else if ((m.state == 4 || m.state == 5) && nShown < in.history)
			{
				nShown += 1;
				drawModel(m, m.endT + 2 * barMs);
			}
			else if (m.state == 0 && in.full)
				labels.push_back(DLabel{ m.endT, (m.g->top + m.g->bot) / 2, "\xC3\x97 " + m.why, mkBad, AL_LEFT });
		}
	}
	const bool amOkDraw = in.showAmd && chartSec <= in.amdMin * 20;
	if (amOkDraw && !S.amT.empty())
	{
		const double amPh = in.amdMin / 3.0;
		const int j0 = (std::max)(0, (int)S.amT.size() - in.amdKept * 3);
		for (int j = j0; j < (int)S.amT.size(); ++j)
		{
			const int p = S.amP[j];
			const COLORREF ac = p == 0 ? amdA : p == 1 ? amdM : amdD;
			const int atr = p == 0 ? amdATr : p == 1 ? amdMTr : amdDTr;
			const char* at = p == 0 ? "A" : p == 1 ? "M" : "D";
			boxes.push_back(DBox{ S.amT[j], S.amT[j] + (int64_t)(amPh * 60000), S.amH[j], S.amL[j], ac, atr, in.showLabels ? at : "", inkCol, 0, 0 });
		}
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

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

	const int boxFirst = (std::max)(0, (int)boxes.size() - MAX_BOXES);
	int usedBoxes = 0, usedBoxText = 0;
	for (int k = boxFirst; k < (int)boxes.size(); ++k)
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
		t.Color = b.fill;   // Pine border is fully transparent
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;

		if (!b.tx.empty())
		{
			s_UseTool x;
			x.Clear();
			x.ChartNumber = sc.ChartNumber;
			x.DrawingType = DRAWING_TEXT;
			x.LineNumber = lineBase + SLOT_BOXTEXT + usedBoxText;
			x.AddMethod = UTAM_ADD_OR_ADJUST;
			x.AddAsUserDrawnDrawing = 0;
			x.Region = sc.GraphRegion;
			x.BeginDateTime = toChart(b.ha == 0 ? b.x1 : b.ha == 2 ? b.x2 : b.x1 + (b.x2 - b.x1) / 2);
			x.BeginValue = b.va == 0 ? (std::max)(b.top, b.bot) : b.va == 2 ? (std::min)(b.top, b.bot) : (b.top + b.bot) / 2;
			x.Text = b.tx.c_str();
			x.Color = b.tc;
			x.FontSize = fontSize;
			x.FontFace = "Consolas";
			x.TransparentLabelBackground = 1;
			x.TextAlignment = (b.ha == 0 ? DT_LEFT : b.ha == 2 ? DT_RIGHT : DT_CENTER) | (b.va == 0 ? DT_TOP : b.va == 2 ? DT_BOTTOM : DT_VCENTER);
			sc.UseTool(x);
			++usedBoxText;
		}
	}

	const int labFirst = (std::max)(0, (int)labels.size() - MAX_LABELS);
	int usedLabels = 0;
	for (int k = labFirst; k < (int)labels.size(); ++k)
	{
		const DLabel& g = labels[k];
		if (g.tx.empty() || naT(g.x) || naD(g.y))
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
		t.Text = g.tx.c_str();
		t.Color = g.c;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		// label_left: right of the point; label_up: below; label_down: above;
		// abovebar marker: above the bar high; belowbar marker: below the bar low
		t.TextAlignment = g.al == AL_LEFT ? (DT_LEFT | DT_VCENTER) : (g.al == AL_UP || g.al == AL_BELOW) ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- table ----
	int usedPanel = 0;
	if (showTable)
	{
		std::vector<std::string> rows;
		rows.push_back("Forever Model (" + TfName(ltfSec) + "-" + TfName(htf.sec) + ")");
		rows.push_back(std::string("Bias: ") + (in.bias == 0 ? "Neutral" : in.bias == 1 ? "Bullish" : "Bearish"));
		const std::string selfSym = sc.Symbol.GetChars();
		rows.push_back(p1Ok ? selfSym + " / " + p1Nm + (p2Ok ? " + " + p2Nm : "") : "No SMT pair chart for " + selfSym + ", set the SMT pair chart number");
		if (!tfOk)
			rows.push_back("Needs a " + TfName(ltfSec) + " chart");
		if (in.useTime && (in.bOn[0] || in.bOn[1] || in.bOn[2] || in.bOn[3]))
		{
			std::string bl;
			const int bIdx[4] = { IN_B1_START, IN_B2_START, IN_B3_START, IN_B4_START };
			for (int b = 0; b < 4; ++b)
			{
				if (!in.bOn[b]) continue;
				char buf[32];
				snprintf(buf, sizeof(buf), "%04d-%04d", sc.Input[bIdx[b]].GetInt(), sc.Input[bIdx[b] + 1].GetInt());
				if (!bl.empty()) bl += " | ";
				bl += buf;
			}
			rows.push_back(bl);
		}
		{
			static const char* MON[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
			int y, m, d;
			CivilFromSerial(sc.BaseDateTimeIn[last].GetDate(), y, m, d);
			char buf[32];
			snprintf(buf, sizeof(buf), "%d %s %d", d, MON[(m + 11) % 12], y);
			rows.push_back(buf);
		}
		int w = 0;
		for (const std::string& r : rows) w = (std::max)(w, Utf8Len(r));
		std::string txt;
		for (const std::string& r : rows)
		{
			const int padL = (w - Utf8Len(r)) / 2;
			txt += std::string(padL, ' ') + r + std::string(w - Utf8Len(r) - padL, ' ') + "\n";   // centred cells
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
		const bool right = tablePos == 0 || tablePos == 1;
		const bool top = tablePos == 0 || tablePos == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = tblText;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 0;
		t.FontBackColor = tblFill;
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
	sweep(SLOT_BOXTEXT, usedBoxText, r_UsedBoxText, MAX_BOXES);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedBoxText = usedBoxText;
	r_UsedPanel = usedPanel;
}
