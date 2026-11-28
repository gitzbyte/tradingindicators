#include "sierrachart.h"
SCDLLName("ORB Ultimate+ z1.1")

/*
  ORB Ultimate+  -  Sierra Chart ACSIL port, version z1.1

  Original: "ORB Ultimate+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/orb-ultimate/orb-ultimate.pine in this repository.
  License:  No license notice in the original; credit to arleay (@arleaynt).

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
    - The Pine script runs on every bar, also on the forming one, and only the
      opening-range close and the CW / fakeout block wait for a closed bar. The
      port processes closed bars once each into a persistent state, then on every
      update copies that state, runs the forming bar on the copy (closed-bar-only
      parts skipped) and draws from the copy, so the forming bar never commits.
    - Every Pine drawing is a record in the state (levels, kept levels, SMT lines,
      rejection blocks, opening ranges, fakeouts, CW entries) with its creation
      order. The drawing pass keeps the newest 500 lines / labels / boxes, like
      Pine's drawing garbage collection. Objects Pine extends at the last bar are
      drawn to the last bar's right edge (time + 3 bars).
    - All request.security series (HTF bias, HTF liquidity pivots, HTF rejection
      blocks, HTF FVGs, PDH / PDL, PWH / PWL) are rebuilt from the chart's bars.

  Differences from the Pine version
    - HTF candles: intraday ones are aligned to the start of Sierra's trading day
      (chart session times), D / W / M use Sierra's trading-day date; the HTF
      candle time is the time of its first chart bar. The first HTF candles on the
      chart have no history. A HTF below the chart timeframe acts as the chart one.
    - SMT: Sierra cannot request another symbol from a study. Open the correlated
      symbol (Pine's automatic pair, e.g. ES for NQ) in another chart with the same
      bar period and time zone and set "Comparison chart number" (0 = SMT off).
      Bars are matched by exact start time (Pine gaps_on). The pair name in labels
      is an input (Pine derived it from the symbol).
    - DATA H / L (Pine request.security_lower_tf, 1 minute): exact on a 1-minute
      chart; on slower charts set "DATA 1-minute chart number" to a 1-minute chart
      of the same symbol, otherwise the chart bar that holds 08:30 New York is used.
    - Timeframe inputs are lists; sessions are text inputs "HHMM-HHMM" in New York
      time, parsed like Pine (two time inputs per session would pass Sierra's 128
      input limit). An unreadable session falls back to the Pine default.
    - Tooltips (CW details) do not exist in Sierra and are dropped.
    - Line colours with transparency (CE lines at 30%) are drawn at full colour:
      Sierra lines have no alpha. Box fills keep their transparency (inputs next
      to each colour). Box text is a separate text drawing at the box's right edge.
    - Tables are fixed-position text drawings in a monospace font with one text
      colour each (inputs); Pine's per-cell colours and grey background are lost.
    - Pine alert(): one sc.SetAlert per message on the bar that just closed (never
      on historical bars), switched by the Pine alert inputs. Alert number 1.
      The two Pine alertcondition() entries (CW long / short) have no Sierra
      counterpart; the CW alert above covers them.
    - The chart must be time based.
  Assumptions to check
    - ta.pivothigh / ta.pivotlow: the centre bar must be strictly higher (lower)
      than every other bar of the window.
    - ta.highest / ta.lowest of the pair series ignore na values and are na
      until the window is full.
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

namespace orb_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int CW_WIN = 10;
const int64_t GRADE_MS = 60 * 60 * 1000;
const int SMT_SPAN = 120;

static const char* TF_LIST = "1m;3m;5m;10m;15m;30m;45m;1H;2H;3H;4H;D;W;M";
static const int TF_SEC[] = { 60, 180, 300, 600, 900, 1800, 2700, 3600, 7200, 10800, 14400, 86400, 604800, 2628003 };
const int TF_COUNT = 14;
enum { TFI_15 = 4, TFI_60 = 7, TFI_240 = 10, TFI_D = 11, TFI_W = 12 };

enum { ST_LEFT = 0, ST_RIGHT, ST_UP, ST_DOWN };

struct HBar { double o, h, l, c; int64_t t; };

// HTF candles built from chart bars (Pine request.security, lookahead on)
struct Htf
{
	int sec = 60;
	int64_t id = INT64_MIN;
	bool open = false;
	HBar cur{ 0, 0, 0, 0, 0 };
	std::deque<HBar> done;
	// returns true on the first chart bar of a new candle; the previous one is in done
	bool Feed(int64_t pid, double O, double H, double L, double C, int64_t t)
	{
		if (!open || pid != id)
		{
			if (open)
			{
				done.push_back(cur);
				if (done.size() > 20) done.pop_front();
			}
			cur = HBar{ O, H, L, C, t };
			id = pid;
			open = true;
			return true;
		}
		if (H > cur.h) cur.h = H;
		if (L < cur.l) cur.l = L;
		cur.c = C;
		return false;
	}
};

// Pine ta.pivothigh / ta.pivotlow on closed HTF candles (centre strictly beyond the others)
static double HtfPivot(const std::deque<HBar>& d, int n, bool high)
{
	int m = (int)d.size() - 1 - n;
	if (m - n < 0) return NA_D;
	double v = high ? d[m].h : d[m].l;
	for (int k = m - n; k <= m + n; ++k)
		if (k != m && (high ? d[k].h >= v : d[k].l <= v))
			return NA_D;
	return v;
}

// Pine f_rbCalc body (shared by the chart and the HTF context)
static void RbCalc(double& sh, double& sl, double ph, double pl, double O, double H, double L, double C, int& d, double& top, double& bot)
{
	if (!naD(ph)) sh = ph;
	if (!naD(pl)) sl = pl;
	d = 0; top = NA_D; bot = NA_D;
	if (!naD(sh) && H > sh)
	{
		if ((std::max)(O, C) < sh) { d = -1; top = H; bot = (std::max)(O, C); }
		sh = NA_D;
	}
	if (!naD(sl) && L < sl)
	{
		if ((std::min)(O, C) > sl) { d = 1; top = (std::min)(O, C); bot = L; }
		sl = NA_D;
	}
}

struct BiasEng { Htf h; int st = 0; double sh = NA_D, sl = NA_D; };
struct RbEng { Htf h; double sh = NA_D, sl = NA_D; int d = 0; double top = NA_D, bot = NA_D; int64_t x = NA_T; };

struct Lvl { double y; int64_t t; int side; int kind; bool hasLb; std::string txt; int64_t seqLn, seqLb; };
struct Kept { double y; int64_t t, x2; int side; int kind; bool hasLb; std::string txt; int64_t seqLn, seqLb; };
struct Ses { double h = NA_D, l = NA_D; int64_t hT = 0, lT = 0; };
struct SmtD { int d; int64_t x1; double y1; int64_t x2; double y2; std::string txt; bool hasLb; int64_t seqLn, seqLb; };

struct QCyc
{
	int lenS = 1350;
	const char* nm = "Micro";
	int64_t id = -1;
	double h = NA_D, l = NA_D; int64_t hT = 0, lT = 0; double qh = NA_D, ql = NA_D;
	double h1 = NA_D, l1 = NA_D; int64_t hT1 = 0, lT1 = 0; double qh1 = NA_D, ql1 = NA_D;
};

struct Zone { int dir; double top, bot; int64_t t; int src; std::string tag; bool hasCe; int64_t seqBx, seqCe; };
struct Sw { double y; int64_t t; bool swept; };
struct OrDraw { int64_t t, x2; double h, m, l; bool hasLb; int64_t seq; };
struct Fake { int64_t t; double y; int64_t seq; };
struct Cw { int64_t t, x2; double en; int fd; double sl; int64_t slT; double be; int64_t beT; double tp1; int64_t tp1T; double tp2; int64_t tp2T; bool lim; int64_t seq; };

struct State
{
	int64_t seq = 1;   // Pine object creation order
	std::deque<int64_t> tHist;   // time, time[1], ... (newest last)
	int64_t tsSmt[2] = { 0, 0 }, tsRb[2] = { 0, 0 }, tsFvg[2] = { 0, 0 }, tsSwp[2] = { 0, 0 };
	BiasEng be[4];
	int bsCur[4] = { 0, 0, 0, 0 };
	int biasCur = 0;
	std::deque<Lvl> lvls;
	std::deque<Kept> kept;
	Htf hl;
	Ses sAm, sPm, sAs, sLo;
	bool pAm = false, pPm = false, pAs = false, pLo = false;
	Htf dayH, weekH;
	// SMT
	double fH = NA_D, fL = NA_D;
	std::deque<double> fHh, fLh;
	double lPh = NA_D, lPph = NA_D; int64_t lPhT = 0; int lPhBi = 0;
	double lPl = NA_D, lPpl = NA_D; int64_t lPlT = 0; int lPlBi = 0;
	std::deque<SmtD> smts;
	// last bar values for the real-time SMT
	bool pOkCur = false; double pHCur = NA_D, pLCur = NA_D;
	QCyc qMic, q90, qDay;
	// rejection blocks
	double rbSh = NA_D, rbSl = NA_D;
	RbEng rbH;
	std::deque<Zone> rbs;
	// FVGs
	Htf fv[3];
	std::deque<Zone> gaps;
	// swings / targets
	std::deque<Sw> swHi, swLo;
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trN = 0;
	std::deque<double> bgTop, buBot;
	std::deque<int> bgBi, buBi;
	double beRunO = NA_D, buRunO = NA_D;
	// opening range
	bool prevInOR = false; int prevWinSt = -1;
	bool orAct = false;
	double orH = NA_D, orL = NA_D, orM = NA_D;
	int64_t orT = 0; int orFin = -1; int64_t orDead = 0;
	double bH = NA_D, bL = NA_D, exLo = NA_D, exHi = NA_D;
	int64_t exLoT = 0, exHiT = 0;
	bool orAbv = false, orBlw = false, cwDone = false, fkDone = false;
	int armDir = 0; double armLvl = NA_D; int armExp = 0;
	bool orHas = false;
	OrDraw orCur{ 0, 0, 0, 0, 0, false, 0 };
	std::deque<OrDraw> orHist;
	std::deque<Fake> fakes;
	std::deque<Cw> cws;
	std::string gGr = "-", gBi = "-", gSmt = "-", gRb = "-", gFvg = "-", gSwp = "-";
	// caches
	int lastTd = INT_MIN; int64_t dayStart = 0;
	int lastDone = -1;

	void Reset(const int* biasTf, int hlTf, int rbTf, const int* fvTf)
	{
		*this = State();
		for (int k = 0; k < 4; ++k) be[k].h.sec = TF_SEC[biasTf[k]];
		hl.sec = TF_SEC[hlTf];
		rbH.h.sec = TF_SEC[rbTf];
		for (int k = 0; k < 3; ++k) fv[k].sec = TF_SEC[fvTf[k]];
		dayH.sec = 86400;
		weekH.sec = 604800;
		qMic.lenS = 1350; qMic.nm = "Micro";
		q90.lenS = 5400; q90.nm = "90m";
		qDay.lenS = 21600; qDay.nm = "Daily";
	}
};

struct Inputs
{
	bool hlOn; COLORREF hlBsl, hlSsl; int hlTf; int hlN; int hlSt, hlW; bool hlLb; int hlLbSz;
	int slSt, slLbSz; bool slKeep;
	bool amOn; COLORREF amC; int amS, amE;
	bool pmOn; COLORREF pmC; int pmS, pmE;
	bool asOn; COLORREF asC; int asS, asE;
	bool loOn; COLORREF loC; int loS, loE;
	bool pdOn; COLORREF pdC; bool pwOn; COLORREF pwC; bool dtOn; COLORREF dtC; double dtMin; int dtChart;
	int smChart; std::string pairNm; int smN; int smMax; bool smRt, smGap, smSeq;
	COLORREF smBuC; int smBuW, smBuSt; COLORREF smBeC; int smBeW, smBeSt; bool smLb; COLORREF smLbC; int smLbSz; bool smSymT;
	bool rbOn; COLORREF rbBu; int rbBuT; COLORREF rbBe; int rbBeT; bool rbCe; int rbCeSt; bool rbHtf; int rbTf; bool rbTfLb;
	bool orOn; int orLen; bool orAs, orLo; COLORREF orFill; int orFillT; COLORREF orHc, orMc, orLc, orLnC; int orSt, orW; bool orLb; int orLbSz; bool orPx, orNoon;
	bool fvOn; bool fvOnK[3]; int fvTf[3]; COLORREF fvBu; int fvBuT; COLORREF fvBe; int fvBeT; bool fvBrd, fvCe; int fvCeSt; COLORREF fvLbC; int fvLbSz; double fvMin;
	bool bOn[4]; int bTf[4]; bool biTbl, fkOn; COLORREF fkC; bool cwOn; COLORREF cwBu, cwBe; bool lim; COLORREF slC, beC, tpC; bool minRR, chk;
	bool alSw, alCw; bool aw1On; int aw1S, aw1E; bool aw2On; int aw2S, aw2E; bool aw3On; int aw3S, aw3E;
};

// Pair (SMT) and 1-minute (DATA) chart data from other charts
struct Ext
{
	int smChartNo = 0, dtChartNo = 0;
	bool pairOk = false;
	SCGraphData pair;
	SCDateTimeArray pairDT;
	int pairN = 0;
	bool dataOk = false;
	SCGraphData data;
	SCDateTimeArray dataDT;
	int dataN = 0;
};

inline int64_t Secs(const SCDateTime& d) { return (int64_t)d.GetDate() * 86400 + d.GetTimeInSeconds(); }
inline int64_t UtcMsFromSC(const SCDateTime& utc) { return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000; }
inline SCDateTime SCFromUtcMs(int64_t ms) { return SCDateTime(25569.0 + (double)ms / 86400000.0); }

inline bool InSession(int sec, int st, int en)
{
	if (st == en) return true;
	if (st < en) return sec >= st && sec < en;
	return sec >= st || sec < en;
}

// Pine session text "HHMM-HHMM" -> seconds of day
static void ParseSession(const char* s, int defSt, int defEn, int& st, int& en)
{
	st = defSt; en = defEn;
	if (s == nullptr) return;
	std::string t = s;
	if (t.size() < 9 || t[4] != '-') return;
	for (int k : { 0, 1, 2, 3, 5, 6, 7, 8 })
		if (t[k] < '0' || t[k] > '9') return;
	int h1 = (t[0] - '0') * 10 + (t[1] - '0'), m1 = (t[2] - '0') * 10 + (t[3] - '0');
	int h2 = (t[5] - '0') * 10 + (t[6] - '0'), m2 = (t[7] - '0') * 10 + (t[8] - '0');
	if (h1 > 24 || h2 > 24 || m1 > 59 || m2 > 59) return;
	st = (h1 * 60 + m1) * 60 % 86400;
	en = (h2 * 60 + m2) * 60 % 86400;
}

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

static std::string TfLong(int idx)
{
	int s = TF_SEC[idx];
	return s >= 2419200 ? "Monthly" : s >= 604800 ? "Weekly" : s >= 86400 ? "Daily" : s >= 3600 ? std::to_string(s / 3600) + "H" : std::to_string(s / 60) + "m";
}
static std::string TfShort(int idx)
{
	int s = TF_SEC[idx];
	return s >= 2419200 ? "MN" : s >= 604800 ? "W1" : s >= 86400 ? "D1" : s >= 3600 ? "H" + std::to_string(s / 3600) : "M" + std::to_string(s / 60);
}
static const char* Grade(int n) { return n >= 4 ? "A+" : n == 3 ? "A" : n == 2 ? "B" : n == 1 ? "C" : "D"; }

static COLORREF LvlColor(const Inputs& in, int k, int side)
{
	switch (k)
	{
	case 0: return side == 1 ? in.hlBsl : in.hlSsl;
	case 1: return in.amC;
	case 2: return in.pmC;
	case 3: return in.asC;
	case 4: return in.loC;
	case 5: return in.pdC;
	case 6: return in.pwC;
	default: return in.dtC;
	}
}

// ---------- the per-bar Pine script ----------

struct BarOut { bool swHit = false; std::string swTxt; bool cwL = false, cwS = false; bool alWin = false; };

static void Step(SCStudyInterfaceRef sc, State& S, const Inputs& in, Ext& X, int i, bool confirmed, BarOut& out)
{
	const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
	const SCDateTime dt = sc.BaseDateTimeIn[i];
	const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));
	const SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_NEW_YORK);
	const int nySecDay = ny.GetTimeInSeconds();
	const int nyHour = nySecDay / 3600, nyMinute = (nySecDay / 60) % 60, nySecond = nySecDay % 60;
	const int td = sc.GetTradingDayDate(dt);
	const int tfSec = sc.SecondsPerBar;
	const int64_t tfMs = (int64_t)tfSec * 1000;
	const int64_t rx = time + 3 * tfMs;
	const bool intraday = tfSec > 0 && tfSec < 86400;

	S.tHist.push_back(time);
	if (S.tHist.size() > 8) S.tHist.pop_front();
	auto timeAgo = [&](int n) -> int64_t { int k = (int)S.tHist.size() - 1 - n; return k >= 0 ? S.tHist[k] : NA_T; };
	auto chartPivot = [&](int n, bool high) -> double {
		int m = i - n;
		if (m - n < 0) return NA_D;
		double v = high ? sc.High[m] : sc.Low[m];
		for (int k = m - n; k <= m + n; ++k)
			if (k != m && (high ? sc.High[k] >= v : sc.Low[k] <= v))
				return NA_D;
		return v;
	};
	auto recent = [&](const int64_t* a, int d) { int64_t t = a[d == 1 ? 0 : 1]; return t > 0 && t >= time - GRADE_MS; };

	// ---- HTF bias (f_bias, st[1]) ----
	for (int k = 0; k < 4; ++k)
	{
		BiasEng& b = S.be[k];
		if (b.h.Feed(PeriodId(sc, S, dt, td, b.h.sec), O, H, L, C, time) && !b.h.done.empty())
		{
			double ph = HtfPivot(b.h.done, 2, true), pl = HtfPivot(b.h.done, 2, false);
			double cl = b.h.done.back().c;
			if (!naD(ph)) b.sh = ph;
			if (!naD(pl)) b.sl = pl;
			if (!naD(b.sh) && cl > b.sh) { b.st = 1; b.sh = NA_D; }
			if (!naD(b.sl) && cl < b.sl) { b.st = -1; b.sl = NA_D; }
		}
		S.bsCur[k] = b.st;
	}
	int nBu = 0, nBe = 0;
	for (int k = 0; k < 4; ++k)
	{
		if (in.bOn[k] && S.bsCur[k] == 1) nBu += 1;
		if (in.bOn[k] && S.bsCur[k] == -1) nBe += 1;
	}
	const int bias = nBu > nBe ? 1 : nBe > nBu ? -1 : 0;
	S.biasCur = bias;

	auto addLvl = [&](double y, int64_t t, int side, int k, const std::string& txt) {
		bool hl = k == 0;
		bool hasLb = !hl || in.hlLb;
		Lvl l{ y, t, side, k, hasLb, txt, S.seq++, 0 };
		if (hasLb) l.seqLb = S.seq++;
		S.lvls.push_back(l);
	};
	auto dropKind = [&](int k) {
		for (int j = (int)S.lvls.size() - 1; j >= 0; --j)
			if (S.lvls[j].kind == k) S.lvls.erase(S.lvls.begin() + j);
	};
	auto capKind = [&](int k, int side, int mx) {
		int n = 0;
		for (int j = (int)S.lvls.size() - 1; j >= 0; --j)
		{
			if (S.lvls[j].kind == k && S.lvls[j].side == side)
			{
				n += 1;
				if (n > mx) S.lvls.erase(S.lvls.begin() + j);
			}
		}
	};

	const bool sesShow = intraday && tfSec < 14400;
	const bool pdShow = intraday;
	const bool pwShow = tfSec < 604800;
	const bool hlShow = in.hlOn && TF_SEC[in.hlTf] > tfSec;
	const bool dtShow = in.dtOn && tfSec >= 60 && tfSec < 3600;

	// ---- HTF liquidity (f_piv) ----
	if (S.hl.Feed(PeriodId(sc, S, dt, td, S.hl.sec), O, H, L, C, time) && hlShow)
	{
		const std::deque<HBar>& d = S.hl.done;
		double hlPh = HtfPivot(d, in.hlN, true), hlPl = HtfPivot(d, in.hlN, false);
		int m = (int)d.size() - 1 - in.hlN;
		int64_t hlPt = m >= 0 ? d[m].t : NA_T;
		if (!naD(hlPh)) { addLvl(hlPh, hlPt, 1, 0, "BSL"); capKind(0, 1, 10); }
		if (!naD(hlPl)) { addLvl(hlPl, hlPt, -1, 0, "SSL"); capKind(0, -1, 10); }
	}

	// ---- session liquidity ----
	auto track = [&](Ses& s, bool inS, bool st) {
		if (st) { s.h = H; s.l = L; s.hT = time; s.lT = time; }
		else if (inS)
		{
			if (H > s.h) { s.h = H; s.hT = time; }
			if (L < s.l) { s.l = L; s.lT = time; }
		}
	};
	auto sesEnd = [&](const Ses& s, int k, const char* nm) {
		if (!naD(s.h))
		{
			dropKind(k);
			addLvl(s.h, s.hT, 1, k, std::string(nm) + " H");
			addLvl(s.l, s.lT, -1, k, std::string(nm) + " L");
		}
	};
	const bool inAm = InSession(nySecDay, in.amS, in.amE);
	const bool inPm = InSession(nySecDay, in.pmS, in.pmE);
	const bool inAs = InSession(nySecDay, in.asS, in.asE);
	const bool inLo = InSession(nySecDay, in.loS, in.loE);
	track(S.sAm, inAm, inAm && !S.pAm);
	track(S.sPm, inPm, inPm && !S.pPm);
	track(S.sAs, inAs, inAs && !S.pAs);
	track(S.sLo, inLo, inLo && !S.pLo);
	if (sesShow)
	{
		if (in.amOn && !inAm && S.pAm) sesEnd(S.sAm, 1, "NY AM");
		if (in.pmOn && !inPm && S.pPm) sesEnd(S.sPm, 2, "NY PM");
		if (in.asOn && !inAs && S.pAs) sesEnd(S.sAs, 3, "Asia");
		if (in.loOn && !inLo && S.pLo) sesEnd(S.sLo, 4, "London");
	}
	S.pAm = inAm; S.pPm = inPm; S.pAs = inAs; S.pLo = inLo;

	// ---- PDH / PDL, PWH / PWL (levels start at the new period's time, as in Pine) ----
	{
		bool newD = S.dayH.Feed(td, O, H, L, C, time);
		if (in.pdOn && pdShow && newD && !S.dayH.done.empty())
		{
			dropKind(5);
			addLvl(S.dayH.done.back().h, S.dayH.cur.t, 1, 5, "PDH");
			addLvl(S.dayH.done.back().l, S.dayH.cur.t, -1, 5, "PDL");
		}
		bool newW = S.weekH.Feed(PeriodId(sc, S, dt, td, 604800), O, H, L, C, time);
		if (in.pwOn && pwShow && newW && !S.weekH.done.empty())
		{
			dropKind(6);
			addLvl(S.weekH.done.back().h, S.weekH.cur.t, 1, 6, "PWH");
			addLvl(S.weekH.done.back().l, S.weekH.cur.t, -1, 6, "PWL");
		}
	}

	// ---- DATA H / L (08:30 New York 1-minute candle) ----
	if (dtShow)
	{
		const int target = 8 * 3600 + 30 * 60;
		const bool covers = nySecDay <= target && target < nySecDay + tfSec;
		bool got = false;
		double dO = 0, dH = 0, dL = 0, dC = 0;
		int64_t tt = NA_T;
		if (tfSec == 60)
		{
			if (nyHour == 8 && nyMinute == 30) { got = true; dO = O; dH = H; dL = L; dC = C; tt = time; }
		}
		else if (covers && X.dataOk)
		{
			SCDateTime nyT((double)ny.GetDate() + target / 86400.0);
			SCDateTime chartT = sc.ConvertDateTimeToChartTimeZone(nyT, TIMEZONE_NEW_YORK);
			int m = sc.GetContainingIndexForSCDateTime(X.dtChartNo, chartT);
			if (m >= 0 && m < X.dataN && Secs(X.dataDT[m]) == Secs(chartT))
			{
				SCGraphData& dd = X.data;
				got = true;
				dO = dd[SC_OPEN][m]; dH = dd[SC_HIGH][m]; dL = dd[SC_LOW][m]; dC = dd[SC_LAST][m];
				tt = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(chartT, TIMEZONE_UTC));
			}
		}
		else if (covers && !X.dataOk)
		{
			// approximation without a 1-minute chart: the chart bar that holds 08:30
			got = true; dO = O; dH = H; dL = L; dC = C; tt = time;
		}
		if (got)
		{
			double uw = dH - (std::max)(dO, dC);
			double lw = (std::min)(dO, dC) - dL;
			if (uw >= in.dtMin || lw >= in.dtMin) dropKind(7);
			if (uw >= in.dtMin) addLvl(dH, tt, 1, 7, "DATA H");
			if (lw >= in.dtMin) addLvl(dL, tt, -1, 7, "DATA L");
		}
	}

	// ---- sweeps of the levels ----
	for (int j = (int)S.lvls.size() - 1; j >= 0; --j)
	{
		const Lvl l = S.lvls[j];
		if (l.t < time && (l.side == 1 ? H > l.y : L < l.y))
		{
			S.tsSwp[l.side == 1 ? 1 : 0] = time;
			if (l.kind > 0)
			{
				out.swHit = true;
				out.swTxt += (out.swTxt.empty() ? "" : ", ") + l.txt;
			}
			if (in.slKeep && l.kind > 0)
			{
				S.kept.push_back(Kept{ l.y, l.t, time, l.side, l.kind, l.hasLb, l.txt, l.seqLn, l.seqLb });
				if (S.kept.size() > 500) S.kept.pop_front();
			}
			S.lvls.erase(S.lvls.begin() + j);
		}
	}

	// ---- SMT pair ----
	const bool smOn = intraday;
	bool pOk = false;
	double pH = NA_D, pL = NA_D;
	bool pFb = false, pFs = false;
	if (X.pairOk && smOn)
	{
		int j = sc.GetNearestMatchForDateTimeIndex(X.smChartNo, i);
		if (j >= 0 && j < X.pairN && Secs(X.pairDT[j]) == Secs(dt))
		{
			SCGraphData& pd = X.pair;
			pOk = true;
			pH = pd[SC_HIGH][j];
			pL = pd[SC_LOW][j];
			pFb = j >= 2 && pd[SC_LOW][j] > pd[SC_HIGH][j - 2];
			pFs = j >= 2 && pd[SC_HIGH][j] < pd[SC_LOW][j - 2];
		}
	}
	if (pOk) { S.fH = pH; S.fL = pL; }
	S.pOkCur = pOk; S.pHCur = pH; S.pLCur = pL;

	auto smtDraw = [&](int d, int64_t x1, double y1, int64_t x2, double y2, const std::string& tag) {
		std::string tx = tag + (in.smSymT ? " w/ " + in.pairNm : "");
		SmtD s{ d, x1, y1, x2, y2, tx, in.smLb, S.seq++, 0 };
		if (in.smLb) s.seqLb = S.seq++;
		S.smts.push_back(s);
		if ((int)S.smts.size() > in.smMax) S.smts.pop_front();
	};

	const int smN = in.smN;
	const int win = 2 * smN + 1;
	S.fHh.push_back(S.fH); S.fLh.push_back(S.fL);
	while ((int)S.fHh.size() > 13) { S.fHh.pop_front(); S.fLh.pop_front(); }
	double pWinH = NA_D, pWinL = NA_D;
	if (i + 1 >= win)
	{
		for (int k = (int)S.fHh.size() - win; k < (int)S.fHh.size(); ++k)
		{
			if (k < 0) continue;
			if (!naD(S.fHh[k]) && (naD(pWinH) || S.fHh[k] > pWinH)) pWinH = S.fHh[k];
			if (!naD(S.fLh[k]) && (naD(pWinL) || S.fLh[k] < pWinL)) pWinL = S.fLh[k];
		}
	}
	const double cPh = chartPivot(smN, true);
	const double cPl = chartPivot(smN, false);
	const int64_t pvT = timeAgo(smN);
	if (smOn && !naD(cPh))
	{
		if (!naD(S.lPh) && !naD(S.lPph) && !naD(pWinH) && i - smN - S.lPhBi <= SMT_SPAN)
		{
			if ((cPh > S.lPh && pWinH <= S.lPph) || (cPh < S.lPh && pWinH > S.lPph))
			{
				S.tsSmt[1] = time;
				smtDraw(-1, S.lPhT, S.lPh, pvT, cPh, "SMT");
			}
		}
		S.lPh = cPh; S.lPph = pWinH; S.lPhT = pvT; S.lPhBi = i - smN;
	}
	if (smOn && !naD(cPl))
	{
		if (!naD(S.lPl) && !naD(S.lPpl) && !naD(pWinL) && i - smN - S.lPlBi <= SMT_SPAN)
		{
			if ((cPl < S.lPl && pWinL >= S.lPpl) || (cPl > S.lPl && pWinL < S.lPpl))
			{
				S.tsSmt[0] = time;
				smtDraw(1, S.lPlT, S.lPl, pvT, cPl, "SMT");
			}
		}
		S.lPl = cPl; S.lPpl = pWinL; S.lPlT = pvT; S.lPlBi = i - smN;
	}

	const bool cFb = i >= 2 && L > sc.High[i - 2];
	const bool cFs = i >= 2 && H < sc.Low[i - 2];
	if (in.smGap && pOk)
	{
		if (cFb != pFb) { S.tsSmt[0] = time; smtDraw(1, timeAgo(2), i >= 2 ? sc.Low[i - 2] : NA_D, time, L, "Gap SMT"); }
		if (cFs != pFs) { S.tsSmt[1] = time; smtDraw(-1, timeAgo(2), i >= 2 ? sc.High[i - 2] : NA_D, time, H, "Gap SMT"); }
	}

	// ---- sequential SMT (quarter cycles) ----
	auto qstep = [&](QCyc& c, int sNy) {
		int64_t nid = (int64_t)std::floor((double)sNy / c.lenS);
		if (nid != c.id)
		{
			if (c.id != -1 && !naD(c.h))
			{
				if (!naD(c.h1) && !naD(c.qh) && !naD(c.qh1))
				{
					if ((c.h > c.h1 && c.qh <= c.qh1) || (c.h < c.h1 && c.qh > c.qh1))
					{
						S.tsSmt[1] = time;
						smtDraw(-1, c.hT1, c.h1, c.hT, c.h, std::string("SSMT ") + c.nm);
					}
				}
				if (!naD(c.l1) && !naD(c.ql) && !naD(c.ql1))
				{
					if ((c.l < c.l1 && c.ql >= c.ql1) || (c.l > c.l1 && c.ql < c.ql1))
					{
						S.tsSmt[0] = time;
						smtDraw(1, c.lT1, c.l1, c.lT, c.l, std::string("SSMT ") + c.nm);
					}
				}
				c.h1 = c.h; c.l1 = c.l; c.hT1 = c.hT; c.lT1 = c.lT; c.qh1 = c.qh; c.ql1 = c.ql;
			}
			c.id = nid;
			c.h = H; c.l = L; c.hT = time; c.lT = time;
			c.qh = pOk ? pH : NA_D;
			c.ql = pOk ? pL : NA_D;
		}
		else
		{
			if (H > c.h) { c.h = H; c.hT = time; }
			if (L < c.l) { c.l = L; c.lT = time; }
			if (pOk)
			{
				c.qh = naD(c.qh) ? pH : (std::max)(c.qh, pH);
				c.ql = naD(c.ql) ? pL : (std::min)(c.ql, pL);
			}
		}
	};
	const int sNy = ((nyHour + 6) % 24) * 3600 + nyMinute * 60 + nySecond;
	if (in.smSeq && smOn)
	{
		if (tfSec <= 60) qstep(S.qMic, sNy);
		if (tfSec <= 900) qstep(S.q90, sNy);
		if (tfSec <= 3600) qstep(S.qDay, sNy);
	}

	// ---- rejection blocks ----
	int rbD; double rbTop, rbBot;
	RbCalc(S.rbSh, S.rbSl, chartPivot(2, true), chartPivot(2, false), O, H, L, C, rbD, rbTop, rbBot);
	bool rhNew = S.rbH.h.Feed(PeriodId(sc, S, dt, td, S.rbH.h.sec), O, H, L, C, time);
	if (rhNew)
	{
		S.rbH.d = 0; S.rbH.top = NA_D; S.rbH.bot = NA_D; S.rbH.x = NA_T;
		if (!S.rbH.h.done.empty())
		{
			const HBar& b = S.rbH.h.done.back();
			RbCalc(S.rbH.sh, S.rbH.sl, HtfPivot(S.rbH.h.done, 2, true), HtfPivot(S.rbH.h.done, 2, false), b.o, b.h, b.l, b.c, S.rbH.d, S.rbH.top, S.rbH.bot);
			S.rbH.x = b.t;
		}
	}
	const bool rbUseHtf = in.rbHtf && TF_SEC[in.rbTf] > tfSec;
	auto rbAdd = [&](int d, double tp, double bt, int64_t t, const std::string& tag) {
		Zone z{ d, tp, bt, t, 0, tag, in.rbCe, S.seq++, 0 };
		if (in.rbCe) z.seqCe = S.seq++;
		S.rbs.push_back(z);
		S.tsRb[d == 1 ? 0 : 1] = time;
		if (S.rbs.size() > 10) S.rbs.pop_front();
	};
	if (in.rbOn)
	{
		if (rbUseHtf)
		{
			if (rhNew && S.rbH.d != 0)
				rbAdd(S.rbH.d, S.rbH.top, S.rbH.bot, S.rbH.x, in.rbTfLb ? TfShort(in.rbTf) : "");
		}
		else if (rbD != 0)
			rbAdd(rbD, rbTop, rbBot, time, "");
	}
	for (int j = (int)S.rbs.size() - 1; j >= 0; --j)
	{
		const Zone& z = S.rbs[j];
		if (z.t < time)
		{
			if ((z.dir == 1 && C < z.bot) || (z.dir == -1 && C > z.top))
				S.rbs.erase(S.rbs.begin() + j);
			else if (z.dir == 1 ? L <= z.top : H >= z.bot)
				S.tsRb[z.dir == 1 ? 0 : 1] = time;
		}
	}

	// ---- HTF FVGs (f_gap) ----
	for (int s = 0; s < 3; ++s)
	{
		bool gNew = S.fv[s].Feed(PeriodId(sc, S, dt, td, S.fv[s].sec), O, H, L, C, time);
		bool fvShow = in.fvOn && in.fvOnK[s] && TF_SEC[in.fvTf[s]] > tfSec;
		const std::deque<HBar>& d = S.fv[s].done;
		int n = (int)d.size();
		if (fvShow && gNew && n >= 3)
		{
			const HBar& b1 = d[n - 1]; const HBar& b3 = d[n - 3];
			int gd = b1.l > b3.h ? 1 : b1.h < b3.l ? -1 : 0;
			double top = gd == 1 ? b1.l : gd == -1 ? b3.l : NA_D;
			double bot = gd == 1 ? b3.h : gd == -1 ? b1.h : NA_D;
			if (gd != 0 && !naD(top) && top - bot >= in.fvMin)
			{
				S.gaps.push_back(Zone{ gd, top, bot, d[n - 2].t, s, "", false, 0, 0 });
				if (S.gaps.size() > 90) S.gaps.pop_front();
			}
		}
	}
	for (int j = (int)S.gaps.size() - 1; j >= 0; --j)
	{
		const Zone& z = S.gaps[j];
		if ((z.dir == 1 && C < z.bot) || (z.dir == -1 && C > z.top))
			S.gaps.erase(S.gaps.begin() + j);
		else if (L <= z.top && H >= z.bot)
			S.tsFvg[z.dir == 1 ? 0 : 1] = time;
	}

	// ---- swings for targets ----
	const double tPh = chartPivot(2, true);
	const double tPl = chartPivot(2, false);
	if (!naD(tPh)) { S.swHi.push_back(Sw{ tPh, timeAgo(2), false }); if (S.swHi.size() > 60) S.swHi.pop_front(); }
	if (!naD(tPl)) { S.swLo.push_back(Sw{ tPl, timeAgo(2), false }); if (S.swLo.size() > 60) S.swLo.pop_front(); }
	for (Sw& s : S.swHi) if (!s.swept && H > s.y) s.swept = true;
	for (Sw& s : S.swLo) if (!s.swept && L < s.y) s.swept = true;

	// ---- ATR(14), inverted FVG, displacement, CISD ----
	{
		double tr = naD(S.prevClose) ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - S.prevClose), std::fabs(L - S.prevClose)));
		S.prevClose = C;
		if (naD(S.atr)) { S.trSum += tr; S.trN += 1; if (S.trN == 14) S.atr = S.trSum / 14.0; }
		else S.atr = (S.atr * 13.0 + tr) / 14.0;
	}
	const double atr = S.atr;
	const double close1 = i >= 1 ? sc.Close[i - 1] : NA_D;
	bool ifvBu = false, ifvBe = false;
	for (int j = (int)S.bgTop.size() - 1; j >= 0; --j)
	{
		if (i - S.bgBi[j] > 30) { S.bgTop.erase(S.bgTop.begin() + j); S.bgBi.erase(S.bgBi.begin() + j); }
		else if (C > S.bgTop[j] && close1 <= S.bgTop[j]) { ifvBu = true; S.bgTop.erase(S.bgTop.begin() + j); S.bgBi.erase(S.bgBi.begin() + j); }
	}
	for (int j = (int)S.buBot.size() - 1; j >= 0; --j)
	{
		if (i - S.buBi[j] > 30) { S.buBot.erase(S.buBot.begin() + j); S.buBi.erase(S.buBi.begin() + j); }
		else if (C < S.buBot[j] && close1 >= S.buBot[j]) { ifvBe = true; S.buBot.erase(S.buBot.begin() + j); S.buBi.erase(S.buBi.begin() + j); }
	}
	if (cFs) { S.bgTop.push_back(sc.Low[i - 2]); S.bgBi.push_back(i); }
	if (cFb) { S.buBot.push_back(sc.High[i - 2]); S.buBi.push_back(i); }
	const bool dispBu = C > O && C - O >= 1.5 * atr;
	const bool dispBe = C < O && O - C >= 1.5 * atr;
	const bool cisdBu = C > O && !naD(S.beRunO) && C > S.beRunO;
	const bool cisdBe = C < O && !naD(S.buRunO) && C < S.buRunO;
	const bool prevDn = i >= 1 && sc.Close[i - 1] < sc.Open[i - 1];
	const bool prevUp = i >= 1 && sc.Close[i - 1] > sc.Open[i - 1];
	if (C < O && !prevDn) S.beRunO = O;
	if (C > O && !prevUp) S.buRunO = O;

	// ---- opening range ----
	const int orLen = in.orLen;
	const bool orTfOk = intraday && tfSec <= orLen * 60;
	const int asSt = in.asS / 60, asEn = in.asE / 60, loSt = in.loS / 60, loEn = in.loE / 60;
	const int nyMin = nyHour * 60 + nyMinute;
	const int nySec = nyMin * 60 + nySecond;
	auto fwin = [&](int st) { return nyMin >= st && nyMin < st + orLen; };
	const int winSt = fwin(570) ? 570 : (in.orAs && fwin(asSt)) ? asSt : (in.orLo && fwin(loSt)) ? loSt : -1;
	const bool inOR = orTfOk && winSt >= 0;
	const bool orBeg = inOR && (!S.prevInOR || winSt != S.prevWinSt);
	const bool orEnd = inOR && nySec + tfSec >= (winSt + orLen) * 60;
	S.prevInOR = inOR; S.prevWinSt = winSt;

	if (orBeg)
	{
		if (S.orAct && S.orHas)
		{
			// Pine set_right / set_x2 / set_x (time): the old range stays as history
			OrDraw old = S.orCur;
			old.x2 = time;
			S.orHist.push_back(old);
			if (S.orHist.size() > 500) S.orHist.pop_front();
			S.orHas = false;
		}
		S.orAct = false;
		S.bH = H; S.bL = L; S.orT = time;
		S.exLo = L; S.exHi = H; S.exLoT = time; S.exHiT = time;
	}
	else
	{
		if (inOR)
		{
			S.bH = (std::max)(S.bH, H);
			S.bL = (std::min)(S.bL, L);
		}
		if (L < S.exLo) { S.exLo = L; S.exLoT = time; }
		if (H > S.exHi) { S.exHi = H; S.exHiT = time; }
	}
	if (orEnd && confirmed)
	{
		S.orH = S.bH; S.orL = S.bL; S.orM = (S.bH + S.bL) / 2;
		S.orAct = true;
		S.orFin = i;
		int rmMin = winSt == 570 ? 720 : winSt == asSt ? asEn : loEn;
		S.orDead = time + (int64_t)((rmMin * 60 - nySec + 86400) % 86400) * 1000;
		S.orAbv = false; S.orBlw = false; S.cwDone = false; S.fkDone = false;
		S.armDir = 0;
		if (S.orHas)
		{
			// Quirk kept: Pine drops the reference (orBx := na) and the old objects stay on the chart
			OrDraw old = S.orCur;
			// x2 stays where the Pine object was left (its creation-time rx)
			S.orHist.push_back(old);
			if (S.orHist.size() > 500) S.orHist.pop_front();
		}
		S.orHas = false;
		if (in.orOn)
		{
			S.orCur = OrDraw{ S.orT, rx, S.orH, S.orM, S.orL, in.orLb, S.seq };
			S.seq += 7;
			S.orHas = true;
		}
	}
	if (S.orAct && in.orNoon && time >= S.orDead)
	{
		S.orHas = false;
		S.orAct = false;
		S.armDir = 0;
	}

	// ---- fakeout and CW trigger (closed bars only) ----
	if (S.orAct && i > S.orFin && confirmed)
	{
		const bool wasAbv = S.orAbv, wasBlw = S.orBlw;
		if (in.fkOn && !S.fkDone)
		{
			if (bias == 1 && C < S.orL)
			{
				S.fkDone = true;
				S.fakes.push_back(Fake{ time, L, S.seq++ });
			}
			else if (bias == -1 && C > S.orH)
			{
				S.fkDone = true;
				S.fakes.push_back(Fake{ time, H, S.seq++ });
			}
			if (S.fakes.size() > 500) S.fakes.pop_front();
		}
		if (in.cwOn && !S.cwDone)
		{
			if (S.armDir != 0 && S.armDir != bias) S.armDir = 0;
			if (bias == 1)
			{
				bool rH = wasAbv && C > S.orH && close1 <= S.orH;
				bool rL = wasBlw && C > S.orL && close1 <= S.orL;
				if (rH || rL) { S.armDir = 1; S.armLvl = rH ? S.orH : S.orL; S.armExp = i + CW_WIN; }
			}
			else if (bias == -1)
			{
				bool rL = wasBlw && C < S.orL && close1 >= S.orL;
				bool rH = wasAbv && C < S.orH && close1 >= S.orH;
				if (rH || rL) { S.armDir = -1; S.armLvl = rL ? S.orL : S.orH; S.armExp = i + CW_WIN; }
			}
			int fd = 0;
			if (S.armDir == 1)
			{
				if (C < O) S.armExp = i + CW_WIN;
				if (C > S.armLvl && C > O && (ifvBu || dispBu || cisdBu)) fd = 1;
				else if (i > S.armExp) S.armDir = 0;
			}
			else if (S.armDir == -1)
			{
				if (C > O) S.armExp = i + CW_WIN;
				if (C < S.armLvl && C < O && (ifvBe || dispBe || cisdBe)) fd = -1;
				else if (i > S.armExp) S.armDir = 0;
			}
			if (fd != 0)
			{
				double en = C;
				double sl = fd == 1 ? S.exLo : S.exHi;
				int64_t slT = fd == 1 ? S.exLoT : S.exHiT;
				double r = std::fabs(en - sl);
				if (r > 0)
				{
					S.cwDone = true;
					S.armDir = 0;
					out.cwL = fd == 1;
					out.cwS = fd == -1;
					// Pine f_targets
					const std::deque<Sw>& src = fd == 1 ? S.swHi : S.swLo;
					std::vector<double> ys;
					std::vector<int64_t> ts;
					for (const Sw& s : src)
						if (!s.swept && fd * (s.y - en) > 0) { ys.push_back(s.y); ts.push_back(s.t); }
					std::vector<int> idx(ys.size());
					for (size_t k = 0; k < idx.size(); ++k) idx[k] = (int)k;
					std::stable_sort(idx.begin(), idx.end(), [&](int a, int b) { return fd == 1 ? ys[a] < ys[b] : ys[a] > ys[b]; });
					size_t k = 0;
					double be = en + fd * r; int64_t beT = time;
					if (!idx.empty()) { be = ys[idx[0]]; beT = ts[idx[0]]; k = 1; }
					double tp1 = NA_D; int64_t tp1T = time;
					while (k < idx.size() && naD(tp1))
					{
						double y = ys[idx[k]];
						if (fd * (y - be) > 0 && (!in.minRR || fd * (y - en) >= r)) { tp1 = y; tp1T = ts[idx[k]]; }
						k += 1;
					}
					if (naD(tp1)) tp1 = fd * (en + fd * 2 * r - be) > 0 ? en + fd * 2 * r : be + fd * r;
					double tp2 = NA_D; int64_t tp2T = time;
					while (k < idx.size() && naD(tp2))
					{
						double y = ys[idx[k]];
						if (fd * (y - tp1) > 0 && (!in.minRR || fd * (y - en) >= 2 * r)) { tp2 = y; tp2T = ts[idx[k]]; }
						k += 1;
					}
					if (naD(tp2)) tp2 = fd * (en + fd * 3 * r - tp1) > 0 ? en + fd * 3 * r : tp1 + fd * r;

					bool cSmt = recent(S.tsSmt, fd), cRb = recent(S.tsRb, fd), cFvg = recent(S.tsFvg, fd), cSwp = recent(S.tsSwp, fd);
					int n = (cSmt ? 1 : 0) + (cRb ? 1 : 0) + (cFvg ? 1 : 0) + (cSwp ? 1 : 0);
					const char* CHECK = "\xE2\x9C\x93";
					S.gGr = Grade(n);
					S.gBi = fd == 1 ? "Bullish" : "Bearish";
					S.gSmt = cSmt ? CHECK : "-";
					S.gRb = cRb ? CHECK : "-";
					S.gFvg = cFvg ? CHECK : "-";
					S.gSwp = cSwp ? CHECK : "-";
					// the Pine tooltip text is not drawn (no tooltips in Sierra)
					S.cws.push_back(Cw{ time, time + 8 * tfMs, en, fd, sl, slT, be, beT, tp1, tp1T, tp2, tp2T, in.lim, S.seq });
					S.seq += in.lim ? 10 : 2;
					if (S.cws.size() > 500) S.cws.pop_front();
				}
			}
		}
		if (C > S.orH) S.orAbv = true;
		if (C < S.orL) S.orBlw = true;
	}

	out.alWin = (!in.aw1On && !in.aw2On && !in.aw3On) || (in.aw1On && InSession(nySecDay, in.aw1S, in.aw1E)) || (in.aw2On && InSession(nySecDay, in.aw2S, in.aw2E)) || (in.aw3On && InSession(nySecDay, in.aw3S, in.aw3E));
}

// ---------- drawing collection ----------
struct DLine { int64_t seq; int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DLabel { int64_t seq; int64_t x; double y; std::string txt; COLORREF c; int style; int size; };
struct DBox { int64_t seq; int64_t x1, x2; double top, bot; COLORREF fill; int transp; bool border; std::string txt; COLORREF txtC; int txtSize; };

} // namespace orb_z11


enum InputIndex
{
	IN_HL_ON = 0, IN_HL_BSL, IN_HL_SSL, IN_HL_TF, IN_HL_STR, IN_HL_ST, IN_HL_W, IN_HL_LB, IN_HL_LBSZ,
	IN_SL_ST, IN_SL_LBSZ, IN_SL_KEEP,
	IN_AM_ON, IN_AM_C, IN_AM_S, IN_PM_ON, IN_PM_C, IN_PM_S, IN_AS_ON, IN_AS_C, IN_AS_S, IN_LO_ON, IN_LO_C, IN_LO_S,
	IN_PD_ON, IN_PD_C, IN_PW_ON, IN_PW_C, IN_DT_ON, IN_DT_C, IN_DT_MIN, IN_DT_CHART,
	IN_SM_CHART, IN_SM_NAME, IN_SM_SENS, IN_SM_MAX, IN_SM_RT, IN_SM_GAP, IN_SM_SEQ,
	IN_SM_BU_C, IN_SM_BU_W, IN_SM_BU_ST, IN_SM_BE_C, IN_SM_BE_W, IN_SM_BE_ST, IN_SM_LB, IN_SM_LB_C, IN_SM_LB_SZ, IN_SM_SYM_T,
	IN_RB_ON, IN_RB_BU, IN_RB_BU_T, IN_RB_BE, IN_RB_BE_T, IN_RB_CE, IN_RB_CE_ST, IN_RB_HTF, IN_RB_TF, IN_RB_TF_LB,
	IN_OR_ON, IN_OR_LEN, IN_OR_AS, IN_OR_LO, IN_OR_FILL, IN_OR_FILL_T, IN_OR_HC, IN_OR_MC, IN_OR_LC, IN_OR_LNC, IN_OR_ST, IN_OR_W, IN_OR_LB, IN_OR_LBSZ, IN_OR_PX, IN_OR_NOON,
	IN_FV_ON, IN_FV1_ON, IN_FV1, IN_FV2_ON, IN_FV2, IN_FV3_ON, IN_FV3, IN_FV_BU, IN_FV_BU_T, IN_FV_BE, IN_FV_BE_T, IN_FV_BRD, IN_FV_CE, IN_FV_CE_ST, IN_FV_LB_C, IN_FV_LB_SZ, IN_FV_MIN,
	IN_B1_ON, IN_B1, IN_B2_ON, IN_B2, IN_B3_ON, IN_B3, IN_B4_ON, IN_B4, IN_BI_TBL, IN_FK_ON, IN_FK_C, IN_CW_ON, IN_CW_BU, IN_CW_BE, IN_LIM, IN_SL_C, IN_BE_C, IN_TP_C, IN_MIN_RR, IN_CHK,
	IN_AL_SW, IN_AL_CW, IN_AW1_ON, IN_AW1, IN_AW2_ON, IN_AW2, IN_AW3_ON, IN_AW3,
	IN_TBL_COLOR,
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
const int SLOT_BOX_TEXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_BOX_TEXT + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 2;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 32;

SCSFExport scsf_ORBUltimatePlus_z11(SCStudyInterfaceRef sc)
{
	using namespace orb_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxText = sc.GetPersistentInt(5);
	int& r_UsedPanel = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	static const char* SIZES = "Tiny;Small;Normal;Large;Huge";
	static const char* STYLES = "Solid;Dashed;Dotted";

	if (sc.SetDefaults)
	{
		sc.GraphName = "ORB Ultimate+ z1.1";
		sc.StudyDescription = "Port of ORB Ultimate+ (Pine v6) by arleay (@arleaynt). Opening range, HTF / session liquidity, SMT, rejection blocks, HTF FVGs, HTF bias and CW trigger.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		auto yesNo = [&](int k, const char* n, int v) { sc.Input[k].Name = n; sc.Input[k].SetYesNo(v); };
		auto color = [&](int k, const char* n, COLORREF c) { sc.Input[k].Name = n; sc.Input[k].SetColor(c); };
		auto list = [&](int k, const char* n, const char* items, int idx) { sc.Input[k].Name = n; sc.Input[k].SetCustomInputStrings(items); sc.Input[k].SetCustomInputIndex(idx); };
		auto integer = [&](int k, const char* n, int v, int lo, int hi) { sc.Input[k].Name = n; sc.Input[k].SetInt(v); sc.Input[k].SetIntLimits(lo, hi); };
		auto real = [&](int k, const char* n, double v, double lo, double hi) { sc.Input[k].Name = n; sc.Input[k].SetFloat(v); sc.Input[k].SetFloatLimits(lo, hi); };
		auto text = [&](int k, const char* n, const char* v) { sc.Input[k].Name = n; sc.Input[k].SetString(v); };
		const COLORREF grey = RGB(0x78, 0x7B, 0x86);

		yesNo(IN_HL_ON, "01 HTF liquidity: enable", 1);
		color(IN_HL_BSL, "01 BSL", grey);
		color(IN_HL_SSL, "01 SSL", grey);
		list(IN_HL_TF, "01 Timeframe", TF_LIST, TFI_60);
		list(IN_HL_STR, "01 Strictness", "Sensitive;Normal;Strict", 1);
		list(IN_HL_ST, "01 Line style", STYLES, 2);
		integer(IN_HL_W, "01 Width", 1, 1, 4);
		yesNo(IN_HL_LB, "01 Labels", 1);
		list(IN_HL_LBSZ, "01 Label size", SIZES, 0);

		list(IN_SL_ST, "02 Session liquidity: line style", STYLES, 2);
		list(IN_SL_LBSZ, "02 Label size", SIZES, 0);
		yesNo(IN_SL_KEEP, "02 Preserve after mitigation", 0);
		yesNo(IN_AM_ON, "02 NY AM", 1); color(IN_AM_C, "02 NY AM color", grey); text(IN_AM_S, "02 NY AM session (HHMM-HHMM, New York)", "0930-1100");
		yesNo(IN_PM_ON, "02 NY PM", 1); color(IN_PM_C, "02 NY PM color", grey); text(IN_PM_S, "02 NY PM session (HHMM-HHMM, New York)", "1330-1600");
		yesNo(IN_AS_ON, "02 Asia", 1); color(IN_AS_C, "02 Asia color", grey); text(IN_AS_S, "02 Asia session (HHMM-HHMM, New York)", "2000-0000");
		yesNo(IN_LO_ON, "02 London", 1); color(IN_LO_C, "02 London color", grey); text(IN_LO_S, "02 London session (HHMM-HHMM, New York)", "0200-0500");
		yesNo(IN_PD_ON, "02 PDH / PDL", 1); color(IN_PD_C, "02 PDH / PDL color", grey);
		yesNo(IN_PW_ON, "02 PWH / PWL", 1); color(IN_PW_C, "02 PWH / PWL color", grey);
		yesNo(IN_DT_ON, "02 DATA H / L", 1); color(IN_DT_C, "02 DATA color", grey);
		real(IN_DT_MIN, "02 DATA min wick (pts)", 10.0, 0, 1000000);
		integer(IN_DT_CHART, "02 DATA 1-minute chart number (0 = none, Sierra only)", 0, 0, 10000);

		integer(IN_SM_CHART, "03 SMT comparison chart number (0 = off, Sierra only)", 0, 0, 10000);
		text(IN_SM_NAME, "03 Pair name for labels (Sierra only)", "ES");
		list(IN_SM_SENS, "03 Sensitivity", "Sensitive;Normal;Strict", 1);
		integer(IN_SM_MAX, "03 Max visible", 5, 1, 50);
		yesNo(IN_SM_RT, "03 Real-time SMTs", 0);
		yesNo(IN_SM_GAP, "03 Gap SMTs", 0);
		yesNo(IN_SM_SEQ, "03 Sequential SMTs", 0);
		color(IN_SM_BU_C, "03 Bullish", RGB(0x5D, 0x60, 0x6B));
		integer(IN_SM_BU_W, "03 Bullish width", 1, 1, 4);
		list(IN_SM_BU_ST, "03 Bullish style", STYLES, 0);
		color(IN_SM_BE_C, "03 Bearish", RGB(0x5D, 0x60, 0x6B));
		integer(IN_SM_BE_W, "03 Bearish width", 1, 1, 4);
		list(IN_SM_BE_ST, "03 Bearish style", STYLES, 0);
		yesNo(IN_SM_LB, "03 Labels", 1);
		color(IN_SM_LB_C, "03 Label color", RGB(0x5D, 0x60, 0x6B));
		list(IN_SM_LB_SZ, "03 Label size", SIZES, 0);
		yesNo(IN_SM_SYM_T, "03 Show symbol", 1);

		yesNo(IN_RB_ON, "04 Rejection blocks: enable", 1);
		color(IN_RB_BU, "04 Bullish", RGB(0x08, 0x99, 0x81));
		integer(IN_RB_BU_T, "04 Bullish transparency (0-100)", 82, 0, 100);
		color(IN_RB_BE, "04 Bearish", RGB(0xF2, 0x36, 0x45));
		integer(IN_RB_BE_T, "04 Bearish transparency (0-100)", 82, 0, 100);
		yesNo(IN_RB_CE, "04 50% (CE) line", 1);
		list(IN_RB_CE_ST, "04 CE style", STYLES, 1);
		yesNo(IN_RB_HTF, "04 Project from HTF", 0);
		list(IN_RB_TF, "04 HTF", TF_LIST, TFI_15);
		yesNo(IN_RB_TF_LB, "04 HTF box timeframe label", 1);

		yesNo(IN_OR_ON, "05 Opening range: enable", 1);
		list(IN_OR_LEN, "05 Range", "15m;5m", 0);
		yesNo(IN_OR_AS, "05 Asia ORB", 0);
		yesNo(IN_OR_LO, "05 London ORB", 0);
		color(IN_OR_FILL, "05 Fill", RGB(0x29, 0x62, 0xFF));
		integer(IN_OR_FILL_T, "05 Fill transparency (0-100)", 88, 0, 100);
		color(IN_OR_HC, "05 High", RGB(0x08, 0x99, 0x81));
		color(IN_OR_MC, "05 50%", grey);
		color(IN_OR_LC, "05 Low", RGB(0xF2, 0x36, 0x45));
		color(IN_OR_LNC, "05 Line", RGB(0x43, 0x46, 0x51));
		list(IN_OR_ST, "05 Line style", STYLES, 0);
		integer(IN_OR_W, "05 Line width", 1, 1, 4);
		yesNo(IN_OR_LB, "05 Labels", 1);
		list(IN_OR_LBSZ, "05 Label size", SIZES, 0);
		yesNo(IN_OR_PX, "05 Show prices", 0);
		yesNo(IN_OR_NOON, "05 Remove ORB after 12:00 ET", 1);

		yesNo(IN_FV_ON, "06 HTF FVGs: enable", 1);
		yesNo(IN_FV1_ON, "06 FVG 1", 1); list(IN_FV1, "06 FVG 1 timeframe", TF_LIST, TFI_15);
		yesNo(IN_FV2_ON, "06 FVG 2", 1); list(IN_FV2, "06 FVG 2 timeframe", TF_LIST, TFI_60);
		yesNo(IN_FV3_ON, "06 FVG 3", 1); list(IN_FV3, "06 FVG 3 timeframe", TF_LIST, TFI_240);
		color(IN_FV_BU, "06 Bullish", RGB(0x08, 0x99, 0x81));
		integer(IN_FV_BU_T, "06 Bullish transparency (0-100)", 75, 0, 100);
		color(IN_FV_BE, "06 Bearish", RGB(0xF2, 0x36, 0x45));
		integer(IN_FV_BE_T, "06 Bearish transparency (0-100)", 75, 0, 100);
		yesNo(IN_FV_BRD, "06 Border", 0);
		yesNo(IN_FV_CE, "06 50% (CE) line", 0);
		list(IN_FV_CE_ST, "06 CE style", STYLES, 1);
		color(IN_FV_LB_C, "06 Label", RGB(0x43, 0x46, 0x51));
		list(IN_FV_LB_SZ, "06 Label size", SIZES, 0);
		real(IN_FV_MIN, "06 Min gap size (pts)", 0.0, 0, 1000000);

		yesNo(IN_B1_ON, "07 Bias 1", 1); list(IN_B1, "07 Bias 1 timeframe", TF_LIST, TFI_W);
		yesNo(IN_B2_ON, "07 Bias 2", 1); list(IN_B2, "07 Bias 2 timeframe", TF_LIST, TFI_D);
		yesNo(IN_B3_ON, "07 Bias 3", 1); list(IN_B3, "07 Bias 3 timeframe", TF_LIST, TFI_240);
		yesNo(IN_B4_ON, "07 Bias 4", 1); list(IN_B4, "07 Bias 4 timeframe", TF_LIST, TFI_60);
		yesNo(IN_BI_TBL, "07 Bias table", 1);
		yesNo(IN_FK_ON, "07 ORB Fakeout", 1); color(IN_FK_C, "07 Fakeout color", grey);
		yesNo(IN_CW_ON, "07 CW Trigger", 1);
		color(IN_CW_BU, "07 CW bullish", RGB(0x08, 0x99, 0x81));
		color(IN_CW_BE, "07 CW bearish", RGB(0xF2, 0x36, 0x45));
		yesNo(IN_LIM, "07 Limit lines (SL / BE / TP)", 1);
		color(IN_SL_C, "07 SL", RGB(0xF2, 0x36, 0x45));
		color(IN_BE_C, "07 BE", RGB(0xFF, 0x98, 0x00));
		color(IN_TP_C, "07 TP", RGB(0x08, 0x99, 0x81));
		yesNo(IN_MIN_RR, "07 Min RR for TP levels", 1);
		yesNo(IN_CHK, "07 Setup Checklist", 1);

		yesNo(IN_AL_SW, "08 Alert: session liquidity sweep", 1);
		yesNo(IN_AL_CW, "08 Alert: CW entry", 1);
		yesNo(IN_AW1_ON, "08 Window 1", 1); text(IN_AW1, "08 Window 1 (HHMM-HHMM, New York)", "0930-1200");
		yesNo(IN_AW2_ON, "08 Window 2", 0); text(IN_AW2, "08 Window 2 (HHMM-HHMM, New York)", "1330-1600");
		yesNo(IN_AW3_ON, "08 Window 3", 0); text(IN_AW3, "08 Window 3 (HHMM-HHMM, New York)", "0200-0500");

		color(IN_TBL_COLOR, "09 Table text color (Sierra only)", RGB(0xFF, 0xFF, 0xFF));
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
	auto sz = [&](int k) { return FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[k].GetIndex()))]; };
	auto st = [&](int k) { int x = (int)sc.Input[k].GetIndex(); return x == 1 ? 1 : x == 2 ? 2 : 0; };   // 0 solid, 1 dashed, 2 dotted
	auto tf = [&](int k) { return (std::min)(TF_COUNT - 1, (std::max)(0, (int)sc.Input[k].GetIndex())); };
	auto yn = [&](int k) { return sc.Input[k].GetYesNo() != 0; };
	auto col = [&](int k) { return sc.Input[k].GetColor(); };
	auto ses = [&](int k, int defSt, int defEn, int& s, int& e) { ParseSession(sc.Input[k].GetString(), defSt, defEn, s, e); };

	Inputs in;
	in.hlOn = yn(IN_HL_ON); in.hlBsl = col(IN_HL_BSL); in.hlSsl = col(IN_HL_SSL); in.hlTf = tf(IN_HL_TF);
	{ int x = (int)sc.Input[IN_HL_STR].GetIndex(); in.hlN = x == 0 ? 1 : x == 2 ? 3 : 2; }
	in.hlSt = st(IN_HL_ST); in.hlW = sc.Input[IN_HL_W].GetInt(); in.hlLb = yn(IN_HL_LB); in.hlLbSz = sz(IN_HL_LBSZ);
	in.slSt = st(IN_SL_ST); in.slLbSz = sz(IN_SL_LBSZ); in.slKeep = yn(IN_SL_KEEP);
	in.amOn = yn(IN_AM_ON); in.amC = col(IN_AM_C); ses(IN_AM_S, ((9) * 3600 + ( 30) * 60 + ( 0)), ((11) * 3600 + ( 0) * 60 + ( 0)), in.amS, in.amE);
	in.pmOn = yn(IN_PM_ON); in.pmC = col(IN_PM_C); ses(IN_PM_S, ((13) * 3600 + ( 30) * 60 + ( 0)), ((16) * 3600 + ( 0) * 60 + ( 0)), in.pmS, in.pmE);
	in.asOn = yn(IN_AS_ON); in.asC = col(IN_AS_C); ses(IN_AS_S, ((20) * 3600 + ( 0) * 60 + ( 0)), 0, in.asS, in.asE);
	in.loOn = yn(IN_LO_ON); in.loC = col(IN_LO_C); ses(IN_LO_S, ((2) * 3600 + ( 0) * 60 + ( 0)), ((5) * 3600 + ( 0) * 60 + ( 0)), in.loS, in.loE);
	in.pdOn = yn(IN_PD_ON); in.pdC = col(IN_PD_C); in.pwOn = yn(IN_PW_ON); in.pwC = col(IN_PW_C);
	in.dtOn = yn(IN_DT_ON); in.dtC = col(IN_DT_C); in.dtMin = sc.Input[IN_DT_MIN].GetFloat(); in.dtChart = sc.Input[IN_DT_CHART].GetInt();
	in.smChart = sc.Input[IN_SM_CHART].GetInt(); in.pairNm = sc.Input[IN_SM_NAME].GetString();
	{ int x = (int)sc.Input[IN_SM_SENS].GetIndex(); in.smN = x == 0 ? 1 : x == 2 ? 6 : 4; }
	in.smMax = sc.Input[IN_SM_MAX].GetInt(); in.smRt = yn(IN_SM_RT); in.smGap = yn(IN_SM_GAP); in.smSeq = yn(IN_SM_SEQ);
	in.smBuC = col(IN_SM_BU_C); in.smBuW = sc.Input[IN_SM_BU_W].GetInt(); in.smBuSt = st(IN_SM_BU_ST);
	in.smBeC = col(IN_SM_BE_C); in.smBeW = sc.Input[IN_SM_BE_W].GetInt(); in.smBeSt = st(IN_SM_BE_ST);
	in.smLb = yn(IN_SM_LB); in.smLbC = col(IN_SM_LB_C); in.smLbSz = sz(IN_SM_LB_SZ); in.smSymT = yn(IN_SM_SYM_T);
	in.rbOn = yn(IN_RB_ON); in.rbBu = col(IN_RB_BU); in.rbBuT = sc.Input[IN_RB_BU_T].GetInt(); in.rbBe = col(IN_RB_BE); in.rbBeT = sc.Input[IN_RB_BE_T].GetInt();
	in.rbCe = yn(IN_RB_CE); in.rbCeSt = st(IN_RB_CE_ST); in.rbHtf = yn(IN_RB_HTF); in.rbTf = tf(IN_RB_TF); in.rbTfLb = yn(IN_RB_TF_LB);
	in.orOn = yn(IN_OR_ON); in.orLen = (int)sc.Input[IN_OR_LEN].GetIndex() == 1 ? 5 : 15; in.orAs = yn(IN_OR_AS); in.orLo = yn(IN_OR_LO);
	in.orFill = col(IN_OR_FILL); in.orFillT = sc.Input[IN_OR_FILL_T].GetInt();
	in.orHc = col(IN_OR_HC); in.orMc = col(IN_OR_MC); in.orLc = col(IN_OR_LC); in.orLnC = col(IN_OR_LNC);
	in.orSt = st(IN_OR_ST); in.orW = sc.Input[IN_OR_W].GetInt(); in.orLb = yn(IN_OR_LB); in.orLbSz = sz(IN_OR_LBSZ); in.orPx = yn(IN_OR_PX); in.orNoon = yn(IN_OR_NOON);
	in.fvOn = yn(IN_FV_ON);
	in.fvOnK[0] = yn(IN_FV1_ON); in.fvTf[0] = tf(IN_FV1);
	in.fvOnK[1] = yn(IN_FV2_ON); in.fvTf[1] = tf(IN_FV2);
	in.fvOnK[2] = yn(IN_FV3_ON); in.fvTf[2] = tf(IN_FV3);
	in.fvBu = col(IN_FV_BU); in.fvBuT = sc.Input[IN_FV_BU_T].GetInt(); in.fvBe = col(IN_FV_BE); in.fvBeT = sc.Input[IN_FV_BE_T].GetInt();
	in.fvBrd = yn(IN_FV_BRD); in.fvCe = yn(IN_FV_CE); in.fvCeSt = st(IN_FV_CE_ST); in.fvLbC = col(IN_FV_LB_C); in.fvLbSz = sz(IN_FV_LB_SZ); in.fvMin = sc.Input[IN_FV_MIN].GetFloat();
	in.bOn[0] = yn(IN_B1_ON); in.bTf[0] = tf(IN_B1);
	in.bOn[1] = yn(IN_B2_ON); in.bTf[1] = tf(IN_B2);
	in.bOn[2] = yn(IN_B3_ON); in.bTf[2] = tf(IN_B3);
	in.bOn[3] = yn(IN_B4_ON); in.bTf[3] = tf(IN_B4);
	in.biTbl = yn(IN_BI_TBL); in.fkOn = yn(IN_FK_ON); in.fkC = col(IN_FK_C);
	in.cwOn = yn(IN_CW_ON); in.cwBu = col(IN_CW_BU); in.cwBe = col(IN_CW_BE);
	in.lim = yn(IN_LIM); in.slC = col(IN_SL_C); in.beC = col(IN_BE_C); in.tpC = col(IN_TP_C); in.minRR = yn(IN_MIN_RR); in.chk = yn(IN_CHK);
	in.alSw = yn(IN_AL_SW); in.alCw = yn(IN_AL_CW);
	in.aw1On = yn(IN_AW1_ON); ses(IN_AW1, ((9) * 3600 + ( 30) * 60 + ( 0)), ((12) * 3600 + ( 0) * 60 + ( 0)), in.aw1S, in.aw1E);
	in.aw2On = yn(IN_AW2_ON); ses(IN_AW2, ((13) * 3600 + ( 30) * 60 + ( 0)), ((16) * 3600 + ( 0) * 60 + ( 0)), in.aw2S, in.aw2E);
	in.aw3On = yn(IN_AW3_ON); ses(IN_AW3, ((2) * 3600 + ( 0) * 60 + ( 0)), ((5) * 3600 + ( 0) * 60 + ( 0)), in.aw3S, in.aw3E);
	const COLORREF tblColor = col(IN_TBL_COLOR);

	const int tfSec = sc.SecondsPerBar;
	const bool chartOk = tfSec > 0;
	const int64_t tfMs = (int64_t)tfSec * 1000;

	// ---- other charts (SMT pair, DATA 1-minute) ----
	Ext X;
	if (in.smChart > 0)
	{
		X.smChartNo = in.smChart;
		sc.GetChartBaseData(in.smChart, X.pair);
		sc.GetChartDateTimeArray(in.smChart, X.pairDT);
		X.pairN = X.pairDT.GetArraySize();
		X.pairOk = X.pairN > 0;
	}
	if (in.dtChart > 0)
	{
		X.dtChartNo = in.dtChart;
		sc.GetChartBaseData(in.dtChart, X.data);
		sc.GetChartDateTimeArray(in.dtChart, X.dataDT);
		X.dataN = X.dataDT.GetArraySize();
		X.dataOk = X.dataN > 0;
	}

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset(in.bTf, in.hlTf, in.rbTf, in.fvTf);

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };

	// ---- closed bars, committed once each ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed && chartOk; ++i)
	{
		S.lastDone = i;
		BarOut out;
		Step(sc, S, in, X, i, true, out);
		if (i == lastClosed && !sc.IsFullRecalculation && out.alWin)
		{
			if (in.alSw && out.swHit)
			{
				SCString msg;
				msg.Format("%s \xC2\xB7 Session liquidity swept: %s at %s", sc.Symbol.GetChars(), out.swTxt.c_str(), price(sc.Close[i]).c_str());
				sc.SetAlert(1, i, msg);
			}
			if (in.alCw && (out.cwL || out.cwS))
			{
				SCString msg;
				msg.Format("%s \xC2\xB7 %s entry at %s \xC2\xB7 Grade %s", sc.Symbol.GetChars(), out.cwL ? "CW+ long" : "CW- short", price(sc.Close[i]).c_str(), S.gGr.c_str());
				sc.SetAlert(1, i, msg);
			}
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

	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DBox> boxes;
	std::string panelTop, panelBottom;

	if (chartOk && S.lastDone == last - 1)
	{
		// ---- the forming bar runs on a copy of the state (Pine rolls it back each tick) ----
		State T = S;
		BarOut out;
		Step(sc, T, in, X, last, false, out);

		const int64_t time = T.tHist.back();
		const int64_t rx = time + 3 * tfMs;
		const double close = sc.Close[last];

		// levels (extended to rx at the last bar) and kept levels
		for (const Lvl& l : T.lvls)
		{
			COLORREF c = LvlColor(in, l.kind, l.side);
			bool hl = l.kind == 0;
			lines.push_back(DLine{ l.seqLn, l.t, rx, l.y, l.y, c, hl ? in.hlSt : in.slSt, hl ? in.hlW : 1 });
			if (l.hasLb)
				labels.push_back(DLabel{ l.seqLb, rx, l.y, l.txt, c, ST_LEFT, hl ? in.hlLbSz : in.slLbSz });
		}
		for (const Kept& l : T.kept)
		{
			COLORREF c = LvlColor(in, l.kind, l.side);
			lines.push_back(DLine{ l.seqLn, l.t, l.x2, l.y, l.y, c, in.slSt, 1 });
			if (l.hasLb)
				labels.push_back(DLabel{ l.seqLb, l.x2, l.y, l.txt, c, ST_LEFT, in.slLbSz });
		}

		// SMT lines
		for (const SmtD& s : T.smts)
		{
			lines.push_back(DLine{ s.seqLn, s.x1, s.x2, s.y1, s.y2, s.d == 1 ? in.smBuC : in.smBeC, s.d == 1 ? in.smBuSt : in.smBeSt, s.d == 1 ? in.smBuW : in.smBeW });
			if (s.hasLb)
				labels.push_back(DLabel{ s.seqLb, s.x2, s.y2, s.txt, in.smLbC, s.d == 1 ? ST_UP : ST_DOWN, in.smLbSz });
		}
		// real-time SMT (Pine barstate.islast)
		if (in.smRt && T.pOkCur)
		{
			const double low = sc.Low[last], high = sc.High[last];
			const std::string tx = std::string("SMT") + (in.smSymT ? " w/ " + in.pairNm : "");
			if (!naD(T.lPl) && !naD(T.lPpl) && ((low < T.lPl && T.pLCur >= T.lPpl) || (low > T.lPl && T.pLCur < T.lPpl)))
			{
				lines.push_back(DLine{ T.seq++, T.lPlT, time, T.lPl, low, in.smBuC, 1, in.smBuW });
				if (in.smLb) labels.push_back(DLabel{ T.seq++, time, low, tx, in.smLbC, ST_UP, in.smLbSz });
			}
			if (!naD(T.lPh) && !naD(T.lPph) && ((high > T.lPh && T.pHCur <= T.lPph) || (high < T.lPh && T.pHCur > T.lPph)))
			{
				lines.push_back(DLine{ T.seq++, T.lPhT, time, T.lPh, high, in.smBeC, 1, in.smBeW });
				if (in.smLb) labels.push_back(DLabel{ T.seq++, time, high, tx, in.smLbC, ST_DOWN, in.smLbSz });
			}
		}

		// rejection blocks (extended to rx)
		for (const Zone& z : T.rbs)
		{
			COLORREF c = z.dir == 1 ? in.rbBu : in.rbBe;
			boxes.push_back(DBox{ z.seqBx, z.t, rx, z.top, z.bot, c, z.dir == 1 ? in.rbBuT : in.rbBeT, false, z.tag, c, 7 });
			if (z.hasCe)
				lines.push_back(DLine{ z.seqCe, z.t, rx, (z.top + z.bot) / 2, (z.top + z.bot) / 2, c, in.rbCeSt, 1 });
		}

		// HTF FVGs: nearest gap per timeframe and side (Pine barstate.islast)
		for (int s = 0; s < 3; ++s)
		{
			bool fvShow = in.fvOn && in.fvOnK[s] && TF_SEC[in.fvTf[s]] > tfSec;
			if (!fvShow) continue;
			for (int d : { 1, -1 })
			{
				int bi = -1;
				double bd = NA_D;
				for (int j = 0; j < (int)T.gaps.size(); ++j)
				{
					const Zone& z = T.gaps[j];
					if (z.src == s && z.dir == d)
					{
						double dist = std::fabs(close - (z.top + z.bot) / 2);
						if (naD(bd) || dist < bd) { bd = dist; bi = j; }
					}
				}
				if (bi >= 0)
				{
					const Zone& z = T.gaps[bi];
					COLORREF c = d == 1 ? in.fvBu : in.fvBe;
					boxes.push_back(DBox{ T.seq++, z.t, rx, z.top, z.bot, c, d == 1 ? in.fvBuT : in.fvBeT, in.fvBrd, TfShort(in.fvTf[s]) + " FVG", in.fvLbC, in.fvLbSz });
					if (in.fvCe)
						lines.push_back(DLine{ T.seq++, z.t, rx, (z.top + z.bot) / 2, (z.top + z.bot) / 2, c, in.fvCeSt, 1 });
				}
			}
		}

		// opening ranges: history (frozen) and the active one (extended to rx)
		auto drawOr = [&](const OrDraw& o, int64_t x2) {
			boxes.push_back(DBox{ o.seq, o.t, x2, o.h, o.l, in.orFill, in.orFillT, false, "", in.orFill, 7 });
			lines.push_back(DLine{ o.seq + 1, o.t, x2, o.h, o.h, in.orLnC, in.orSt, in.orW });
			lines.push_back(DLine{ o.seq + 2, o.t, x2, o.m, o.m, in.orMc, in.orSt, in.orW });
			lines.push_back(DLine{ o.seq + 3, o.t, x2, o.l, o.l, in.orLnC, in.orSt, in.orW });
			if (o.hasLb)
			{
				labels.push_back(DLabel{ o.seq + 4, x2, o.h, "ORH" + (in.orPx ? " " + price(o.h) : ""), in.orHc, ST_LEFT, in.orLbSz });
				labels.push_back(DLabel{ o.seq + 5, x2, o.m, "50%" + (in.orPx ? " " + price(o.m) : ""), in.orMc, ST_LEFT, in.orLbSz });
				labels.push_back(DLabel{ o.seq + 6, x2, o.l, "ORL" + (in.orPx ? " " + price(o.l) : ""), in.orLc, ST_LEFT, in.orLbSz });
			}
		};
		for (const OrDraw& o : T.orHist)
			drawOr(o, o.x2);
		if (T.orHas)
			drawOr(T.orCur, T.orAct ? rx : T.orCur.x2);

		// fakeouts and CW entries
		for (const Fake& f : T.fakes)
			labels.push_back(DLabel{ f.seq, f.t, f.y, "Fakeout", in.fkC, ST_RIGHT, 9 });
		for (const Cw& w : T.cws)
		{
			COLORREF cc = w.fd == 1 ? in.cwBu : in.cwBe;
			lines.push_back(DLine{ w.seq, w.t, w.x2, w.en, w.en, cc, 0, 3 });
			labels.push_back(DLabel{ w.seq + 1, w.x2, w.en, w.fd == 1 ? "CW+" : "CW-", cc, ST_LEFT, 11 });
			if (w.lim)
			{
				lines.push_back(DLine{ w.seq + 2, w.slT, w.x2, w.sl, w.sl, in.slC, 2, 1 });
				labels.push_back(DLabel{ w.seq + 3, w.x2, w.sl, "SL", in.slC, ST_LEFT, 9 });
				lines.push_back(DLine{ w.seq + 4, w.beT, w.x2, w.be, w.be, in.beC, 2, 1 });
				labels.push_back(DLabel{ w.seq + 5, w.x2, w.be, "BE", in.beC, ST_LEFT, 9 });
				lines.push_back(DLine{ w.seq + 6, w.tp1T, w.x2, w.tp1, w.tp1, in.tpC, 2, 1 });
				labels.push_back(DLabel{ w.seq + 7, w.x2, w.tp1, "TP1", in.tpC, ST_LEFT, 9 });
				lines.push_back(DLine{ w.seq + 8, w.tp2T, w.x2, w.tp2, w.tp2, in.tpC, 2, 1 });
				labels.push_back(DLabel{ w.seq + 9, w.x2, w.tp2, "TP2", in.tpC, ST_LEFT, 9 });
			}
		}

		// tables
		auto row = [](const std::string& k, const std::string& v, size_t w) -> std::string {
			std::string key = k;
			while (key.size() < w) key += ' ';
			return key + "  " + v + "\n";
		};
		auto stTx = [](int s) -> std::string { return s == 1 ? "Bullish" : s == -1 ? "Bearish" : "Neutral"; };
		if (in.biTbl)
		{
			panelTop = row("Timeframe", "State", 9);
			for (int k = 0; k < 4; ++k)
				if (in.bOn[k])
					panelTop += row(TfLong(in.bTf[k]), stTx(T.bsCur[k]), 9);
			panelTop += row("Overall", stTx(T.biasCur), 9);
		}
		if (in.chk && in.cwOn)
		{
			const char* gk[6] = { "Grade", "HTF Bias", "SMT", "Rejection Block", "HTF FVG", "Liquidity Sweep" };
			const std::string gv[6] = { T.gGr, T.gBi, T.gSmt, T.gRb, T.gFvg, T.gSwp };
			for (int k = 0; k < 6; ++k)
			{
				std::string key = gk[k];
				while (key.size() < 15) key = " " + key;   // Pine text_halign right
				panelBottom += key + "  " + gv[k] + "\n";
			}
		}
	}

	// ---- emit drawings (keep the newest ones by creation order, like Pine) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	auto lineStyle = [](int s) { return s == 0 ? LINESTYLE_SOLID : s == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };
	std::stable_sort(lines.begin(), lines.end(), [](const DLine& a, const DLine& b) { return a.seq < b.seq; });
	std::stable_sort(labels.begin(), labels.end(), [](const DLabel& a, const DLabel& b) { return a.seq < b.seq; });
	std::stable_sort(boxes.begin(), boxes.end(), [](const DBox& a, const DBox& b) { return a.seq < b.seq; });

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
		t.LineStyle = (SubgraphLineStyles)(lineStyle(l.st));
		sc.UseTool(t);
		++usedLines;
	}

	int usedBoxes = 0, usedBoxText = 0;
	for (int k = (std::max)(0, (int)boxes.size() - MAX_BOXES); k < (int)boxes.size(); ++k)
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
		t.Color = b.fill;   // no Pine border: the border takes the fill colour; with border it is the opaque fill colour
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = b.border ? 1 : 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
		if (!b.txt.empty())
		{
			// Pine box text, right aligned, vertically centred
			s_UseTool x;
			x.Clear();
			x.ChartNumber = sc.ChartNumber;
			x.DrawingType = DRAWING_TEXT;
			x.LineNumber = lineBase + SLOT_BOX_TEXT + usedBoxText;
			x.AddMethod = UTAM_ADD_OR_ADJUST;
			x.AddAsUserDrawnDrawing = 0;
			x.Region = sc.GraphRegion;
			x.BeginDateTime = toChart(b.x2);
			x.BeginValue = (b.top + b.bot) / 2;
			x.Text = b.txt.c_str();
			x.Color = b.txtC;
			x.FontSize = b.txtSize;
			x.FontFace = "Consolas";
			x.TransparentLabelBackground = 1;
			x.TextAlignment = DT_RIGHT | DT_VCENTER;
			sc.UseTool(x);
			++usedBoxText;
		}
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
		t.TransparentLabelBackground = 1;   // Pine label colour is na
		t.TextAlignment = g.style == ST_LEFT ? (DT_LEFT | DT_VCENTER) : g.style == ST_RIGHT ? (DT_RIGHT | DT_VCENTER) : g.style == ST_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- tables (Pine table.new at top_right and bottom_right) ----
	int usedPanel = 0;
	const std::string panels[2] = { panelTop, panelBottom };
	for (int p = 0; p < 2; ++p)
	{
		if (panels[p].empty())
		{
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + SLOT_PANEL + p);
			continue;
		}
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL + p;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		t.BeginDateTime = 98.0;                   // horizontal position in % of the chart width
		t.BeginValue = p == 0 ? 98.0 : 2.0;       // vertical position in % of the region height
		t.TextAlignment = DT_RIGHT | (p == 0 ? DT_TOP : DT_BOTTOM);
		t.Text = panels[p].c_str();
		t.Color = tblColor;
		t.FontSize = 9;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedPanel = 2;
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
	sweep(SLOT_BOX_TEXT, usedBoxText, r_UsedBoxText, MAX_BOXES);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedBoxText = usedBoxText;
	r_UsedPanel = usedPanel;
}
