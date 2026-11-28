#include "sierrachart.h"
SCDLLName("VShapeS+ z1.0")

/*
  VShapeS+  -  Sierra Chart ACSIL port, version z1.0

  Original: "VShapeS+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/vshapes-plus/vshapes-plus.pine in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - All state is updated once per closed bar, in order (Pine
      barstate.isconfirmed). The SMT block runs before the main block on every
      bar, the main block only inside the lookback window, as in Pine.
    - Every request.security timeframe (1-5m V-shapes, 2m-4H gaps, bias, HTF
      swings, HTF SMT) is rebuilt from the chart's own bars by an aggregator
      that keeps the higher timeframe bars, their ATR(14) and their
      pivot(2,2) / pivot(3,3) values. lookahead_on with [1] reads the last
      finished bar before the current one; lookahead_off V-shapes fire on the
      chart bar whose close time equals the higher bar's close time.
    - Previous day / week come from Sierra's trading-day date and
      Monday-based weeks. Times are UTC milliseconds like Pine `time`; New York
      clock values come from TIMEZONE_NEW_YORK.
    - Drawings are rebuilt from the state after each closed bar. Each Pine
      object keeps its creation order; over the Pine limits (500 lines, 500
      labels, 300 boxes) only the newest are drawn.

  Differences from the Pine version (Sierra has no direct equivalent)
    - Higher timeframe bars start at the first bar of the trading day
      (TradingView aligns them to the exchange session) and are built only
      from bars on the chart: the first period loaded is incomplete. Use a
      1 minute chart (as the original advises); timeframes that are not a
      multiple of the chart bar are approximations.
    - SMT pair (Pine request.security on ES1! / NQ1! ...): open the pair in
      another chart of the chartbook with the same bar period and enter its
      number in "Pair chart number". Bars are matched by time (containing
      bar). "Auto" only checks that the symbol root is NQ, ES, MNQ, MES, YM or
      MYM; the pair is whatever symbol that chart holds. Higher timeframe pair
      bars are built from the pair values on this chart's bars.
    - Charts above 1 minute and up to 15 minutes: the 9:30 and data candle
      wicks and the 1m ATR need 1 minute bars (Pine
      request.security_lower_tf). Enter a 1 minute chart number in "1m chart
      number"; without it these wicks are not built on such charts.
    - ta.pivothigh / ta.pivotlow: the centre bar must be strictly higher
      (lower) than every other bar of the window. Pine does not document its
      tie handling; this is an assumption the owner may want to check.
    - Previous day / week levels: Pine `pdh != pdh[1]` is also taken as true
      when the previous value is missing (TradingView always has it; Sierra
      has none on the first loaded day).
    - SMT marks are committed when the bar closes (Pine also shows them on the
      forming bar).
    - Tooltips (setup notes, level tips, SMT tips, sizing note) are dropped.
    - Colours with alpha: iFVG and gap boxes have transparency inputs. Text
      and line colours with alpha (key opens, box text, faded panel cells)
      are drawn at full colour. Box text is a separate text drawing at the
      right edge of the box (at the last bar for boxes that extend right).
    - Panel (Pine table) -> one fixed-position monospace text drawing in the
      text colour; per-cell colours (grade, checks) are not available.
    - Pine GC: an object dropped by a Pine limit could reappear here when
      newer objects are deleted later (only possible far above the caps).
    - Targets with equal prices are ordered by insertion (stable sort).
    - alert() and alertcondition() -> sc.SetAlert on the bar where Pine fires,
      only for bars that close while the chart is live (not on history), each
      with its own enable input. Alert numbers: 1 setup alert(), 2-10 setup,
      sweep and trade conditions, 11-14 SMT conditions (Pine order).
    - Inputs: timeframes are minutes, sessions are hhmm integers, the pair
      symbol is a chart number.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <algorithm>
#include <climits>
#include <limits>

namespace vss_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
const int64_t NA_T = INT64_MIN;
const int NA_I = INT_MIN;
inline bool naD(double v) { return std::isnan(v); }
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naI(int v) { return v == NA_I; }

const int SW_CAP = 60;
const int64_t MS = 60000;
const int AGG_CAP = 64;

// ---------- higher timeframe aggregation ----------

struct HBar
{
	double o = NA_D, h = NA_D, l = NA_D, c = NA_D;
	double ph = NA_D, pl = NA_D;              // pair high / low over the bar
	int64_t t = NA_T, tEnd = NA_T;
	double atr = NA_D;                        // ta.atr(14) after this bar
	int trend = 0;                            // f_tr1 / f_vs trs on this bar
	double p2H = NA_D, p2L = NA_D;            // ta.pivothigh/low(2, 2) on this bar
	int64_t p2T = NA_T;                       // time[2]
	double p3H = NA_D, p3L = NA_D;            // ta.pivothigh/low(3, 3) on this bar
	int64_t p3T = NA_T;                       // time[3]
	double pairPH = NA_D, pairPL = NA_D;      // pair highest/lowest(3)[2] on this bar
};

struct Agg
{
	int mins = 0;
	bool live = false, pushed = false;
	int64_t key = NA_T;
	HBar cur;
	std::deque<HBar> bars;
	double prevClose = NA_D, atr = NA_D, trSum = 0;
	int trCount = 0;
	double h1 = NA_D, h0 = NA_D, l1 = NA_D, l0 = NA_D;
	bool newBucket = false, closedExact = false;

	void Init(int m)
	{
		mins = m;
		live = pushed = false;
		key = NA_T;
		cur = HBar();
		bars.clear();
		prevClose = NA_D; atr = NA_D; trSum = 0; trCount = 0;
		h1 = h0 = l1 = l0 = NA_D;
		newBucket = closedExact = false;
	}
	// k bars back from the newest finished bar (the current one when it already closed)
	const HBar* Back(int k) const
	{
		int idx = (int)bars.size() - 1 - k;
		return idx >= 0 ? &bars[idx] : nullptr;
	}
	// lookahead_on [1]: k bars back from the last finished bar before the current one
	const HBar* Prev(int k) const
	{
		int idx = (int)bars.size() - 1 - k - (live && pushed ? 1 : 0);
		return idx >= 0 ? &bars[idx] : nullptr;
	}
	void Push()
	{
		HBar b = cur;
		double tr = naD(prevClose) ? b.h - b.l : (std::max)(b.h - b.l, (std::max)(std::fabs(b.h - prevClose), std::fabs(b.l - prevClose)));
		prevClose = b.c;
		if (naD(atr))
		{
			trSum += tr;
			trCount += 1;
			if (trCount == 14) atr = trSum / 14.0;
		}
		else
			atr = (atr * 13.0 + tr) / 14.0;
		b.atr = atr;
		bars.push_back(b);
		if ((int)bars.size() > AGG_CAP) bars.pop_front();
		const int n = (int)bars.size();
		HBar& nb = bars.back();
		if (n >= 3) nb.p2T = bars[n - 3].t;
		if (n >= 5)
		{
			const int c = n - 3;
			bool okH = true, okL = true;
			for (int j = c - 2; j <= c + 2; ++j)
			{
				if (j == c) continue;
				if (!(bars[j].h < bars[c].h)) okH = false;
				if (!(bars[j].l > bars[c].l)) okL = false;
			}
			if (okH) nb.p2H = bars[c].h;
			if (okL) nb.p2L = bars[c].l;
		}
		// ta.valuewhen(not na(pH), pH, 0 / 1)
		if (!naD(nb.p2H)) { h0 = h1; h1 = nb.p2H; }
		if (!naD(nb.p2L)) { l0 = l1; l1 = nb.p2L; }
		nb.trend = h1 > h0 && l1 > l0 ? 1 : h1 < h0 && l1 < l0 ? -1 : 0;
		if (n >= 4) nb.p3T = bars[n - 4].t;
		if (n >= 7)
		{
			const int c = n - 4;
			bool okH = true, okL = true;
			for (int j = c - 3; j <= c + 3; ++j)
			{
				if (j == c) continue;
				if (!(bars[j].h < bars[c].h)) okH = false;
				if (!(bars[j].l > bars[c].l)) okL = false;
			}
			if (okH) nb.p3H = bars[c].h;
			if (okL) nb.p3L = bars[c].l;
		}
		if (n >= 5)
		{
			// ta.highest(high, 3)[2] / ta.lowest(low, 3)[2] of the pair, na skipped
			for (int j = n - 5; j <= n - 3; ++j)
			{
				if (!naD(bars[j].ph) && (naD(nb.pairPH) || bars[j].ph > nb.pairPH)) nb.pairPH = bars[j].ph;
				if (!naD(bars[j].pl) && (naD(nb.pairPL) || bars[j].pl < nb.pairPL)) nb.pairPL = bars[j].pl;
			}
		}
	}
	void Feed(int64_t k, int64_t t0, int64_t t1, double O, double H, double L, double C, double pH, double pL, int64_t barEnd)
	{
		newBucket = false;
		closedExact = false;
		if (k != key)
		{
			if (live && !pushed) Push();
			newBucket = true;
			key = k;
			cur = HBar();
			cur.o = O; cur.h = H; cur.l = L; cur.c = C; cur.ph = pH; cur.pl = pL;
			cur.t = t0; cur.tEnd = t1;
			live = true;
			pushed = false;
		}
		else if (!pushed)
		{
			if (H > cur.h) cur.h = H;
			if (L < cur.l) cur.l = L;
			cur.c = C;
			if (!naD(pH) && (naD(cur.ph) || pH > cur.ph)) cur.ph = pH;
			if (!naD(pL) && (naD(cur.pl) || pL < cur.pl)) cur.pl = pL;
		}
		if (!pushed && barEnd >= cur.tEnd)
		{
			Push();
			pushed = true;
			closedExact = barEnd == cur.tEnd;
		}
	}
};

// aggregator slots
enum { A_1 = 0, A_2, A_3, A_4, A_5, A_15, A_30, A_60, A_240, A_BIAS, A_HSW, A_SMH, A_COUNT };
static const int A_MINS[] = { 1, 2, 3, 4, 5, 15, 30, 60, 240 };

// ---------- Pine types ----------

struct Sw { double px; int b; };

struct Lv
{
	int uid = 0, kind = 0;
	bool hi = false, strong = false, forming = false;
	double p2 = NA_D;
	int b1 = 0, b2 = 0;
	double sl = 0;
	std::string nm;
	bool drawn = false;
	int64_t lnSeq = 0, lbSeq = 0;
	std::string lbText;
};

// a swept level kept on the chart ("Keep swept levels")
struct Frozen { int64_t lnSeq, lbSeq; int x1, x2; double y1, y2; int lx; double ly; std::string txt; bool hi; };

struct Hz
{
	int dir = 0;
	double top = 0, bot = 0;
	int bi = 0, tfs = 0;
	std::string nm;
	int64_t t0 = 0, tBox = 0;
	int tapB = -1, rejB = -1;
	bool hasBox = false;
	int64_t bxSeq = 0;
};

struct Tgt { double t1 = NA_D, t2 = NA_D; std::string n1, n2; bool st = false; int b1 = NA_I, b2 = NA_I; };

struct TdLine { int x1; double y; COLORREF c; int st; int w; int64_t seq; };
struct TdLabel { double y; std::string txt; COLORREF c; int64_t seq; };

struct Td
{
	int id = 0, dir = 0;
	std::string sig;
	double en = NA_D, sl0 = NA_D, sl = NA_D, be = NA_D, tp1 = NA_D, tp2 = NA_D;
	int n = 0, fillB = 0, endB = 0, st = 0;
	bool beOn = false, t1 = false;
	double r = 0;
	bool inc = false;
	int slB = NA_I, tp1B = NA_I, tp2B = NA_I, beB = NA_I;
	std::string res;
	std::vector<TdLine> lns;
	std::vector<TdLabel> lbs;
	bool ended = false;
};

struct SmSw { double price = NA_D, pairPrice = NA_D; int64_t t = NA_T; bool used = false; bool valid = false; };
struct SmLy { std::string tag; int rank = 0; int64_t maxGapMs = 0; SmSw lastHigh, lastLow; };
struct SmMk { SmSw a, b; int dir; int rank; std::string tag; };
struct SmDraw { int64_t at, bt; double ap, bp; int dir; std::string tag; int64_t lnSeq, lbSeq; };

struct Sg
{
	bool hasLb = false; int lbBar = 0; double lbY = 0; std::string lbTxt; COLORREF lbC = 0; bool lbUp = false; int64_t lbSeq = 0;
	bool hasBx = false; int64_t bxT0 = 0, bxT1 = 0; double bxTop = 0, bxBot = 0; int64_t bxSeq = 0;
	bool hasZb = false; int64_t zbT0 = 0, zbT1 = 0; double zbTop = 0, zbBot = 0; std::string zbTxt; int64_t zbSeq = 0;
	bool hasTd = false;
	Td td;
	std::vector<SmDraw> sm;
	int dir = 0;
	int64_t tm = 0;
	bool k0 = false, k1 = false;
};

struct Vev
{
	int tfs = 0, dir = 0; bool ext = false;
	double gTop = NA_D, gBot = NA_D, entry = NA_D, xW = NA_D, xB = NA_D;
	bool dispOk = false, wickOk = false, eOk = false, cisd = false;
	double erv = 0; int trd = 0; double a = NA_D;
	int64_t tL = NA_T, tF = NA_T;
};

struct Tpl { double sl = NA_D; int b = NA_I; };

struct KeyOpen { bool has = false; int bar = 0; double px = 0; int m = 0; int64_t lnSeq = 0, lbSeq = 0; };

struct Gs
{
	int nid = 0;
	int sbH = -1, sbL = -1;
	std::string snH, snL;
	bool ssH = false, ssL = false, smtH = false, smtL = false;
	int sigBar = -1, sigDir = 0;
	bool hasFull = false;
	std::string lastSw = "none";
	std::string pModel = "Waiting", pStat = "-", pGrade = "-", pLast;
	int pBias = 0;
	std::vector<std::string> pNm;
	std::vector<int> pVal;
	int nTr = 0, nW = 0, nB = 0, nL = 0;
	double sumR = 0;
	bool aRL = false, aRS = false, aCL = false, aCS = false, aSwH = false, aSwL = false, aTw = false, aTb = false, aTl = false;
	int64_t seq = 0;   // creation order of drawing objects
};

struct State
{
	Gs gs;
	std::deque<Sw> swH, swL;
	std::deque<Lv> lvs;
	std::deque<Frozen> frozen;
	std::deque<Hz> hzs;
	std::deque<Sg> sgs;
	std::deque<int> tds;
	int sessLv[8] = { 0 };
	bool sessWas[4] = { false };
	std::vector<int> koM, dtM;
	std::vector<double> koPx;
	std::vector<KeyOpen> ko;
	std::deque<SmMk> smMk;
	SmLy smCh, smHt;
	Agg aggs[A_COUNT];
	std::vector<int64_t> timeMs;
	std::vector<double> oH, oL;
	int lastDone = -1;
	double atr = NA_D, prevAtr = NA_D, prevClose = NA_D, trSum = 0;
	int trCount = 0;
	int prevMinDay = 0, prevDom = 0;
	double dayHi = NA_D, dayLo = NA_D;
	int curDay = INT_MIN, curWeek = INT_MIN;
	double dH = NA_D, dL = NA_D, wH = NA_D, wL = NA_D;
	double pdh = NA_D, pdl = NA_D, pwh = NA_D, pwl = NA_D;
	double prevPdh = NA_D, prevPdl = NA_D, prevPwh = NA_D, prevPwl = NA_D;
	int64_t dayAnchorMs = 0;
	int64_t prevHsT = NA_T;
	int64_t prevZK[7] = { NA_T, NA_T, NA_T, NA_T, NA_T, NA_T, NA_T };
	// ATR(14) of the external 1 minute chart
	std::vector<double> m1Atr;
	double m1PrevClose = NA_D, m1AtrV = NA_D, m1TrSum = 0;
	int m1TrCount = 0;
};

// ---------- formatting helpers ----------

static std::string TfName(int s)
{
	char b[32];
	if (s >= 604800) return "W";
	if (s >= 86400) snprintf(b, sizeof(b), "%dD", s / 86400);
	else if (s >= 3600) snprintf(b, sizeof(b), "%dH", s / 3600);
	else snprintf(b, sizeof(b), "%dM", s / 60);
	return b;
}

static std::string Hm(int m)
{
	char b[32];
	snprintf(b, sizeof(b), "%d:%s%d", m / 60, m % 60 < 10 ? "0" : "", m % 60);
	return b;
}

static std::string SmTag(int sec)
{
	char b[32];
	if (sec < 3600) snprintf(b, sizeof(b), "%dm", sec / 60);
	else if (sec < 86400) snprintf(b, sizeof(b), "%dH", sec / 3600);
	else return "D";
	return b;
}

// Pine str.tostring(x, "#.##")
static std::string FmtHash(double x, int dec)
{
	if (naD(x)) return "NaN";
	char b[64];
	snprintf(b, sizeof(b), "%.*f", dec, x);
	std::string s = b;
	if (s.find('.') != std::string::npos)
	{
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
	}
	if (s == "-0") s = "0";
	return s;
}

static std::string Trim(const std::string& s)
{
	size_t a = s.find_first_not_of(" \t");
	if (a == std::string::npos) return "";
	size_t b = s.find_last_not_of(" \t");
	return s.substr(a, b - a + 1);
}

// Pine f_parseT: "08:30, 10:00" -> minutes of day
static std::vector<int> ParseT(const char* src)
{
	std::vector<int> r;
	std::string s = src != nullptr ? src : "";
	size_t p = 0;
	while (p <= s.size())
	{
		size_t q = s.find(',', p);
		if (q == std::string::npos) q = s.size();
		std::string part = Trim(s.substr(p, q - p));
		size_t c = part.find(':');
		if (c != std::string::npos && part.find(':', c + 1) == std::string::npos)
		{
			std::string hs = Trim(part.substr(0, c)), ms = Trim(part.substr(c + 1));
			char* e1 = nullptr; char* e2 = nullptr;
			double h = std::strtod(hs.c_str(), &e1);
			double m = std::strtod(ms.c_str(), &e2);
			if (!hs.empty() && !ms.empty() && e1 && *e1 == 0 && e2 && *e2 == 0)
				r.push_back((int)(h * 60 + m));
		}
		p = q + 1;
	}
	return r;
}

static std::string RootOf(const char* sym)
{
	static const char* ROOTS[] = { "MNQ", "MES", "MYM", "NQ", "ES", "YM" };
	std::string s = sym != nullptr ? sym : "";
	size_t p = 0;
	if (!s.empty() && s[0] == '[')
	{
		size_t q = s.find(']');
		if (q != std::string::npos) p = q + 1;
	}
	if (s.compare(p, 5, "F.US.") == 0) p += 5;   // CQG style symbols (F.US.MNQZ25)
	while (p < s.size() && !std::isalpha((unsigned char)s[p])) ++p;
	std::string lead;
	while (p < s.size() && std::isalpha((unsigned char)s[p])) lead += (char)std::toupper((unsigned char)s[p++]);
	const std::string months = "FGHJKMNQUVXZ";
	for (const char* r : ROOTS)
	{
		std::string root = r;
		if (lead == root) return root;
		if (lead.size() == root.size() + 1 && lead.compare(0, root.size(), root) == 0 && months.find(lead.back()) != std::string::npos)
			return root;
	}
	return "";
}

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

// display width of a UTF-8 string (code points)
static int Width(const std::string& s)
{
	int n = 0;
	for (unsigned char ch : s)
		if ((ch & 0xC0) != 0x80) ++n;
	return n;
}

// ---------- inputs ----------

struct Inputs
{
	bool t[5], a[5];
	bool revOn, conOn, extOn; int dir; int minGrade;
	int rvLo, rvHi, cnLo, cnHi; bool bias15; int biasTf; bool blk; int blkTf;
	bool smtOnIn; int smtMode; int pairChart; bool reqSmt, smtLn; int smtSens, smtLen; bool smtHtf; int smtHtfTf; COLORREF smtCol; int smtSt;
	bool dSess, d930, dData, dEq, dLrl, dKey, dWk, dHtf; int htfSw; bool dLtf, drawSw, dGap, dFvg;
	double dataMin; int m1Chart; int swN, eqTick; double eqRel; int maxLv; bool keepSw;
	int asA, asB, loA, loB, amA, amB, pmA, pmB;
	bool opOn; int opLen; bool opReq;
	bool showHz, showLtf; int hMit, hMax; bool hTxt; int zTgt;
	bool entOn; int stopMode; double fvgPts, fvgOff; int buf; double minStop, minR; bool tighten; double maxDist; int beMode; double beR; bool oneTd; double risk; bool sizeOn;
	bool winOn; int wnA, wnB; bool outside; int openWait;
	bool minimal; int lb; bool rTxt, resTxt, delSl, delBe, showInc, fvgOn, pxOn, panel; int panelPos; int lblSz; bool past; int maxSg;
	COLORREF longCol, shortCol, riskCol, beCol, fvgCol; int fvgT; COLORREF hCol; int hT; COLORREF lnCol, txtCol, incLong, incShort, incRisk, incBe;
	bool alertSetup, alertCond;
};

// ---------- drawing collection ----------

struct DLine { int64_t seq; SCDateTime x1, x2; double y1, y2; COLORREF c; int st; int w; bool ext; };
struct DLabel { int64_t seq; SCDateTime x; double y; std::string txt; COLORREF c; int size; int align; };
struct DBox { int64_t seq; SCDateTime x1, x2; double top, bot; COLORREF fill; int transp; bool ext; std::string txt; COLORREF txtC; };

// ---------- the engine: one closed bar at a time ----------

struct Engine
{
	SCStudyInterfaceRef sc;
	State& S;
	const Inputs& in;
	// per-call constants
	int cs = 60;
	int nRejB = 1, nSwB = 1, nLegB = 1, nOpB = 1;
	int smLen = 8, smWin = 1, smHSec = 900, smBack = 0;
	bool smHas = false, smtOk = false, smHtfOn = false;
	int64_t lbMs = NA_T, lastBarTime = 0, smWinMs = 0;
	double pointValue = 0;
	// external 1m chart
	SCGraphData* m1Data = nullptr;
	SCDateTimeArray* m1DT = nullptr;
	int m1Size = 0;
	// per-bar values
	int i = 0;
	int64_t tm = 0;
	double O = 0, H = 0, L = 0, C = 0;
	int minDay = 0;
	SCDateTime ny;
	double atr = NA_D, legHi = NA_D, legLo = NA_D;
	int bias15 = 0;
	bool inOpenWait = false, inWin = false;
	bool ltBuilt = false;
	std::vector<double> ltH, ltL;
	std::vector<int> ltM;
	std::vector<std::string> alerts;   // alert() messages of this bar

	Engine(SCStudyInterfaceRef s, State& st, const Inputs& inp) : sc(s), S(st), in(inp) {}

	int64_t NextSeq() { return ++S.gs.seq; }
	std::string Prc(double p) { return naD(p) ? std::string("-") : std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); }
	std::string Clock(bool withDate)
	{
		static const char* MON[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
		char b[48];
		if (withDate)
		{
			int mo = (std::min)(12, (std::max)(1, ny.GetMonth()));
			snprintf(b, sizeof(b), "%02d %s %02d:%02d", ny.GetDay(), MON[mo - 1], ny.GetHour(), ny.GetMinute());
		}
		else
			snprintf(b, sizeof(b), "%02d:%02d", ny.GetHour(), ny.GetMinute());
		return b;
	}
	bool InLookback(int64_t t) const { return naT(lbMs) || t >= lastBarTime - lbMs; }

	// ---- levels ----
	double At(const Lv& v, int x) const { return v.p2 + v.sl * (x - v.b2); }
	static std::string LvNm(const Lv& v) { return v.kind == 0 ? std::string("swing") : v.kind == 1 ? (v.nm == "LRL" ? std::string("trend line") : std::string("equal")) : v.nm; }

	void LvDraw(Lv& v)
	{
		if ((v.kind != 0 || in.drawSw) && !in.minimal)
		{
			v.drawn = true;
			v.lnSeq = NextSeq();
			v.lbSeq = NextSeq();
			v.lbText = v.nm + (in.pxOn ? "  " + Prc(v.p2) : "");
		}
	}

	void Cap(int kind, bool hi, int mx)
	{
		int c = 0;
		for (const Lv& v : S.lvs)
			if (v.kind == kind && v.hi == hi) c += 1;
		if (c > mx)
		{
			for (size_t k = 0; k < S.lvs.size(); ++k)
			{
				if (S.lvs[k].kind == kind && S.lvs[k].hi == hi)
				{
					S.lvs.erase(S.lvs.begin() + k);
					break;
				}
			}
		}
	}

	int AddLv(int kind, bool hi, bool strong, double p2, int b1, int b2, double sl, const std::string& nm, bool forming)
	{
		S.gs.nid += 1;
		Lv v;
		v.uid = S.gs.nid; v.kind = kind; v.hi = hi; v.strong = strong; v.forming = forming;
		v.p2 = p2; v.b1 = b1; v.b2 = b2; v.sl = sl; v.nm = nm;
		LvDraw(v);
		S.lvs.push_back(v);
		if (kind == 0 || kind == 1 || kind == 5)
			Cap(kind, hi, in.maxLv);
		return v.uid;
	}

	Lv* FindLv(int uid)
	{
		for (Lv& v : S.lvs)
			if (v.uid == uid) return &v;
		return nullptr;
	}

	void SetKey(int kind, const std::string& nm, bool hi, double px)
	{
		if (naD(px)) return;
		for (int k = (int)S.lvs.size() - 1; k >= 0; --k)
			if (S.lvs[k].kind == kind && S.lvs[k].nm == nm)
				S.lvs.erase(S.lvs.begin() + k);
		AddLv(kind, hi, true, px, i, i, 0.0, nm, false);
	}

	bool Clean(bool hi, int bA, double pA, int bB, double pB, double tol)
	{
		bool ok = bB - bA <= 200;
		if (ok && bB - bA > 1)
		{
			for (int k = bA + 1; k <= bB - 1; ++k)
			{
				if (k < 0) continue;
				double lnv = pA + (pB - pA) * (k - bA) / (double)(bB - bA);
				if (hi ? sc.High[k] > lnv + tol : sc.Low[k] < lnv - tol)
				{
					ok = false;
					break;
				}
			}
		}
		return ok;
	}

	void Lr(bool hi)
	{
		const std::deque<Sw>& a = hi ? S.swH : S.swL;
		const int n = (int)a.size();
		if (n < 2) return;
		const Sw nw = a[n - 1];
		const double tolP = (std::max)(in.eqTick * sc.TickSize, 0.05 * atr);
		const double tolR = in.eqRel * atr;
		bool done = false;
		if (in.dEq)
		{
			for (int j = n - 2; j >= (std::max)(0, n - 7); --j)
			{
				const Sw p = a[j];
				double df = std::fabs(p.px - nw.px);
				if (!done && df <= tolR && nw.b - p.b <= 150)
				{
					double lv = hi ? (std::max)(p.px, nw.px) : (std::min)(p.px, nw.px);
					if (Clean(hi, p.b, lv, nw.b, lv, tolR))
					{
						AddLv(1, hi, true, lv, p.b, nw.b, 0.0, std::string(df <= tolP ? "EQ" : "rEQ") + (hi ? "H" : "L"), false);
						done = true;
					}
				}
			}
		}
		if (in.dLrl && !done && n >= 3)
		{
			for (int j = n - 3; j >= (std::max)(0, n - 7); --j)
			{
				const Sw p = a[j];
				if (!done && nw.b - p.b <= 150)
				{
					for (int k = j + 1; k <= n - 2; ++k)
					{
						const Sw m = a[k];
						double onl = p.px + (nw.px - p.px) * (m.b - p.b) / (double)(nw.b - p.b);
						if (!done && std::fabs(m.px - onl) <= tolR && std::fabs(nw.px - p.px) > tolR && Clean(hi, p.b, p.px, nw.b, nw.px, tolR))
						{
							AddLv(1, hi, true, nw.px, p.b, nw.b, (nw.px - p.px) / (double)(nw.b - p.b), "LRL", false);
							done = true;
						}
					}
				}
			}
		}
	}

	double ORef(bool hi, int b)
	{
		double r = NA_D;
		for (int k = -2; k <= 2; ++k)
		{
			int idx = b + k;
			int off = i - idx;
			if (off >= 0 && off < 400 && idx >= 0)
			{
				double v = hi ? S.oH[idx] : S.oL[idx];
				if (!naD(v)) r = naD(r) ? v : hi ? (std::max)(r, v) : (std::min)(r, v);
			}
		}
		return r;
	}

	// 1 minute bars inside this chart bar (Pine request.security_lower_tf, charts of 1-15 minutes)
	void BuildLt()
	{
		if (ltBuilt) return;
		ltBuilt = true;
		ltH.clear(); ltL.clear(); ltM.clear();
		if (m1Size <= 0) return;
		const SCDateTime t0 = sc.BaseDateTimeIn[i];
		const SCDateTime t1 = i + 1 < sc.ArraySize ? sc.BaseDateTimeIn[i + 1] : SCDateTime(t0.GetAsDouble() + cs / 86400.0);
		int lo = 0, hi = m1Size;
		while (lo < hi)
		{
			int mid = (lo + hi) / 2;
			if ((*m1DT)[mid] < t0) lo = mid + 1; else hi = mid;
		}
		for (int j = lo; j < m1Size && (*m1DT)[j] < t1; ++j)
		{
			SCDateTime nyj = sc.ConvertDateTimeFromChartTimeZone((*m1DT)[j], TIMEZONE_NEW_YORK);
			ltH.push_back((*m1Data)[SC_HIGH][j]);
			ltL.push_back((*m1Data)[SC_LOW][j]);
			ltM.push_back(nyj.GetHour() * 60 + nyj.GetMinute());
		}
	}

	// Pine f_capMin
	void CapMin(int m, double& h, double& l)
	{
		h = NA_D; l = NA_D;
		if (cs <= 60 || cs > 900)
		{
			// cs > 900: the lower timeframe request falls back to the chart bar itself
			if (minDay == m) { h = H; l = L; }
		}
		else
		{
			BuildLt();
			for (size_t k = 0; k < ltM.size(); ++k)
				if (ltM[k] == m) { h = ltH[k]; l = ltL[k]; }
		}
	}

	// Pine a1m: 1 minute ATR(14)[1]
	double A1m()
	{
		if (cs <= 60)
		{
			const HBar* p = S.aggs[A_1].Prev(0);
			return p ? p->atr : NA_D;
		}
		if (cs > 900)
			return S.prevAtr;
		if (m1Size <= 0) return NA_D;
		const SCDateTime t0 = sc.BaseDateTimeIn[i];
		const SCDateTime t1 = i + 1 < sc.ArraySize ? sc.BaseDateTimeIn[i + 1] : SCDateTime(t0.GetAsDouble() + cs / 86400.0);
		int lo = 0, hi = m1Size;
		while (lo < hi)
		{
			int mid = (lo + hi) / 2;
			if ((*m1DT)[mid] < t1) lo = mid + 1; else hi = mid;
		}
		const int jLast = lo - 1;   // last 1m bar before the chart bar's end
		if (jLast < 1 || (*m1DT)[jLast] < t0) return NA_D;
		if (jLast - 1 >= (int)S.m1Atr.size()) return NA_D;
		return S.m1Atr[jLast - 1];
	}

	// ---- sessions ----
	void SessStart(int s)
	{
		static const char* NM[] = { "ASIA", "LON", "AM", "PM" };
		std::string nm = NM[s];
		S.sessLv[s * 2] = AddLv(3, true, true, H, i, i, 0.0, nm + ".H", true);
		S.sessLv[s * 2 + 1] = AddLv(3, false, true, L, i, i, 0.0, nm + ".L", true);
	}
	void SessUpd(int s)
	{
		Lv* h = S.sessLv[s * 2] ? FindLv(S.sessLv[s * 2]) : nullptr;
		Lv* l = S.sessLv[s * 2 + 1] ? FindLv(S.sessLv[s * 2 + 1]) : nullptr;
		// Pine f_lvMove: the line and label move, the label text keeps its first price
		if (h && H > h->p2) { h->p2 = H; h->b1 = i; h->b2 = i; }
		if (l && L < l->p2) { l->p2 = L; l->b1 = i; l->b2 = i; }
	}
	void SessEnd(int s)
	{
		for (int side = 0; side <= 1; ++side)
		{
			int uid = S.sessLv[s * 2 + side];
			Lv* v = uid ? FindLv(uid) : nullptr;
			if (v)
			{
				const std::string nm = v->nm;
				for (int k = (int)S.lvs.size() - 1; k >= 0; --k)
				{
					const Lv& o = S.lvs[k];
					if (o.kind == 3 && o.nm == nm && !o.forming && o.uid != uid)
						S.lvs.erase(S.lvs.begin() + k);
				}
				v = FindLv(uid);
				if (v) v->forming = false;
			}
			S.sessLv[s * 2 + side] = 0;
		}
	}

	// ---- gaps ----
	void ZMk(int tfs, int dir, double top, double bot, int64_t t0, const std::string& nm)
	{
		Hz z;
		z.dir = dir; z.top = top; z.bot = bot; z.bi = i; z.tfs = tfs; z.nm = nm; z.t0 = t0; z.tBox = tm;
		bool vis = dir == 0 ? in.dGap : (tfs >= 900 ? in.showHz : in.showLtf);
		if (vis && !in.minimal)
		{
			z.hasBox = true;
			z.bxSeq = NextSeq();
		}
		if (dir == 0)
		{
			for (int k = (int)S.hzs.size() - 1; k >= 0; --k)
				if (S.hzs[k].dir == 0 && S.hzs[k].nm == nm)
					S.hzs.erase(S.hzs.begin() + k);
		}
		S.hzs.push_back(z);
		if (dir != 0)
		{
			int c = 0;
			for (const Hz& q : S.hzs)
				if (q.tfs == tfs && q.dir == dir) c += 1;
			if (c > in.hMax)
			{
				// over the cap the gap farthest from price goes, not the oldest
				int fi = -1;
				double fd = -1.0;
				for (int k = 0; k < (int)S.hzs.size(); ++k)
				{
					const Hz& q = S.hzs[k];
					if (q.tfs == tfs && q.dir == dir)
					{
						double dd = std::fabs((q.top + q.bot) / 2 - C);
						if (dd > fd) { fd = dd; fi = k; }
					}
				}
				if (fi >= 0) S.hzs.erase(S.hzs.begin() + fi);
			}
		}
	}

	// where a gap starts on the chart (Pine f_gx)
	int64_t Gx(int tfs, int dir, double lvl, int64_t t0)
	{
		const int64_t tmid = t0 + (int64_t)tfs * 1000;
		const int nb = (std::min)((int)std::ceil(3.0 * tfs / cs) + 5, 480);
		for (int k = 0; k <= nb; ++k)
		{
			int idx = i - k;
			if (idx < 0) break;
			if (S.timeMs[idx] >= tmid && (dir == 1 ? sc.Low[idx] <= lvl : sc.High[idx] >= lvl))
				return S.timeMs[idx];
		}
		return tmid;
	}

	void Zin(int tfs, const HBar* P0, const HBar* P2)
	{
		if (tfs < cs || P0 == nullptr || P2 == nullptr) return;
		const std::string nm = TfName(tfs) + " FVG";
		const double minSz = tfs >= 900 ? 0.0 : 0.1 * atr;
		const bool bu = P0->l > P2->h;
		const bool be = P0->h < P2->l;
		const double buBot = P2->h, buTop = P0->l, beTop = P2->l, beBot = P0->h;
		const int64_t t0 = P2->t;
		if (bu && !naD(buTop) && buTop - buBot >= minSz)
			ZMk(tfs, 1, buTop, buBot, Gx(tfs, 1, buBot, t0), nm);
		if (be && !naD(beBot) && beTop - beBot >= minSz)
			ZMk(tfs, -1, beTop, beBot, Gx(tfs, -1, beTop, t0), nm);
	}

	void ZUpd()
	{
		for (int k = (int)S.hzs.size() - 1; k >= 0; --k)
		{
			Hz& z = S.hzs[k];
			if (i <= z.bi) continue;
			bool rm = false;
			const double mid = (z.top + z.bot) / 2;
			if (z.dir == 0)
				rm = L <= mid && H >= mid;
			else
			{
				if (L <= z.top && H >= z.bot)
				{
					double pen = z.dir == 1 ? (z.top - C) / (z.top - z.bot) : (C - z.bot) / (z.top - z.bot);
					z.tapB = i;
					if (pen <= 50 / 100.0) z.rejB = i;
				}
				if (in.hMit == 1)
					rm = z.dir == 1 ? L < z.bot : H > z.top;
				else
					rm = z.dir == 1 ? C < z.bot : C > z.top;
			}
			if (rm) S.hzs.erase(S.hzs.begin() + k);
		}
	}

	int OpCnt(int d, double px)
	{
		int c = 0;
		for (double v : S.koPx)
			if (!naD(v) && (d == 1 ? v > px : v < px)) c += 1;
		return c;
	}

	// ---- targets, break even, stop ----
	Tgt Tg(bool isL, double en, double risk)
	{
		std::vector<double> px;
		std::vector<std::string> nm;
		std::vector<bool> sg;
		std::vector<int> bb;
		const double thr = isL ? en + in.minR * risk : en - in.minR * risk;
		const double farLvl = en * in.maxDist / 100.0;
		for (const Lv& v : S.lvs)
		{
			if (v.hi == isL)
			{
				double val = At(v, i);
				if ((isL ? val >= thr : val <= thr) && std::fabs(val - en) <= farLvl)
				{
					px.push_back(val); nm.push_back(LvNm(v)); sg.push_back(v.strong); bb.push_back(v.b1);
				}
			}
		}
		if (in.dFvg)
		{
			const int ztTf = in.zTgt * 60;
			for (const Hz& z : S.hzs)
			{
				bool opp = z.dir == (isL ? -1 : 1) && z.tfs >= ztTf;
				if (opp || z.dir == 0)
				{
					double val = isL ? z.bot : z.top;
					if ((isL ? val >= thr && z.bot > en : val <= thr && z.top < en) && std::fabs(val - en) <= farLvl)
					{
						px.push_back(val); nm.push_back(z.nm); sg.push_back(false); bb.push_back(NA_I);
					}
				}
			}
		}
		Tgt t;
		if (!px.empty())
		{
			std::vector<int> ix(px.size());
			for (size_t k = 0; k < ix.size(); ++k) ix[k] = (int)k;
			std::stable_sort(ix.begin(), ix.end(), [&](int a, int b) { return isL ? px[a] < px[b] : px[a] > px[b]; });
			t.t1 = px[ix[0]]; t.n1 = nm[ix[0]]; t.st = sg[ix[0]]; t.b1 = bb[ix[0]];
			for (size_t k = 1; k < ix.size(); ++k)
			{
				double c = px[ix[k]];
				if (naD(t.t2) && std::fabs(c - t.t1) >= 0.5 * risk)
				{
					t.t2 = c; t.n2 = nm[ix[k]]; t.b2 = bb[ix[k]];
				}
			}
		}
		return t;
	}

	Tgt Be(bool isL, double en, double risk, double tp1)
	{
		Tgt r;
		const double nearP = isL ? en + 0.3 * risk : en - 0.3 * risk;
		if (in.beMode == 0)
		{
			for (const Lv& v : S.lvs)
			{
				if (v.hi == isL)
				{
					double val = At(v, i);
					if ((isL ? val > nearP && val < tp1 : val < nearP && val > tp1) && (naD(r.t1) || std::fabs(val - en) < std::fabs(r.t1 - en)))
					{
						r.t1 = val; r.b1 = v.b1;
					}
				}
			}
			const std::deque<Sw>& sws = isL ? S.swH : S.swL;
			if (!sws.empty())
			{
				const Sw& sw = sws.back();
				if ((isL ? sw.px > nearP && sw.px < tp1 : sw.px < nearP && sw.px > tp1) && (naD(r.t1) || std::fabs(sw.px - en) < std::fabs(r.t1 - en)))
				{
					r.t1 = sw.px; r.b1 = sw.b;
				}
			}
		}
		if (naD(r.t1) && in.beMode != 2)
		{
			double rb = isL ? en + in.beR * risk : en - in.beR * risk;
			if (isL ? rb < tp1 : rb > tp1) r.t1 = rb;
		}
		return r;
	}

	int XBar(bool isL, double px, bool body)
	{
		int r = NA_I;
		for (int k = 0; k <= 40; ++k)
		{
			int idx = i - k;
			if (idx < 0) break;
			double v = body ? (isL ? (std::min)(sc.Open[idx], sc.Close[idx]) : (std::max)(sc.Open[idx], sc.Close[idx])) : (isL ? sc.Low[idx] : sc.High[idx]);
			if (naI(r) && std::fabs(v - px) < sc.TickSize / 2)
				r = idx;
		}
		return r;
	}

	Tpl Stop(const Vev& e, bool isCon, double eq)
	{
		const bool isL = e.dir == 1;
		const double buf = in.buf * sc.TickSize;
		const int m = in.stopMode == 0 ? (isCon ? 2 : 1) : in.stopMode;   // 1 leg, 2 iFVG
		Tpl t;
		if (m == 1)
		{
			bool nearX = isL ? e.entry <= eq : e.entry >= eq;
			if (nearX)
			{
				t.sl = isL ? e.xW - buf : e.xW + buf;
				t.b = XBar(isL, e.xW, false);
			}
			else
			{
				t.sl = isL ? e.xB - buf : e.xB + buf;
				t.b = XBar(isL, e.xB, true);
			}
		}
		else
		{
			if (e.gTop - e.gBot <= in.fvgPts)
			{
				t.sl = isL ? e.xW - buf : e.xW + buf;
				t.b = XBar(isL, e.xW, false);
			}
			else
				t.sl = isL ? e.gBot - in.fvgOff : e.gTop + in.fvgOff;
		}
		return t;
	}

	// ---- trades ----
	std::string TdTxt(const Td& t)
	{
		std::string s = t.sig + (t.dir == 1 ? " +" : " -");
		if (in.sizeOn)
		{
			char b[96];
			snprintf(b, sizeof(b), " %d contracts = $%.0f", t.n, std::round(t.n * std::fabs(t.en - t.sl0) * pointValue));
			s += b;
		}
		return s;
	}

	void TdDraw(Td& t)
	{
		const int xa = t.fillB;
		const int xs1 = naI(t.slB) ? xa : (std::min)(t.slB, xa);
		const int xs2 = naI(t.tp1B) ? xa : (std::min)(t.tp1B, xa);
		const int xs3 = naI(t.tp2B) ? xa : (std::min)(t.tp2B, xa);
		const int xs4 = naI(t.beB) ? xa : (std::min)(t.beB, xa);
		const COLORREF ec = t.inc ? (t.dir == 1 ? in.incLong : in.incShort) : (t.dir == 1 ? in.longCol : in.shortCol);
		const COLORREF rc = t.inc ? in.incRisk : in.riskCol;
		const COLORREF bc = t.inc ? in.incBe : in.beCol;
		const double risk0 = std::fabs(t.en - t.sl0);
		t.lns.push_back(TdLine{ xa, t.en, ec, LINESTYLE_SOLID, 2, NextSeq() });
		t.lbs.push_back(TdLabel{ t.en, TdTxt(t), ec, NextSeq() });
		t.lns.push_back(TdLine{ xs1, t.sl, rc, LINESTYLE_DOT, 1, NextSeq() });
		t.lbs.push_back(TdLabel{ t.sl, std::string(in.rTxt ? "-1R" : "SL") + (in.pxOn ? "  " + Prc(t.sl) : ""), rc, NextSeq() });
		if (!naD(t.tp1))
		{
			t.lns.push_back(TdLine{ xs2, t.tp1, rc, LINESTYLE_DOT, 1, NextSeq() });
			t.lbs.push_back(TdLabel{ t.tp1, (in.rTxt ? FmtHash(std::fabs(t.tp1 - t.en) / risk0, 2) + "R" : std::string("TP1")) + (in.pxOn ? "  " + Prc(t.tp1) : ""), rc, NextSeq() });
		}
		if (!naD(t.tp2))
		{
			t.lns.push_back(TdLine{ xs3, t.tp2, rc, LINESTYLE_DOT, 1, NextSeq() });
			t.lbs.push_back(TdLabel{ t.tp2, (in.rTxt ? FmtHash(std::fabs(t.tp2 - t.en) / risk0, 2) + "R" : std::string("TP2")) + (in.pxOn ? "  " + Prc(t.tp2) : ""), rc, NextSeq() });
		}
		if (!naD(t.be))
		{
			t.lns.push_back(TdLine{ xs4, t.be, bc, LINESTYLE_DOT, 1, NextSeq() });
			t.lbs.push_back(TdLabel{ t.be, "BE" + (in.pxOn ? "  " + Prc(t.be) : std::string("")), bc, NextSeq() });
		}
	}

	void TdEnd(Td& t)
	{
		t.ended = true;
		if (!t.lbs.empty())
			t.lbs[0].txt = TdTxt(t) + (in.resTxt ? "  " + t.res : "");
	}

	void TdStep(Td& t)
	{
		Gs& g = S.gs;
		const bool isL = t.dir == 1;
		const double risk0 = std::fabs(t.en - t.sl0);
		const double r1 = std::fabs(t.tp1 - t.en) / risk0;
		const double r2 = naD(t.tp2) ? r1 : std::fabs(t.tp2 - t.en) / risk0;
		if (isL ? L <= t.sl : H >= t.sl)
		{
			t.res = t.t1 ? "TP1" : t.beOn ? "BE" : "SL";
			t.r = t.t1 ? 0.5 * r1 : t.beOn ? 0.0 : -1.0;
			t.st = 1;
		}
		else
		{
			if (!t.beOn && !naD(t.be) && (isL ? H >= t.be : L <= t.be))
			{
				t.beOn = true;
				t.sl = t.en;
			}
			if (!t.t1 && (isL ? H >= t.tp1 : L <= t.tp1))
			{
				t.t1 = true;
				if (naD(t.tp2))
				{
					t.res = "TP1";
					t.r = r1;
					t.st = 1;
				}
				else
					t.sl = t.en;
			}
			if (t.st == 0 && t.t1 && !naD(t.tp2) && (isL ? H >= t.tp2 : L <= t.tp2))
			{
				t.res = "TP2";
				t.r = 0.5 * r1 + 0.5 * r2;
				t.st = 1;
			}
			if (t.st == 0 && i - t.fillB >= 240)
			{
				t.res = "timeout";
				t.r = (C - t.en) * t.dir / risk0;
				t.st = 1;
			}
		}
		if (t.st == 1)
		{
			t.endB = i;
			TdEnd(t);
			g.nTr += 1;
			g.sumR += t.r;
			if (t.r > 0.05) { g.nW += 1; g.aTw = true; }
			else if (t.r < -0.05) { g.nL += 1; g.aTl = true; }
			else { g.nB += 1; g.aTb = true; }
		}
	}

	void SgDel(int idx)
	{
		const Sg& s = S.sgs[idx];
		if (s.hasTd)
		{
			for (int k = (int)S.tds.size() - 1; k >= 0; --k)
				if (S.tds[k] == s.td.id) S.tds.erase(S.tds.begin() + k);
		}
		S.sgs.erase(S.sgs.begin() + idx);
	}

	void DropSg(int id)
	{
		for (int k = (int)S.sgs.size() - 1; k >= 0; --k)
			if (S.sgs[k].hasTd && S.sgs[k].td.id == id)
				SgDel(k);
	}

	Td* FindTd(int id)
	{
		for (Sg& g : S.sgs)
			if (g.hasTd && g.td.id == id) return &g.td;
		return nullptr;
	}

	bool AlertTf(int tfs) const
	{
		switch (tfs)
		{
		case 60: return in.a[0];
		case 120: return in.a[1];
		case 180: return in.a[2];
		case 240: return in.a[3];
		case 300: return in.a[4];
		default: return false;
		}
	}

	// ---- SMT ----
	void SmOn(Sg& g, const SmMk& m)
	{
		bool has = m.rank == 0 ? g.k0 : g.k1;
		if (g.dir == m.dir && !has && m.b.t <= g.tm && g.tm - m.b.t <= smWinMs)
		{
			SmDraw d;
			d.at = m.a.t; d.bt = m.b.t; d.ap = m.a.price; d.bp = m.b.price; d.dir = m.dir; d.tag = m.tag;
			d.lnSeq = NextSeq();
			d.lbSeq = NextSeq();
			g.sm.push_back(d);
			if (m.rank == 0) g.k0 = true; else g.k1 = true;
		}
	}

	void SmStore(const SmLy& l, int dir, const SmSw& a, const SmSw& b)
	{
		SmMk m;
		m.a = a; m.b = b; m.dir = dir; m.rank = l.rank; m.tag = l.tag;
		S.smMk.push_back(m);
		if (S.smMk.size() > 40) S.smMk.pop_front();
		for (Sg& g : S.sgs)
			SmOn(g, m);
	}

	void SmAttach(Sg& g)
	{
		if (in.smtLn && !S.smMk.empty())
			for (int k = (int)S.smMk.size() - 1; k >= 0; --k)
				SmOn(g, S.smMk[k]);
	}

	bool SmNew(SmLy& l, int dir, double price, double pairPrice, int64_t t)
	{
		const bool atHigh = dir == -1;
		bool found = false;
		SmSw cur;
		cur.price = price; cur.pairPrice = pairPrice; cur.t = t; cur.used = false; cur.valid = true;
		const SmSw prev = atHigh ? l.lastHigh : l.lastLow;
		if (prev.valid && !naD(pairPrice) && !naD(prev.pairPrice) && t - prev.t <= l.maxGapMs && !prev.used)
		{
			bool chartBroke = atHigh ? price > prev.price : price < prev.price;
			bool pairBroke = atHigh ? pairPrice > prev.pairPrice : pairPrice < prev.pairPrice;
			if (chartBroke != pairBroke)
			{
				found = true;
				cur.used = true;
				if (InLookback(t))
					SmStore(l, dir, prev, cur);
			}
		}
		if (atHigh) l.lastHigh = cur; else l.lastLow = cur;
		return found;
	}

	// the pair's extreme over the same bar and one either side
	double SmPx(bool atHigh)
	{
		double e = NA_D;
		for (int k = smLen - smWin; k <= smLen + smWin; ++k)
		{
			int idx = i - k;
			if (idx < 0) continue;
			double v = atHigh ? S.oH[idx] : S.oL[idx];
			if (!naD(v)) e = naD(e) ? v : atHigh ? (std::max)(e, v) : (std::min)(e, v);
		}
		return e;
	}

	// the chart bar that holds the higher timeframe wick
	int64_t SmWick(bool atHigh, double price, int64_t barOpen)
	{
		for (int k = 0; k <= smBack; ++k)
		{
			int idx = i - k;
			if (idx < 0) break;
			int64_t t = S.timeMs[idx];
			if (t >= barOpen && t < barOpen + (int64_t)smHSec * 1000 && (atHigh ? sc.High[idx] == price : sc.Low[idx] == price))
				return t;
		}
		return barOpen;
	}

	// ---- V-shape on a higher timeframe bar (Pine f_vs), index 0 = the bar that just closed ----
	bool Vs(const Agg& A, int tfs, Vev& out)
	{
		auto bk = [&](int k) -> const HBar* { return A.Back(k); };
		auto Ox = [&](int k) { const HBar* b = bk(k); return b ? b->o : NA_D; };
		auto Hx = [&](int k) { const HBar* b = bk(k); return b ? b->h : NA_D; };
		auto Lx = [&](int k) { const HBar* b = bk(k); return b ? b->l : NA_D; };
		auto Cx = [&](int k) { const HBar* b = bk(k); return b ? b->c : NA_D; };
		auto Tx = [&](int k) { const HBar* b = bk(k); return b ? b->t : NA_T; };
		const HBar* b0 = bk(0);
		if (b0 == nullptr) return false;
		const double a = b0->atr;
		if (naD(a)) return false;
		const double minGap = (std::max)(0.1 * a, sc.TickSize * 4);
		const double open = b0->o, high = b0->h, low = b0->l, close = b0->c;
		const bool upC = close > open, dnC = close < open;
		const double topL = Lx(3), botL = Hx(1);
		const bool vL = topL > botL && topL - botL >= minGap && close > topL && upC && Cx(2) < Ox(2);
		const double botS = Hx(3), topS = Lx(1);
		const bool vS = topS > botS && topS - botS >= minGap && close < botS && dnC && Cx(2) > Ox(2);
		const double topLx = Lx(4), botLx = Hx(2);
		const bool xL = in.extOn && topLx > botLx && topLx - botLx >= minGap && close > topLx && upC && Cx(1) <= botLx && Cx(3) < Ox(3);
		const double botSx = Hx(4), topSx = Lx(2);
		const bool xS = in.extOn && topSx > botSx && topSx - botSx >= minGap && close < botSx && dnC && Cx(1) >= topSx && Cx(3) > Ox(3);
		const int dir = vL ? 1 : vS ? -1 : xL ? 1 : xS ? -1 : 0;
		if (dir == 0) return false;
		const bool isExt = !vL && !vS;
		const int trs = b0->trend;
		Vev e;
		e.tfs = tfs; e.dir = dir; e.ext = isExt; e.entry = close; e.a = a; e.tF = b0->tEnd;
		e.gTop = dir == 1 ? (isExt ? topLx : topL) : (isExt ? topSx : topS);
		e.gBot = dir == 1 ? (isExt ? botLx : botL) : (isExt ? botSx : botS);
		e.xW = dir == -1 ? high : low;
		e.xB = dir == -1 ? (std::max)(open, close) : (std::min)(open, close);
		const int nn = isExt ? 3 : 2;
		for (int k = 1; k <= nn; ++k)
		{
			e.xW = dir == -1 ? (std::max)(e.xW, Hx(k)) : (std::min)(e.xW, Lx(k));
			e.xB = dir == -1 ? (std::max)(e.xB, (std::max)(Ox(k), Cx(k))) : (std::min)(e.xB, (std::min)(Ox(k), Cx(k)));
		}
		const int ei = isExt ? 2 : 1;
		const double eBody = std::fabs(Cx(ei) - Ox(ei));
		const double dBody = std::fabs(Cx(ei + 1) - Ox(ei + 1));
		const bool eToward = dir == 1 ? Cx(ei) > Ox(ei) : Cx(ei) < Ox(ei);
		// a strong second candle is fine when the third one reclaims at least half of the first and is much bigger
		const double dMid = (Ox(ei + 1) + Cx(ei + 1)) / 2;
		const bool dominates = (dir == 1 ? close >= dMid : close <= dMid) && std::fabs(close - open) >= 1.5 * eBody;
		e.eOk = eToward || eBody <= 0.5 * a || eBody <= 0.5 * dBody || dominates;
		const double body = std::fabs(close - open);
		const double rng = high - low;
		e.dispOk = rng > 0 && body >= 0.8 * a && body / rng >= 55 / 100.0;
		const double oppW = dir == -1 ? high - open : open - low;
		e.wickOk = oppW <= 1.0 * body;
		int k0 = -1;
		for (int k = 1; k <= 3; ++k)
			if (k0 == -1 && (dir == 1 ? Cx(k) < Ox(k) : Cx(k) > Ox(k))) k0 = k;
		double cLvl = NA_D;
		if (k0 != -1)
		{
			int kk = k0;
			while (kk < k0 + 40 && (dir == 1 ? Cx(kk) < Ox(kk) : Cx(kk) > Ox(kk)))
			{
				cLvl = Ox(kk);
				kk += 1;
			}
		}
		e.cisd = !naD(cLvl) && (dir == 1 ? close > cLvl : close < cLvl);
		const double net = std::fabs(close - Cx(20));
		double path = 0.0;
		for (int k = 0; k <= 19; ++k) path += std::fabs(Cx(k) - Cx(k + 1));
		e.erv = path > 0 ? net / path : 0.0;   // na path -> 0, as in Pine
		int upN = 0, dnN = 0;
		for (int k = 0; k <= 5; ++k)
		{
			double bd = Cx(k) - Ox(k);
			if (bd >= 0.8 * a) upN += 1;
			else if (bd <= -0.8 * a) dnN += 1;
		}
		const int trr = upN >= 3 && upN > dnN ? 1 : dnN >= 3 && dnN > upN ? -1 : 0;
		e.trd = trs != 0 ? trs : trr;
		e.tL = isExt ? Tx(4) : Tx(3);
		out = e;
		return true;
	}

	// ---- Pine f_ev ----
	void Ev(const Vev& e)
	{
		Gs& g = S.gs;
		const int d = e.dir;
		const bool isL = d == 1;
		const int bi = i;
		const bool dirOk = in.dir == 0 || (in.dir == 1 && isL) || (in.dir == 2 && !isL);
		const bool dup = g.sigBar == bi && g.sigDir == d;
		const bool busy = in.entOn && in.oneTd && !S.tds.empty();
		if (dirOk && !dup && busy)
			g.pLast = TfName(e.tfs) + " " + (isL ? "long" : "short") + " " + Clock(false) + " skipped, a trade is open";
		if (!(dirOk && !dup && !busy))
			return;
		const double tol = 0.5 * e.a;
		const int span = (int)std::ceil((e.ext ? 4.0 : 3.0) * e.tfs / cs);
		const std::string tfn = TfName(e.tfs);
		const int rvLo = in.rvLo * 60, rvHi = in.rvHi * 60, cnLo = in.cnLo * 60, cnHi = in.cnHi * 60;
		bool revRej = false, conRej = false;
		const Hz* cz = nullptr;
		const Hz* rzR = nullptr;
		for (const Hz& z : S.hzs)
		{
			if (z.dir == d && z.rejB != -1 && bi - z.rejB <= nRejB + span && e.xW <= z.top + tol && e.xW >= z.bot - tol)
			{
				if (z.tfs >= rvLo && z.tfs <= rvHi) { revRej = true; rzR = &z; }
				if (z.tfs >= cnLo && z.tfs <= cnHi) { conRej = true; cz = &z; }
			}
		}
		bool spons = false;
		if (cz != nullptr)
			for (const Hz& y : S.hzs)
				if (y.dir == d && y.tfs >= 900 && y.top >= cz->bot && y.bot <= cz->top) spons = true;
		const int sb = isL ? g.sbL : g.sbH;
		const bool swOk = sb != -1 && bi - sb <= nSwB + span;
		const bool smt = swOk && (isL ? g.smtL : g.smtH);
		double hh = legHi, ll = legLo;   // Pine iPdMode = "Leg"
		if (isL) ll = naD(ll) ? NA_D : (std::min)(ll, e.xW);
		else hh = naD(hh) ? NA_D : (std::max)(hh, e.xW);
		const double eq = (hh + ll) / 2;
		const bool pdOk = !naD(eq) && (isL ? e.entry <= eq : e.entry >= eq);
		const bool biasOk = e.trd == d || (in.bias15 && bias15 == d);
		const int opn = OpCnt(d, e.entry);
		const int rvP = (revRej ? 1 : 0) + (swOk ? 1 : 0) + (pdOk ? 1 : 0);
		const int cnP = (conRej ? 1 : 0) + (biasOk ? 1 : 0);
		const bool revC = in.revOn && rvP == 3;
		const bool conC = in.conOn && cnP == 2;
		bool cand = revC || conC;
		bool isCon = conC && !revC;
		if (!cand)
			isCon = in.conOn && (!in.revOn || cnP / 2.0 >= rvP / 3.0);
		if (cand && in.reqSmt && !isCon && !smt) cand = false;
		if (cand && in.opReq && opn == 0) cand = false;
		Tpl tp;
		Tgt tg;
		double risk = NA_D, beLv = NA_D;
		int beB = NA_I;
		bool tgOk = false, slOk = false;
		if (cand || in.showInc)
		{
			tp = Stop(e, isCon, eq);
			risk = std::fabs(e.entry - tp.sl);
			slOk = risk >= in.minStop && (isL ? tp.sl < e.entry : tp.sl > e.entry);
			if (slOk)
			{
				tg = Tg(isL, e.entry, risk);
				if (naD(tg.t1) && in.tighten)
				{
					Tgt t0 = Tg(isL, e.entry, in.minStop);
					if (!naD(t0.t1))
					{
						double r2 = std::fabs(t0.t1 - e.entry) / in.minR;
						if (r2 >= in.minStop && r2 < risk)
						{
							tp.sl = isL ? e.entry - r2 : e.entry + r2;
							tp.b = NA_I;
							risk = r2;
							tg = Tg(isL, e.entry, risk);
						}
					}
				}
				tgOk = !naD(tg.t1);
			}
			if (tgOk)
			{
				Tgt bt = Be(isL, e.entry, risk, tg.t1);
				beLv = bt.t1;
				beB = bt.b1;
			}
		}
		const bool q1 = e.dispOk, q2 = e.eOk, q3 = e.wickOk;
		const bool q4 = e.erv >= 0.12 || (revRej && swOk);
		bool q5 = true;
		if (in.blk && tgOk)
		{
			const int blkTf = in.blkTf * 60;
			for (const Hz& z : S.hzs)
				if (z.dir == -d && z.tfs >= blkTf && (isL ? z.bot > e.entry && z.bot < tg.t1 : z.top < e.entry && z.top > tg.t1))
					q5 = false;
		}
		const bool strongT = tgOk && tg.st;
		const bool q6 = !inOpenWait && (!in.winOn || inWin || (in.outside && strongT));
		const bool q7 = !e.ext || strongT;
		const int fails = (q1 ? 0 : 1) + (q2 ? 0 : 1) + (q3 ? 0 : 1) + (q4 ? 0 : 1) + (q5 ? 0 : 1) + (q6 ? 0 : 1) + (q7 ? 0 : 1);
		const bool gOk = (in.minGrade == 0 && fails == 0) || (in.minGrade == 1 && fails <= 1) || (in.minGrade == 2 && fails <= 2);
		const std::string grade = !cand || !tgOk ? "-" : fails == 0 ? "A" : fails == 1 ? "B" : fails == 2 ? "C" : "D";
		const bool full = cand && tgOk && gOk;
		// the panel's last line: what became of the latest V
		const std::string missL = std::string(q1 ? "" : " displacement") + (q2 ? "" : " 2nd candle") + (q3 ? "" : " wick") + (q4 ? "" : " chop") + (q5 ? "" : " gap in path") + (q6 ? "" : " time") + (q7 ? "" : " extended");
		std::string whyL;
		if (full) whyL = "taken";
		else if (!cand)
			whyL = "checklist " + (isCon ? std::to_string(cnP) + "/2 no" + (conRej ? "" : " LTF gap") + (biasOk ? "" : " bias")
				: std::to_string(rvP) + "/3 no" + (revRej ? "" : " HTF gap") + (swOk ? "" : " sweep") + (pdOk ? "" : " side"));
		else if (!slOk) whyL = "stop too small";
		else if (!tgOk) whyL = "no target";
		else whyL = "grade " + grade + " (" + Trim(missL) + ")";
		g.pLast = tfn + " " + (isL ? "long" : "short") + " " + Clock(false) + " " + whyL;
		const bool upd = full || !g.hasFull;
		if (upd)
		{
			g.hasFull = g.hasFull || full;
			g.pModel = isCon ? "Continuation" : "Reversal";
			g.pStat = full ? (isL ? "Long" : "Short") : "Incomplete";
			g.pGrade = grade;
			g.pBias = e.trd != 0 ? e.trd : bias15;
			g.pNm.clear();
			g.pVal.clear();
			if (isCon)
			{
				g.pNm.push_back("LTF rejection"); g.pVal.push_back(conRej ? 1 : 0);
				g.pNm.push_back("V shape"); g.pVal.push_back(1);
				g.pNm.push_back("Obvious bias"); g.pVal.push_back(biasOk ? 1 : 0);
				g.pNm.push_back("Clear targets"); g.pVal.push_back(tgOk ? 1 : cand ? 0 : 2);
				g.pNm.push_back("HTF sponsored"); g.pVal.push_back(spons ? 1 : 2);
			}
			else
			{
				g.pNm.push_back("HTF rejection"); g.pVal.push_back(revRej ? 1 : 0);
				g.pNm.push_back("Liquidity sweep"); g.pVal.push_back(swOk ? 1 : 0);
				g.pNm.push_back(isL ? "Discount" : "Premium"); g.pVal.push_back(pdOk ? 1 : 0);
				g.pNm.push_back("V shape"); g.pVal.push_back(1);
				g.pNm.push_back("Clear targets"); g.pVal.push_back(tgOk ? 1 : cand ? 0 : 2);
				g.pNm.push_back("SMT"); g.pVal.push_back(smtOk ? (smt ? 1 : 0) : 2);
			}
		}
		if (full || (in.showInc && slOk))
		{
			const bool inc = !full;
			const COLORREF scol = isL ? in.longCol : in.shortCol;
			const std::string sig = tfn + " " + (isCon ? "CONT" : "REV") + (e.ext ? " EXT" : "");
			Sg sg;
			sg.dir = d;
			sg.tm = tm;
			SmAttach(sg);
			if (in.fvgOn)
			{
				sg.hasBx = true;
				sg.bxT0 = e.tL; sg.bxT1 = tm; sg.bxTop = e.gTop; sg.bxBot = e.gBot;
				sg.bxSeq = NextSeq();
			}
			if (inc || (in.entOn && (!in.oneTd || S.tds.empty())))
			{
				g.nid += 1;
				const int cn = pointValue > 0 ? (int)std::floor(in.risk / (risk * pointValue)) : 0;
				Td td;
				td.id = g.nid; td.dir = d; td.sig = sig; td.en = e.entry; td.sl0 = tp.sl; td.sl = tp.sl; td.be = beLv;
				td.tp1 = tg.t1; td.tp2 = tg.t2; td.n = cn; td.fillB = bi; td.slB = tp.b; td.tp1B = tg.b1; td.tp2B = tg.b2;
				td.beB = beB; td.inc = inc;
				TdDraw(td);
				if (!inc) S.tds.push_back(td.id);
				sg.hasTd = true;
				sg.td = td;
			}
			if (!sg.hasTd)
			{
				sg.hasLb = true;
				sg.lbBar = bi; sg.lbY = isL ? L : H; sg.lbTxt = tfn + " V" + (e.ext ? "x" : ""); sg.lbC = scol; sg.lbUp = isL;
				sg.lbSeq = NextSeq();
			}
			const Hz* rz = isCon ? cz : rzR;
			if (in.minimal && rz != nullptr)
			{
				sg.hasZb = true;
				sg.zbT0 = rz->t0; sg.zbT1 = tm; sg.zbTop = rz->top; sg.zbBot = rz->bot; sg.zbTxt = in.hTxt ? rz->nm : "";
				sg.zbSeq = NextSeq();
			}
			S.sgs.push_back(sg);
			while ((int)S.sgs.size() > (in.past ? in.maxSg : 1))
				SgDel(0);
			if (full)
			{
				if (AlertTf(e.tfs))
				{
					if (isCon) { g.aCL = g.aCL || isL; g.aCS = g.aCS || !isL; }
					else { g.aRL = g.aRL || isL; g.aRS = g.aRS || !isL; }
					char tfb[16];
					snprintf(tfb, sizeof(tfb), "%dm", e.tfs / 60);
					alerts.push_back(std::string("VShapeS+ ") + sc.Symbol.GetChars() + " \xC2\xB7 " + tfb + " " + (isCon ? "continuation" : "reversal") + " " + (isL ? "long" : "short") + " \xC2\xB7 entry " + Prc(e.entry) + " \xC2\xB7 free script by @arleaynt");
				}
				if (!isCon)
				{
					if (isL) g.sbL = -1; else g.sbH = -1;
				}
			}
			g.sigBar = bi;
			g.sigDir = d;
		}
	}
};

} // namespace vss_z10

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_T1 = 0, IN_T2, IN_T3, IN_T4, IN_T5,
	IN_A1, IN_A2, IN_A3, IN_A4, IN_A5,
	IN_REV_ON, IN_CON_ON, IN_EXT_ON, IN_DIR, IN_MIN_GRADE,
	IN_RV_LO, IN_RV_HI, IN_CN_LO, IN_CN_HI, IN_BIAS15, IN_BIAS_TF, IN_BLK, IN_BLK_TF,
	IN_SMT_ON, IN_SMT_MODE, IN_PAIR_CHART, IN_REQ_SMT, IN_SMT_LN, IN_SMT_SENS, IN_SMT_LEN, IN_SMT_HTF, IN_SMT_HTF_TF, IN_SMT_COL, IN_SMT_ST,
	IN_D_SESS, IN_D_930, IN_D_DATA, IN_D_EQ, IN_D_LRL, IN_D_KEY, IN_D_WK, IN_D_HTF, IN_HTF_SW, IN_D_LTF, IN_DRAW_SW, IN_D_GAP, IN_D_FVG,
	IN_DATA_T, IN_DATA_MIN, IN_M1_CHART, IN_SW_N, IN_EQ_TICK, IN_EQ_REL, IN_MAX_LV, IN_KEEP_SW,
	IN_ASIA_A, IN_ASIA_B, IN_LON_A, IN_LON_B, IN_AM_A, IN_AM_B, IN_PM_A, IN_PM_B,
	IN_OP_ON, IN_OP_TIMES, IN_OP_LEN, IN_OP_REQ,
	IN_SHOW_HZ, IN_SHOW_LTF, IN_H_MIT, IN_H_MAX, IN_H_TXT, IN_Z_TGT,
	IN_ENT_ON, IN_STOP_MODE, IN_FVG_PTS, IN_FVG_OFF, IN_BUF, IN_MIN_STOP, IN_MIN_R, IN_TIGHTEN, IN_MAX_DIST, IN_BE_MODE, IN_BE_R, IN_ONE_TD, IN_RISK, IN_SIZE_ON,
	IN_WIN_ON, IN_WIN_A, IN_WIN_B, IN_OUTSIDE, IN_OPEN_WAIT,
	IN_MIN, IN_LB, IN_R_TXT, IN_RES_TXT, IN_DEL_SL, IN_DEL_BE, IN_SHOW_INC, IN_FVG_ON, IN_PX_ON, IN_PANEL, IN_PANEL_POS, IN_LBL_SZ, IN_PAST, IN_MAX,
	IN_LONG_COL, IN_SHORT_COL, IN_RISK_COL, IN_BE_COL, IN_FVG_COL, IN_FVG_T, IN_H_COL, IN_H_T, IN_LN_COL, IN_TXT_COL, IN_INC_LONG, IN_INC_SHORT, IN_INC_RISK, IN_INC_BE,
	IN_ALERT_SETUP, IN_ALERT_COND,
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
const int SLOT_BOXTXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_BOXTXT + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");

SCSFExport scsf_VShapeSPlus_z10(SCStudyInterfaceRef sc)
{
	using namespace vss_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxTxt = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "VShapeS+ z1.0";
		sc.StudyDescription = "Port of VShapeS+ (Pine v6) by arleay (@arleaynt). V-shape reversals and continuations off fair value gaps, with draws on liquidity, SMT and trade levels.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		auto yn = [&](int k, const char* nm, int v) { sc.Input[k].Name = nm; sc.Input[k].SetYesNo(v); };
		auto iv = [&](int k, const char* nm, int v, int lo, int hi) { sc.Input[k].Name = nm; sc.Input[k].SetInt(v); sc.Input[k].SetIntLimits(lo, hi); };
		auto fv = [&](int k, const char* nm, double v, double lo, double hi) { sc.Input[k].Name = nm; sc.Input[k].SetFloat(v); sc.Input[k].SetFloatLimits(lo, hi); };
		auto cv = [&](int k, const char* nm, const char* opts, int idx) { sc.Input[k].Name = nm; sc.Input[k].SetCustomInputStrings(opts); sc.Input[k].SetCustomInputIndex(idx); };
		auto col = [&](int k, const char* nm, COLORREF c) { sc.Input[k].Name = nm; sc.Input[k].SetColor(c); };
		const char* STYLES = "Solid;Dashed;Dotted";

		yn(IN_T1, "01 Setup timeframe 1m", 1);
		yn(IN_T2, "01 Setup timeframe 2m", 1);
		yn(IN_T3, "01 Setup timeframe 3m", 1);
		yn(IN_T4, "01 Setup timeframe 4m", 1);
		yn(IN_T5, "01 Setup timeframe 5m", 1);
		yn(IN_A1, "02 Alert timeframe 1m", 1);
		yn(IN_A2, "02 Alert timeframe 2m", 1);
		yn(IN_A3, "02 Alert timeframe 3m", 1);
		yn(IN_A4, "02 Alert timeframe 4m", 1);
		yn(IN_A5, "02 Alert timeframe 5m", 1);
		yn(IN_REV_ON, "01 Reversals", 1);
		yn(IN_CON_ON, "01 Continuations", 1);
		yn(IN_EXT_ON, "01 Extended V-shapes", 1);
		cv(IN_DIR, "01 Bias", "Both;Long;Short", 0);
		cv(IN_MIN_GRADE, "01 Min grade", "A;B;C", 1);

		iv(IN_RV_LO, "03 Reversal gaps from (min)", 15, 1, 10080);
		iv(IN_RV_HI, "03 Reversal gaps to (min)", 240, 1, 10080);
		iv(IN_CN_LO, "03 Continuation gaps from (min)", 2, 1, 10080);
		iv(IN_CN_HI, "03 Continuation gaps to (min)", 15, 1, 10080);
		yn(IN_BIAS15, "03 Bias from higher timeframe", 1);
		iv(IN_BIAS_TF, "03 Bias timeframe (min)", 15, 1, 1440);
		yn(IN_BLK, "03 Opposing gap in the path", 1);
		iv(IN_BLK_TF, "03 Opposing gap timeframe (min)", 15, 1, 10080);

		yn(IN_SMT_ON, "04 SMT", 1);
		cv(IN_SMT_MODE, "04 Pair", "Auto;Manual", 0);
		iv(IN_PAIR_CHART, "04 Pair chart number (0 = none, Sierra only)", 0, 0, 10000);
		yn(IN_REQ_SMT, "04 Require SMT on reversals", 0);
		yn(IN_SMT_LN, "04 SMT on setups", 1);
		cv(IN_SMT_SENS, "04 Sensitivity", "Low;Medium;High;Custom", 1);
		iv(IN_SMT_LEN, "04 Custom swing length", 5, 1, 50);
		yn(IN_SMT_HTF, "04 HTF SMT", 1);
		iv(IN_SMT_HTF_TF, "04 HTF SMT timeframe (min)", 15, 1, 1440);
		col(IN_SMT_COL, "04 Line", RGB(0, 0, 0));
		cv(IN_SMT_ST, "04 Line style", STYLES, 2);

		yn(IN_D_SESS, "05 Session wicks", 1);
		yn(IN_D_930, "05 9:30 wick", 1);
		yn(IN_D_DATA, "05 Data wicks", 1);
		yn(IN_D_EQ, "05 Equal highs / lows", 1);
		yn(IN_D_LRL, "05 Trend line", 1);
		yn(IN_D_KEY, "05 Previous day", 1);
		yn(IN_D_WK, "05 Previous week", 0);
		yn(IN_D_HTF, "05 HTF swing wicks", 1);
		iv(IN_HTF_SW, "05 HTF swing timeframe (min)", 60, 1, 1440);
		yn(IN_D_LTF, "05 LTF swing wicks", 1);
		yn(IN_DRAW_SW, "05 Draw them", 0);
		yn(IN_D_GAP, "05 Opening gaps", 1);
		yn(IN_D_FVG, "05 HTF gaps as targets", 1);
		sc.Input[IN_DATA_T].Name = "05 Data candle times";
		sc.Input[IN_DATA_T].SetString("08:30, 10:00, 14:00");
		fv(IN_DATA_MIN, "05 Data candle min range (1m ATR)", 3.0, 0.5, 1000.0);
		iv(IN_M1_CHART, "05 1m chart number for charts above 1m (0 = none, Sierra only)", 0, 0, 10000);
		iv(IN_SW_N, "05 Swing strength", 3, 1, 10);
		iv(IN_EQ_TICK, "05 Equal tolerance (ticks)", 2, 0, 100000);
		fv(IN_EQ_REL, "05 Relative equal tolerance (ATR)", 0.3, 0.05, 1000.0);
		iv(IN_MAX_LV, "05 Swing and wick levels per side", 4, 1, 10);
		yn(IN_KEEP_SW, "05 Keep swept levels", 0);

		iv(IN_ASIA_A, "06 Asia start (hhmm, New York)", 2000, 0, 2359);
		iv(IN_ASIA_B, "06 Asia end (hhmm)", 0, 0, 2359);
		iv(IN_LON_A, "06 London start (hhmm)", 200, 0, 2359);
		iv(IN_LON_B, "06 London end (hhmm)", 500, 0, 2359);
		iv(IN_AM_A, "06 NY AM start (hhmm)", 930, 0, 2359);
		iv(IN_AM_B, "06 NY AM end (hhmm)", 1100, 0, 2359);
		iv(IN_PM_A, "06 NY PM start (hhmm)", 1330, 0, 2359);
		iv(IN_PM_B, "06 NY PM end (hhmm)", 1600, 0, 2359);

		yn(IN_OP_ON, "07 Key opens", 1);
		sc.Input[IN_OP_TIMES].Name = "07 Times (New York)";
		sc.Input[IN_OP_TIMES].SetString("00:00, 06:00, 08:30, 09:30, 09:45, 10:15");
		iv(IN_OP_LEN, "07 Line length (min)", 180, 10, 100000);
		yn(IN_OP_REQ, "07 Require price beyond an open", 0);

		yn(IN_SHOW_HZ, "08 Show gaps from 15m up", 1);
		yn(IN_SHOW_LTF, "08 Show lower timeframe gaps", 0);
		cv(IN_H_MIT, "08 Mitigation", "Close through;Wick through", 0);
		iv(IN_H_MAX, "08 Max gaps", 8, 1, 12);
		yn(IN_H_TXT, "08 Show text", 1);
		iv(IN_Z_TGT, "08 Gaps as targets from (min)", 15, 1, 10080);

		yn(IN_ENT_ON, "09 Entries", 1);
		cv(IN_STOP_MODE, "09 Stop", "Auto;Leg;iFVG", 0);
		fv(IN_FVG_PTS, "09 iFVG points", 10.0, 0, 1000000);
		fv(IN_FVG_OFF, "09 Beyond the iFVG", 10.0, 0, 1000000);
		iv(IN_BUF, "09 Buffer (ticks)", 2, 0, 100000);
		fv(IN_MIN_STOP, "09 Min stop", 3.0, 0, 1000000);
		fv(IN_MIN_R, "09 Min R to first target", 1.0, 0.25, 1000);
		yn(IN_TIGHTEN, "09 Tighten the stop for the min R", 1);
		fv(IN_MAX_DIST, "09 Max target distance (%)", 0.9, 0.05, 1000);
		cv(IN_BE_MODE, "09 Break even", "Level;R multiple;Off", 0);
		fv(IN_BE_R, "09 BE at (R)", 1.0, 0.25, 1000);
		yn(IN_ONE_TD, "09 One trade at a time", 1);
		fv(IN_RISK, "09 Risk per trade ($)", 600.0, 0, 100000000);
		yn(IN_SIZE_ON, "09 Sizing on entry label", 0);

		yn(IN_WIN_ON, "10 Trade window", 1);
		iv(IN_WIN_A, "10 Trade window start (hhmm, New York)", 930, 0, 2359);
		iv(IN_WIN_B, "10 Trade window end (hhmm)", 1200, 0, 2359);
		yn(IN_OUTSIDE, "10 Outside it with a strong draw", 1);
		iv(IN_OPEN_WAIT, "10 Skip after the 9:30 open (min)", 5, 0, 1440);

		yn(IN_MIN, "11 Minimal", 1);
		cv(IN_LB, "11 Lookback Period", "1 Day;3 Days;1 Week;2 Weeks;Max", 2);
		yn(IN_R_TXT, "11 R text on TP / SL", 1);
		yn(IN_RES_TXT, "11 Result on entry label", 1);
		yn(IN_DEL_SL, "11 Delete stopped setups", 1);
		yn(IN_DEL_BE, "11 Delete break even setups", 0);
		yn(IN_SHOW_INC, "11 Show incomplete setups", 0);
		yn(IN_FVG_ON, "11 iFVG boxes", 1);
		yn(IN_PX_ON, "11 Price text", 0);
		yn(IN_PANEL, "11 Panel", 1);
		cv(IN_PANEL_POS, "11 Panel position", "Top Right;Top Left;Bottom Right;Bottom Left", 2);
		cv(IN_LBL_SZ, "11 Label size", "Tiny;Small;Normal;Large", 1);
		yn(IN_PAST, "11 Show past setups", 1);
		iv(IN_MAX, "11 How many", 3, 1, 30);

		col(IN_LONG_COL, "12 Long", RGB(0x29, 0x62, 0xFF));
		col(IN_SHORT_COL, "12 Short", RGB(0xF2, 0x36, 0x45));
		col(IN_RISK_COL, "12 SL / TP", RGB(0, 0, 0));
		col(IN_BE_COL, "12 BE", RGB(0xFF, 0x98, 0x00));
		col(IN_FVG_COL, "12 iFVG", RGB(0x78, 0x7B, 0x86));
		iv(IN_FVG_T, "12 iFVG transparency (0-100)", 55, 0, 100);
		col(IN_H_COL, "12 Gaps", RGB(0x95, 0x98, 0xA1));
		iv(IN_H_T, "12 Gaps transparency (0-100)", 85, 0, 100);
		col(IN_LN_COL, "12 Levels", RGB(0, 0, 0));
		col(IN_TXT_COL, "12 Text", RGB(0, 0, 0));
		col(IN_INC_LONG, "12 Incomplete long", RGB(0x78, 0x7B, 0x86));
		col(IN_INC_SHORT, "12 Incomplete short", RGB(0x78, 0x7B, 0x86));
		col(IN_INC_RISK, "12 Incomplete SL / TP", RGB(0x95, 0x98, 0xA1));
		col(IN_INC_BE, "12 Incomplete BE", RGB(0xB2, 0xB5, 0xBE));

		yn(IN_ALERT_SETUP, "13 Alert on setups, alert() (Sierra only)", 0);
		yn(IN_ALERT_COND, "13 Alert on alert conditions (Sierra only)", 0);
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
	for (int k = 0; k < 5; ++k)
	{
		in.t[k] = sc.Input[IN_T1 + k].GetYesNo() != 0;
		in.a[k] = sc.Input[IN_A1 + k].GetYesNo() != 0;
	}
	in.revOn = sc.Input[IN_REV_ON].GetYesNo() != 0;
	in.conOn = sc.Input[IN_CON_ON].GetYesNo() != 0;
	in.extOn = sc.Input[IN_EXT_ON].GetYesNo() != 0;
	in.dir = (int)sc.Input[IN_DIR].GetIndex();
	in.minGrade = (int)sc.Input[IN_MIN_GRADE].GetIndex();
	in.rvLo = sc.Input[IN_RV_LO].GetInt();
	in.rvHi = sc.Input[IN_RV_HI].GetInt();
	in.cnLo = sc.Input[IN_CN_LO].GetInt();
	in.cnHi = sc.Input[IN_CN_HI].GetInt();
	in.bias15 = sc.Input[IN_BIAS15].GetYesNo() != 0;
	in.biasTf = sc.Input[IN_BIAS_TF].GetInt();
	in.blk = sc.Input[IN_BLK].GetYesNo() != 0;
	in.blkTf = sc.Input[IN_BLK_TF].GetInt();
	in.smtOnIn = sc.Input[IN_SMT_ON].GetYesNo() != 0;
	in.smtMode = (int)sc.Input[IN_SMT_MODE].GetIndex();
	in.pairChart = sc.Input[IN_PAIR_CHART].GetInt();
	in.reqSmt = sc.Input[IN_REQ_SMT].GetYesNo() != 0;
	in.smtLn = sc.Input[IN_SMT_LN].GetYesNo() != 0;
	in.smtSens = (int)sc.Input[IN_SMT_SENS].GetIndex();
	in.smtLen = sc.Input[IN_SMT_LEN].GetInt();
	in.smtHtf = sc.Input[IN_SMT_HTF].GetYesNo() != 0;
	in.smtHtfTf = sc.Input[IN_SMT_HTF_TF].GetInt();
	in.smtCol = sc.Input[IN_SMT_COL].GetColor();
	in.smtSt = (int)sc.Input[IN_SMT_ST].GetIndex();
	in.dSess = sc.Input[IN_D_SESS].GetYesNo() != 0;
	in.d930 = sc.Input[IN_D_930].GetYesNo() != 0;
	in.dData = sc.Input[IN_D_DATA].GetYesNo() != 0;
	in.dEq = sc.Input[IN_D_EQ].GetYesNo() != 0;
	in.dLrl = sc.Input[IN_D_LRL].GetYesNo() != 0;
	in.dKey = sc.Input[IN_D_KEY].GetYesNo() != 0;
	in.dWk = sc.Input[IN_D_WK].GetYesNo() != 0;
	in.dHtf = sc.Input[IN_D_HTF].GetYesNo() != 0;
	in.htfSw = sc.Input[IN_HTF_SW].GetInt();
	in.dLtf = sc.Input[IN_D_LTF].GetYesNo() != 0;
	in.drawSw = sc.Input[IN_DRAW_SW].GetYesNo() != 0;
	in.dGap = sc.Input[IN_D_GAP].GetYesNo() != 0;
	in.dFvg = sc.Input[IN_D_FVG].GetYesNo() != 0;
	in.dataMin = sc.Input[IN_DATA_MIN].GetFloat();
	in.m1Chart = sc.Input[IN_M1_CHART].GetInt();
	in.swN = sc.Input[IN_SW_N].GetInt();
	in.eqTick = sc.Input[IN_EQ_TICK].GetInt();
	in.eqRel = sc.Input[IN_EQ_REL].GetFloat();
	in.maxLv = sc.Input[IN_MAX_LV].GetInt();
	in.keepSw = sc.Input[IN_KEEP_SW].GetYesNo() != 0;
	auto hhmm = [&](int k) { int v = sc.Input[k].GetInt(); return (v / 100) * 60 + v % 100; };   // Pine f_sA / f_sB
	in.asA = hhmm(IN_ASIA_A); in.asB = hhmm(IN_ASIA_B);
	in.loA = hhmm(IN_LON_A); in.loB = hhmm(IN_LON_B);
	in.amA = hhmm(IN_AM_A); in.amB = hhmm(IN_AM_B);
	in.pmA = hhmm(IN_PM_A); in.pmB = hhmm(IN_PM_B);
	in.opOn = sc.Input[IN_OP_ON].GetYesNo() != 0;
	in.opLen = sc.Input[IN_OP_LEN].GetInt();
	in.opReq = sc.Input[IN_OP_REQ].GetYesNo() != 0;
	in.showHz = sc.Input[IN_SHOW_HZ].GetYesNo() != 0;
	in.showLtf = sc.Input[IN_SHOW_LTF].GetYesNo() != 0;
	in.hMit = (int)sc.Input[IN_H_MIT].GetIndex();
	in.hMax = sc.Input[IN_H_MAX].GetInt();
	in.hTxt = sc.Input[IN_H_TXT].GetYesNo() != 0;
	in.zTgt = sc.Input[IN_Z_TGT].GetInt();
	in.entOn = sc.Input[IN_ENT_ON].GetYesNo() != 0;
	in.stopMode = (int)sc.Input[IN_STOP_MODE].GetIndex();
	in.fvgPts = sc.Input[IN_FVG_PTS].GetFloat();
	in.fvgOff = sc.Input[IN_FVG_OFF].GetFloat();
	in.buf = sc.Input[IN_BUF].GetInt();
	in.minStop = sc.Input[IN_MIN_STOP].GetFloat();
	in.minR = sc.Input[IN_MIN_R].GetFloat();
	in.tighten = sc.Input[IN_TIGHTEN].GetYesNo() != 0;
	in.maxDist = sc.Input[IN_MAX_DIST].GetFloat();
	in.beMode = (int)sc.Input[IN_BE_MODE].GetIndex();
	in.beR = sc.Input[IN_BE_R].GetFloat();
	in.oneTd = sc.Input[IN_ONE_TD].GetYesNo() != 0;
	in.risk = sc.Input[IN_RISK].GetFloat();
	in.sizeOn = sc.Input[IN_SIZE_ON].GetYesNo() != 0;
	in.winOn = sc.Input[IN_WIN_ON].GetYesNo() != 0;
	in.wnA = hhmm(IN_WIN_A); in.wnB = hhmm(IN_WIN_B);
	in.outside = sc.Input[IN_OUTSIDE].GetYesNo() != 0;
	in.openWait = sc.Input[IN_OPEN_WAIT].GetInt();
	in.minimal = sc.Input[IN_MIN].GetYesNo() != 0;
	in.lb = (int)sc.Input[IN_LB].GetIndex();
	in.rTxt = sc.Input[IN_R_TXT].GetYesNo() != 0;
	in.resTxt = sc.Input[IN_RES_TXT].GetYesNo() != 0;
	in.delSl = sc.Input[IN_DEL_SL].GetYesNo() != 0;
	in.delBe = sc.Input[IN_DEL_BE].GetYesNo() != 0;
	in.showInc = sc.Input[IN_SHOW_INC].GetYesNo() != 0;
	in.fvgOn = sc.Input[IN_FVG_ON].GetYesNo() != 0;
	in.pxOn = sc.Input[IN_PX_ON].GetYesNo() != 0;
	in.panel = sc.Input[IN_PANEL].GetYesNo() != 0;
	in.panelPos = (int)sc.Input[IN_PANEL_POS].GetIndex();
	static const int FONT_SIZES[] = { 7, 9, 11, 14 };
	in.lblSz = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_LBL_SZ].GetIndex()))];
	in.past = sc.Input[IN_PAST].GetYesNo() != 0;
	in.maxSg = sc.Input[IN_MAX].GetInt();
	in.longCol = sc.Input[IN_LONG_COL].GetColor();
	in.shortCol = sc.Input[IN_SHORT_COL].GetColor();
	in.riskCol = sc.Input[IN_RISK_COL].GetColor();
	in.beCol = sc.Input[IN_BE_COL].GetColor();
	in.fvgCol = sc.Input[IN_FVG_COL].GetColor();
	in.fvgT = sc.Input[IN_FVG_T].GetInt();
	in.hCol = sc.Input[IN_H_COL].GetColor();
	in.hT = sc.Input[IN_H_T].GetInt();
	in.lnCol = sc.Input[IN_LN_COL].GetColor();
	in.txtCol = sc.Input[IN_TXT_COL].GetColor();
	in.incLong = sc.Input[IN_INC_LONG].GetColor();
	in.incShort = sc.Input[IN_INC_SHORT].GetColor();
	in.incRisk = sc.Input[IN_INC_RISK].GetColor();
	in.incBe = sc.Input[IN_INC_BE].GetColor();
	in.alertSetup = sc.Input[IN_ALERT_SETUP].GetYesNo() != 0;
	in.alertCond = sc.Input[IN_ALERT_COND].GetYesNo() != 0;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	const int cs = sc.SecondsPerBar > 0 ? sc.SecondsPerBar : 60;

	// ---- per-call constants (Pine globals) ----
	Engine E(sc, S, in);
	E.cs = cs;
	auto fBars = [&](int mins) { return (std::max)(1, (int)std::ceil(mins * 60.0 / cs)); };
	E.nRejB = fBars(20);
	E.nSwB = fBars(30);
	E.nLegB = fBars(120);
	E.nOpB = fBars(in.opLen);
	E.smLen = in.smtSens == 0 ? 15 : in.smtSens == 2 ? 3 : in.smtSens == 3 ? in.smtLen : 8;
	E.smWin = (std::min)(1, E.smLen);
	E.smHSec = in.smtHtfTf * 60;
	const std::string root = RootOf(sc.Symbol.GetChars());
	const bool pairWanted = in.smtMode == 1 || !root.empty();   // Pine pairSym != ""
	const bool pairChartOk = in.pairChart > 0 && in.pairChart != sc.ChartNumber;
	E.smHas = pairWanted && pairChartOk;
	E.smtOk = in.smtOnIn && E.smHas;
	E.smHtfOn = in.smtHtf && E.smHas && E.smHSec > cs;
	E.smBack = (std::min)((int)((3 + 2) * (int64_t)E.smHSec / cs), 480);
	E.smWinMs = (int64_t)(30 * 60 + 900) * 1000;
	static const int64_t LB_MS[] = { 86400000LL, 3 * 86400000LL, 7 * 86400000LL, 14 * 86400000LL };
	E.lbMs = in.lb >= 0 && in.lb <= 3 ? LB_MS[in.lb] : NA_T;
	E.pointValue = sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 0.0;
	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;
	E.lastBarTime = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));

	// pair chart (SMT)
	SCGraphData pairData;
	SCDateTimeArray pairDT;
	int pairSize = 0;
	if (E.smHas)
	{
		sc.GetChartBaseData(in.pairChart, pairData);
		sc.GetChartDateTimeArray(in.pairChart, pairDT);
		pairSize = pairDT.GetArraySize();
		if (pairData[SC_HIGH].GetArraySize() < pairSize || pairData[SC_LOW].GetArraySize() < pairSize)
			pairSize = 0;
	}
	// 1 minute chart for charts of 1-15 minutes
	SCGraphData m1Data;
	SCDateTimeArray m1DT;
	if (cs > 60 && cs <= 900 && in.m1Chart > 0 && in.m1Chart != sc.ChartNumber)
	{
		sc.GetChartBaseData(in.m1Chart, m1Data);
		sc.GetChartDateTimeArray(in.m1Chart, m1DT);
		int n = m1DT.GetArraySize();
		if (m1Data[SC_HIGH].GetArraySize() >= n && m1Data[SC_LOW].GetArraySize() >= n && m1Data[SC_LAST].GetArraySize() >= n)
		{
			E.m1Data = &m1Data;
			E.m1DT = &m1DT;
			E.m1Size = n;
		}
	}

	if (sc.UpdateStartIndex == 0)
	{
		S = State();
		for (int k = 0; k < A_COUNT; ++k)
			S.aggs[k].Init(k < A_BIAS ? A_MINS[k] : k == A_BIAS ? in.biasTf : k == A_HSW ? in.htfSw : in.smtHtfTf);
		S.koM = ParseT(sc.Input[IN_OP_TIMES].GetString());
		S.dtM = ParseT(sc.Input[IN_DATA_T].GetString());
		S.koPx.assign(S.koM.size(), NA_D);
		S.ko.assign(S.koM.size(), KeyOpen());
		S.smCh.tag = SmTag(cs); S.smCh.rank = 0; S.smCh.maxGapMs = (int64_t)60 * cs * 1000;
		S.smHt.tag = SmTag(E.smHSec); S.smHt.rank = 1; S.smHt.maxGapMs = (int64_t)20 * E.smHSec * 1000;
	}

	// 1m chart ATR(14), committed for closed 1m bars
	if (E.m1Size > 1)
	{
		for (int j = (int)S.m1Atr.size(); j <= E.m1Size - 2; ++j)
		{
			const double h = m1Data[SC_HIGH][j], l = m1Data[SC_LOW][j], c = m1Data[SC_LAST][j];
			const double tr = naD(S.m1PrevClose) ? h - l : (std::max)(h - l, (std::max)(std::fabs(h - S.m1PrevClose), std::fabs(l - S.m1PrevClose)));
			S.m1PrevClose = c;
			if (naD(S.m1AtrV))
			{
				S.m1TrSum += tr;
				S.m1TrCount += 1;
				if (S.m1TrCount == 14) S.m1AtrV = S.m1TrSum / 14.0;
			}
			else
				S.m1AtrV = (S.m1AtrV * 13.0 + tr) / 14.0;
			S.m1Atr.push_back(S.m1AtrV);
		}
	}

	if ((int)S.timeMs.size() < sc.ArraySize)
	{
		S.timeMs.resize(sc.ArraySize, 0);
		S.oH.resize(sc.ArraySize, NA_D);
		S.oL.resize(sc.ArraySize, NA_D);
	}

	auto inS = [](int m, int a, int b) { return b > a ? m >= a && m < b : a != b && (m >= a || m < b); };
	auto pivot = [&](int c, int n, bool hi) -> bool {
		if (c - n < 0) return false;
		const double v = hi ? sc.High[c] : sc.Low[c];
		for (int j = c - n; j <= c + n; ++j)
		{
			if (j == c) continue;
			const double w = hi ? sc.High[j] : sc.Low[j];
			if (hi ? !(w < v) : !(w > v)) return false;
		}
		return true;
	};

	// ---- closed-bar processing (Pine: barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	bool processedAny = false;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		processedAny = true;
		Gs& g = S.gs;
		E.i = i;
		E.ltBuilt = false;
		E.alerts.clear();
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		E.O = O; E.H = H; E.L = L; E.C = C;
		const SCDateTime dt = sc.BaseDateTimeIn[i];
		const int64_t tm = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));
		E.tm = tm;
		S.timeMs[i] = tm;
		E.ny = sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_NEW_YORK);
		const int minDay = E.ny.GetHour() * 60 + E.ny.GetMinute();
		const int dom = E.ny.GetDay();
		E.minDay = minDay;
		const int64_t barEnd = tm + (int64_t)cs * 1000;   // Pine time_close

		// pair values on this bar (Pine oH / oL, and the pair for the HTF SMT)
		double pairH = NA_D, pairL = NA_D;
		if (pairSize > 0)
		{
			int pi = sc.GetContainingIndexForDateTimeIndex(in.pairChart, i);
			if (pi >= 0 && pi < pairSize && !(dt < pairDT[pi]))
			{
				pairH = pairData[SC_HIGH][pi];
				pairL = pairData[SC_LOW][pi];
			}
		}
		S.oH[i] = E.smtOk ? pairH : H;
		S.oL[i] = E.smtOk ? pairL : L;
		const double hPairH = E.smHas ? pairH : H;
		const double hPairL = E.smHas ? pairL : L;

		// chart ATR(14)
		S.prevAtr = S.atr;
		{
			const double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
			if (naD(S.atr))
			{
				S.trSum += tr;
				S.trCount += 1;
				if (S.trCount == 14) S.atr = S.trSum / 14.0;
			}
			else
				S.atr = (S.atr * 13.0 + tr) / 14.0;
		}
		E.atr = S.atr;

		// previous day / week from chart bars, and the trading day anchor for HTF bars
		const int day = sc.GetTradingDayDate(dt);
		const int week = day - ((SCDateTime((double)day).GetDayOfWeek() + 6) % 7);
		if (day != S.curDay)
		{
			if (S.curDay != INT_MIN) { S.pdh = S.dH; S.pdl = S.dL; }
			S.curDay = day; S.dH = H; S.dL = L;
			S.dayAnchorMs = tm;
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

		// higher timeframe bars
		for (int k = 0; k < A_COUNT; ++k)
		{
			Agg& A = S.aggs[k];
			const int64_t tfMs = (int64_t)A.mins * MS;
			if (A.mins >= 1440)
				A.Feed((int64_t)day, S.dayAnchorMs, INT64_MAX, O, H, L, C, hPairH, hPairL, barEnd);
			else
			{
				const int64_t idx = (tm - S.dayAnchorMs) / tfMs;
				const int64_t t0 = S.dayAnchorMs + idx * tfMs;
				A.Feed((int64_t)day * 1000000 + idx, t0, t0 + tfMs, O, H, L, C, hPairH, hPairL, barEnd);
			}
		}
		{
			const HBar* pb = S.aggs[A_BIAS].Prev(0);
			E.bias15 = pb ? pb->trend : 0;
		}

		// chart series
		const bool isPh = pivot(i - in.swN, in.swN, true);
		const bool isPl = pivot(i - in.swN, in.swN, false);
		E.legHi = NA_D; E.legLo = NA_D;
		if (i + 1 >= E.nLegB)
		{
			double hh = sc.High[i], ll = sc.Low[i];
			for (int k = i - E.nLegB + 1; k <= i; ++k)
			{
				if (sc.High[k] > hh) hh = sc.High[k];
				if (sc.Low[k] < ll) ll = sc.Low[k];
			}
			E.legHi = hh; E.legLo = ll;
		}
		const bool inAs = inS(minDay, in.asA, in.asB);
		const bool inLo = inS(minDay, in.loA, in.loB);
		const bool inAm = inS(minDay, in.amA, in.amB);
		const bool inPm = inS(minDay, in.pmA, in.pmB);
		E.inWin = inS(minDay, in.wnA, in.wnB);
		const bool inView = E.InLookback(tm);

		// ---- SMT lines (runs on every bar, before the main block) ----
		bool smBear = false, smBull = false, smHBear = false, smHBull = false;
		if (in.smtLn && E.smHas)
		{
			const int c = i - E.smLen;
			if (c >= 0)
			{
				const int64_t smT = S.timeMs[c];
				if (pivot(c, E.smLen, true))
					smBear = E.SmNew(S.smCh, -1, sc.High[c], E.SmPx(true), smT);
				if (pivot(c, E.smLen, false))
					smBull = E.SmNew(S.smCh, 1, sc.Low[c], E.SmPx(false), smT);
			}
			const Agg& AS = S.aggs[A_SMH];
			const bool smHNew = E.smHtfOn && AS.newBucket;
			const HBar* p = AS.Prev(0);
			if (smHNew && p != nullptr && !naD(p->p3H))
				smHBear = E.SmNew(S.smHt, -1, p->p3H, p->pairPH, E.SmWick(true, p->p3H, p->p3T));
			if (smHNew && p != nullptr && !naD(p->p3L))
				smHBull = E.SmNew(S.smHt, 1, p->p3L, p->pairPL, E.SmWick(false, p->p3L, p->p3T));
		}
		E.inOpenWait = in.openWait > 0 && minDay >= 570 && minDay < 570 + in.openWait;
		const int64_t tPrev = i > 0 ? S.timeMs[i - 1] : NA_T;
		const bool brkNow = i > 0 && tm - tPrev >= 45 * MS && tm - tPrev > 3 * (int64_t)cs * 1000;
		const bool dayCh = i > 0 && dom != S.prevDom;
		if (brkNow || naD(S.dayHi)) { S.dayHi = H; S.dayLo = L; }
		else { if (H > S.dayHi) S.dayHi = H; if (L < S.dayLo) S.dayLo = L; }

		// lookahead_on [1] series of the higher timeframes, read on every bar
		const HBar* hsP = S.aggs[A_HSW].Prev(0);
		const int64_t hsT = hsP ? hsP->p2T : NA_T;
		static const int FVG_AGG[7] = { A_2, A_3, A_5, A_15, A_30, A_60, A_240 };
		int64_t zK[7];
		for (int k = 0; k < 7; ++k)
		{
			const HBar* p0 = S.aggs[FVG_AGG[k]].Prev(0);
			zK[k] = p0 ? p0->t : NA_T;
		}

		if (inView)
		{
			g.aRL = g.aRS = g.aCL = g.aCS = g.aSwH = g.aSwL = g.aTw = g.aTb = g.aTl = false;

			if (isPh)
			{
				S.swH.push_back(Sw{ sc.High[i - in.swN], i - in.swN });
				if ((int)S.swH.size() > SW_CAP) S.swH.pop_front();
				if (in.dLtf)
					E.AddLv(0, true, false, sc.High[i - in.swN], i - in.swN, i - in.swN, 0.0, "swing", false);
				E.Lr(true);
			}
			if (isPl)
			{
				S.swL.push_back(Sw{ sc.Low[i - in.swN], i - in.swN });
				if ((int)S.swL.size() > SW_CAP) S.swL.pop_front();
				if (in.dLtf)
					E.AddLv(0, false, false, sc.Low[i - in.swN], i - in.swN, i - in.swN, 0.0, "swing", false);
				E.Lr(false);
			}

			// Pine `x != x[1]`; a missing previous value counts as a change (see header)
			auto changed = [](double v, double p) { return !naD(v) && (naD(p) || v != p); };
			if (in.dKey)
			{
				if (changed(S.pdh, S.prevPdh)) E.SetKey(2, "PDH", true, S.pdh);
				if (changed(S.pdl, S.prevPdl)) E.SetKey(2, "PDL", false, S.pdl);
			}
			if (in.dWk)
			{
				if (changed(S.pwh, S.prevPwh)) E.SetKey(2, "PWH", true, S.pwh);
				if (changed(S.pwl, S.prevPwl)) E.SetKey(2, "PWL", false, S.pwl);
			}

			if (in.dHtf && !naT(hsT) && hsT != S.prevHsT)
			{
				const int hb = (std::max)(0, i - (int)((tm - hsT) / ((int64_t)cs * 1000)));
				const std::string hn = TfName(in.htfSw * 60);
				if (!naD(hsP->p2H)) E.AddLv(5, true, false, hsP->p2H, hb, hb, 0.0, hn + " H", false);
				if (!naD(hsP->p2L)) E.AddLv(5, false, false, hsP->p2L, hb, hb, 0.0, hn + " L", false);
			}

			if (in.dSess)
			{
				const bool cur4[4] = { inAs, inLo, inAm, inPm };
				for (int s = 0; s < 4; ++s)
				{
					const bool cur = cur4[s];
					const bool was = S.sessWas[s];
					if (cur && !was) E.SessStart(s);
					else if (cur) E.SessUpd(s);
					else if (was) E.SessEnd(s);
					S.sessWas[s] = cur;
				}
			}

			if (in.d930 && (cs > 60 || minDay == 570))
			{
				double h930, l930;
				E.CapMin(570, h930, l930);
				if (!naD(h930))
				{
					E.SetKey(4, "9:30 H", true, h930);
					E.SetKey(4, "9:30 L", false, l930);
				}
			}
			if (in.dData && !S.dtM.empty() && (cs > 60 || std::find(S.dtM.begin(), S.dtM.end(), minDay) != S.dtM.end()))
			{
				const double a1m = E.A1m();
				for (int m : S.dtM)
				{
					double dh, dl;
					E.CapMin(m, dh, dl);
					if (!naD(dh) && !naD(a1m) && dh - dl >= in.dataMin * a1m)
					{
						E.SetKey(4, Hm(m) + " H", true, dh);
						E.SetKey(4, Hm(m) + " L", false, dl);
					}
				}
			}

			if (in.opOn && !S.koM.empty())
			{
				if (dayCh)
					for (double& v : S.koPx) v = NA_D;
				for (size_t k = 0; k < S.koM.size(); ++k)
				{
					const int m = S.koM[k];
					if (minDay >= m && (i == 0 || S.prevMinDay < m || dayCh) && naD(S.koPx[k]))
					{
						S.koPx[k] = O;
						S.ko[k] = KeyOpen();
						if (!in.minimal)
						{
							KeyOpen& q = S.ko[k];
							q.has = true; q.bar = i; q.px = O; q.m = m;
							q.lnSeq = E.NextSeq();
							q.lbSeq = E.NextSeq();
						}
					}
				}
			}

			if (in.dGap && brkNow)
			{
				const double gH = (std::max)(O, sc.Close[i - 1]);
				const double gL = (std::min)(O, sc.Close[i - 1]);
				if (gH - gL >= 0.3 * E.atr)
					E.ZMk(0, 0, gH, gL, tm, tm - tPrev > 36 * 3600000LL ? "NWOG" : "NDOG");
			}

			static const int FVG_TFS[7] = { 120, 180, 300, 900, 1800, 3600, 14400 };
			for (int k = 0; k < 7; ++k)
			{
				if (zK[k] != S.prevZK[k] && !naT(zK[k]))
				{
					const Agg& A = S.aggs[FVG_AGG[k]];
					E.Zin(FVG_TFS[k], A.Prev(0), A.Prev(2));
				}
			}

			bool swHiNow = false, swLoNow = false, stHi = false, stLo = false, smHi = false, smLo = false;
			std::string nmHi, nmLo;
			for (int k = (int)S.lvs.size() - 1; k >= 0; --k)
			{
				Lv& v = S.lvs[k];
				if (v.forming || v.b2 >= i) continue;
				const double lvp = v.sl == 0.0 ? v.p2 : E.At(v, i);
				const bool sw = v.hi ? H > lvp : L < lvp;
				if (!sw) continue;
				if (v.kind != 0)   // Pine iSwpInt = false
				{
					bool sm = false;
					if (E.smtOk && v.kind <= 1 && i - v.b2 < 380)
					{
						const double rp = E.ORef(v.hi, v.b2);
						const double onow = v.hi ? S.oH[i] : S.oL[i];
						sm = !naD(rp) && !naD(onow) && (v.hi ? onow <= rp : onow >= rp);
					}
					if (v.hi)
					{
						if (!swHiNow || (v.strong && !stHi)) { nmHi = v.nm; stHi = v.strong; }
						swHiNow = true;
						smHi = smHi || sm;
					}
					else
					{
						if (!swLoNow || (v.strong && !stLo)) { nmLo = v.nm; stLo = v.strong; }
						swLoNow = true;
						smLo = smLo || sm;
					}
				}
				if (in.keepSw && v.drawn)
				{
					Frozen f;
					f.lnSeq = v.lnSeq; f.lbSeq = v.lbSeq;
					f.x1 = v.b1; f.y1 = v.p2 - v.sl * (v.b2 - v.b1);
					f.x2 = i; f.y2 = lvp;
					f.lx = v.kind == 1 ? v.b2 : v.b1;
					f.ly = v.kind == 1 ? v.p2 : f.y1;
					f.txt = v.lbText; f.hi = v.hi;
					S.frozen.push_back(f);
					while (S.frozen.size() > (size_t)MAX_LINES) S.frozen.pop_front();
				}
				S.lvs.erase(S.lvs.begin() + k);
			}
			if (swHiNow)
			{
				g.aSwH = true;
				if (g.sbH == -1 || i - g.sbH > E.nSwB || stHi || !g.ssH)
				{
					g.sbH = i; g.snH = nmHi; g.ssH = stHi; g.smtH = smHi;
				}
				g.lastSw = "buyside \xC2\xB7 " + nmHi;
			}
			if (swLoNow)
			{
				g.aSwL = true;
				if (g.sbL == -1 || i - g.sbL > E.nSwB || stLo || !g.ssL)
				{
					g.sbL = i; g.snL = nmLo; g.ssL = stLo; g.smtL = smLo;
				}
				g.lastSw = "sellside \xC2\xB7 " + nmLo;
			}

			E.ZUpd();

			for (int k = (int)S.tds.size() - 1; k >= 0; --k)
			{
				const int id = S.tds[k];
				Td* t = E.FindTd(id);
				if (t == nullptr) { S.tds.erase(S.tds.begin() + k); continue; }
				if (i > t->fillB)
				{
					E.TdStep(*t);
					if (t->st == 1)
					{
						const std::string res = t->res;
						S.tds.erase(S.tds.begin() + k);
						if ((in.delSl && res == "SL") || (in.delBe && res == "BE"))
							E.DropSg(id);
					}
				}
			}

			// V-shapes on 5m, 4m, 3m, 2m, 1m (Pine nv5 .. nv1)
			for (int k = 4; k >= 0; --k)
			{
				const int tfs = (k + 1) * 60;
				const bool ok = in.t[k] && tfs >= cs;
				const Agg& A = S.aggs[A_1 + k];
				if (!ok || !A.closedExact) continue;
				Vev e;
				if (E.Vs(A, tfs, e) && e.tF == barEnd)
					E.Ev(e);
			}
		}

		// ---- alerts: only for bars closing while the chart is live ----
		if (!sc.IsFullRecalculation && i == lastClosed)
		{
			if (in.alertSetup)
				for (const std::string& msg : E.alerts)
					sc.SetAlert(1, i, SCString(msg.c_str()));
			if (in.alertCond)
			{
				const bool conf[13] = { inView && g.aRL, inView && g.aRS, inView && g.aCL, inView && g.aCS, inView && g.aSwL, inView && g.aSwH,
					inView && g.aTw, inView && g.aTb, inView && g.aTl, smBear, smBull, smHBear, smHBull };
				static const char* MSG[13] = {
					"VShapeS+ reversal long", "VShapeS+ reversal short", "VShapeS+ continuation long", "VShapeS+ continuation short",
					"VShapeS+ sellside draw on liquidity swept", "VShapeS+ buyside draw on liquidity swept",
					"VShapeS+ trade reached a target", "VShapeS+ trade closed at break even", "VShapeS+ trade stopped out",
					"VShapeS+ bearish SMT vs the pair", "VShapeS+ bullish SMT vs the pair", "VShapeS+ bearish HTF SMT vs the pair", "VShapeS+ bullish HTF SMT vs the pair" };
				for (int k = 0; k < 13; ++k)
					if (conf[k]) sc.SetAlert(2 + k, i, SCString(MSG[k]));
			}
		}

		// values Pine reads as x[1] on the next bar
		S.prevMinDay = minDay;
		S.prevDom = dom;
		S.prevClose = C;
		S.prevPdh = S.pdh; S.prevPdl = S.pdl; S.prevPwh = S.pwh; S.prevPwl = S.pwl;
		S.prevHsT = hsT;
		for (int k = 0; k < 7; ++k) S.prevZK[k] = zK[k];
	}

	// ---- HideStudy: calculation above keeps running, drawings removed once ----
	const int lineBase = 75000000 + 39 * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
		{
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		}
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedLabels = r_UsedBoxes = r_UsedBoxTxt = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;

	// the drawings change only when a bar closes
	if (!processedAny && !fullSweep)
		return;

	// ---- collect drawings (Pine objects) ----
	auto xIdx = [&](int idx) -> SCDateTime {
		if (idx <= last)
			return sc.BaseDateTimeIn[(std::max)(0, idx)];
		return SCDateTime(sc.BaseDateTimeIn[last].GetAsDouble() + (double)(idx - last) * cs / 86400.0);
	};
	auto xMs = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	const int smtStyle = in.smtSt == 0 ? LINESTYLE_SOLID : in.smtSt == 1 ? LINESTYLE_DASH : LINESTYLE_DOT;
	const int A_DOWN = DT_CENTER | DT_BOTTOM;   // Pine label_down: text above the point
	const int A_UP = DT_CENTER | DT_TOP;        // Pine label_up: text below the point
	const int A_LEFT = DT_LEFT | DT_VCENTER;    // Pine label_left

	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;

	for (const Lv& v : S.lvs)
	{
		if (!v.drawn) continue;
		const double p1 = v.p2 - v.sl * (v.b2 - v.b1);
		lines.push_back(DLine{ v.lnSeq, xIdx(v.b1), xIdx(v.b2 + 1), p1, E.At(v, v.b2 + 1), in.lnCol, LINESTYLE_DOT, 1, true });
		const int lx = v.kind == 1 ? v.b2 : v.b1;
		const double ly = v.kind == 1 ? v.p2 : p1;
		labels.push_back(DLabel{ v.lbSeq, xIdx(lx), ly, v.lbText, in.txtCol, 7, v.hi ? A_DOWN : A_UP });
	}
	for (const Frozen& f : S.frozen)
	{
		lines.push_back(DLine{ f.lnSeq, xIdx(f.x1), xIdx(f.x2), f.y1, f.y2, in.lnCol, LINESTYLE_DOT, 1, false });
		labels.push_back(DLabel{ f.lbSeq, xIdx(f.lx), f.ly, f.txt, in.txtCol, 7, f.hi ? A_DOWN : A_UP });
	}
	for (const Hz& z : S.hzs)
	{
		if (!z.hasBox) continue;
		boxes.push_back(DBox{ z.bxSeq, xMs(z.t0), xMs(z.tBox), z.top, z.bot, in.hCol, in.hT, true, in.hTxt ? z.nm : std::string(""), in.txtCol });
	}
	for (const KeyOpen& q : S.ko)
	{
		if (!q.has) continue;
		lines.push_back(DLine{ q.lnSeq, xIdx(q.bar), xIdx(q.bar + E.nOpB), q.px, q.px, in.lnCol, LINESTYLE_DASH, 1, false });
		labels.push_back(DLabel{ q.lbSeq, xIdx(q.bar + E.nOpB), q.px, q.m == 0 ? std::string("TDO") : Hm(q.m) + " O", in.txtCol, 7, A_LEFT });
	}
	for (const Sg& s : S.sgs)
	{
		for (const SmDraw& d : s.sm)
		{
			lines.push_back(DLine{ d.lnSeq, xMs(d.at), xMs(d.bt), d.ap, d.bp, in.smtCol, smtStyle, 1, false });
			labels.push_back(DLabel{ d.lbSeq, xMs(d.bt), d.bp, "SMT [" + d.tag + "]", in.smtCol, in.lblSz, d.dir == -1 ? A_DOWN : A_UP });
		}
		if (s.hasBx)
			boxes.push_back(DBox{ s.bxSeq, xMs(s.bxT0), xMs(s.bxT1), s.bxTop, s.bxBot, in.fvgCol, in.fvgT, false, "", in.txtCol });
		if (s.hasTd)
		{
			const Td& t = s.td;
			const int xz = t.fillB + 20;
			const int xe = t.ended ? (std::min)(t.endB, xz) : xz;
			for (const TdLine& l : t.lns)
				lines.push_back(DLine{ l.seq, xIdx(l.x1), xIdx(xe), l.y, l.y, l.c, l.st, l.w, false });
			for (const TdLabel& l : t.lbs)
				labels.push_back(DLabel{ l.seq, xIdx(xe), l.y, l.txt, l.c, in.lblSz, A_LEFT });
		}
		if (s.hasLb)
			labels.push_back(DLabel{ s.lbSeq, xIdx(s.lbBar), s.lbY, s.lbTxt, s.lbC, 7, s.lbUp ? A_UP : A_DOWN });
		if (s.hasZb)
			boxes.push_back(DBox{ s.zbSeq, xMs(s.zbT0), xMs(s.zbT1), s.zbTop, s.zbBot, in.hCol, in.hT, false, s.zbTxt, in.txtCol });
	}

	// Pine garbage collection: keep the newest objects of each kind
	auto bySeq = [](const auto& a, const auto& b) { return a.seq < b.seq; };
	std::sort(lines.begin(), lines.end(), bySeq);
	std::sort(labels.begin(), labels.end(), bySeq);
	std::sort(boxes.begin(), boxes.end(), bySeq);

	// ---- emit drawings ----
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
		t.LineStyle = (SubgraphLineStyles)(l.st);
		t.ExtendRight = l.ext ? 1 : 0;   // Pine extend.right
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
		t.BeginDateTime = g.x;
		t.BeginValue = g.y;
		t.Text = g.txt.c_str();
		t.Color = g.c;
		t.FontSize = g.size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = g.align;
		sc.UseTool(t);
		++usedLabels;
	}

	const int boxFirst = (std::max)(0, (int)boxes.size() - MAX_BOXES);
	int usedBoxes = 0, usedBoxTxt = 0;
	for (int k = boxFirst; k < (int)boxes.size(); ++k)
	{
		const DBox& b = boxes[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = b.ext ? DRAWING_RECTANGLE_EXT_HIGHLIGHT : DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = b.x1;
		t.EndDateTime = b.x2;
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.fill;          // Pine border colour is transparent: no visible border
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
		if (!b.txt.empty())
		{
			// Pine box text (right aligned, tiny); an extended box shows it at the last bar
			s_UseTool x;
			x.Clear();
			x.ChartNumber = sc.ChartNumber;
			x.DrawingType = DRAWING_TEXT;
			x.LineNumber = lineBase + SLOT_BOXTXT + usedBoxTxt;
			x.AddMethod = UTAM_ADD_OR_ADJUST;
			x.AddAsUserDrawnDrawing = 0;
			x.Region = sc.GraphRegion;
			x.BeginDateTime = b.ext ? sc.BaseDateTimeIn[last] : b.x2;
			x.BeginValue = (b.top + b.bot) / 2;
			x.Text = b.txt.c_str();
			x.Color = b.txtC;
			x.FontSize = 7;
			x.FontFace = "Consolas";
			x.TransparentLabelBackground = 1;
			x.TextAlignment = DT_RIGHT | DT_VCENTER;
			sc.UseTool(x);
			++usedBoxTxt;
		}
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (in.panel)
	{
		const Gs& g = S.gs;
		std::vector<std::pair<std::string, std::string>> rows;
		rows.push_back({ g.pModel, g.pStat });
		rows.push_back({ "Setup Grade", g.pGrade });
		for (int r = 0; r < 6 && r < (int)g.pNm.size(); ++r)
		{
			const int rv = g.pVal[r];
			rows.push_back({ g.pNm[r], rv == 1 ? "\xE2\x9C\x94" : rv == 0 ? "\xE2\x9C\x96" : "\xE2\x80\x93" });
		}
		int wk = 0, wv = 0;
		for (const auto& rw : rows) { wk = (std::max)(wk, Width(rw.first)); wv = (std::max)(wv, Width(rw.second)); }
		std::string txt;
		for (const auto& rw : rows)
		{
			std::string line = rw.first;
			for (int k = Width(rw.first); k < wk + 2; ++k) line += ' ';
			for (int k = Width(rw.second); k < wv; ++k) line += ' ';
			txt += line + rw.second + "\n";
		}
		txt += (g.pLast.empty() ? std::string("no V yet") : "last V  " + g.pLast) + "\n";
		txt += "free \xC2\xB7 @arleaynt on X";

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = in.panelPos == 0 || in.panelPos == 2;
		const bool top = in.panelPos == 0 || in.panelPos == 1;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = in.txtCol;
		t.FontSize = 7;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedPanel = 1;
	}

	// ---- incremental deletion of slots no longer used ----
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_LINES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_LABELS);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_BOXTXT, usedBoxTxt, r_UsedBoxTxt, MAX_BOXES);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedBoxTxt = usedBoxTxt;
	r_UsedPanel = usedPanel;
}
