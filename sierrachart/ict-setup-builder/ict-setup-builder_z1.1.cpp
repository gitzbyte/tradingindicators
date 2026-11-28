#include "sierrachart.h"
SCDLLName("ICT Setup Builder z1.1")

/*
  ICT Setup Builder  -  Sierra Chart ACSIL port, version z1.1

  Original: "ICT Setup Builder" (listed on the site as "ICT Setup Builder+"),
            Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/ict-setup-builder/ict-setup-builder.pine in this repository.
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
                       - sc.TransparencyLevel does not exist: the shading
                         transparency (90, as in Pine) is now set with
                         sc.SetChartStudyTransparencyLevel when the study
                         loads or the chartbook opens.
                       - Alerts now pass the bar index to sc.SetAlert, so
                         they fire on the bar that triggered them (the study
                         loops over bars itself, and the short form uses
                         sc.Index).
                       - Position sizing falls back to a point value of 1
                         when Sierra reports no currency value per tick,
                         instead of dividing by zero; contract counts are
                         capped.
                       - On charts that use Sierra's evening session,
                         session-relative times (the 4H anchor and the time
                         since session start) now start at the evening
                         session start, where Sierra begins the trading day.
                         Charts without an evening session are unchanged.

  How the port maps the Pine script
    - Everything Pine runs under barstate.isconfirmed runs once per closed bar,
      in script order: HTF orderflow, swings and sweeps, liquidity levels, the six
      entry models (IFVG, breaker, CISD, suspension block, MSS + FVG, FVG
      rejection), zone and plan updates. A full recalculation rebuilds everything.
    - Pine creates drawings and edits them later. Here each object (level, zone,
      plan, skip mark, macro name) keeps its drawing coordinates and a creation
      number; the drawing pass rebuilds them on every update and emits the newest
      500 lines / labels / boxes, like Pine's drawing limits.
    - Macro shading (bgcolor) and the rejection candle (barcolor) are subgraphs.
      The shading's 90% transparency is the study's Transparency Level, set to
      90 when the study is added or the chartbook is opened.
    - Pine quirks are kept and marked "Quirk kept".

  Differences from the Pine version
    - HTF data (15m / 1H / 4H / D orderflow and gaps, HTF swings, PDH/PDL,
      PWH/PWL) is built from the chart's own bars. Intraday HTF periods start at
      the chart session start (sc.StartTime1) inside Sierra's trading day, days
      are Sierra trading days, weeks start on Monday. The first, partial HTF
      period on the chart is skipped for orderflow and swings; PD/PW start with
      the second day/week loaded. TradingView has HTF history before the first
      chart bar, so the first periods differ. An HTF bar's time is the time of
      its first chart bar.
    - ta.pivothigh/pivotlow ties: the centre bar must be strictly higher (lower)
      than every other bar of the window (assumption, see report).
    - Sierra line and text drawings have no alpha: faded colours (non-setup zone
      names, held / taken / stale levels, the 50% LRLR trendline, dim marks) are
      drawn at full colour. Box fills keep their Pine transparency.
    - Tooltips (skip reasons on the x marks, plan details, dashboard notes) are
      not available in Sierra and are dropped.
    - The dashboard (Pine table) is one fixed text drawing; cell backgrounds are
      dropped. "Chart text color" replaces chart.fg_color (dashboard and live
      plan labels).
    - The HTF FVG box caption is a separate text drawing at the box edge.
    - alert() and alertcondition() become sc.SetAlert on the newest closed bar
      only (never on history), enabled with "Enable alerts".
    - "Unlock advanced settings" is kept for input order but has no effect, as in
      Pine (it only greys out inputs). The custom session is two hhmm inputs.
    - syminfo.root is read from the leading letters of the Sierra symbol (month
      code stripped); point value = CurrencyValuePerTick / TickSize (1 when
      Sierra reports no currency value per tick).
    - A drawing that Pine's limit garbage-collected stays deleted in Pine; here a
      still-live object can reappear when the count drops below 500 again.
    - Needs a time-based chart (Pine timeframe.in_seconds).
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

namespace isb_z11 {

const int64_t NA_T = INT64_MIN;
const int NA_I = INT_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int ZCAP = 40;
const int XCAP = 60;

// label placement (Pine label styles)
enum { ST_LEFT = 0, ST_RIGHT, ST_UP, ST_DOWN, ST_CENTER };

// ---------- HTF aggregation (request.security replacement) ----------

struct HBar { int64_t t; double o, h, l, c; };

struct Agg
{
	int64_t key = NA_T;
	bool partial = true;
	HBar cur{ 0, 0, 0, 0, 0 };
	std::deque<HBar> hist;

	void Reset() { key = NA_T; partial = true; hist.clear(); }
	// returns true on the first chart bar of a new period (the previous one closed)
	bool Feed(int64_t k, int64_t t, double O, double H, double L, double C)
	{
		bool closed = false;
		if (k != key)
		{
			if (key != NA_T)
			{
				if (!partial)
				{
					hist.push_back(cur);
					if (hist.size() > 40) hist.pop_front();
					closed = true;
				}
				partial = false;
			}
			key = k;
			cur = HBar{ t, O, H, L, C };
		}
		else
		{
			if (H > cur.h) cur.h = H;
			if (L < cur.l) cur.l = L;
			cur.c = C;
		}
		return closed;
	}
	// Pine x[k] of the HTF series seen with lookahead_on: k = 1 is the last closed period
	const HBar* Back(int k) const
	{
		int n = (int)hist.size();
		return k >= 1 && k <= n ? &hist[n - k] : nullptr;
	}
	double H(int k) const { const HBar* b = Back(k); return b ? b->h : NA_D; }
	double L(int k) const { const HBar* b = Back(k); return b ? b->l : NA_D; }
	double C(int k) const { const HBar* b = Back(k); return b ? b->c : NA_D; }
	int64_t T(int k) const { const HBar* b = Back(k); return b ? b->t : NA_T; }
	// ta.pivothigh/low(src, k, k)[1] on the HTF series
	double Pivot(int k, bool hi) const
	{
		int n = (int)hist.size();
		if (n < 2 * k + 1) return NA_D;
		double v = hi ? H(k + 1) : L(k + 1);
		for (int j = 1; j <= 2 * k + 1; ++j)
		{
			if (j == k + 1) continue;
			double w = hi ? H(j) : L(j);
			if (hi ? !(v > w) : !(v < w)) return NA_D;
		}
		return v;
	}
};

// ---------- Pine types ----------

struct Sw { double p; int b; bool used; };
struct Gp { int d; double top; double bot; int64_t b0; int64_t bm; bool inv; };

struct Zn
{
	int mdl = 0, d = 0;
	double top = NA_D, bot = NA_D;
	int b0 = 0, b1 = 0;
	double swing = NA_D;
	bool setup = false, mit = false;
	bool drawn = false;
	int right = 0;          // box right edge and label x (bar index)
	int seqBx = 0, seqLb = 0;
};

struct Dot { int b; double p; int seq; };

struct Lq
{
	double p = NA_D;
	int d = 0, kind = 0;
	std::string nm;
	int64_t t0 = NA_T;
	int born = 0;
	int cnt = 1;
	bool taken = false;
	int64_t takenT = NA_T;
	bool held = false, brk = false;
	double lastTouch = NA_D;
	int64_t lnX2 = NA_T;
	int lnStyle = 0, lnWidth = 1;
	int64_t lbX = NA_T;
	bool hasTl = false;
	int tlB1 = 0, tlB2 = 0;
	double tlP1 = NA_D, tlP2 = NA_D;
	std::vector<Dot> dots;
	int seqLn = 0, seqLb = 0, seqTl = 0;
};

struct Pl
{
	int d = 0, mdl = 0;
	double en = NA_D, sl = NA_D, tp = NA_D;
	std::string tpNm;
	int n = 0, micro = 0;
	double rUsd = 0;
	int st = 0;
	int b0 = 0;
	int fillB = NA_I, endB = NA_I;
	double res = NA_D;
	bool hid = false;
	int seqTp = 0, seqSl = 0, seqLe = 0, seqLb = 0;
};

struct Hs
{
	std::deque<Gp> gaps;
	int64_t lastT = 0;
	double shP = NA_D;
	int64_t shT = NA_T;
	double slP = NA_D;
	int64_t slT = NA_T;
	int bias = 0;
	void Reset() { gaps.clear(); lastT = 0; shP = NA_D; shT = NA_T; slP = NA_D; slT = NA_T; bias = 0; }
};

struct St
{
	int warnB = -100, warnBs = -100, nSetup = 0, nSkip = 0, usedH = -1, usedL = -1;
	bool aL = false, aS = false;
};

struct Ss { double hi = NA_D, lo = NA_D; int64_t hiT = NA_T, loT = NA_T; bool inS = false; };

struct MacLbl { int64_t t; double y; std::string nm; int seq; };
struct XLbl { int b; double y; int d; int seq; };

struct State
{
	int lastDone = -1;
	int seq = 0;
	std::vector<int64_t> tms;   // UTC ms per bar (Pine time)
	std::vector<int> tday;      // Sierra trading day per bar (Pine time("D"))
	std::vector<int> nyMin;     // New York minute of day per bar
	std::vector<int64_t> hkey;  // intraday period key base per bar
	// ATR(14), mv15 history
	double prevClose = NA_D, atr = NA_D, trSum = 0;
	int trCount = 0;
	double mv15Prev = NA_D;
	bool prevInMac = false;
	std::deque<MacLbl> macL;
	// HTF
	Agg a15, a60, a240, aD;
	int curDay = INT_MIN, curWeek = INT_MIN;
	double dH = NA_D, dL = NA_D, wH = NA_D, wL = NA_D;
	double pdh = NA_D, pdl = NA_D, pwh = NA_D, pwl = NA_D;
	double pdhPrev = NA_D, pwhPrev = NA_D;
	Hs hs[4];
	Ss ss[2];
	int lastHtfB = -100, lastHtfS = -100;
	// swings and sweeps
	std::deque<Sw> s1H, s1L, s2H, s2L;
	std::deque<int> swpB, swpS;
	// liquidity
	std::deque<Lq> lqs;
	int64_t lastSwT = 0;
	// zones, marks, plans
	std::deque<Zn> zns;
	std::deque<XLbl> xs;
	std::deque<Pl> pls;
	St st;
	std::deque<Gp> gps;
	// CISD
	double bOrg = NA_D, bExt = NA_D, sOrg = NA_D, sExt = NA_D;
	int bOrgB = NA_I, sOrgB = NA_I;
	int lastCd = 0;
	double lastCdLv = NA_D;
	bool lastCdLive = false;
	// suspension block
	std::deque<Zn> sbs;
	// MSS
	double sh5 = NA_D, sl5 = NA_D, mStart = NA_D;
	int sh5b = NA_I, sl5b = NA_I, mState = 0, mDir = 0, mBar = NA_I;
	bool mOk = false, mOut = false;
	std::string mWhy;

	void Reset()
	{
		*this = State();
	}
};

struct In
{
	int mIfvg, kIfB, kIfS, mBrk, kBrB, kBrS, mCisd, kCdB, kCdS, mSb, kSbB, kSbS, mMss, kMsB, kMsS, mRej, kRjB, kRjS;
	bool allZones;
	int fBias, fSess, custStart, custEnd;
	bool mShade, fSweep, fHtfFvg;
	int fHtfTf;
	bool fPd, lDay, lWeek, lSess, lSw;
	int lSwTf;
	bool lEq, lTl, aPlans;
	int aEntry, aStop, aTicks, aTp;
	double aRR, aMaxR, aRisk;
	int aShown;
	bool aSkip, aHideMit, aUpd, aDash;
	int aDashPos, aDashSz, sTxt;
	bool alerts;
};

// ---------- helpers ----------

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

// Pine str.tostring(float) default formatting (trailing zeros removed)
static std::string FmtNum(double v, int dec = 6)
{
	char b[64];
	snprintf(b, sizeof(b), "%.*f", dec, v);
	std::string s = b;
	if (s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s;
}

static size_t U8Len(const std::string& s)
{
	size_t n = 0;
	for (unsigned char ch : s)
		if ((ch & 0xC0) != 0x80) ++n;
	return n;
}

static std::string PadTo(const std::string& s, size_t w)
{
	std::string out = s;
	for (size_t n = U8Len(s); n < w; ++n) out += ' ';
	return out;
}

static const char* ModelName(int m)
{
	switch (m)
	{
	case 0: return "IFVG";
	case 1: return "BRKR";
	case 2: return "CISD";
	case 3: return "SB";
	case 4: return "MSS";
	default: return "FVG";
	}
}

inline bool InSess(int m, int startMin, int endMin)
{
	if (startMin == endMin) return true;
	return startMin < endMin ? (m >= startMin && m < endMin) : (m >= startMin || m < endMin);
}

inline int HhmmToMin(int v) { return (v / 100) * 60 + (v % 100); }

// int(math.floor(v)) for a contract count, clamped so the cast cannot overflow
inline int FloorToInt(double v)
{
	if (!(v > 0)) return 0;
	return v >= (double)INT_MAX ? INT_MAX : (int)std::floor(v);
}

// Pine syminfo.root from a Sierra symbol: leading letters, month code dropped
static std::string SymbolRoot(const char* sym)
{
	std::string s = sym ? sym : "";
	size_t k = 0;
	while (k < s.size() && ((s[k] >= 'A' && s[k] <= 'Z') || (s[k] >= 'a' && s[k] <= 'z'))) ++k;
	std::string root = s.substr(0, k);
	bool digitsNext = k < s.size() && s[k] >= '0' && s[k] <= '9';
	if (digitsNext && root.size() >= 2 && std::string("FGHJKMNQUVXZ").find(root.back()) != std::string::npos)
		root.pop_back();
	return root;
}

// ---------- drawing collection ----------

struct DLine { int seq; SCDateTime x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DBox { int seq; SCDateTime x1, x2; double top, bot; COLORREF border, fill; int transp; bool noBorder; };
struct DLabel { int seq; SCDateTime x; double y; std::string text; COLORREF c; int style; int size; };

} // namespace isb_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_IFVG = 0, IN_IF_B, IN_IF_S, IN_BRK, IN_BR_B, IN_BR_S, IN_CISD, IN_CD_B, IN_CD_S,
	IN_SB, IN_SB_B, IN_SB_S, IN_MSS, IN_MS_B, IN_MS_S, IN_REJ, IN_RJ_B, IN_RJ_S, IN_ALL_ZONES, IN_REJ_COLOR,
	IN_BIAS, IN_SESS, IN_CUST_START, IN_CUST_END, IN_MAC_SHADE, IN_MAC_COLOR, IN_SWEEP, IN_HTF_FVG, IN_HTF_TF, IN_PD,
	IN_L_DAY, IN_L_WEEK, IN_L_SESS, IN_L_SW, IN_L_SW_TF, IN_L_EQ, IN_L_TL,
	IN_UNLOCK, IN_PLANS, IN_ENTRY, IN_STOP, IN_TICKS, IN_TP, IN_RR, IN_MAX_R, IN_RISK, IN_SHOWN, IN_SKIP,
	IN_HIDE_MIT, IN_UPD, IN_DASH, IN_DASH_POS, IN_DASH_SZ,
	IN_C_BULL, IN_C_BEAR, IN_C_BUY, IN_C_SEL, IN_C_HTF, IN_C_TP, IN_C_SL, IN_TXT,
	IN_TEXT_COLOR, IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

enum SubgraphIndex { SG_MACRO = 0, SG_REJ, SG_COUNT };
static_assert(SG_COUNT <= SC_SUBGRAPHS_AVAILABLE, "too many subgraphs");

// Pine limits: max_lines_count = max_labels_count = max_boxes_count = 500
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 500;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_BOXES + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");

SCSFExport scsf_ICTSetupBuilder_z11(SCStudyInterfaceRef sc)
{
	using namespace isb_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "ICT Setup Builder z1.1";
		sc.StudyDescription = "Port of ICT Setup Builder (Pine v6) by arleay (@arleaynt). Six ICT entry models with filters, liquidity levels and trade plans.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Subgraph[SG_MACRO].Name = "ICT macros";
		sc.Subgraph[SG_MACRO].DrawStyle = DRAWSTYLE_BACKGROUND_TRANSPARENT;
		sc.Subgraph[SG_MACRO].PrimaryColor = RGB(0x78, 0x7B, 0x86);
		sc.Subgraph[SG_MACRO].DrawZeros = 0;
		sc.Subgraph[SG_REJ].Name = "FVG rejection candle";
		sc.Subgraph[SG_REJ].DrawStyle = DRAWSTYLE_COLOR_BAR;
		sc.Subgraph[SG_REJ].PrimaryColor = RGB(0x4F, 0xC3, 0xF7);
		sc.Subgraph[SG_REJ].DrawZeros = 0;

		const char* KEEP_B = "    bullish zones kept (0 hides)";
		const char* KEEP_S = "    bearish zones kept (0 hides)";
		auto keepInput = [&](int idx, const char* model, const char* side) {
			std::string nm = std::string("01 ") + model + side;
			sc.Input[idx].Name = nm.c_str();
			sc.Input[idx].SetInt(1);
			sc.Input[idx].SetIntLimits(0, 40);
		};
		sc.Input[IN_IFVG].Name = "01 IFVG";
		sc.Input[IN_IFVG].SetCustomInputStrings("Off;On;Singular");
		sc.Input[IN_IFVG].SetCustomInputIndex(2);
		keepInput(IN_IF_B, "IFVG", KEEP_B);
		keepInput(IN_IF_S, "IFVG", KEEP_S);
		sc.Input[IN_BRK].Name = "01 Breaker Block";
		sc.Input[IN_BRK].SetCustomInputStrings("Off;On;Unicorn");
		sc.Input[IN_BRK].SetCustomInputIndex(1);
		keepInput(IN_BR_B, "Breaker", KEEP_B);
		keepInput(IN_BR_S, "Breaker", KEEP_S);
		sc.Input[IN_CISD].Name = "01 CISD";
		sc.Input[IN_CISD].SetCustomInputStrings("Off;On;2X");
		sc.Input[IN_CISD].SetCustomInputIndex(0);
		keepInput(IN_CD_B, "CISD", KEEP_B);
		keepInput(IN_CD_S, "CISD", KEEP_S);
		sc.Input[IN_SB].Name = "01 Suspension Block";
		sc.Input[IN_SB].SetCustomInputStrings("Off;On;A+ only;Inverse");
		sc.Input[IN_SB].SetCustomInputIndex(2);
		keepInput(IN_SB_B, "Suspension Block", KEEP_B);
		keepInput(IN_SB_S, "Suspension Block", KEEP_S);
		sc.Input[IN_MSS].Name = "01 MSS + FVG";
		sc.Input[IN_MSS].SetCustomInputStrings("Off;On;Displaced");
		sc.Input[IN_MSS].SetCustomInputIndex(2);
		keepInput(IN_MS_B, "MSS + FVG", KEEP_B);
		keepInput(IN_MS_S, "MSS + FVG", KEEP_S);
		sc.Input[IN_REJ].Name = "01 FVG rejection";
		sc.Input[IN_REJ].SetCustomInputStrings("Off;On");
		sc.Input[IN_REJ].SetCustomInputIndex(1);
		keepInput(IN_RJ_B, "FVG rejection", KEEP_B);
		keepInput(IN_RJ_S, "FVG rejection", KEEP_S);
		sc.Input[IN_ALL_ZONES].Name = "01 Show every zone";
		sc.Input[IN_ALL_ZONES].SetYesNo(0);
		sc.Input[IN_REJ_COLOR].Name = "01 Rejection candle";
		sc.Input[IN_REJ_COLOR].SetColor(RGB(0x4F, 0xC3, 0xF7));

		sc.Input[IN_BIAS].Name = "02 HTF bias";
		sc.Input[IN_BIAS].SetCustomInputStrings("Off;15m;1H;4H;Daily;15m + 4H;1H + Daily");
		sc.Input[IN_BIAS].SetCustomInputIndex(0);
		sc.Input[IN_SESS].Name = "02 Session";
		sc.Input[IN_SESS].SetCustomInputStrings("Off;Asia;London;NY AM;NY PM;Custom;ICT macros");
		sc.Input[IN_SESS].SetCustomInputIndex(0);
		sc.Input[IN_CUST_START].Name = "02 Custom session start (hhmm, New York)";
		sc.Input[IN_CUST_START].SetInt(930); sc.Input[IN_CUST_START].SetIntLimits(0, 2359);
		sc.Input[IN_CUST_END].Name = "02 Custom session end (hhmm, New York)";
		sc.Input[IN_CUST_END].SetInt(1100); sc.Input[IN_CUST_END].SetIntLimits(0, 2359);
		sc.Input[IN_MAC_SHADE].Name = "02 Shade and name macros";
		sc.Input[IN_MAC_SHADE].SetYesNo(1);
		sc.Input[IN_MAC_COLOR].Name = "02 Macro color";
		sc.Input[IN_MAC_COLOR].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_SWEEP].Name = "02 Liquidity sweep";
		sc.Input[IN_SWEEP].SetYesNo(0);
		sc.Input[IN_HTF_FVG].Name = "02 HTF FVG";
		sc.Input[IN_HTF_FVG].SetYesNo(0);
		sc.Input[IN_HTF_TF].Name = "02 HTF FVG timeframe";
		sc.Input[IN_HTF_TF].SetCustomInputStrings("15m;1H;4H;Daily");
		sc.Input[IN_HTF_TF].SetCustomInputIndex(1);
		sc.Input[IN_PD].Name = "02 Premium / Discount";
		sc.Input[IN_PD].SetYesNo(0);

		sc.Input[IN_L_DAY].Name = "03 Day";
		sc.Input[IN_L_DAY].SetYesNo(1);
		sc.Input[IN_L_WEEK].Name = "03 Week";
		sc.Input[IN_L_WEEK].SetYesNo(1);
		sc.Input[IN_L_SESS].Name = "03 Asia / London";
		sc.Input[IN_L_SESS].SetYesNo(1);
		sc.Input[IN_L_SW].Name = "03 HTF swings";
		sc.Input[IN_L_SW].SetYesNo(1);
		sc.Input[IN_L_SW_TF].Name = "03 HTF swings timeframe";
		sc.Input[IN_L_SW_TF].SetCustomInputStrings("15m;1H;4H");
		sc.Input[IN_L_SW_TF].SetCustomInputIndex(0);
		sc.Input[IN_L_EQ].Name = "03 Equal highs / lows";
		sc.Input[IN_L_EQ].SetYesNo(1);
		sc.Input[IN_L_TL].Name = "03 Trendlines (LRLR)";
		sc.Input[IN_L_TL].SetYesNo(1);

		sc.Input[IN_UNLOCK].Name = "04 Unlock advanced settings (no effect, as in Pine)";
		sc.Input[IN_UNLOCK].SetYesNo(0);
		sc.Input[IN_PLANS].Name = "04 Show trade plans";
		sc.Input[IN_PLANS].SetYesNo(0);
		sc.Input[IN_ENTRY].Name = "04 Entry";
		sc.Input[IN_ENTRY].SetCustomInputStrings("Market;Zone edge");
		sc.Input[IN_ENTRY].SetCustomInputIndex(0);
		sc.Input[IN_STOP].Name = "04 Stop";
		sc.Input[IN_STOP].SetCustomInputStrings("Swing;Zone edge");
		sc.Input[IN_STOP].SetCustomInputIndex(0);
		sc.Input[IN_TICKS].Name = "04 Stop + ticks";
		sc.Input[IN_TICKS].SetInt(2); sc.Input[IN_TICKS].SetIntLimits(0, 50);
		sc.Input[IN_TP].Name = "04 Take profit";
		sc.Input[IN_TP].SetCustomInputStrings("Liquidity;Fixed R:R");
		sc.Input[IN_TP].SetCustomInputIndex(0);
		sc.Input[IN_RR].Name = "04 Take profit R";
		sc.Input[IN_RR].SetFloat(2.0); sc.Input[IN_RR].SetFloatLimits(0.5, 1000);
		sc.Input[IN_MAX_R].Name = "04 Max R to liquidity";
		sc.Input[IN_MAX_R].SetFloat(5.0); sc.Input[IN_MAX_R].SetFloatLimits(1, 1000);
		sc.Input[IN_RISK].Name = "04 Risk ($)";
		sc.Input[IN_RISK].SetFloat(500.0); sc.Input[IN_RISK].SetFloatLimits(1, 100000000);
		sc.Input[IN_SHOWN].Name = "04 Setups shown";
		sc.Input[IN_SHOWN].SetInt(5); sc.Input[IN_SHOWN].SetIntLimits(0, 30);
		sc.Input[IN_SKIP].Name = "04 Show skipped setups";
		sc.Input[IN_SKIP].SetYesNo(1);
		sc.Input[IN_HIDE_MIT].Name = "04 Hide mitigated";
		sc.Input[IN_HIDE_MIT].SetYesNo(0);
		sc.Input[IN_UPD].Name = "04 Also alert trade updates";
		sc.Input[IN_UPD].SetYesNo(0);
		sc.Input[IN_DASH].Name = "04 Dashboard";
		sc.Input[IN_DASH].SetYesNo(1);
		sc.Input[IN_DASH_POS].Name = "04 Dashboard position";
		sc.Input[IN_DASH_POS].SetCustomInputStrings("Top right;Top left;Bottom right;Bottom left");
		sc.Input[IN_DASH_POS].SetCustomInputIndex(0);
		sc.Input[IN_DASH_SZ].Name = "04 Dashboard text size";
		sc.Input[IN_DASH_SZ].SetCustomInputStrings("Tiny;Small;Normal");
		sc.Input[IN_DASH_SZ].SetCustomInputIndex(1);

		sc.Input[IN_C_BULL].Name = "05 Bull";
		sc.Input[IN_C_BULL].SetColor(RGB(0x26, 0xA6, 0x9A));
		sc.Input[IN_C_BEAR].Name = "05 Bear";
		sc.Input[IN_C_BEAR].SetColor(RGB(0xE0, 0x45, 0x7B));
		sc.Input[IN_C_BUY].Name = "05 Buyside";
		sc.Input[IN_C_BUY].SetColor(RGB(0xE0, 0x45, 0x7B));
		sc.Input[IN_C_SEL].Name = "05 Sellside";
		sc.Input[IN_C_SEL].SetColor(RGB(0x26, 0xA6, 0x9A));
		sc.Input[IN_C_HTF].Name = "05 HTF swings";
		sc.Input[IN_C_HTF].SetColor(RGB(0x95, 0x98, 0xA1));
		sc.Input[IN_C_TP].Name = "05 Target";
		sc.Input[IN_C_TP].SetColor(RGB(0x08, 0x99, 0x81));
		sc.Input[IN_C_SL].Name = "05 Stop";
		sc.Input[IN_C_SL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_TXT].Name = "05 Text";
		sc.Input[IN_TXT].SetCustomInputStrings("Tiny;Small;Normal");
		sc.Input[IN_TXT].SetCustomInputIndex(0);

		sc.Input[IN_TEXT_COLOR].Name = "06 Chart text color (Sierra only, Pine chart.fg_color)";
		sc.Input[IN_TEXT_COLOR].SetColor(RGB(0xB2, 0xB5, 0xBE));
		sc.Input[IN_ALERTS].Name = "06 Enable alerts (Sierra only)";
		sc.Input[IN_ALERTS].SetYesNo(0);
		return;
	}

	// z1.1: sc.TransparencyLevel does not exist in ACSIL. The study transparency
	// level (used by the transparent background shading) is set with
	// sc.SetChartStudyTransparencyLevel once per load of the study (persistent ints
	// are not saved with the chartbook), so a change in Study Settings lasts until
	// the chartbook is reopened.
	if (!sc.LastCallToFunction && sc.GetPersistentInt(9871) == 0)
	{
		sc.SetChartStudyTransparencyLevel(sc.ChartNumber, sc.StudyGraphInstanceID, 90);
		sc.GetPersistentInt(9871) = 1;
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
	In in;
	in.mIfvg = (int)sc.Input[IN_IFVG].GetIndex();
	in.kIfB = sc.Input[IN_IF_B].GetInt();
	in.kIfS = sc.Input[IN_IF_S].GetInt();
	in.mBrk = (int)sc.Input[IN_BRK].GetIndex();
	in.kBrB = sc.Input[IN_BR_B].GetInt();
	in.kBrS = sc.Input[IN_BR_S].GetInt();
	in.mCisd = (int)sc.Input[IN_CISD].GetIndex();
	in.kCdB = sc.Input[IN_CD_B].GetInt();
	in.kCdS = sc.Input[IN_CD_S].GetInt();
	in.mSb = (int)sc.Input[IN_SB].GetIndex();
	in.kSbB = sc.Input[IN_SB_B].GetInt();
	in.kSbS = sc.Input[IN_SB_S].GetInt();
	in.mMss = (int)sc.Input[IN_MSS].GetIndex();
	in.kMsB = sc.Input[IN_MS_B].GetInt();
	in.kMsS = sc.Input[IN_MS_S].GetInt();
	in.mRej = (int)sc.Input[IN_REJ].GetIndex();
	in.kRjB = sc.Input[IN_RJ_B].GetInt();
	in.kRjS = sc.Input[IN_RJ_S].GetInt();
	in.allZones = sc.Input[IN_ALL_ZONES].GetYesNo() != 0;
	const COLORREF cRej = sc.Input[IN_REJ_COLOR].GetColor();
	in.fBias = (int)sc.Input[IN_BIAS].GetIndex();
	in.fSess = (int)sc.Input[IN_SESS].GetIndex();
	in.custStart = HhmmToMin(sc.Input[IN_CUST_START].GetInt());
	in.custEnd = HhmmToMin(sc.Input[IN_CUST_END].GetInt());
	in.mShade = sc.Input[IN_MAC_SHADE].GetYesNo() != 0;
	const COLORREF mCol = sc.Input[IN_MAC_COLOR].GetColor();
	in.fSweep = sc.Input[IN_SWEEP].GetYesNo() != 0;
	in.fHtfFvg = sc.Input[IN_HTF_FVG].GetYesNo() != 0;
	in.fHtfTf = (int)sc.Input[IN_HTF_TF].GetIndex();
	in.fPd = sc.Input[IN_PD].GetYesNo() != 0;
	in.lDay = sc.Input[IN_L_DAY].GetYesNo() != 0;
	in.lWeek = sc.Input[IN_L_WEEK].GetYesNo() != 0;
	in.lSess = sc.Input[IN_L_SESS].GetYesNo() != 0;
	in.lSw = sc.Input[IN_L_SW].GetYesNo() != 0;
	in.lSwTf = (int)sc.Input[IN_L_SW_TF].GetIndex();
	in.lEq = sc.Input[IN_L_EQ].GetYesNo() != 0;
	in.lTl = sc.Input[IN_L_TL].GetYesNo() != 0;
	in.aPlans = sc.Input[IN_PLANS].GetYesNo() != 0;
	in.aEntry = (int)sc.Input[IN_ENTRY].GetIndex();
	in.aStop = (int)sc.Input[IN_STOP].GetIndex();
	in.aTicks = sc.Input[IN_TICKS].GetInt();
	in.aTp = (int)sc.Input[IN_TP].GetIndex();
	in.aRR = sc.Input[IN_RR].GetFloat();
	in.aMaxR = sc.Input[IN_MAX_R].GetFloat();
	in.aRisk = sc.Input[IN_RISK].GetFloat();
	in.aShown = sc.Input[IN_SHOWN].GetInt();
	in.aSkip = sc.Input[IN_SKIP].GetYesNo() != 0;
	in.aHideMit = sc.Input[IN_HIDE_MIT].GetYesNo() != 0;
	in.aUpd = sc.Input[IN_UPD].GetYesNo() != 0;
	in.aDash = sc.Input[IN_DASH].GetYesNo() != 0;
	in.aDashPos = (int)sc.Input[IN_DASH_POS].GetIndex();
	in.aDashSz = (int)sc.Input[IN_DASH_SZ].GetIndex();
	const COLORREF cBull = sc.Input[IN_C_BULL].GetColor();
	const COLORREF cBear = sc.Input[IN_C_BEAR].GetColor();
	const COLORREF cBuy = sc.Input[IN_C_BUY].GetColor();
	const COLORREF cSel = sc.Input[IN_C_SEL].GetColor();
	const COLORREF cHtfL = sc.Input[IN_C_HTF].GetColor();
	const COLORREF cTp = sc.Input[IN_C_TP].GetColor();
	const COLORREF cSl = sc.Input[IN_C_SL].GetColor();
	in.sTxt = (int)sc.Input[IN_TXT].GetIndex();
	const COLORREF cTxt = sc.Input[IN_TEXT_COLOR].GetColor();
	in.alerts = sc.Input[IN_ALERTS].GetYesNo() != 0;
	const COLORREF cDim = RGB(0x8D, 0x94, 0x9F);
	const COLORREF cWarn = RGB(0xFF, 0xA7, 0x26);
	static const int SIZES3[] = { 7, 9, 11 };   // Tiny, Small, Normal
	const int txtSize = SIZES3[(std::min)(2, (std::max)(0, in.sTxt))];
	const int dashSize = SIZES3[(std::min)(2, (std::max)(0, in.aDashSz))];


	const int cs = sc.SecondsPerBar;
	const bool chartOk = cs > 0;
	const bool intraday = cs > 0 && cs < 86400;
	const double tk = sc.TickSize > 0 ? sc.TickSize : 0.01;
	const double pv = sc.CurrencyValuePerTick > 0 ? sc.CurrencyValuePerTick / tk : 1.0;
	const int64_t extMs = (int64_t)20 * cs * 1000;
	const bool planOn = in.aPlans && in.aShown > 0;
	const bool onIfvg = in.mIfvg != 0, onBrk = in.mBrk != 0, onCisd = in.mCisd != 0;
	const bool onSb = in.mSb != 0, onMss = in.mMss != 0, onRej = in.mRej != 0;
	const bool showMac = in.fSess == 6 && cs <= 900;
	static const int HTF_SEC[] = { 900, 3600, 14400, 86400 };
	const int fHtfSec = HTF_SEC[(std::min)(3, (std::max)(0, in.fHtfTf))];
	static const char* HTF_NAME[] = { "15m", "1H", "4H", "Daily" };
	const char* fHtfName = HTF_NAME[(std::min)(3, (std::max)(0, in.fHtfTf))];
	static const char* SW_NAME[] = { "15m", "1H", "4H" };
	const int swIdx = (std::min)(2, (std::max)(0, in.lSwTf));
	const int swTfSec = HTF_SEC[swIdx];
	const std::string symbol = sc.Symbol.GetChars();
	const std::string root = SymbolRoot(symbol.c_str());
	const bool hasMicro = root == "NQ" || root == "ES" || root == "YM" || root == "RTY" || root == "GC" || root == "CL";
	const std::string DOT = " \xC2\xB7 ";   // " · "
	const std::string CR = "free script by @arleaynt" + DOT + "if you paid for this, you were scammed :(";

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	if (sc.ArraySize <= 0)
		return;

	// ---- per-bar caches (time, trading day, New York minute, period key) ----
	{
		const int n = sc.ArraySize;
		S.tms.resize(n, 0);
		S.tday.resize(n, 0);
		S.nyMin.resize(n, 0);
		S.hkey.resize(n, 0);
		const int from = (std::max)(0, (std::min)(S.lastDone + 1, sc.UpdateStartIndex));
		for (int k = from; k < n; ++k)
		{
			const SCDateTime dt = sc.BaseDateTimeIn[k];
			S.tms[k] = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));
			S.tday[k] = sc.GetTradingDayDate(dt);
			const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_NEW_YORK);
			S.nyMin[k] = ny.GetHour() * 60 + ny.GetMinute();
			S.hkey[k] = ((dt.GetTimeInSeconds() - (sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1)) % 86400 + 86400) % 86400;   // seconds since session start
		}
	}

	auto macroOf = [&](int m, std::string* nm) -> bool {
		static const int MAC[8][2] = { { 153, 180 }, { 243, 270 }, { 530, 550 }, { 590, 610 }, { 650, 670 }, { 710, 730 }, { 790, 820 }, { 915, 945 } };
		static const char* MAC_NM[8] = { "London Open", "London Close", "NY AM 1", "NY AM 2", "NY AM 3", "NY Lunch", "NY PM", "Macro Close" };
		for (int k = 0; k < 8; ++k)
		{
			if (InSess(m, MAC[k][0], MAC[k][1]))
			{
				if (nm) *nm = MAC_NM[k];
				return true;
			}
		}
		if (nm) *nm = "Macro Close";
		return false;
	};
	auto sessOf = [&](int m, bool mac) -> bool {
		switch (in.fSess)
		{
		case 1: return InSess(m, 20 * 60, 2 * 60);
		case 2: return InSess(m, 3 * 60, 9 * 60);
		case 3: return InSess(m, 9 * 60 + 30, 12 * 60);
		case 4: return InSess(m, 13 * 60, 16 * 60);
		case 5: return InSess(m, in.custStart, in.custEnd);
		case 6: return mac && cs <= 900;
		default: return true;
		}
	};

	// ---- macro shading subgraph (Pine bgcolor, every bar including the forming one) ----
	for (int k = (std::max)(0, sc.UpdateStartIndex); k < sc.ArraySize; ++k)
	{
		const bool mac = macroOf(S.nyMin[k], nullptr);
		const bool on = showMac && in.mShade && mac;
		sc.Subgraph[SG_MACRO][k] = on ? 1.0 : 0.0;
		sc.Subgraph[SG_MACRO].DataColor[k] = mCol;
	}

	// ---- current-bar context used by the Pine-mirroring helpers ----
	int bi = 0;
	double O = 0, H = 0, L = 0, C = 0, atrV = NA_D, pdMid = NA_D;
	int64_t tm = 0;
	bool inSes = true;
	std::vector<std::string> alertMsgs;

	auto Hi = [&](int j) -> double { return j >= 0 && j < sc.ArraySize ? (double)sc.High[j] : NA_D; };
	auto Lo = [&](int j) -> double { return j >= 0 && j < sc.ArraySize ? (double)sc.Low[j] : NA_D; };
	auto Op = [&](int j) -> double { return j >= 0 && j < sc.ArraySize ? (double)sc.Open[j] : NA_D; };
	auto Cl = [&](int j) -> double { return j >= 0 && j < sc.ArraySize ? (double)sc.Close[j] : NA_D; };
	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };

	// Pine f_hiBetween / f_loBetween (bar indices, na when a > b)
	auto HiBetween = [&](int a, int b) -> double {
		double r = NA_D;
		if (a <= b)
			for (int j = (std::max)(a, 0); j <= b; ++j)
			{
				double v = Hi(j);
				r = naD(r) ? v : (v > r ? v : r);
			}
		return r;
	};
	auto LoBetween = [&](int a, int b) -> double {
		double r = NA_D;
		if (a <= b)
			for (int j = (std::max)(a, 0); j <= b; ++j)
			{
				double v = Lo(j);
				r = naD(r) ? v : (v < r ? v : r);
			}
		return r;
	};
	// ta.pivothigh/low(src, k, k) on chart bars, evaluated at bar i
	auto PivotAt = [&](int i, int k, bool hi) -> double {
		if (i - 2 * k < 0) return NA_D;
		const int m = i - k;
		const double v = hi ? Hi(m) : Lo(m);
		for (int j = i - 2 * k; j <= i; ++j)
		{
			if (j == m) continue;
			const double w = hi ? Hi(j) : Lo(j);
			if (hi ? !(v > w) : !(v < w)) return NA_D;
		}
		return v;
	};
	auto HighestLowest = [&](int i, int n, bool hi) -> double {
		if (i - n + 1 < 0) return NA_D;
		double r = hi ? Hi(i) : Lo(i);
		for (int j = i - n + 1; j < i; ++j)
		{
			double v = hi ? Hi(j) : Lo(j);
			if (hi ? v > r : v < r) r = v;
		}
		return r;
	};

	auto biasOf = [&](int k) -> int { return S.hs[k].bias; };
	auto BiasF = [&]() -> int {
		switch (in.fBias)
		{
		case 1: return biasOf(0);
		case 2: return biasOf(1);
		case 3: return biasOf(2);
		case 4: return biasOf(3);
		case 5: return biasOf(0) == biasOf(2) ? biasOf(0) : 0;
		case 6: return biasOf(1) == biasOf(3) ? biasOf(1) : 0;
		default: return 0;
		}
	};

	auto sweepIdx = [&](int d) -> int {
		int r = -1;
		const std::deque<int>& a = d == 1 ? S.swpB : S.swpS;
		for (int k = (int)a.size() - 1; k >= 0; --k)
		{
			if (bi - a[k] <= 10 && a[k] >= 0)
			{
				r = k;
				break;
			}
		}
		return r;
	};

	auto filt = [&](int d, double mid, bool chkSess, bool chkSweep, bool chkHtf, bool chkPd) -> std::string {
		(void)chkSess;   // Quirk kept: unused in the Pine f_filt as well
		std::string r;
		const int biasF = BiasF();
		if (in.fBias != 0 && biasF != d)
			r = biasF == 0 ? "htf bias neutral" : "htf bias against";
		else if (chkSweep && in.fSweep && sweepIdx(d) < 0)
			r = "no liquidity sweep";
		else if (chkHtf && in.fHtfFvg && fHtfSec > cs && bi - (d == 1 ? S.lastHtfB : S.lastHtfS) > 5)
			r = "not from an htf gap";
		else if (chkPd && in.fPd && (d == 1 ? mid >= pdMid : mid <= pdMid))
			r = d == 1 ? "zone in premium" : "zone in discount";
		return r;
	};

	// ---------- liquidity levels ----------
	auto lqCol = [&](const Lq& q) -> COLORREF { return q.kind == 2 ? cHtfL : q.d == 1 ? cBuy : cSel; };
	auto lqSt = [](int kind) -> int { return kind == 1 ? 1 : kind == 2 ? 2 : 0; };   // 0 solid, 1 dashed, 2 dotted
	auto lqTxt = [&](const Lq& q) -> std::string {
		std::string s = q.nm + (q.kind >= 3 ? " \xC3\x97" + std::to_string(q.cnt) : std::string());
		return q.taken ? s + " \xE2\x9C\x93" : s;
	};

	// Pine f_lqAdd; returns the index of the new level or -1
	auto lqAdd = [&](double p, int d, int kind, const std::string& nm, int64_t t0, int born) -> int {
		int r = -1;
		bool dup = false;
		for (const Lq& q : S.lqs)
			if (!q.taken && q.d == d && q.kind == kind && std::fabs(q.p - p) <= tk)
				dup = true;
		if (!dup && !naD(p))
		{
			Lq q;
			q.p = p; q.d = d; q.kind = kind; q.nm = nm; q.t0 = t0; q.born = born;
			const bool pool = kind >= 3;
			q.lnX2 = pool ? tm : tm + extMs;
			q.lnStyle = lqSt(kind);
			q.lnWidth = pool ? 2 : 1;
			q.seqLn = S.seq++;
			q.lbX = pool ? t0 : tm + extMs;
			q.seqLb = S.seq++;
			S.lqs.push_back(q);
			r = (int)S.lqs.size() - 1;
			int nT = 0;
			for (const Lq& x : S.lqs)
				if (x.taken) nT += 1;
			if (S.lqs.size() > 90 || nT > 30)
			{
				for (int j = 0; j < (int)S.lqs.size(); ++j)
				{
					const Lq& o = S.lqs[j];
					if ((o.taken || S.lqs.size() > 90) && !o.held)
					{
						S.lqs.erase(S.lqs.begin() + j);
						r = j < r ? r - 1 : j == r ? -1 : r;
						break;
					}
				}
			}
		}
		return r;
	};
	auto dot = [&](int qi, int b, double p) { S.lqs[qi].dots.push_back(Dot{ b, p, S.seq++ }); };
	auto replaceLq = [&](int kind, int d, const std::string& nm) {
		for (int j = (int)S.lqs.size() - 1; j >= 0; --j)
		{
			const Lq& o = S.lqs[j];
			if (o.kind == kind && o.d == d && o.nm == nm && !o.taken && !o.held)
				S.lqs.erase(S.lqs.begin() + j);
		}
	};

	auto eqLevels = [&](int d) {
		const std::deque<Sw>& a = d == 1 ? S.s2H : S.s2L;
		const int n = (int)a.size();
		if (n < 2) return;
		const Sw r = a[n - 1];
		for (int ii = n - 2; ii >= 0; --ii)
		{
			const Sw l = a[ii];
			if (r.b - l.b > 200)
				break;
			const bool nearV = std::fabs(r.p - l.p) <= 0.15 * atrV;
			const bool apart = r.b - l.b >= 5;
			const bool ext = d == 1 ? l.p >= r.p : l.p <= r.p;
			if (nearV && apart && ext)
			{
				const double between = d == 1 ? HiBetween(l.b + 1, r.b - 1) : LoBetween(l.b + 1, r.b - 1);
				const bool untaken = d == 1 ? between <= l.p : between >= l.p;
				const double pull = d == 1 ? LoBetween(l.b + 1, r.b - 1) : HiBetween(l.b + 1, r.b - 1);
				const bool pulled = d == 1 ? l.p - pull >= atrV : pull - l.p >= atrV;
				const double origin = d == 1 ? LoBetween(l.b - 30, l.b) : HiBetween(l.b - 30, l.b);
				const bool moved = std::fabs(l.p - origin) >= 2.5 * atrV || std::fabs(l.p - pull) >= 2.5 * atrV;
				if (untaken && pulled && moved)
				{
					int ex = -1;
					for (int k = 0; k < (int)S.lqs.size(); ++k)
					{
						const Lq& q = S.lqs[k];
						if (q.kind == 3 && q.d == d && !q.taken && std::fabs(q.p - l.p) <= tk)
							ex = k;
					}
					if (ex >= 0)
					{
						S.lqs[ex].cnt += 1;
						dot(ex, r.b, r.p);
					}
					else
					{
						int q = lqAdd(l.p, d, 3, d == 1 ? "EQH" : "EQL", S.tms[l.b], l.b);
						if (q >= 0)
						{
							S.lqs[q].cnt = 2;
							dot(q, l.b, l.p);
							dot(q, r.b, r.p);
						}
					}
					break;
				}
			}
		}
	};

	auto trendLevels = [&](int d) {
		const std::deque<Sw>& a = d == 1 ? S.s2H : S.s2L;
		const int n = (int)a.size();
		if (n < 3) return;
		std::vector<Sw> ch;
		ch.push_back(a[n - 1]);
		for (int ii = n - 2; ii >= 0; --ii)
		{
			const Sw prv = a[ii];
			const Sw nxt = ch.back();
			const bool step = d == 1 ? prv.p > nxt.p : prv.p < nxt.p;
			if (nxt.b - prv.b <= 20 && step)
				ch.push_back(prv);
			else
				break;
		}
		const int k = (int)ch.size();
		if (k < 3) return;
		const Sw st0 = ch.back();
		const Sw en = ch[0];
		const double slope = (en.p - st0.p) / (double)(std::max)(en.b - st0.b, 1);
		const bool shallow = std::fabs(slope) <= 0.25 * atrV;
		bool lineOk = true;
		for (const Sw& s : ch)
		{
			const double y = st0.p + slope * (s.b - st0.b);
			if (std::fabs(s.p - y) > 0.15 * atrV)
				lineOk = false;
		}
		const bool clean = d == 1 ? HiBetween(st0.b + 1, bi) <= st0.p : LoBetween(st0.b + 1, bi) >= st0.p;
		if (shallow && lineOk && clean)
		{
			int ex = -1;
			for (int j = 0; j < (int)S.lqs.size(); ++j)
			{
				const Lq& q = S.lqs[j];
				if (q.kind == 4 && q.d == d && !q.taken && std::fabs(q.p - st0.p) <= tk)
					ex = j;
			}
			if (ex >= 0)
			{
				S.lqs[ex].cnt = k;
				S.lqs[ex].lastTouch = en.p;
				dot(ex, en.b, en.p);
			}
			else
			{
				int q = lqAdd(st0.p, d, 4, "LRLR", S.tms[st0.b], st0.b);
				if (q >= 0)
				{
					S.lqs[q].cnt = k;
					for (const Sw& s : ch)
						dot(q, s.b, s.p);
					Lq& Q = S.lqs[q];
					Q.lastTouch = en.p;
					Q.hasTl = true;
					Q.tlB1 = st0.b; Q.tlP1 = st0.p; Q.tlB2 = en.b; Q.tlP2 = en.p;
					Q.seqTl = S.seq++;
				}
			}
		}
	};

	auto sessLevels = [&](Ss& s, int startMin, int endMin, const std::string& nm, int m) {
		const bool inNow = InSess(m, startMin, endMin);
		if (inNow && !s.inS)
		{
			s.hi = H; s.lo = L; s.hiT = tm; s.loT = tm;
		}
		else if (inNow)
		{
			if (H > s.hi) { s.hi = H; s.hiT = tm; }
			if (L < s.lo) { s.lo = L; s.loT = tm; }
		}
		if (s.inS && !inNow)
		{
			replaceLq(1, 1, nm + " H");
			replaceLq(1, -1, nm + " L");
			lqAdd(s.hi, 1, 1, nm + " H", s.hiT, bi);
			lqAdd(s.lo, -1, 1, nm + " L", s.loT, bi);
		}
		s.inS = inNow;
	};

	auto chartT = [&](double p, int64_t t0, int64_t ms, bool hi) -> int64_t {
		int64_t r = t0;
		for (int k = 0; k <= 400; ++k)
		{
			const int j = bi - k;
			if (j < 0) break;
			const int64_t tt = S.tms[j];
			if (tt < t0) break;
			if (tt < t0 + ms && (hi ? Hi(j) == p : Lo(j) == p))
			{
				r = tt;
				break;
			}
		}
		return r;
	};

	auto target = [&](int d, double en) -> int {
		int r = -1;
		for (int k = 0; k < (int)S.lqs.size(); ++k)
		{
			const Lq& q = S.lqs[k];
			const bool typeOn = q.kind == 0 ? ((q.nm == "PDH" || q.nm == "PDL") ? in.lDay : in.lWeek) : q.kind == 1 ? in.lSess : q.kind == 2 ? in.lSw : q.kind == 3 ? in.lEq : in.lTl;
			const bool fresh = q.kind < 3 || bi - q.born <= 200;
			if (!q.taken && typeOn && fresh && q.d == d && (d == 1 ? q.p > en : q.p < en))
				if (r < 0 || std::fabs(q.p - en) < std::fabs(S.lqs[r].p - en))
					r = k;
		}
		return r;
	};

	// ---------- zones, skip marks, plans ----------
	auto keepOf = [&](int m, int d) -> int {
		int n;
		switch (m)
		{
		case 0: n = d == 1 ? in.kIfB : in.kIfS; break;
		case 1: n = d == 1 ? in.kBrB : in.kBrS; break;
		case 2: n = d == 1 ? in.kCdB : in.kCdS; break;
		case 3: n = d == 1 ? in.kSbB : in.kSbS; break;
		case 4: n = d == 1 ? in.kMsB : in.kMsS; break;
		default: n = d == 1 ? in.kRjB : in.kRjS; break;
		}
		return (std::min)(n, ZCAP);
	};
	auto zDraw = [&](Zn& z) {
		if (keepOf(z.mdl, z.d) > 0)
		{
			z.drawn = true;
			z.right = z.b1 + 5;
			z.seqBx = S.seq++;
			z.seqLb = S.seq++;
		}
	};
	auto zPush = [&](const Zn& z) {
		const int keep = keepOf(z.mdl, z.d);
		if (keep > 0)
		{
			S.zns.push_back(z);
			int n = 0;
			for (const Zn& q : S.zns)
				if (q.mdl == z.mdl && q.d == z.d) n += 1;
			while (n > keep)
			{
				for (int j = 0; j < (int)S.zns.size(); ++j)
				{
					if (S.zns[j].mdl == z.mdl && S.zns[j].d == z.d)
					{
						S.zns.erase(S.zns.begin() + j);
						break;
					}
				}
				n -= 1;
			}
		}
	};
	auto xMark = [&](int d, const std::string& why) {
		(void)why;   // Pine tooltip, not available in Sierra
		if (in.aSkip)
		{
			S.xs.push_back(XLbl{ bi, d == 1 ? L : H, d, S.seq++ });
			while ((int)S.xs.size() > XCAP)
				S.xs.pop_front();
		}
	};
	auto plDraw = [&](Pl& p) {
		p.seqTp = S.seq++;
		p.seqSl = S.seq++;
		p.seqLe = S.seq++;
		p.seqLb = S.seq++;
	};
	auto plTrim = [&]() {
		while ((int)S.pls.size() > in.aShown + 20)
			S.pls.pop_front();
		const int n = (int)S.pls.size();
		for (int k = 0; k < n; ++k)
		{
			Pl& p = S.pls[k];
			if (k < n - in.aShown && !p.hid)
				p.hid = true;
		}
	};
	auto hold = [&](const Pl& p, bool on) {
		for (Lq& q : S.lqs)
			if (std::fabs(q.p - p.tp) <= tk && q.d == p.d)
				q.held = on;
	};
	auto msgOf = [&](const Pl& p) -> std::string {
		return std::string(p.d == 1 ? "Long" : "Short") + " " + ModelName(p.mdl) + " " + symbol + " entry " + price(p.en) + (p.st == 0 ? " limit" : " market") + " stop " + price(p.sl) + " tp " + price(p.tp) + " " + p.tpNm + " size " + std::to_string(p.n) + DOT + CR;
	};

	auto setupZone = [&](const Zn& z) -> bool {
		std::string why;
		double en = z.d == 1 ? z.top : z.bot;
		const bool lim = in.aEntry == 1 && (z.d == 1 ? C > z.top : C < z.bot);
		en = lim ? en : C;
		const double sw = z.d == 1 ? z.swing - in.aTicks * tk : z.swing + in.aTicks * tk;
		const double ze = z.d == 1 ? z.bot - in.aTicks * tk : z.top + in.aTicks * tk;
		double sl = in.aStop == 0 && !naD(z.swing) && (z.d == 1 ? sw < en : sw > en) ? sw : ze;
		if (z.d == 1 ? sl >= en : sl <= en)
			sl = z.d == 1 ? en - in.aTicks * tk - tk : en + in.aTicks * tk + tk;
		const double risk = std::fabs(en - sl);
		double tp = NA_D;
		std::string tpNm;
		if (in.aTp == 1)
		{
			tp = z.d == 1 ? en + in.aRR * risk : en - in.aRR * risk;
			tpNm = FmtNum(in.aRR) + "R";
		}
		else
		{
			const int q = target(z.d, en);
			if (q < 0)
				why = "no liquidity to target";
			else if (std::fabs(S.lqs[q].p - en) / risk > in.aMaxR)
				why = "liquidity beyond " + FmtNum(in.aMaxR) + "R";
			else
			{
				tp = S.lqs[q].p;
				tpNm = S.lqs[q].nm;
			}
		}
		if (!why.empty())
		{
			xMark(z.d, why);
			if (why == "no liquidity to target")
			{
				if (z.d == 1) S.st.warnB = bi;
				else S.st.warnBs = bi;
			}
		}
		else
		{
			for (Pl& o : S.pls)
			{
				if (o.st == 0 && o.d == z.d)
				{
					o.st = 5;
					o.endB = bi;
					hold(o, false);
					if (planOn && !o.hid)
						plDraw(o);
				}
			}
			const double rUsd = risk * pv;
			const int n = rUsd > 0 ? FloorToInt(in.aRisk / rUsd) : 0;
			const int mi = n == 0 && hasMicro ? FloorToInt(in.aRisk / (rUsd / 10)) : 0;
			Pl p;
			p.d = z.d; p.mdl = z.mdl; p.en = en; p.sl = sl; p.tp = tp; p.tpNm = tpNm;
			p.n = n; p.micro = mi; p.rUsd = n > 0 ? n * rUsd : rUsd;
			p.st = lim ? 0 : 1; p.b0 = bi; p.fillB = lim ? NA_I : bi;
			S.pls.push_back(p);
			hold(S.pls.back(), true);
			if (planOn)
				plDraw(S.pls.back());
			const std::string msg = msgOf(S.pls.back());
			plTrim();
			alertMsgs.push_back(msg);
		}
		return why.empty();
	};

	auto cand = [&](int mdl, int d, double top, double bot, int b0, double swing, bool chkSess, bool chkSweep, bool chkHtf, bool chkPd, bool isSetup) -> bool {
		Zn z;
		z.mdl = mdl; z.d = d; z.top = top; z.bot = bot; z.b0 = b0; z.b1 = bi; z.swing = swing;
		bool made = false;
		if (isSetup && (!chkSess || inSes))
		{
			const std::string why = filt(d, (top + bot) / 2, chkSess, chkSweep, chkHtf, chkPd);
			if (!why.empty())
			{
				xMark(d, why);
				S.st.nSkip += 1;
			}
			else
			{
				z.setup = true;
				if (in.fSweep && chkSweep)
				{
					const int si = sweepIdx(d);
					if (si >= 0)
					{
						if (d == 1) S.swpB[si] = -1000;
						else S.swpS[si] = -1000;
					}
				}
				made = setupZone(z);
				S.st.nSetup += 1;
				if (made)
				{
					if (d == 1) S.st.aL = true;
					else S.st.aS = true;
				}
			}
		}
		if (z.setup || in.allZones)
		{
			zDraw(z);
			zPush(z);
		}
		return made;
	};

	auto lastSw = [](const std::deque<Sw>& a, int beforeB) -> int {
		for (int k = (int)a.size() - 1; k >= 0; --k)
			if (a[k].b < beforeB)
				return a[k].b;
		return -1;
	};
	auto singular = [&](const Gp& g) -> bool {
		const int leg = lastSw(g.d == 1 ? S.s2L : S.s2H, (int)g.b0 + 1);
		int n = 0;
		for (const Gp& x : S.gps)
			if (x.d == g.d && x.b0 >= leg && x.b0 <= bi)
				n += 1;
		return n <= 1;
	};

	auto breaker = [&](int d) {
		const std::deque<Sw>& hs2 = d == 1 ? S.s2H : S.s2L;
		const std::deque<Sw>& ls2 = d == 1 ? S.s2L : S.s2H;
		if (hs2.empty() || ls2.empty()) return;
		const Sw h = hs2.back();
		const double c1 = Cl(bi - 1);
		const bool brk = d == 1 ? (C > h.p && c1 <= h.p) : (C < h.p && c1 >= h.p);
		const bool fresh = d == 1 ? h.b != S.st.usedH : h.b != S.st.usedL;
		if (!(brk && fresh)) return;
		const int l1b = lastSw(ls2, h.b);
		if (l1b < 0) return;
		const double l1 = d == 1 ? Lo(l1b) : Hi(l1b);
		const double l2 = d == 1 ? LoBetween(h.b + 1, bi) : HiBetween(h.b + 1, bi);
		int l2b = h.b + 1;
		for (int j = h.b + 1; j <= bi; ++j)
		{
			if ((d == 1 ? Lo(j) : Hi(j)) == l2)
			{
				l2b = j;
				break;
			}
		}
		if (!(d == 1 ? l2 < l1 : l2 > l1)) return;
		auto upAt = [&](int k) -> bool { return k >= 0 && (d == 1 ? Cl(k) > Op(k) : Cl(k) < Op(k)); };
		int e = h.b;
		for (int j = 0; j <= 3; ++j)
		{
			if (upAt(h.b - j))
			{
				e = h.b - j;
				break;
			}
		}
		int s = e;
		for (int j = 1; j <= 15; ++j)
		{
			if (upAt(e - j)) s = e - j;
			else break;
		}
		const double top = HiBetween(s, e);
		const double bot = LoBetween(s, e);
		if (top - bot >= 5)   // Quirk kept: fixed 5 points, whatever the instrument
		{
			bool uni = in.mBrk != 2;
			if (!uni)
			{
				for (const Gp& g : S.gps)
				{
					if (g.d == d && g.b0 > l2b && g.top - g.bot >= 2 && g.bot <= top && g.top >= bot)
					{
						const bool closed = d == 1 ? LoBetween((int)g.bm + 2, bi) < g.bot : HiBetween((int)g.bm + 2, bi) > g.top;
						if (!closed || g.bm + 2 > bi)
							uni = true;
					}
				}
			}
			if (d == 1) S.st.usedH = h.b;
			else S.st.usedL = h.b;
			if (uni)
				cand(1, d, top, bot, s, l2, true, true, true, true, true);
		}
	};

	// ---- closed-bar processing (Pine: barstate.isconfirmed blocks, in script order) ----
	const int lastClosed = sc.ArraySize - 2;
	const bool liveUpdate = sc.UpdateStartIndex != 0 && !sc.IsFullRecalculation;
	if (chartOk)
	{
		for (int i = S.lastDone + 1; i <= lastClosed; ++i)
		{
			S.lastDone = i;
			bi = i;
			O = sc.Open[i]; H = sc.High[i]; L = sc.Low[i]; C = sc.Close[i];
			tm = S.tms[i];
			alertMsgs.clear();
			S.st.aL = false;
			S.st.aS = false;

			// ta.atr(14): RMA of true range seeded with an SMA; atr[1] kept for the rejection model
			const double atr1 = S.atr;
			{
				const double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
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
			atrV = S.atr;
			const double mv15 = HighestLowest(i, 15, true) - HighestLowest(i, 15, false);
			const double mv15Prev = S.mv15Prev;
			pdMid = (HighestLowest(i, 60, true) + HighestLowest(i, 60, false)) / 2;

			// sessions and macros (New York time)
			const int nyM = S.nyMin[i];
			std::string macNm;
			const bool inMac = macroOf(nyM, &macNm);
			inSes = sessOf(nyM, inMac);
			if (showMac && in.mShade && inMac && !S.prevInMac)
			{
				S.macL.push_back(MacLbl{ tm, H, macNm, S.seq++ });
				while (S.macL.size() > 16)
					S.macL.pop_front();
			}

			// HTF periods from chart bars (request.security replacement)
			const int64_t day = S.tday[i];
			const int64_t since = S.hkey[i];
			const bool c15 = S.a15.Feed(day * 1000 + since / 900, tm, O, H, L, C);
			const bool c60 = S.a60.Feed(day * 1000 + since / 3600, tm, O, H, L, C);
			const bool c240 = S.a240.Feed(day * 1000 + since / 14400, tm, O, H, L, C);
			const bool cD = S.aD.Feed(day, tm, O, H, L, C);
			{
				const int dow = SCDateTime((double)day).GetDayOfWeek();   // 0 = Sunday
				const int week = (int)day - ((dow + 6) % 7);               // Monday of that week
				if ((int)day != S.curDay)
				{
					if (S.curDay != INT_MIN) { S.pdh = S.dH; S.pdl = S.dL; }
					S.curDay = (int)day; S.dH = H; S.dL = L;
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

			// Pine f_hsUpd: HTF orderflow per timeframe
			auto hsUpd = [&](Hs& s, const Agg& a) {
				const int64_t tick = a.T(1);
				if (naT(tick) || tick == s.lastT) return;
				s.lastT = tick;
				const double h1 = a.H(1), l1 = a.L(1), c1 = a.C(1), h3 = a.H(3), l3 = a.L(3);
				const int64_t tg = a.T(2);
				const double ph = a.Pivot(3, true), pl = a.Pivot(3, false);
				const int64_t tp = a.T(4);
				for (int k = (int)s.gaps.size() - 1; k >= 0; --k)
				{
					const Gp& g = s.gaps[k];
					if ((g.d == 1 && c1 < g.bot) || (g.d == -1 && c1 > g.top))
						s.gaps.erase(s.gaps.begin() + k);
				}
				if (!naD(ph)) { s.shP = ph; s.shT = tp; }
				if (!naD(pl)) { s.slP = pl; s.slT = tp; }
				if (l1 > h3) s.gaps.push_back(Gp{ 1, l1, h3, tg, tg, false });
				if (h1 < l3) s.gaps.push_back(Gp{ -1, l3, h1, tg, tg, false });
				while (s.gaps.size() > 30) s.gaps.pop_front();
				int dir = 0;
				int64_t aT = NA_T;
				if (!naT(s.shT) && (naT(s.slT) || s.shT > s.slT)) { dir = -1; aT = s.shT; }
				else if (!naT(s.slT)) { dir = 1; aT = s.slT; }
				int b = 0;
				if (dir != 0)
					for (const Gp& g : s.gaps)
						if (g.d == dir && g.b0 > aT) b = dir;
				s.bias = b;
			};
			if (cs < 900 && c15) hsUpd(S.hs[0], S.a15);
			if (cs < 3600 && c60) hsUpd(S.hs[1], S.a60);
			if (cs < 14400 && c240) hsUpd(S.hs[2], S.a240);
			if (cs < 86400 && cD) hsUpd(S.hs[3], S.aD);
			{
				const int hk = (std::min)(3, (std::max)(0, in.fHtfTf));
				for (const Gp& g : S.hs[hk].gaps)
				{
					const bool live = g.d == 1 ? C >= g.bot : C <= g.top;
					if (live && L <= g.top && H >= g.bot)
					{
						if (g.d == 1) S.lastHtfB = bi;
						else S.lastHtfS = bi;
					}
				}
			}

			// chart swings and sweeps
			const double p1h = PivotAt(i, 1, true), p1l = PivotAt(i, 1, false);
			const double p2h = PivotAt(i, 2, true), p2l = PivotAt(i, 2, false);
			const double p5h = PivotAt(i, 5, true), p5l = PivotAt(i, 5, false);
			bool newP2H = false, newP2L = false;
			if (!naD(p1h)) { S.s1H.push_back(Sw{ p1h, bi - 1, false }); while (S.s1H.size() > 5) S.s1H.pop_front(); }
			if (!naD(p1l)) { S.s1L.push_back(Sw{ p1l, bi - 1, false }); while (S.s1L.size() > 5) S.s1L.pop_front(); }
			if (!naD(p2h)) { S.s2H.push_back(Sw{ p2h, bi - 2, false }); newP2H = true; while (S.s2H.size() > 60) S.s2H.pop_front(); }
			if (!naD(p2l)) { S.s2L.push_back(Sw{ p2l, bi - 2, false }); newP2L = true; while (S.s2L.size() > 60) S.s2L.pop_front(); }
			for (int k = (int)S.s1L.size() - 1; k >= 0; --k)
			{
				Sw& s = S.s1L[k];
				if (s.b < bi)
				{
					if ((L < s.p && C > s.p) || (s.used && C > s.p)) { S.swpB.push_back(bi); S.s1L.erase(S.s1L.begin() + k); }
					else if (s.used) S.s1L.erase(S.s1L.begin() + k);
					else if (L < s.p) s.used = true;
				}
			}
			for (int k = (int)S.s1H.size() - 1; k >= 0; --k)
			{
				Sw& s = S.s1H[k];
				if (s.b < bi)
				{
					if ((H > s.p && C < s.p) || (s.used && C < s.p)) { S.swpS.push_back(bi); S.s1H.erase(S.s1H.begin() + k); }
					else if (s.used) S.s1H.erase(S.s1H.begin() + k);
					else if (H > s.p) s.used = true;
				}
			}
			while (S.swpB.size() > 10) S.swpB.pop_front();
			while (S.swpS.size() > 10) S.swpS.pop_front();

			// liquidity levels (Pine: barstate.isconfirmed and timeframe.isintraday)
			if (intraday)
			{
				if (in.lSess)
				{
					sessLevels(S.ss[0], 20 * 60, 2 * 60, "Asia", nyM);
					sessLevels(S.ss[1], 3 * 60, 9 * 60, "London", nyM);
				}
				// Quirk kept: a new level only when the value changes (pdh != pdh[1])
				if (in.lDay && cs < 86400 && !naD(S.pdh) && S.pdh != S.pdhPrev)
				{
					replaceLq(0, 1, "PDH");
					replaceLq(0, -1, "PDL");
					lqAdd(S.pdh, 1, 0, "PDH", tm, bi);
					lqAdd(S.pdl, -1, 0, "PDL", tm, bi);
				}
				if (in.lWeek && !naD(S.pwh) && S.pwh != S.pwhPrev)
				{
					replaceLq(0, 1, "PWH");
					replaceLq(0, -1, "PWL");
					lqAdd(S.pwh, 1, 0, "PWH", tm, bi);
					lqAdd(S.pwl, -1, 0, "PWL", tm, bi);
				}
				const Agg& aSw = swIdx == 0 ? S.a15 : swIdx == 1 ? S.a60 : S.a240;
				const int64_t swT = aSw.T(1);
				if (in.lSw && swTfSec > cs && !naT(swT) && swT != S.lastSwT)
				{
					S.lastSwT = swT;
					const int64_t ms = (int64_t)swTfSec * 1000;
					const double swH = aSw.Pivot(2, true), swL = aSw.Pivot(2, false);
					const int64_t swP = aSw.T(3);
					const std::string swNm = SW_NAME[swIdx];
					if (!naD(swH)) lqAdd(swH, 1, 2, swNm + " SH", chartT(swH, swP, ms, true), bi);
					if (!naD(swL)) lqAdd(swL, -1, 2, swNm + " SL", chartT(swL, swP, ms, false), bi);
					int nh = 0, nl = 0;
					for (int j = (int)S.lqs.size() - 1; j >= 0; --j)
					{
						const Lq& o = S.lqs[j];
						if (o.kind == 2 && !o.taken && !o.held)
						{
							if (o.d == 1)
							{
								nh += 1;
								if (nh > 3) S.lqs.erase(S.lqs.begin() + j);
							}
							else
							{
								nl += 1;
								if (nl > 3) S.lqs.erase(S.lqs.begin() + j);
							}
						}
					}
				}
				if (in.lEq && newP2H) eqLevels(1);
				if (in.lEq && newP2L) eqLevels(-1);
				if (in.lTl && newP2H) trendLevels(1);
				if (in.lTl && newP2L) trendLevels(-1);
				for (int j = (int)S.lqs.size() - 1; j >= 0; --j)
				{
					Lq& q = S.lqs[j];
					if (q.taken) continue;
					const bool hit = q.d == 1 ? H >= q.p : L <= q.p;
					const bool stale = q.kind >= 3 && bi - q.born > 200;
					if (hit)
					{
						q.taken = true;
						q.takenT = tm;
						q.lnX2 = tm;
						if (q.kind >= 3) { q.lnStyle = 1; q.lnWidth = 1; }
						else q.lbX = tm;
					}
					else if (q.kind == 4 && !q.brk && !naD(q.lastTouch))
					{
						if (q.d == 1 ? H > q.lastTouch : L < q.lastTouch)
							q.brk = true;
					}
					else if (q.kind == 4 && q.brk && (q.d == 1 ? newP2L : newP2H) && !q.held)
					{
						S.lqs.erase(S.lqs.begin() + j);
						continue;
					}
					// stale fade at bar 201 (Pine colour transparency) is not drawable: no-op
					if (!q.taken && !stale)
					{
						if (q.kind >= 3) q.lnX2 = tm;
						else { q.lnX2 = tm + extMs; q.lbX = tm + extMs; }
					}
				}
			}

			// chart gaps
			const bool bGap = i >= 2 && L > Hi(i - 2) && Cl(i - 1) > Hi(i - 2);
			const bool sGap = i >= 2 && H < Lo(i - 2) && Cl(i - 1) < Lo(i - 2);
			if (bGap) S.gps.push_back(Gp{ 1, L, Hi(i - 2), bi - 2, bi - 1, false });
			if (sGap) S.gps.push_back(Gp{ -1, Lo(i - 2), H, bi - 2, bi - 1, false });
			while (S.gps.size() > 150) S.gps.pop_front();

			// IFVG
			if (onIfvg)
			{
				for (size_t gi = 0; gi < S.gps.size(); ++gi)
				{
					Gp& g = S.gps[gi];
					if (!g.inv && bi - g.bm <= 5 && bi > g.bm + 1)
					{
						const bool thru = g.d == 1 ? C < g.bot : C > g.top;
						if (thru)
						{
							g.inv = true;
							const int nd = -g.d;
							const bool ok = in.mIfvg == 1 || singular(g);
							const bool htfOk = !in.fHtfFvg || fHtfSec <= cs || bi - (nd == 1 ? S.lastHtfB : S.lastHtfS) <= 5;
							if (ok && htfOk)
							{
								const double sw = nd == -1 ? HiBetween((int)g.b0, bi) : LoBetween((int)g.b0, bi);
								const Gp gc = g;
								cand(0, nd, gc.top, gc.bot, (int)gc.b0, sw, true, true, false, true, true);
							}
						}
					}
				}
			}

			// breaker block
			if (onBrk)
			{
				breaker(1);
				breaker(-1);
			}

			// CISD
			if (onCisd)
			{
				if (!naD(S.bOrg)) S.bExt = (std::min)(S.bExt, L);
				if (!naD(S.sOrg)) S.sExt = (std::max)(S.sExt, H);
				if (S.lastCdLive && (S.lastCd == 1 ? C < S.lastCdLv : C > S.lastCdLv))
					S.lastCdLive = false;
				const bool firedB = !naD(S.bOrg) && C > S.bOrg;
				const bool firedS = !naD(S.sOrg) && C < S.sOrg;
				if (firedB)
				{
					const bool two = S.lastCd == 1 && S.lastCdLive && S.bOrg > S.lastCdLv;
					cand(2, 1, S.bOrg, S.bExt, S.bOrgB, S.bExt, true, true, true, true, in.mCisd == 1 || two);
					S.lastCd = 1;
					S.lastCdLv = S.bOrg;
					S.lastCdLive = true;
					S.bOrg = NA_D;
				}
				if (firedS)
				{
					const bool two = S.lastCd == -1 && S.lastCdLive && S.sOrg < S.lastCdLv;
					cand(2, -1, S.sExt, S.sOrg, S.sOrgB, S.sExt, true, true, true, true, in.mCisd == 1 || two);
					S.lastCd = -1;
					S.lastCdLv = S.sOrg;
					S.lastCdLive = true;
					S.sOrg = NA_D;
				}
				if (C < O && Cl(i - 1) > Op(i - 1)) { S.bOrg = O; S.bExt = L; S.bOrgB = bi; }
				if (C > O && Cl(i - 1) < Op(i - 1)) { S.sOrg = O; S.sExt = H; S.sOrgB = bi; }
			}

			// suspension block
			if (onSb)
			{
				const double t0 = (std::max)(O, C), b0 = (std::min)(O, C);
				const double t1 = (std::max)(Op(i - 1), Cl(i - 1)), b1 = (std::min)(Op(i - 1), Cl(i - 1));
				const double t2 = (std::max)(Op(i - 2), Cl(i - 2)), b2 = (std::min)(Op(i - 2), Cl(i - 2));
				const bool ok2 = i >= 2;
				const bool bu = ok2 && b1 > t2 && b0 > t1;
				const bool be = ok2 && t1 < b2 && t0 < b1;
				const double half = 0.5 * (Hi(i - 1) - Lo(i - 1));
				const bool aBu = bu && C > O && Cl(i - 1) > Op(i - 1) && Cl(i - 2) > Op(i - 2) && t1 - b1 >= half;
				const bool aBe = be && C < O && Cl(i - 1) < Op(i - 1) && Cl(i - 2) < Op(i - 2) && t1 - b1 >= half;
				const bool okBu = in.mSb == 2 ? aBu : bu;
				const bool okBe = in.mSb == 2 ? aBe : be;
				if (in.mSb == 3)
				{
					for (int j = (int)S.sbs.size() - 1; j >= 0; --j)
					{
						const Zn z = S.sbs[j];
						if (bi - z.b1 > 10)
							S.sbs.erase(S.sbs.begin() + j);
						else if (z.d == 1 ? C < z.bot : C > z.top)
						{
							const double sw = z.d == 1 ? HiBetween(z.b0, bi) : LoBetween(z.b0, bi);
							cand(3, -z.d, z.top, z.bot, z.b0, sw, true, true, true, true, true);
							S.sbs.erase(S.sbs.begin() + j);
						}
					}
					if (bu) { Zn z; z.mdl = 3; z.d = 1; z.top = t1; z.bot = b1; z.b0 = bi - 1; z.b1 = bi; S.sbs.push_back(z); }
					if (be) { Zn z; z.mdl = 3; z.d = -1; z.top = t1; z.bot = b1; z.b0 = bi - 1; z.b1 = bi; S.sbs.push_back(z); }
				}
				else
				{
					if (okBu) cand(3, 1, t1, b1, bi - 1, Lo(i - 2), true, true, true, true, true);
					if (okBe) cand(3, -1, t1, b1, bi - 1, Hi(i - 2), true, true, true, true, true);
				}
			}

			// MSS + FVG
			if (onMss)
			{
				if (!naD(p5h)) { S.sh5 = p5h; S.sh5b = bi - 5; }
				if (!naD(p5l)) { S.sl5 = p5l; S.sl5b = bi - 5; }
				if (S.mDir != 0)
				{
					if (bi - S.mBar > 10 || (S.mDir == 1 ? C < S.mStart : C > S.mStart))
						S.mDir = 0;
					else
					{
						const bool g = S.mDir == 1 ? bGap : sGap;
						const double gT = S.mDir == 1 ? L : Lo(i - 2);
						const double gB = S.mDir == 1 ? Hi(i - 2) : H;
						if (g && gT - gB >= 0.15 * atrV && bi > S.mBar)
						{
							const double sw = S.mDir == 1 ? Lo(i - 2) : Hi(i - 2);
							if (S.mOut)
								cand(4, S.mDir, gT, gB, bi - 2, sw, false, false, false, true, false);
							else if (!S.mWhy.empty())
							{
								xMark(S.mDir, S.mWhy);
								Zn z;
								z.mdl = 4; z.d = S.mDir; z.top = gT; z.bot = gB; z.b0 = bi - 2; z.b1 = bi;
								if (in.allZones)
								{
									zDraw(z);
									zPush(z);
								}
							}
							else
								cand(4, S.mDir, gT, gB, bi - 2, sw, false, false, false, true, S.mOk);
							S.mDir = 0;
						}
					}
				}
				const double c1 = Cl(i - 1);
				const bool upB = !naD(S.sh5) && C > S.sh5 && c1 <= S.sh5;
				const bool dnB = !naD(S.sl5) && C < S.sl5 && c1 >= S.sl5;
				if (upB)
				{
					if (S.mState == -1)
					{
						S.mDir = 1;
						S.mBar = bi;
						S.mStart = S.sl5;
						S.mOk = in.mMss == 1 || C - O >= atrV;
						S.mOut = !inSes;
						S.mWhy = S.mOut ? std::string() : filt(1, C, true, true, true, false);
						if (S.mWhy.empty() && in.fSweep)
						{
							const int si = sweepIdx(1);
							if (si >= 0) S.swpB[si] = -1000;
						}
					}
					S.mState = 1;
					S.sh5 = NA_D;
				}
				if (dnB)
				{
					if (S.mState == 1)
					{
						S.mDir = -1;
						S.mBar = bi;
						S.mStart = S.sh5;
						S.mOk = in.mMss == 1 || O - C >= atrV;
						S.mOut = !inSes;
						S.mWhy = S.mOut ? std::string() : filt(-1, C, true, true, true, false);
						if (S.mWhy.empty() && in.fSweep)
						{
							const int si = sweepIdx(-1);
							if (si >= 0) S.swpS[si] = -1000;
						}
					}
					S.mState = -1;
					S.sl5 = NA_D;
				}
			}

			// FVG rejection
			bool paint = false;
			if (onRej && i >= 3)
			{
				const int dk = S.tday[i];
				const bool oneDay = dk == S.tday[i - 1] && dk == S.tday[i - 2] && dk == S.tday[i - 3];
				const bool gb = Lo(i - 1) > Hi(i - 3) && Cl(i - 2) > Hi(i - 3);
				const bool gs = Hi(i - 1) < Lo(i - 3) && Cl(i - 2) < Lo(i - 3);
				const double mv = mv15Prev;
				const bool strong = mv >= 3 * atr1 || std::fabs(Cl(i - 2) - Op(i - 2)) >= 1.5 * atr1;
				if (gb && oneDay && Lo(i - 1) - Hi(i - 3) >= 0.1 * atr1 && strong)
				{
					const double gT = Lo(i - 1), gB = Hi(i - 3);
					if (L <= gT && L >= gB && (std::min)(O, C) > gT)
					{
						paint = true;
						cand(5, 1, gT, gB, bi - 3, L, true, true, true, true, true);
					}
				}
				if (gs && oneDay && Lo(i - 3) - Hi(i - 1) >= 0.1 * atr1 && strong)
				{
					const double gT = Lo(i - 3), gB = Hi(i - 1);
					if (H >= gB && H <= gT && (std::max)(O, C) < gB)
					{
						paint = true;
						cand(5, -1, gT, gB, bi - 3, H, true, true, true, true, true);
					}
				}
			}
			sc.Subgraph[SG_REJ][i] = paint ? 1.0 : 0.0;
			sc.Subgraph[SG_REJ].DataColor[i] = cRej;

			// zone mitigation and extension
			for (int j = (int)S.zns.size() - 1; j >= 0; --j)
			{
				Zn& z = S.zns[j];
				if (!z.mit)
				{
					const bool m = z.d == 1 ? C < z.bot : C > z.top;
					if (m)
					{
						z.mit = true;
						if (in.aHideMit && !z.setup)
						{
							S.zns.erase(S.zns.begin() + j);
							continue;
						}
						z.right = bi;
					}
					else if (bi - z.b1 <= 50)
						z.right = bi + 1;
				}
			}

			// trade plan updates
			if (!S.pls.empty())
			{
				for (Pl& p : S.pls)
				{
					if ((p.st == 0 || p.st == 1) && bi > p.b0)
					{
						bool chg = false;
						if (p.st == 0)
						{
							const bool tpFirst = p.d == 1 ? H >= p.tp : L <= p.tp;
							const bool fill = p.d == 1 ? L <= p.en : H >= p.en;
							if (fill)
							{
								p.st = 1;
								p.fillB = bi;
								chg = true;
								if (in.aUpd)
									alertMsgs.push_back(std::string(ModelName(p.mdl)) + " limit filled " + price(p.en) + DOT + CR);
							}
							else if (tpFirst && bi > p.b0)
								p.st = 4;
							else if (bi - p.b0 >= 20)
								p.st = 6;
						}
						if (p.st == 1)
						{
							const bool slHit = p.d == 1 ? L <= p.sl : H >= p.sl;
							const bool tpHit = bi > p.fillB && (p.d == 1 ? H >= p.tp : L <= p.tp);
							if (slHit) { p.st = 3; p.res = -1; }
							else if (tpHit) { p.st = 2; p.res = std::fabs(p.tp - p.en) / std::fabs(p.en - p.sl); }
						}
						if (p.st >= 2)
						{
							p.endB = bi;
							hold(p, false);
							chg = true;
							if (in.aUpd)
							{
								const char* o = p.st == 2 ? "target hit" : p.st == 3 ? "stopped" : p.st == 4 ? "missed" : "expired";
								alertMsgs.push_back(std::string(ModelName(p.mdl)) + " " + o + DOT + CR);
							}
						}
						if (chg && planOn && !p.hid)
							plDraw(p);
						// else: a live plan's right edge follows bar_index + 10 (computed when drawing)
					}
				}
				plTrim();
			}

			// alerts (Pine alert / alertcondition): newest closed bar only, never on history
			if (in.alerts && liveUpdate && i == lastClosed)
			{
				for (const std::string& m : alertMsgs)
					sc.SetAlert(1, i, m.c_str());   // explicit bar index (manual looping: sc.Index is not the bar)
			}

			S.prevInMac = inMac;
			S.pdhPrev = S.pdh;
			S.pwhPrev = S.pwh;
			S.mv15Prev = mv15;
		}
	}
	if (sc.ArraySize - 1 > lastClosed && sc.ArraySize - 1 >= 0)
		sc.Subgraph[SG_REJ][sc.ArraySize - 1] = 0.0;   // Pine paints confirmed bars only

	// ---- HideStudy: calculation above keeps running, drawings removed once ----
	const int lineBase = 75000000 + 7 * 1000000 + sc.StudyGraphInstanceID * 10000;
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

	// ---- build the drawing pass ----
	const int last = sc.ArraySize - 1;
	const int64_t lastTime = S.tms[last];
	const double lastClose = sc.Close[last];
	const int lastBar = S.lastDone;   // last bar processed by the confirmed blocks

	auto XT = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	auto XB = [&](int idx) -> SCDateTime {
		if (idx < 0) idx = 0;
		if (idx <= last) return sc.BaseDateTimeIn[idx];
		return SCDateTime(sc.BaseDateTimeIn[last].GetAsDouble() + (double)(idx - last) * cs / 86400.0);
	};

	std::vector<DLine> lines;
	std::vector<DBox> boxes;
	std::vector<DLabel> labels;
	int liveSeq = S.seq;

	if (chartOk)
	{
		// macro names
		for (const MacLbl& m : S.macL)
			labels.push_back(DLabel{ m.seq, XT(m.t), m.y, m.nm, mCol, ST_DOWN, 7 });
		{
			// forming bar (Pine creates the label on the realtime bar as well)
			std::string nm;
			const bool macNow = macroOf(S.nyMin[last], &nm);
			if (last > lastClosed && showMac && in.mShade && macNow && !S.prevInMac)
				labels.push_back(DLabel{ liveSeq++, XB(last), (double)sc.High[last], nm, mCol, ST_DOWN, 7 });
		}

		// liquidity levels
		for (const Lq& q : S.lqs)
		{
			const COLORREF c = lqCol(q);
			lines.push_back(DLine{ q.seqLn, XT(q.t0), XT(q.lnX2), q.p, q.p, c, q.lnStyle, q.lnWidth });
			const int style = q.kind >= 3 ? (q.d == 1 ? ST_DOWN : ST_UP) : ST_LEFT;
			labels.push_back(DLabel{ q.seqLb, XT(q.lbX), q.p, lqTxt(q), c, style, txtSize });
			if (q.hasTl)
				lines.push_back(DLine{ q.seqTl, XB(q.tlB1), XB(q.tlB2), q.tlP1, q.tlP2, q.d == 1 ? cBear : cBull, 2, 1 });
			for (const Dot& dt : q.dots)
				labels.push_back(DLabel{ dt.seq, XB(dt.b), dt.p, "\xE2\x97\xAF", c, ST_CENTER, 9 });
		}

		// zones
		for (const Zn& z : S.zns)
		{
			if (!z.drawn) continue;
			const COLORREF c = z.d == 1 ? cBull : cBear;
			boxes.push_back(DBox{ z.seqBx, XB(z.b0), XB(z.right), z.top, z.bot, c, c, z.setup ? 82 : 93, false });
			labels.push_back(DLabel{ z.seqLb, XB(z.right), (z.top + z.bot) / 2, std::string(z.d == 1 ? "+" : "-") + ModelName(z.mdl), c, ST_LEFT, txtSize });
		}

		// skipped setups
		for (const XLbl& x : S.xs)
			labels.push_back(DLabel{ x.seq, XB(x.b), x.y, "\xE2\x9C\x97", cDim, x.d == 1 ? ST_UP : ST_DOWN, 7 });

		// trade plans
		if (planOn)
		{
			for (const Pl& p : S.pls)
			{
				if (p.hid) continue;
				const int x1 = p.b0;
				const int x2 = p.endB == NA_I ? lastBar + 10 : (std::max)(p.endB, p.b0 + 1);
				const int tr = p.st >= 4 ? 92 : 84;
				boxes.push_back(DBox{ p.seqTp, XB(x1), XB(x2), (std::max)(p.en, p.tp), (std::min)(p.en, p.tp), cTp, cTp, tr, true });
				boxes.push_back(DBox{ p.seqSl, XB(x1), XB(x2), (std::max)(p.en, p.sl), (std::min)(p.en, p.sl), cSl, cSl, tr, true });
				lines.push_back(DLine{ p.seqLe, XB(x1), XB(x2), p.en, p.en, p.d == 1 ? cBull : cBear, p.st == 0 ? 1 : 0, 1 });
				const std::string sz = p.n > 0 ? std::to_string(p.n) + " ct" : "$" + FmtNum(std::round(p.rUsd), 0) + (p.micro > 0 ? DOT + std::to_string(p.micro) + " micro" : "");
				std::string res;
				switch (p.st)
				{
				case 2: res = "\xE2\x9C\x93 +" + FmtNum(p.res, 1) + "R" + DOT + p.tpNm; break;
				case 3: res = "\xE2\x9C\x97 -1R"; break;
				case 4: res = "missed"; break;
				case 5: res = "replaced"; break;
				case 6: res = "expired"; break;
				default: res = std::string(p.d == 1 ? "\xE2\x96\xB2 " : "\xE2\x96\xBC ") + ModelName(p.mdl) + DOT + sz; break;
				}
				const COLORREF tc = p.st == 3 ? cSl : p.st == 2 ? cTp : p.st >= 4 ? cDim : cTxt;
				labels.push_back(DLabel{ p.seqLb, XB(x2), p.en, res, tc, ST_LEFT, txtSize });
			}
		}

		// HTF FVG boxes (Pine barstate.islast)
		if (in.fHtfFvg && fHtfSec > cs)
		{
			const int hk2 = (std::min)(3, (std::max)(0, in.fHtfTf));
			const Gp* gb = nullptr;
			const Gp* gs = nullptr;
			for (const Gp& g : S.hs[hk2].gaps)
			{
				if (g.d == 1) gb = &g;
				else gs = &g;
			}
			const std::string cap = std::string(fHtfName) + " FVG";
			if (gb != nullptr)
			{
				boxes.push_back(DBox{ liveSeq++, XT(gb->b0), XT(lastTime), gb->top, gb->bot, cBull, cBull, 92, false });
				labels.push_back(DLabel{ liveSeq++, XT(lastTime), gb->bot, cap, cBull, ST_DOWN + 100, 7 });
			}
			if (gs != nullptr)
			{
				boxes.push_back(DBox{ liveSeq++, XT(gs->b0), XT(lastTime), gs->top, gs->bot, cBear, cBear, 92, false });
				labels.push_back(DLabel{ liveSeq++, XT(lastTime), gs->top, cap, cBear, ST_UP + 100, 7 });
			}
		}
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto bySeq = [](const auto& a, const auto& b) { return a.seq < b.seq; };
	std::stable_sort(lines.begin(), lines.end(), bySeq);
	std::stable_sort(boxes.begin(), boxes.end(), bySeq);
	std::stable_sort(labels.begin(), labels.end(), bySeq);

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
		t.BeginDateTime = l.x1;
		t.EndDateTime = l.x2;
		t.BeginValue = l.y1;
		t.EndValue = l.y2;
		t.Color = l.c;
		t.LineWidth = l.w;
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
		t.BeginDateTime = b.x1;
		t.EndDateTime = b.x2;
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.border;
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = b.noBorder ? 0 : 1;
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
		t.BeginDateTime = g.x;
		t.BeginValue = g.y;
		t.Text = g.text.c_str();
		t.Color = g.c;
		t.FontSize = g.size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		// Pine label_left: text right of the point; label_right: left of it;
		// label_up: below the point; label_down: above it; label_center: centred.
		// +100: HTF FVG caption kept inside the box at its right edge.
		switch (g.style)
		{
		case ST_LEFT: t.TextAlignment = DT_LEFT | DT_VCENTER; break;
		case ST_RIGHT: t.TextAlignment = DT_RIGHT | DT_VCENTER; break;
		case ST_UP: t.TextAlignment = DT_CENTER | DT_TOP; break;
		case ST_DOWN: t.TextAlignment = DT_CENTER | DT_BOTTOM; break;
		case ST_UP + 100: t.TextAlignment = DT_RIGHT | DT_TOP; break;
		case ST_DOWN + 100: t.TextAlignment = DT_RIGHT | DT_BOTTOM; break;
		default: t.TextAlignment = DT_CENTER | DT_VCENTER; break;
		}
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- dashboard (Pine table) ----
	int usedPanel = 0;
	if (in.aDash && chartOk)
	{
		const int bl = last;   // Pine bar_index on the last bar
		const double pdMidLast = (HighestLowest(last, 60, true) + HighestLowest(last, 60, false)) / 2;
		std::string macNow;
		const bool inMacLast = macroOf(S.nyMin[last], &macNow);
		const bool inSesLast = sessOf(S.nyMin[last], inMacLast);
		auto arrow = [](int b) -> std::string { return b == 1 ? "\xE2\x96\xB2" : b == -1 ? "\xE2\x96\xBC" : "\xE2\x80\x93"; };
		auto row = [](const std::string& k, const std::string& v) -> std::string { return PadTo(k, 9) + v + "\n"; };
		auto nearLq = [&](int d) -> const Lq* {
			const Lq* r = nullptr;
			for (const Lq& q : S.lqs)
				if (!q.taken && q.d == d && (d == 1 ? q.p > lastClose : q.p < lastClose) && (q.kind < 3 || bl - q.born <= 200))
					if (r == nullptr || std::fabs(q.p - lastClose) < std::fabs(r->p - lastClose))
						r = &q;
			return r;
		};
		const int biasF = BiasF();
		std::string txt = PadTo("ISB", 9) + (in.aTp == 0 ? "liquidity tp" + DOT + FmtNum(in.aMaxR) + "R max" : FmtNum(in.aRR) + "R fixed") + "\n";
		static const char* BIAS_NAME[] = { "Off", "15m", "1H", "4H", "Daily", "15m + 4H", "1H + Daily" };
		const std::string bTx = in.fBias != 0
			? arrow(biasF) + " " + (biasF == 1 ? "bullish" : biasF == -1 ? "bearish" : "neutral") + DOT + BIAS_NAME[(std::min)(6, in.fBias)]
			: "1H " + arrow(biasOf(1)) + "  4H " + arrow(biasOf(2)) + "  D " + arrow(biasOf(3));
		txt += row("Bias", bTx);
		std::vector<std::string> ml;
		if (onIfvg) ml.push_back(in.mIfvg == 2 ? "IFVG S" : "IFVG");
		if (onBrk) ml.push_back(in.mBrk == 2 ? "UNI" : "BRKR");
		if (onCisd) ml.push_back(in.mCisd == 2 ? "CISD 2X" : "CISD");
		if (onSb) ml.push_back(in.mSb == 2 ? "SB A+" : in.mSb == 3 ? "SB inv" : "SB");
		if (onMss) ml.push_back(in.mMss == 2 ? "MSS disp" : "MSS");
		if (onRej) ml.push_back("FVG");
		std::string mls;
		for (size_t k = 0; k < ml.size(); ++k) mls += (k ? DOT : std::string()) + ml[k];
		txt += row("Models", ml.empty() ? std::string("none") : mls);
		const Lq* up = nearLq(1);
		const Lq* dn = nearLq(-1);
		txt += row("Above", up == nullptr ? std::string("none") : up->nm + "  " + price(up->p));
		txt += row("Below", dn == nullptr ? std::string("none") : dn->nm + "  " + price(dn->p));
		if (in.fSess != 0)
		{
			static const char* SESS_NAME[] = { "Off", "Asia", "London", "NY AM", "NY PM", "Custom", "ICT macros" };
			const std::string sn = in.fSess == 6 ? (inMacLast ? macNow : std::string("outside")) : std::string(SESS_NAME[(std::min)(6, in.fSess)]);
			txt += row("Session", std::string(inSesLast ? "in" : "out") + DOT + sn);
		}
		if (in.fSweep)
		{
			const int saveBi = bi;
			bi = bl;
			const bool lr = sweepIdx(1) >= 0;
			const bool sr = sweepIdx(-1) >= 0;
			bi = saveBi;
			txt += row("Sweep", lr && sr ? "long + short ready" : lr ? "long ready" : sr ? "short ready" : "none");
		}
		if (in.fHtfFvg)
		{
			const bool hb = bl - S.lastHtfB <= 5;
			const bool hsS = bl - S.lastHtfS <= 5;
			txt += row("HTF FVG", std::string(fHtfName) + (hb ? DOT + "in bull gap" : hsS ? DOT + "in bear gap" : DOT + "outside"));
		}
		if (in.fPd)
			txt += row("P / D", lastClose < pdMidLast ? "discount" : "premium");
		int nOpen = 0;
		for (const Pl& p : S.pls)
			if (p.st <= 1) nOpen += 1;
		txt += row("Plans", std::to_string(nOpen) + " live" + DOT + std::to_string(S.st.nSetup) + " setups" + DOT + std::to_string(S.st.nSkip) + " skipped");
		if (in.aTp == 0)
		{
			const bool wB = up == nullptr || bl - S.st.warnB <= 20;
			const bool wS = dn == nullptr || bl - S.st.warnBs <= 20;
			if (wB || wS)
				txt += row("\xE2\x9A\xA0", wB && wS ? "no target either side" : wB ? "no long target" : "no short target");
		}
		txt += "free" + DOT + "@arleaynt on X";
		(void)cWarn;   // Pine colours the warning row orange; one text drawing has one colour

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = in.aDashPos == 0 || in.aDashPos == 2;
		const bool top = in.aDashPos == 0 || in.aDashPos == 1;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = cTxt;
		t.FontSize = dashSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedPanel = 1;
	}

	// ---- incremental deletion of slots no longer used ----
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		const int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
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
