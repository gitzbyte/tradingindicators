#include "sierrachart.h"
SCDLLName("2022 Model Pro+ z1.1")

/*
  2022 Model Pro+  -  Sierra Chart ACSIL port, version z1.1

  Original: "2022 Model Pro+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/2022-model-pro/2022-model-pro.pine in this repository.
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
                         transparency (85, as in Pine) is now set with
                         sc.SetChartStudyTransparencyLevel when the study
                         loads or the chartbook opens.
                       - Alerts now pass the bar index to sc.SetAlert, so
                         they fire on the bar that triggered them (the study
                         loops over bars itself, and the short form uses
                         sc.Index).
                       - New York date and minute are now computed from
                         whole seconds, so a bar at exactly 00:00 New York
                         no longer lands on the previous day (new day and
                         Asia end were one bar late).
                       - Contract sizing no longer divides by a zero point
                         value; the entry tag shows "NaN contracts" as Pine
                         shows na.

  How the port maps the Pine script
    - The Pine script runs on every bar with no confirmed-bar gate. Closed bars
      are processed once, in order, on the persistent state; the forming bar is
      processed on a copy of that state on every update (Pine's realtime
      rollback), and the chart shows the copy.
    - Pine drawings are kept in a virtual drawing table with the same handles,
      "na" checks and garbage collection of the oldest object past 500 lines /
      labels / boxes, then copied to Sierra drawings after each update.
    - Pivots, ta.highest/lowest, ta.barssince, sessions (New York time) and the
      5m / 15m / 1H / 4H gap timeframes (Pine timeframe.change) are computed from
      the chart's own bars.

  Differences from the Pine version
    - SMT / ES alignment: Pine reads ES1! (or NQ1!) with request.security. Sierra
      reads the open / high / low / close of another chart in the same chartbook
      ("SMT comparison chart number", bars matched by time with
      GetContainingIndexForDateTimeIndex). With no comparison chart (0) SMT is
      never detected and "Only display setups when ES is aligned" is skipped.
      The "Automatic / Manual" symbol choice only names the asset in the
      checklist (input "SMT asset name", blank = automatic: NQ when the chart
      symbol starts with "ES" / "MES", standing in for syminfo.root, else ES).
    - Higher timeframe buckets follow UTC-epoch boundaries; TradingView's 4H bars
      start at the exchange session open, so 4H gaps can differ.
    - ta.pivothigh/low: the centre bar must be strictly higher (lower) than every
      other bar of the window. Tie handling of TradingView is undocumented.
    - Inputs: sessions are "hhmm-hhmm" text in New York time (all days);
      "Alignment timeframe" is minutes (0 = Automatic); the eleven custom alert
      message inputs are dropped (Pine default texts are used), the unused
      "Show Potential Breaker Blocks" input is dropped, box transparency inputs
      replace the colour alpha (the CTF transparency also applies to the Silver
      Bullet fill) and the checklist header colours are dropped, all to stay
      within Sierra's 128 inputs.
    - Line colours with alpha (liquidity 30%) and the watermark alpha are drawn
      opaque. Box borders are drawn opaque.
    - Tables: the watermark and the checklist are fixed-position text drawings
      (Consolas). Row sizes, cell backgrounds and header colours are not
      reproduced; the checklist marks are "Yes" / "No" instead of emoji.
      syminfo.ticker is Sierra's chart symbol.
    - The HTF box text is a separate text drawing at the box's bottom-right.
    - Macro shading uses the transparent background draw style at 85%
      (study Transparency Level, set to 85 each time the study loads, so a
      level changed in Study Settings lasts until the chartbook is reopened).
    - Alerts: Sierra alerts on the bar close (Pine alert.freq_once_per_bar_close),
      only for the newest closed bar; never on history.
    - Contract sizing uses Sierra's currency value per point
      (sc.CurrencyValuePerTick / sc.TickSize) for syminfo.pointvalue.
    - The chart must be time-based (seconds per bar > 0).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <climits>
#include <limits>
#include <unordered_map>

namespace m2022_z11 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
const int64_t NA_T = INT64_MIN;
const int NA_I = INT_MIN;
const int64_t NO_ID = -1;
inline bool naD(double v) { return std::isnan(v); }

// ---------- virtual drawing table (Pine line / label / box objects) ----------

enum { K_LINE = 0, K_LABEL = 1, K_BOX = 2 };
enum { LS_SOLID = 0, LS_DASHED = 1, LS_DOTTED = 2 };
enum { LB_LEFT = 0, LB_UP, LB_DOWN };

struct VObj
{
	int kind = K_LINE;
	int x1 = 0, x2 = 0;
	double y1 = 0, y2 = 0;
	COLORREF col = 0;      // line colour / box border colour
	bool border = true;    // box border drawn (Pine border_color na -> none)
	int lstyle = LS_SOLID;
	int width = 1;
	COLORREF fill = 0;
	int fillTr = 0;
	std::string text;      // label text, box text
	COLORREF textCol = 0;
	int lbStyle = LB_LEFT;
	int size = 11;
};

struct Registry
{
	std::unordered_map<int64_t, VObj> objs;
	std::deque<int64_t> order[3];
	int alive[3] = { 0, 0, 0 };
	int maxN[3] = { 500, 500, 500 };   // Pine max_lines_count / max_labels_count / max_boxes_count
	int64_t next = 0;

	void Compact(int k)
	{
		while (!order[k].empty() && objs.find(order[k].front()) == objs.end())
			order[k].pop_front();
		if (order[k].size() > (size_t)(4 * maxN[k] + 1000))
		{
			std::deque<int64_t> keep;
			for (int64_t id : order[k])
				if (objs.find(id) != objs.end()) keep.push_back(id);
			order[k].swap(keep);
		}
	}
	int64_t Add(const VObj& o)
	{
		int64_t id = next++;
		objs[id] = o;
		order[o.kind].push_back(id);
		alive[o.kind] += 1;
		// Pine garbage collection: the oldest object of the type is deleted
		while (alive[o.kind] > maxN[o.kind] && !order[o.kind].empty())
		{
			int64_t old = order[o.kind].front();
			order[o.kind].pop_front();
			if (objs.erase(old) > 0) alive[o.kind] -= 1;
		}
		Compact(o.kind);
		return id;
	}
	VObj* Get(int64_t id)
	{
		if (id < 0) return nullptr;
		auto it = objs.find(id);
		return it == objs.end() ? nullptr : &it->second;
	}
	void Del(int64_t id)
	{
		if (id < 0) return;
		auto it = objs.find(id);
		if (it != objs.end())
		{
			alive[it->second.kind] -= 1;
			objs.erase(it);
		}
	}
};

// ---------- Pine user types ----------

struct Liq
{
	double px = NA_D;
	bool hi = false;
	std::string src;
	int bar = NA_I;
	int pri = 0;
	bool drawn = false;
	COLORREF col = 0;
	int64_t ln = NO_ID, lb = NO_ID;
};

struct GapR   // Pine type Gap
{
	int64_t id = 0;
	double top = NA_D, bot = NA_D;
	bool bull = false;
	int bar = NA_I;
	std::string tag;
};

struct Leg
{
	bool active = false, built = false;
	int swBar = NA_I;
	double ext = NA_D;
	int extBar = NA_I;
	int pri = NA_I;
	std::string src;
	double ref = NA_D;
	int refBar = NA_I;
	bool mss = false;
	int mssBar = NA_I;
	bool fvg = false, fvgSb = false;
	double fvgTop = NA_D, fvgBot = NA_D, fvgC = NA_D;
	int fvgBar = NA_I;
	bool brk = false;
	double brkTop = NA_D, brkBot = NA_D;
	int brkBar = NA_I;
	int64_t lb = NO_ID, sln = NO_ID;
};

struct Setup
{
	bool valid = false;   // false = Pine na
	int id = NA_I;
	bool isLong = false, uni = false;
	std::string sig;
	double entry = NA_D, sl = NA_D, origSl = NA_D, tp1 = NA_D, tp2 = NA_D, risk = NA_D;
	int detBar = NA_I, fillBar = NA_I, fvgBar = NA_I;
	int stage = 0;
	bool beHit = false, tp1Hit = false;
	bool ckBrk = false, ckDisc = false, ckPda = false, ckPd = false, ckSmt = false;
	std::string grade;
	int64_t lEntry = NO_ID, lSl = NO_ID, lTp1 = NO_ID, lTp2 = NO_ID, lMss = NO_ID, lSw = NO_ID;
	int64_t bEntry = NO_ID, bSl = NO_ID, bTp1 = NO_ID, bTp2 = NO_ID, bMss = NO_ID, bSw = NO_ID;
	int64_t bx = NO_ID, bkx = NO_ID;
};

struct SessV { double hi = NA_D, lo = NA_D; int hiB = NA_I, loB = NA_I; bool prevIn = false; };

struct HtfV
{
	int64_t prevBucket = NA_T;
	double ah = NA_D, al = NA_D, bh = NA_D, bl = NA_D, ch = NA_D, cl = NA_D, kh = NA_D, kl = NA_D;
	int bb = NA_I, cb = NA_I, kb = NA_I;
};

// Everything Pine keeps in `var` (rolled back on the forming bar)
struct State
{
	Registry R;
	std::vector<Liq> levels;
	std::deque<GapR> gaps;
	std::deque<double> tgtH, tgtL;
	std::deque<int> tgtHB, tgtLB;
	Leg legL, legS;
	Setup cur, lastS;
	int lastSmtBar = NA_I;
	int64_t smtLn = NO_ID, smtLb = NO_ID;
	double dHi = NA_D, dLo = NA_D; int dHiB = NA_I, dLoB = NA_I;
	int64_t moLn = NO_ID, moLb = NO_ID, o8Ln = NO_ID, o8Lb = NO_ID;
	double dtHi = NA_D, dtLo = NA_D; int dtHiB = NA_I, dtLoB = NA_I;
	double pH1 = NA_D, pEH1 = NA_D; int pHB1 = NA_I;
	double pL1 = NA_D, pEL1 = NA_D; int pLB1 = NA_I;
	int64_t hbBull = NO_ID, hbBear = NO_ID;
	int64_t hbBullId = NA_T, hbBearId = NA_T;
	int64_t pdLn = NO_ID;
	SessV sNy, sAs, sLo;
	HtfV htf[4];
	int lastEsUp = NA_I, lastEsDn = NA_I;   // ta.barssince(esBullDisp / esBearDisp)
};

// Per-bar values that depend only on the bar (not rolled back)
struct Series
{
	std::vector<int> nyMin, nyDate;
	std::vector<int64_t> tms;
	std::vector<double> eO, eH, eL, eC;
	void Size(int n)
	{
		if ((int)nyMin.size() < n)
		{
			nyMin.resize(n, 0); nyDate.resize(n, 0); tms.resize(n, 0);
			eO.resize(n, NA_D); eH.resize(n, NA_D); eL.resize(n, NA_D); eC.resize(n, NA_D);
		}
	}
};

struct Persist
{
	State S;
	Series Ser;
	int lastDone = -1;
	int64_t cacheHour = NA_T;
	double offUtc = 0, offNy = 0;
};

struct In
{
	int bias, model; bool removeLoss; int minGrade; bool onlyAligned;
	int alignTf; bool showLiq; COLORREF liqBuy, liqSell; int liqW, liqS, liqLbl;
	bool showSweeps; COLORREF sweepCol; std::string sweepTxt; int sweepW, sweepS, sweepLbl;
	bool sessLiq; int sessW, sessS, sessLbl; bool showMit; COLORREF mitCol; int mitStyle;
	bool nyamOn; COLORREF nyamCol; int nyS, nyE; bool asiaOn; COLORREF asiaCol; int asS, asE; bool lonOn; COLORREF lonCol; int loS, loE;
	bool pdOn; COLORREF pdhCol, pdlCol;
	bool mnoOn; COLORREF mnoCol; bool o830On; COLORREF o830Col; int koW, koS, koLbl;
	bool dataOn; COLORREF dataCol; int dataW, dataS, dataLbl;
	bool htfOn, htfBorder; COLORREF htfLblCol; int htfLblSize; COLORREF htfBull, htfBear; int htfTr; bool htfInclCur;
	bool ctfOn, ctfBorder; COLORREF ctfBull, ctfBear; int ctfTr;
	bool smtOn; int smtChart; std::string smtName; bool smtShowCorr; COLORREF smtCol; int smtW, smtS, smtLbl;
	bool pdLineOn; COLORREF pdCol; int pdW, pdS;
	bool brkOn, brkBorder; COLORREF brkBull, brkBear; int brkTr;
	int entryPlace; COLORREF zoneCol, longCol, shortCol; int entryW, entryLbl;
	bool mssOn; COLORREF mssCol; int mssW, mssS, mssLbl;
	bool showPrices;
	bool tp1On; COLORREF tp1Col; int tp1W, tp1S;
	bool tp2On; COLORREF tp2Col; int tp2W, tp2S;
	bool slOn; COLORREF slCol; int slW, slS;
	bool trailSL; double slBase;
	bool sizeOn; double riskUsd;
	bool alOn, alM1, alM2, alM3, alM4, alMacro, alSb, alUL, alUS, alSL, alSS, alNy, alAs, alLo;
	bool wmOn; COLORREF wmCol;
	bool chkOn, gradeOn; int chkSize; COLORREF chkCell;
};

struct Alerts { bool macro = false, sb = false, ul = false, us = false, sl = false, ss = false, ny = false, as = false, lo = false; };

inline bool InSess(int m, int s, int e)   // [start, end) in minutes, overnight when start >= end
{
	return s < e ? (m >= s && m < e) : (m >= s || m < e);
}
inline int64_t UtcMs(double utcDays) { return (int64_t)std::llround((utcDays - 25569.0) * 86400.0) * 1000; }

static std::string GradeOf(int e) { return e >= 4 ? "A+" : e == 3 ? "A" : e == 2 ? "A-" : e == 1 ? "B+" : "B"; }
static int GradeRank(const std::string& g) { return g == "A+" ? 4 : g == "A" ? 3 : g == "A-" ? 2 : g == "B+" ? 1 : 0; }
static std::string Tag(int sec)   // Pine f_tag
{
	return sec < 3600 ? "M" + std::to_string(sec / 60) : sec < 86400 ? "H" + std::to_string(sec / 3600) : "D";
}
inline bool StartsWith(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

// ---------- the engine: one Pine bar ----------

struct Eng
{
	SCStudyInterfaceRef sc;
	State* S = nullptr;
	Series& Ser;
	const In& in;
	int tfSec = 60;
	double tfMin = 1;
	int legBars = 8, n90 = 3, swL = 2;
	double mintick = 0.25, pointValue = 1.0;
	bool esAvail = false;
	// per bar
	int bar = 0;
	double O = 0, H = 0, L = 0, C = 0;
	int64_t time = 0;
	int nyMin = 0, prevNyMin = NA_I;
	bool newDay = false, inSB = false;
	double fh = NA_D, fl = NA_D, th = NA_D, tl = NA_D, sh = NA_D, sl = NA_D;
	double eq90 = NA_D, esHiWin = NA_D, esLoWin = NA_D;
	int bsEsUp = NA_I, bsEsDn = NA_I;

	Eng(SCStudyInterfaceRef s, Series& ser, const In& i) : sc(s), Ser(ser), in(i) {}

	std::string P(double p) { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); }
	std::string PxTxt(const std::string& t, double p) { return in.showPrices ? t + " " + P(p) : t; }

	// --- drawing primitives ---
	int64_t NewLine(int x1, double y1, int x2, double y2, COLORREF col, int w, int sty)
	{
		VObj o; o.kind = K_LINE; o.x1 = x1; o.y1 = y1; o.x2 = x2; o.y2 = y2; o.col = col; o.width = w; o.lstyle = sty;
		return S->R.Add(o);
	}
	int64_t NewLabel(int x, double y, const std::string& txt, int sty, COLORREF tc, int sz)
	{
		VObj o; o.kind = K_LABEL; o.x1 = x; o.y1 = y; o.text = txt; o.lbStyle = sty; o.textCol = tc; o.size = sz;
		return S->R.Add(o);
	}
	int64_t NewBox(int left, double top, int right, double bottom, bool border, COLORREF fill, int ftr)
	{
		VObj o; o.kind = K_BOX; o.x1 = left; o.y1 = top; o.x2 = right; o.y2 = bottom;
		o.border = border; o.col = fill; o.fill = fill; o.fillTr = ftr;
		return S->R.Add(o);
	}
	void SetX2(int64_t id, int x) { if (VObj* o = S->R.Get(id)) o->x2 = x; }
	void SetLX(int64_t id, int x) { if (VObj* o = S->R.Get(id)) o->x1 = x; }

	// --- liquidity levels ---
	void KillLiq(Liq& q, bool keep)
	{
		if (q.drawn)
		{
			if (keep && in.showMit)
			{
				if (VObj* o = S->R.Get(q.ln)) { o->x2 = bar; o->col = in.mitCol; o->lstyle = in.mitStyle; }
				if (VObj* o = S->R.Get(q.lb)) { o->x1 = bar; o->textCol = in.mitCol; }
			}
			else
			{
				S->R.Del(q.ln);
				S->R.Del(q.lb);
			}
		}
	}
	void AddLiq(const std::string& src, bool hi, double px, int lvBar, int pri, bool draw, COLORREF col, const std::string& txt, int w, int sty, int sz)
	{
		Liq q;
		q.px = px; q.hi = hi; q.src = src; q.bar = lvBar; q.pri = pri; q.drawn = draw; q.col = col;
		if (draw)
		{
			q.ln = NewLine(lvBar, px, bar, px, col, w, sty);
			q.lb = NewLabel(bar, px, txt, LB_LEFT, col, sz);
		}
		S->levels.push_back(q);
	}
	void DropSrc(const std::string& src)
	{
		for (int i = (int)S->levels.size() - 1; i >= 0; --i)
		{
			if (S->levels[i].src == src)
			{
				KillLiq(S->levels[i], false);
				S->levels.erase(S->levels.begin() + i);
			}
		}
	}
	void CapSrc(const std::string& src, int mx)
	{
		int cnt = 0;
		for (int i = (int)S->levels.size() - 1; i >= 0; --i)
		{
			if (S->levels[i].src == src)
			{
				cnt += 1;
				if (cnt > mx)
				{
					KillLiq(S->levels[i], false);
					S->levels.erase(S->levels.begin() + i);
				}
			}
		}
	}
	void SessLevels(const std::string& nm, const SessV& v, COLORREF col)
	{
		DropSrc(nm + ".H");
		DropSrc(nm + ".L");
		AddLiq(nm + ".H", true, v.hi, v.hiB, 3, in.sessLiq, col, nm + ".H", in.sessW, in.sessS, in.sessLbl);
		AddLiq(nm + ".L", false, v.lo, v.loB, 3, in.sessLiq, col, nm + ".L", in.sessW, in.sessS, in.sessLbl);
	}
	// Pine f_sess(): returns true on the first bar after the session
	bool Sess(SessV& v, int s, int e)
	{
		bool inS = InSess(nyMin, s, e);
		bool ended = false;
		if (inS)
		{
			if (!v.prevIn) { v.hi = H; v.lo = L; v.hiB = bar; v.loB = bar; }
			else
			{
				if (H > v.hi) { v.hi = H; v.hiB = bar; }
				if (L < v.lo) { v.lo = L; v.loB = bar; }
			}
		}
		else if (v.prevIn)
			ended = true;
		v.prevIn = inS;
		return ended;
	}
	// Pine f_htf(): three-candle gap on a higher timeframe rebuilt from chart bars
	void Htf(HtfV& v, int secs, int& dir, double& top, double& bot, int& lb)
	{
		dir = 0; top = NA_D; bot = NA_D; lb = NA_I;
		int64_t bucket = time / ((int64_t)secs * 1000);
		bool nb = v.prevBucket == NA_T || bucket != v.prevBucket;
		v.prevBucket = bucket;
		if (nb || naD(v.kh))
		{
			v.ah = v.bh; v.al = v.bl;
			v.bh = v.ch; v.bl = v.cl; v.bb = v.cb;
			v.ch = v.kh; v.cl = v.kl; v.cb = v.kb;
			v.kh = H; v.kl = L; v.kb = bar;
			if (!naD(v.ah) && !naD(v.ch))
			{
				if (v.cl > v.ah) { dir = 1; top = v.cl; bot = v.ah; lb = v.bb; }
				else if (v.ch < v.al) { dir = -1; top = v.al; bot = v.ch; lb = v.bb; }
			}
		}
		else
		{
			v.kh = (std::max)(v.kh, H);
			v.kl = (std::min)(v.kl, L);
		}
	}
	void RegGap(int dir, double top, double bot, int lb, const std::string& tag, int64_t id, bool ok)
	{
		if (ok && dir != 0 && lb != NA_I)
		{
			GapR g; g.id = id; g.top = top; g.bot = bot; g.bull = dir > 0; g.bar = lb; g.tag = tag;
			S->gaps.push_back(g);
			if (S->gaps.size() > 24) S->gaps.pop_front();
		}
	}

	// --- legs and setups ---
	void ResetLeg(Leg& g)
	{
		S->R.Del(g.lb);
		S->R.Del(g.sln);
		g.lb = NO_ID; g.sln = NO_ID;
		g.active = false; g.built = false; g.mss = false; g.fvg = false; g.fvgSb = false; g.brk = false;
		g.ref = NA_D;
	}
	void KillSetup(Setup& s)
	{
		S->R.Del(s.lEntry); S->R.Del(s.lSl); S->R.Del(s.lTp1); S->R.Del(s.lTp2); S->R.Del(s.lMss); S->R.Del(s.lSw);
		S->R.Del(s.bEntry); S->R.Del(s.bSl); S->R.Del(s.bTp1); S->R.Del(s.bTp2); S->R.Del(s.bMss); S->R.Del(s.bSw);
		S->R.Del(s.bx); S->R.Del(s.bkx);
	}
	void UpdSetup(Setup& s)
	{
		SetX2(s.lEntry, bar); SetLX(s.bEntry, bar);
		if (s.lSl != NO_ID) { SetX2(s.lSl, bar); SetLX(s.bSl, bar); }
		if (s.lTp1 != NO_ID) { SetX2(s.lTp1, bar); SetLX(s.bTp1, bar); }
		if (s.lTp2 != NO_ID) { SetX2(s.lTp2, bar); SetLX(s.bTp2, bar); }
		if (s.bx != NO_ID) SetX2(s.bx, bar);
	}
	bool PdaFor(const Leg& g, bool isLong)
	{
		bool ok = false;
		double ex = isLong ? g.ext : -g.ext;
		for (const GapR& gp : S->gaps)
		{
			double w = gp.top - gp.bot;
			if (isLong && gp.bull && ex <= gp.top && ex >= gp.bot - w) ok = true;
			if (!isLong && !gp.bull && ex >= gp.bot && ex <= gp.top + w) ok = true;
		}
		return ok;
	}
	// mirrored series of the leg (Pine h/l/c/o inside stepLeg); na before the first bar
	double sH(bool lg, int k) { int b = bar - k; return b < 0 ? NA_D : lg ? (double)sc.High[b] : -(double)sc.Low[b]; }
	double sL(bool lg, int k) { int b = bar - k; return b < 0 ? NA_D : lg ? (double)sc.Low[b] : -(double)sc.High[b]; }
	double sC(bool lg, int k) { int b = bar - k; return b < 0 ? NA_D : lg ? (double)sc.Close[b] : -(double)sc.Close[b]; }
	double sO(bool lg, int k) { int b = bar - k; return b < 0 ? NA_D : lg ? (double)sc.Open[b] : -(double)sc.Open[b]; }

	void StepLeg(Leg& g, bool isLong, int swPri, const std::string& swSrc, double swPx, int swBar)
	{
		const double h = sH(isLong, 0), l = sL(isLong, 0), c = sC(isLong, 0);
		const double fr = isLong ? fh : (naD(fl) ? NA_D : -fl);
		if (swPri > 0)
		{
			if (!g.active || g.mss)
			{
				ResetLeg(g);
				g.active = true;
				g.swBar = bar;
				g.ext = l;
				g.extBar = bar;
				g.pri = swPri;
				g.src = swSrc;
				if (in.showSweeps)
				{
					g.lb = NewLabel(bar, isLong ? L : H, in.sweepTxt, LB_LEFT, in.sweepCol, in.sweepLbl);
					if (swPri > 1)
						g.sln = NewLine(swBar, swPx, bar, swPx, in.sweepCol, in.sweepW, in.sweepS);
				}
			}
			else if (swPri > g.pri)
			{
				g.pri = swPri;
				g.src = swSrc;
			}
		}
		if (g.active && !g.mss)
		{
			if (l < g.ext)
			{
				g.ext = l;
				g.extBar = bar;
				g.ref = NA_D;
				g.fvg = false;
				if (VObj* o = S->R.Get(g.lb)) { o->x1 = bar; o->y1 = isLong ? L : H; }
			}
			if (bar - g.swBar > legBars)
				ResetLeg(g);
		}
		if (g.active && !g.mss && !naD(fr) && bar - 1 > g.extBar)
		{
			g.ref = fr;
			g.refBar = bar - 1;
		}
		bool mssNow = false;
		if (g.active && !g.mss && !naD(g.ref) && c > g.ref)
		{
			g.mss = true;
			g.mssBar = bar;
			mssNow = true;
			int off0 = bar - g.extBar;
			for (int k = off0 + 1; k <= off0 + 40; ++k)
			{
				if (!g.brk && sC(isLong, k) > sO(isLong, k))
				{
					bool broken = false;
					for (int m = off0; m <= k - 1; ++m)
					{
						if (sC(isLong, m) < sL(isLong, k)) { broken = true; break; }
					}
					if (broken)
					{
						g.brk = true;
						g.brkTop = sH(isLong, k);
						g.brkBot = sL(isLong, k);
						g.brkBar = bar - k;
					}
				}
			}
		}
		const double h1 = sH(isLong, 1), l1 = sL(isLong, 1), c1 = sC(isLong, 1), o1 = sO(isLong, 1), h2 = sH(isLong, 2);
		bool gapNow = g.active && l > h2 && bar - 2 >= g.extBar && c1 > o1 && (c1 - o1) >= 0.5 * (h1 - l1);
		if (gapNow)
		{
			bool newOv = g.brk && l > g.brkBot && h2 < g.brkTop;
			bool oldOv = g.fvg && g.brk && g.fvgTop > g.brkBot && g.fvgBot < g.brkTop;
			if (!(oldOv && !newOv))
			{
				g.fvg = true;
				g.fvgTop = l;
				g.fvgBot = h2;
				g.fvgC = l1;
				g.fvgBar = bar;
				g.fvgSb = inSB;
			}
		}
		(void)h;
		if (mssNow && g.brk)
		{
			int off1 = bar - g.extBar - 2;
			if (off1 >= 0)
			{
				for (int k = 0; k <= off1; ++k)
				{
					double ck1 = sC(isLong, k + 1), ok1 = sO(isLong, k + 1);
					bool gp = sL(isLong, k) > sH(isLong, k + 2) && ck1 > ok1 && (ck1 - ok1) >= 0.5 * (sH(isLong, k + 1) - sL(isLong, k + 1));
					if (gp && sL(isLong, k) > g.brkBot && sH(isLong, k + 2) < g.brkTop)
					{
						g.fvg = true;
						g.fvgTop = sL(isLong, k);
						g.fvgBot = sH(isLong, k + 2);
						g.fvgC = sL(isLong, k + 1);
						g.fvgBar = bar - k;
						int nk = bar - k >= 0 ? Ser.nyMin[bar - k] : NA_I;
						g.fvgSb = nk != NA_I && nk >= 600 && nk < 660;
						break;
					}
				}
			}
		}
	}
	bool IsReady(const Leg& g, bool uni)
	{
		bool ok = g.active && g.mss && g.fvg && !g.built;
		if (ok)
		{
			if (uni) ok = g.brk && g.fvgBot < g.brkTop && g.fvgTop > g.brkBot;
			else ok = inSB && g.fvgSb;
		}
		return ok;
	}
	Setup MakeSetup(Leg& g, bool isLong, bool uni, bool disc, bool pda, bool pdsw, bool smt, int ex)
	{
		const double sg = isLong ? 1.0 : -1.0;
		double entryLs = g.fvgTop;
		if (uni && in.entryPlace == 1)
			entryLs = g.brkTop;
		else if (uni && in.entryPlace == 2)
			entryLs = ((std::min)(g.fvgTop, g.brkTop) + (std::max)(g.fvgBot, g.brkBot)) / 2;
		const double buf = mintick * 4;
		const double cap = in.slBase * 1.5;
		double slLs = entryLs - in.slBase;
		if (uni)
		{
			double c1 = g.brkBot - buf;
			if (c1 < entryLs && entryLs - c1 <= cap && c1 < slLs) slLs = c1;
		}
		double c2 = g.fvgC - buf;
		if (c2 < entryLs && entryLs - c2 <= cap && c2 < slLs) slLs = c2;
		double c3 = g.ext - buf;
		if (c3 < entryLs && entryLs - c3 <= cap && c3 < slLs) slLs = c3;
		const double risk = entryLs - slLs;
		const bool revDay = isLong ? g.ext <= S->dLo : -g.ext >= S->dHi;
		const double minRR = revDay ? 3.0 : 2.0;
		const double want = entryLs + minRR * risk;
		double t1 = NA_D;
		int t1b = bar;
		for (const Liq& q : S->levels)
		{
			if (q.hi == isLong)
			{
				double p = sg * q.px;
				if (p >= want && (naD(t1) || p < t1)) { t1 = p; t1b = q.bar; }
			}
		}
		const std::deque<double>& tg = isLong ? S->tgtH : S->tgtL;
		const std::deque<int>& tgb = isLong ? S->tgtHB : S->tgtLB;
		for (size_t i = 0; i < tg.size(); ++i)
		{
			double p = isLong ? tg[i] : -tg[i];
			if (p >= want && (naD(t1) || p < t1)) { t1 = p; t1b = tgb[i]; }
		}
		double t2 = NA_D;
		int t2b = bar;
		if (!naD(t1))
		{
			for (const Liq& q : S->levels)
			{
				if (q.hi == isLong)
				{
					double p = sg * q.px;
					if (p > t1 && (naD(t2) || p < t2)) { t2 = p; t2b = q.bar; }
				}
			}
			for (size_t i = 0; i < tg.size(); ++i)
			{
				double p = isLong ? tg[i] : -tg[i];
				if (p > t1 && (naD(t2) || p < t2)) { t2 = p; t2b = tgb[i]; }
			}
		}
		if (naD(t1)) { t1 = want; t1b = bar; }
		if (naD(t2)) { t2 = entryLs + (minRR + 1.0) * risk; t2b = bar; }

		Setup s;
		s.valid = true;
		s.id = bar;
		s.isLong = isLong;
		s.uni = uni;
		s.sig = uni ? (isLong ? "ICTKESIK+" : "ICTKESIK-") : (isLong ? "SB+" : "SB-");
		s.entry = sg * entryLs;
		s.sl = sg * slLs;
		s.origSl = s.sl;
		s.tp1 = sg * t1;
		s.tp2 = sg * t2;
		s.risk = risk;
		s.detBar = bar;
		s.fvgBar = g.fvgBar;
		s.stage = 1;
		s.ckBrk = uni; s.ckDisc = disc; s.ckPda = pda; s.ckPd = pdsw; s.ckSmt = smt;
		s.grade = GradeOf(ex);
		const COLORREF ec = isLong ? in.longCol : in.shortCol;
		std::string txt = s.sig;
		if (in.sizeOn)
		{
			// Pine: na when the division is undefined (point value 0 if the symbol's
			// currency value per tick is not set in Sierra)
			const double q = in.riskUsd / (risk * pointValue);
			if (std::isfinite(q) && q < 1.0e9)
			{
				int cts = (int)(std::max)(1.0, std::floor(q));
				txt += " - " + std::to_string(cts) + " contracts";
			}
			else
				txt += " - NaN contracts";
		}
		s.lEntry = NewLine(bar, s.entry, bar, s.entry, ec, in.entryW, LS_SOLID);
		s.bEntry = NewLabel(bar, s.entry, txt, LB_LEFT, ec, in.entryLbl);
		if (in.slOn)
		{
			s.lSl = NewLine(bar, s.sl, bar, s.sl, in.slCol, in.slW, in.slS);
			s.bSl = NewLabel(bar, s.sl, PxTxt("SL", s.sl), LB_LEFT, in.slCol, in.entryLbl);
		}
		if (in.tp1On)
		{
			s.lTp1 = NewLine(t1b, s.tp1, bar, s.tp1, in.tp1Col, in.tp1W, in.tp1S);
			s.bTp1 = NewLabel(bar, s.tp1, PxTxt("TP1", s.tp1), LB_LEFT, in.tp1Col, in.entryLbl);
		}
		if (in.tp2On)
		{
			s.lTp2 = NewLine(t2b, s.tp2, bar, s.tp2, in.tp2Col, in.tp2W, in.tp2S);
			s.bTp2 = NewLabel(bar, s.tp2, PxTxt("TP2", s.tp2), LB_LEFT, in.tp2Col, in.entryLbl);
		}
		if (in.mssOn)
		{
			double mp = sg * g.ref;
			s.lMss = NewLine(g.refBar, mp, g.mssBar, mp, in.mssCol, in.mssW, in.mssS);
			s.bMss = NewLabel((int)std::floor((g.refBar + g.mssBar) / 2.0 + 0.5), mp, "MSS", isLong ? LB_DOWN : LB_UP, in.mssCol, in.mssLbl);
		}
		if (uni && in.brkOn)
		{
			double bt = isLong ? g.brkTop : -g.brkBot;
			double bb = isLong ? g.brkBot : -g.brkTop;
			s.bkx = NewBox(g.brkBar, bt, bar, bb, in.brkBorder, isLong ? in.brkBull : in.brkBear, in.brkTr);
		}
		if (in.ctfOn)
		{
			double ft = isLong ? g.fvgTop : -g.fvgBot;
			double fb = isLong ? g.fvgBot : -g.fvgTop;
			COLORREF fc = uni ? (isLong ? in.ctfBull : in.ctfBear) : in.zoneCol;
			s.bx = NewBox(g.fvgBar, ft, bar, fb, in.ctfBorder, fc, in.ctfTr);
		}
		s.lSw = g.sln;
		s.bSw = g.lb;
		g.sln = NO_ID;
		g.lb = NO_ID;
		g.built = true;
		return s;
	}
	int Manage(Setup& s)
	{
		int res = 0;
		const bool Lg = s.isLong;
		if (s.stage == 1)
		{
			bool tpFirst = Lg ? H >= s.tp1 : L <= s.tp1;
			bool inv = Lg ? C <= s.sl : C >= s.sl;
			if (tpFirst || inv)
			{
				KillSetup(s);
				res = 2;
			}
			else if (bar > s.detBar && (Lg ? L <= s.entry : H >= s.entry))
			{
				s.stage = 2;
				s.fillBar = bar;
			}
		}
		if (res == 0 && s.stage == 2)
		{
			bool slHit = Lg ? L <= s.sl : H >= s.sl;
			if (!s.beHit && (Lg ? H >= s.entry + s.risk : L <= s.entry - s.risk))
				s.beHit = true;
			if (slHit)
			{
				if (s.sl == s.origSl && in.removeLoss)
				{
					KillSetup(s);
					res = 2;
				}
				else
				{
					UpdSetup(s);
					res = 1;
				}
			}
			else
			{
				if (Lg ? H >= s.tp2 : L <= s.tp2)
				{
					s.tp1Hit = true;
					UpdSetup(s);
					res = 1;
				}
				else
				{
					if (!s.tp1Hit && (Lg ? H >= s.tp1 : L <= s.tp1))
						s.tp1Hit = true;
					if (in.trailSL && s.fillBar != NA_I && bar - 3 > s.fillBar)
					{
						double np = NA_D;
						if (Lg && !naD(tl) && tl > s.sl && tl > s.entry) np = tl;
						if (!Lg && !naD(th) && th < s.sl && th < s.entry) np = th;
						if (!naD(np))
						{
							s.sl = np;
							if (s.lSl != NO_ID)
							{
								if (VObj* o = S->R.Get(s.lSl)) { o->y1 = np; o->y2 = np; }
								if (VObj* o = S->R.Get(s.bSl)) { o->y1 = np; o->text = PxTxt("SL", np); }
							}
						}
					}
				}
			}
		}
		if (res == 0)
			UpdSetup(s);
		return res;
	}

	// pivot of `arr` with r bars each side, confirmed on bar i (centre strictly above / below)
	double Pivot(SCFloatArrayRef arr, int i, int r, bool high)
	{
		if (i < 2 * r) return NA_D;
		const int c = i - r;
		const double v = arr[c];
		for (int k = c - r; k <= c + r; ++k)
		{
			if (k == c) continue;
			if (high ? arr[k] >= v : arr[k] <= v) return NA_D;
		}
		return v;
	}

	// one Pine bar on *S
	void Step(int i, Alerts* al)
	{
		bar = i;
		O = sc.Open[i]; H = sc.High[i]; L = sc.Low[i]; C = sc.Close[i];
		time = Ser.tms[i];
		nyMin = Ser.nyMin[i];
		prevNyMin = i > 0 ? Ser.nyMin[i - 1] : NA_I;
		newDay = i > 0 && Ser.nyDate[i] != Ser.nyDate[i - 1];
		inSB = nyMin >= 600 && nyMin < 660;
		auto crossUp = [&](int m) { return nyMin >= m && prevNyMin != NA_I && prevNyMin < m; };

		fh = Pivot(sc.High, i, 1, true);
		fl = Pivot(sc.Low, i, 1, false);
		th = Pivot(sc.High, i, 3, true);
		tl = Pivot(sc.Low, i, 3, false);
		sh = Pivot(sc.High, i, swL, true);
		sl = Pivot(sc.Low, i, swL, false);

		// eq90 = (ta.highest(high, n90)[1] + ta.lowest(low, n90)[1]) / 2
		eq90 = NA_D;
		if (i >= n90)
		{
			double hh = sc.High[i - 1], ll = sc.Low[i - 1];
			for (int k = i - n90; k <= i - 1; ++k)
			{
				if (sc.High[k] > hh) hh = sc.High[k];
				if (sc.Low[k] < ll) ll = sc.Low[k];
			}
			eq90 = (hh + ll) / 2;
		}
		// correlated asset: ta.highest(eH, 5)[1], ta.lowest(eL, 5)[1], displacement, barssince
		esHiWin = NA_D; esLoWin = NA_D;
		if (i >= 5)
		{
			for (int k = i - 5; k <= i - 1; ++k)
			{
				if (!naD(Ser.eH[k]) && (naD(esHiWin) || Ser.eH[k] > esHiWin)) esHiWin = Ser.eH[k];
				if (!naD(Ser.eL[k]) && (naD(esLoWin) || Ser.eL[k] < esLoWin)) esLoWin = Ser.eL[k];
			}
		}
		if (i >= 2)
		{
			bool esBullDisp = Ser.eL[i] > Ser.eH[i - 2] && Ser.eC[i - 1] > Ser.eO[i - 1];
			bool esBearDisp = Ser.eH[i] < Ser.eL[i - 2] && Ser.eC[i - 1] < Ser.eO[i - 1];
			if (esBullDisp) S->lastEsUp = i;
			if (esBearDisp) S->lastEsDn = i;
		}
		bsEsUp = S->lastEsUp == NA_I ? NA_I : i - S->lastEsUp;
		bsEsDn = S->lastEsDn == NA_I ? NA_I : i - S->lastEsDn;

		const bool nyEnd = Sess(S->sNy, in.nyS, in.nyE);
		const bool asEnd = Sess(S->sAs, in.asS, in.asE);
		const bool loEnd = Sess(S->sLo, in.loS, in.loE);

		if (newDay || naD(S->dHi))
		{
			if (newDay && !naD(S->dHi) && in.pdOn)
			{
				DropSrc("PDH");
				DropSrc("PDL");
				AddLiq("PDH", true, S->dHi, S->dHiB, 4, in.sessLiq, in.pdhCol, "PDH", in.sessW, in.sessS, in.sessLbl);
				AddLiq("PDL", false, S->dLo, S->dLoB, 4, in.sessLiq, in.pdlCol, "PDL", in.sessW, in.sessS, in.sessLbl);
			}
			S->dHi = H; S->dLo = L; S->dHiB = bar; S->dLoB = bar;
		}
		else
		{
			if (H > S->dHi) { S->dHi = H; S->dHiB = bar; }
			if (L < S->dLo) { S->dLo = L; S->dLoB = bar; }
		}

		if (newDay)
		{
			S->R.Del(S->moLn); S->R.Del(S->moLb); S->R.Del(S->o8Ln); S->R.Del(S->o8Lb);
			S->moLn = S->moLb = S->o8Ln = S->o8Lb = NO_ID;
			if (in.mnoOn)
			{
				S->moLn = NewLine(bar, O, bar, O, in.mnoCol, in.koW, in.koS);
				S->moLb = NewLabel(bar, O, "0:00 AM", LB_LEFT, in.mnoCol, in.koLbl);
			}
		}
		if (in.o830On && crossUp(510))
		{
			S->R.Del(S->o8Ln); S->R.Del(S->o8Lb);
			S->o8Ln = NewLine(bar, O, bar, O, in.o830Col, in.koW, in.koS);
			S->o8Lb = NewLabel(bar, O, "8:30 AM", LB_LEFT, in.o830Col, in.koLbl);
		}
		if (S->moLn != NO_ID) { SetX2(S->moLn, bar); SetLX(S->moLb, bar); }
		if (S->o8Ln != NO_ID) { SetX2(S->o8Ln, bar); SetLX(S->o8Lb, bar); }

		if (nyEnd && in.nyamOn) SessLevels("NYAM", S->sNy, in.nyamCol);
		if (asEnd && in.asiaOn) SessLevels("ASIA", S->sAs, in.asiaCol);
		if (loEnd && in.lonOn) SessLevels("LON", S->sLo, in.lonCol);

		if (in.dataOn)
		{
			if (nyMin >= 510 && nyMin < 515)
			{
				bool restart = naD(S->dtHi) || (prevNyMin != NA_I && (prevNyMin < 510 || prevNyMin >= 515));
				if (restart) { S->dtHi = H; S->dtLo = L; S->dtHiB = bar; S->dtLoB = bar; }
				else
				{
					if (H > S->dtHi) { S->dtHi = H; S->dtHiB = bar; }
					if (L < S->dtLo) { S->dtLo = L; S->dtLoB = bar; }
				}
			}
			if (crossUp(515) && !naD(S->dtHi) && S->dtHi - S->dtLo >= C * 0.0006)
			{
				DropSrc("DATA.H");
				DropSrc("DATA.L");
				AddLiq("DATA.H", true, S->dtHi, S->dtHiB, 3, in.sessLiq, in.dataCol, "DATA.H", in.dataW, in.dataS, in.dataLbl);
				AddLiq("DATA.L", false, S->dtLo, S->dtLoB, 3, in.sessLiq, in.dataCol, "DATA.L", in.dataW, in.dataS, in.dataLbl);
				S->dtHi = NA_D;
			}
		}

		if (!naD(th))
		{
			S->tgtH.push_back(th); S->tgtHB.push_back(bar - 3);
			if (S->tgtH.size() > 40) { S->tgtH.pop_front(); S->tgtHB.pop_front(); }
		}
		if (!naD(tl))
		{
			S->tgtL.push_back(tl); S->tgtLB.push_back(bar - 3);
			if (S->tgtL.size() > 40) { S->tgtL.pop_front(); S->tgtLB.pop_front(); }
		}
		for (int k = (int)S->tgtH.size() - 1; k >= 0; --k)
			if (H > S->tgtH[k]) { S->tgtH.erase(S->tgtH.begin() + k); S->tgtHB.erase(S->tgtHB.begin() + k); }
		for (int k = (int)S->tgtL.size() - 1; k >= 0; --k)
			if (L < S->tgtL[k]) { S->tgtL.erase(S->tgtL.begin() + k); S->tgtLB.erase(S->tgtLB.begin() + k); }

		if (!naD(sh))
		{
			AddLiq("BSL", true, sh, bar - swL, 1, in.showLiq, in.liqBuy, "BSL", in.liqW, in.liqS, in.liqLbl);
			CapSrc("BSL", 12);
		}
		if (!naD(sl))
		{
			AddLiq("SSL", false, sl, bar - swL, 1, in.showLiq, in.liqSell, "SSL", in.liqW, in.liqS, in.liqLbl);
			CapSrc("SSL", 12);
		}

		double hiPx = NA_D; int hiPri = 0; std::string hiSrc; int hiLvB = NA_I;
		double loPx = NA_D; int loPri = 0; std::string loSrc; int loLvB = NA_I;
		bool swNy = false, swAs = false, swLo = false;
		for (int k = (int)S->levels.size() - 1; k >= 0; --k)
		{
			Liq& q = S->levels[k];
			bool hit = q.hi ? H > q.px : L < q.px;
			if (hit && bar > q.bar)
			{
				if (q.hi)
				{
					// Pine: q.px > hiPx is false while hiPx is na
					if (q.pri > hiPri || (q.pri == hiPri && !naD(hiPx) && q.px > hiPx))
					{
						hiPri = q.pri; hiPx = q.px; hiSrc = q.src; hiLvB = q.bar;
					}
				}
				else
				{
					if (q.pri > loPri || (q.pri == loPri && !naD(loPx) && q.px < loPx))
					{
						loPri = q.pri; loPx = q.px; loSrc = q.src; loLvB = q.bar;
					}
				}
				swNy = swNy || StartsWith(q.src, "NYAM");
				swAs = swAs || StartsWith(q.src, "ASIA");
				swLo = swLo || StartsWith(q.src, "LON");
				KillLiq(q, true);
				S->levels.erase(S->levels.begin() + k);
			}
		}
		for (Liq& q : S->levels)
			if (q.drawn) { SetX2(q.ln, bar); SetLX(q.lb, bar); }

		StepLeg(S->legL, true, loPri, loSrc, loPx, loLvB);
		StepLeg(S->legS, false, hiPri, hiSrc, hiPx, hiLvB);

		if (in.smtOn && esAvail)
		{
			auto neq = [](double a, double b) { return !naD(a) && !naD(b) && a != b; };
			if (!naD(th))
			{
				if (!naD(S->pH1) && bar - 3 - S->pHB1 <= 120)
				{
					bool pUp = th > S->pH1;
					bool eUp = esHiWin > S->pEH1;
					if (pUp != eUp && th != S->pH1 && neq(esHiWin, S->pEH1))
					{
						S->R.Del(S->smtLn); S->R.Del(S->smtLb);
						S->smtLn = NewLine(S->pHB1, S->pH1, bar - 3, th, in.smtCol, in.smtW, in.smtS);
						S->smtLb = NewLabel(bar - 3, th, "SMT", LB_LEFT, in.smtCol, in.smtLbl);
						S->lastSmtBar = bar;
					}
				}
				S->pH1 = th; S->pEH1 = esHiWin; S->pHB1 = bar - 3;
			}
			if (!naD(tl))
			{
				if (!naD(S->pL1) && bar - 3 - S->pLB1 <= 120)
				{
					bool pDn = tl < S->pL1;
					bool eDn = esLoWin < S->pEL1;
					if (pDn != eDn && tl != S->pL1 && neq(esLoWin, S->pEL1))
					{
						S->R.Del(S->smtLn); S->R.Del(S->smtLb);
						S->smtLn = NewLine(S->pLB1, S->pL1, bar - 3, tl, in.smtCol, in.smtW, in.smtS);
						S->smtLb = NewLabel(bar - 3, tl, "SMT", LB_LEFT, in.smtCol, in.smtLbl);
						S->lastSmtBar = bar;
					}
				}
				S->pL1 = tl; S->pEL1 = esLoWin; S->pLB1 = bar - 3;
			}
		}

		// Pine f_pick(): a timeframe below the chart falls back to the chart timeframe
		const int htfSec[4] = { 300, 900, 3600, 14400 };
		for (int k = 0; k < 4; ++k)
		{
			int d, lb; double t, b;
			Htf(S->htf[k], htfSec[k] >= tfSec ? htfSec[k] : tfSec, d, t, b, lb);
			bool ok = in.htfInclCur ? htfSec[k] >= tfSec : htfSec[k] > tfSec;
			RegGap(d, t, b, lb, Tag(htfSec[k]), (int64_t)bar * 10 + (k + 1), ok);
		}
		for (int k = (int)S->gaps.size() - 1; k >= 0; --k)
		{
			const GapR& gm = S->gaps[k];
			if ((gm.bull && C < gm.bot) || (!gm.bull && C > gm.top))
				S->gaps.erase(S->gaps.begin() + k);
		}
		int bullSel = -1, bearSel = -1;
		double bullD = NA_D, bearD = NA_D;
		for (int k = 0; k < (int)S->gaps.size(); ++k)
		{
			const GapR& gq = S->gaps[k];
			double dist = C > gq.top ? C - gq.top : C < gq.bot ? gq.bot - C : 0.0;
			if (gq.bull) { if (naD(bullD) || dist <= bullD) { bullD = dist; bullSel = k; } }
			else { if (naD(bearD) || dist <= bearD) { bearD = dist; bearSel = k; } }
		}
		if (in.htfOn)
		{
			auto showHtf = [&](int sel, int64_t& bx, int64_t& bxId, COLORREF col) {
				if (sel >= 0)
				{
					const GapR& gb = S->gaps[sel];
					if (bx == NO_ID || bxId != gb.id)
					{
						S->R.Del(bx);
						bx = NewBox(gb.bar, gb.top, bar, gb.bot, in.htfBorder, col, in.htfTr);
						if (VObj* o = S->R.Get(bx)) { o->text = gb.tag + " FVG"; o->textCol = in.htfLblCol; o->size = in.htfLblSize; }
						bxId = gb.id;
					}
					else
						SetX2(bx, bar);
				}
				else
				{
					S->R.Del(bx);
					bx = NO_ID;
					bxId = NA_T;
				}
			};
			showHtf(bullSel, S->hbBull, S->hbBullId, in.htfBull);
			showHtf(bearSel, S->hbBear, S->hbBearId, in.htfBear);
		}

		const bool wantL = in.bias != 2;
		const bool wantS = in.bias != 1;
		const bool uL = in.model != 1 && wantL && IsReady(S->legL, true);
		const bool uS = in.model != 1 && wantS && IsReady(S->legS, true);
		const bool sL = in.model != 2 && wantL && IsReady(S->legL, false);
		const bool sS = in.model != 2 && wantS && IsReady(S->legS, false);

		if (S->cur.valid && S->cur.stage == 1 && !S->cur.beHit)
		{
			Leg& gr = S->cur.isLong ? S->legL : S->legS;
			if (gr.built && gr.fvg && gr.fvgBar > S->cur.fvgBar && (!S->cur.uni || (gr.brk && gr.fvgBot < gr.brkTop && gr.fvgTop > gr.brkBot)) && (S->cur.uni || (inSB && gr.fvgSb)))
				gr.built = false;
		}

		const bool found = uL || uS || sL || sS;
		const bool pickUni = uL || uS;
		bool pickL = true;
		if (found)
		{
			bool cL = pickUni ? uL : sL;
			bool cS = pickUni ? uS : sS;
			pickL = cL && (!cS || S->legL.mssBar >= S->legS.mssBar);
		}
		if (found && (!S->cur.valid || S->cur.stage == 1))
		{
			Leg& g = pickL ? S->legL : S->legS;
			double entryPx = pickUni && in.entryPlace == 1 ? (pickL ? g.brkTop : -g.brkBot) : (pickL ? g.fvgTop : -g.fvgBot);
			bool disc = pickL ? entryPx < eq90 : entryPx > eq90;
			bool pda = PdaFor(g, pickL);
			bool pdsw = g.src == "PDL" || g.src == "PDH";
			bool smt = in.smtOn && S->lastSmtBar != NA_I && bar - S->lastSmtBar <= legBars / 2.0;
			int ex = (disc ? 1 : 0) + (pda ? 1 : 0) + (pdsw ? 1 : 0) + (smt ? 1 : 0);
			// with no comparison chart the alignment filter is skipped (see header)
			int bs = pickL ? bsEsUp : bsEsDn;
			bool esOk = !in.onlyAligned || !esAvail || (bs != NA_I && bs <= bar - g.extBar);
			if (esOk && GradeRank(GradeOf(ex)) >= in.minGrade)
			{
				if (S->cur.valid)
					KillSetup(S->cur);
				S->cur = MakeSetup(g, pickL, pickUni, disc, pda, pdsw, smt, ex);
				// Pine: lastS and cur are the same object; only fields that never change after
				// makeSetup (uni, ck*, grade, id) are read from lastS, so a copy is equivalent
				S->lastS = S->cur;
				if (in.alOn && disc && al != nullptr)
				{
					if (pickUni && pickL && in.alUL) al->ul = true;
					if (pickUni && !pickL && in.alUS) al->us = true;
					if (!pickUni && pickL && in.alSL) al->sl = true;
					if (!pickUni && !pickL && in.alSS) al->ss = true;
				}
			}
		}

		if (S->cur.valid)
		{
			int code = Manage(S->cur);
			if (code != 0)
			{
				Leg& gx = S->cur.isLong ? S->legL : S->legS;
				ResetLeg(gx);
				if (code == 2 && S->lastS.valid && S->lastS.id == S->cur.id)
					S->lastS = Setup();
				S->cur = Setup();
			}
		}

		if (in.pdLineOn)
		{
			if (S->pdLn == NO_ID)
				S->pdLn = NewLine(bar - n90, eq90, bar, eq90, in.pdCol, in.pdW, in.pdS);
			else if (VObj* o = S->R.Get(S->pdLn))
			{
				o->x1 = bar - n90; o->y1 = eq90; o->x2 = bar; o->y2 = eq90;
			}
		}

		if (in.alOn && al != nullptr)
		{
			if (in.alMacro && ((in.alM1 && crossUp(585)) || (in.alM2 && crossUp(645)) || (in.alM3 && crossUp(705)) || (in.alM4 && crossUp(825))))
				al->macro = true;
			if (in.alSb && crossUp(600)) al->sb = true;
			if (in.alNy && swNy) al->ny = true;
			if (in.alAs && swAs) al->as = true;
			if (in.alLo && swLo) al->lo = true;
		}
	}
};

static bool ParseSess(const char* s, int& a, int& b)   // "hhmm-hhmm" -> minutes
{
	int h1, m1, h2, m2;
	if (s == nullptr || sscanf(s, "%2d%2d-%2d%2d", &h1, &m1, &h2, &m2) != 4) return false;
	if (h1 < 0 || h1 > 24 || h2 < 0 || h2 > 24 || m1 < 0 || m1 > 59 || m2 < 0 || m2 > 59) return false;
	a = h1 * 60 + m1;
	b = h2 * 60 + m2;
	return true;
}

} // namespace m2022_z11

// ---------- inputs / subgraphs / slots ----------

enum InputIndex
{
	IN_BIAS = 0, IN_MODEL, IN_REMOVE_LOSS, IN_MIN_GRADE, IN_ONLY_ALIGNED,
	IN_ALIGN_TF, IN_SHOW_LIQ, IN_LIQ_BUY, IN_LIQ_SELL, IN_LIQ_W, IN_LIQ_S, IN_LIQ_LBL,
	IN_SHOW_SWEEPS, IN_SWEEP_COL, IN_SWEEP_TXT, IN_SWEEP_W, IN_SWEEP_S, IN_SWEEP_LBL,
	IN_SESS_LIQ, IN_SESS_W, IN_SESS_S, IN_SESS_LBL, IN_SHOW_MIT, IN_MIT_COL, IN_MIT_STYLE,
	IN_NYAM_ON, IN_NYAM_COL, IN_NYAM_SESS, IN_ASIA_ON, IN_ASIA_COL, IN_ASIA_SESS, IN_LON_ON, IN_LON_COL, IN_LON_SESS,
	IN_PD_ON, IN_PDH_COL, IN_PDL_COL,
	IN_MNO_ON, IN_MNO_COL, IN_O830_ON, IN_O830_COL, IN_KO_W, IN_KO_S, IN_KO_LBL,
	IN_DATA_ON, IN_DATA_COL, IN_DATA_W, IN_DATA_S, IN_DATA_LBL,
	IN_HTF_ON, IN_HTF_BORDER, IN_HTF_LBL_COL, IN_HTF_LBL_SIZE, IN_HTF_BULL, IN_HTF_BEAR, IN_HTF_TR, IN_HTF_INCL,
	IN_CTF_ON, IN_CTF_BORDER, IN_CTF_BULL, IN_CTF_BEAR, IN_CTF_TR,
	IN_SMT_ON, IN_SMT_CHART, IN_SMT_NAME, IN_SMT_SHOW_CORR, IN_SMT_COL, IN_SMT_W, IN_SMT_S, IN_SMT_LBL,
	IN_PD_LINE, IN_PD_COL, IN_PD_W, IN_PD_S,
	IN_BRK_ON, IN_BRK_BORDER, IN_BRK_BULL, IN_BRK_BEAR, IN_BRK_TR,
	IN_ENTRY_PLACE, IN_ZONE_COL, IN_LONG_COL, IN_SHORT_COL, IN_ENTRY_W, IN_ENTRY_LBL,
	IN_MSS_ON, IN_MSS_COL, IN_MSS_W, IN_MSS_S, IN_MSS_LBL,
	IN_SHOW_PRICES, IN_TP1_ON, IN_TP1_COL, IN_TP1_W, IN_TP1_S, IN_TP2_ON, IN_TP2_COL, IN_TP2_W, IN_TP2_S,
	IN_SL_ON, IN_SL_COL, IN_SL_W, IN_SL_S, IN_TRAIL, IN_SL_BASE,
	IN_SIZE_ON, IN_RISK_USD,
	IN_AL_ON, IN_AL_M1, IN_AL_M2, IN_AL_M3, IN_AL_M4, IN_AL_MACRO, IN_AL_SB, IN_AL_UL, IN_AL_US, IN_AL_SL, IN_AL_SS, IN_AL_NY, IN_AL_AS, IN_AL_LO,
	IN_WM_ON, IN_WM_COL,
	IN_CHK_ON, IN_GRADE_ON, IN_CHK_SIZE, IN_CHK_CELL,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

enum SubgraphIndex { SG_MACRO = 0, SG_COUNT };
static_assert(SG_COUNT <= SC_SUBGRAPHS_AVAILABLE, "too many subgraphs");

const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 500;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_BOXTEXT = SLOT_BOXES + MAX_BOXES;
const int SLOT_WM = SLOT_BOXTEXT + MAX_BOXES;
const int SLOT_CHK = SLOT_WM + 1;
const int SLOT_TOTAL = SLOT_CHK + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 30;

SCSFExport scsf_Model2022ProPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace m2022_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedBoxText = sc.GetPersistentInt(5);
	int& r_UsedWm = sc.GetPersistentInt(6);
	int& r_UsedChk = sc.GetPersistentInt(7);
	void*& r_Persist = sc.GetPersistentPointer(1);

	static const char* SIZE4 = "Tiny;Small;Normal;Large";
	static const char* SIZE5 = "Tiny;Small;Normal;Large;Huge";
	static const char* WIDTHS = "Thin;Normal;Thick";
	static const char* STYLES = "Solid;Dashed;Dotted";

	if (sc.SetDefaults)
	{
		sc.GraphName = "2022 Model Pro+ z1.1";
		sc.StudyDescription = "Port of 2022 Model Pro+ (Pine v6) by arleay (@arleaynt). Liquidity sweeps, market structure shifts, FVG / breaker entries (Silver Bullet and Unicorn).";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Subgraph[SG_MACRO].Name = "Macro shading";
		sc.Subgraph[SG_MACRO].DrawStyle = DRAWSTYLE_BACKGROUND_TRANSPARENT;
		sc.Subgraph[SG_MACRO].PrimaryColor = RGB(255, 255, 255);
		sc.Subgraph[SG_MACRO].DrawZeros = 0;

		auto list = [&](int idx, const char* name, const char* opts, int def) {
			sc.Input[idx].Name = name;
			sc.Input[idx].SetCustomInputStrings(opts);
			sc.Input[idx].SetCustomInputIndex(def);
		};
		auto yes = [&](int idx, const char* name, int def) { sc.Input[idx].Name = name; sc.Input[idx].SetYesNo(def); };
		auto col = [&](int idx, const char* name, COLORREF c) { sc.Input[idx].Name = name; sc.Input[idx].SetColor(c); };
		auto num = [&](int idx, const char* name, int def, int lo, int hi) { sc.Input[idx].Name = name; sc.Input[idx].SetInt(def); sc.Input[idx].SetIntLimits(lo, hi); };
		auto txt = [&](int idx, const char* name, const char* def) { sc.Input[idx].Name = name; sc.Input[idx].SetString(def); };
		const COLORREF GREY = RGB(0x36, 0x3A, 0x45);
		const COLORREF LIQ = RGB(120, 123, 134);

		list(IN_BIAS, "01 Bias", "Neutral;Bullish;Bearish", 0);
		list(IN_MODEL, "01 Model", "Both;Silver Bullet;Unicorn", 0);
		yes(IN_REMOVE_LOSS, "01 Remove Losing Setups", 1);
		list(IN_MIN_GRADE, "01 Minimum Grade to Display", "B+;A-;A;A+", 0);
		yes(IN_ONLY_ALIGNED, "01 Only Display Setups When ES is Aligned", 1);

		num(IN_ALIGN_TF, "02 Alignment timeframe (min, 0 = Automatic)", 0, 0, 1440);
		yes(IN_SHOW_LIQ, "02 Show Liquidity", 0);
		col(IN_LIQ_BUY, "02 Buyside", LIQ);
		col(IN_LIQ_SELL, "02 Sellside", LIQ);
		list(IN_LIQ_W, "02 Liquidity width", WIDTHS, 0);
		list(IN_LIQ_S, "02 Liquidity style", STYLES, 2);
		list(IN_LIQ_LBL, "02 Liquidity label", SIZE5, 0);
		yes(IN_SHOW_SWEEPS, "02 Show Liquidity Sweeps", 1);
		col(IN_SWEEP_COL, "02 Sweep color", GREY);
		txt(IN_SWEEP_TXT, "02 Sweep text", "$$$");
		list(IN_SWEEP_W, "02 Sweep width", WIDTHS, 0);
		list(IN_SWEEP_S, "02 Sweep style", STYLES, 2);
		list(IN_SWEEP_LBL, "02 Sweep label", SIZE4, 0);

		yes(IN_SESS_LIQ, "03 Session Liquidity", 1);
		list(IN_SESS_W, "03 Session width", WIDTHS, 0);
		list(IN_SESS_S, "03 Session style", STYLES, 2);
		list(IN_SESS_LBL, "03 Session label", SIZE4, 0);
		yes(IN_SHOW_MIT, "03 Show Mitigated Levels", 0);
		col(IN_MIT_COL, "03 Mitigated color", GREY);
		list(IN_MIT_STYLE, "03 Mitigated style", STYLES, 2);
		yes(IN_NYAM_ON, "03 NYAM", 1);
		col(IN_NYAM_COL, "03 NYAM color", GREY);
		txt(IN_NYAM_SESS, "03 NYAM session (hhmm-hhmm, New York)", "0900-1130");
		yes(IN_ASIA_ON, "03 ASIA", 1);
		col(IN_ASIA_COL, "03 ASIA color", GREY);
		txt(IN_ASIA_SESS, "03 ASIA session (hhmm-hhmm, New York)", "2000-0000");
		yes(IN_LON_ON, "03 LONDON", 1);
		col(IN_LON_COL, "03 LONDON color", GREY);
		txt(IN_LON_SESS, "03 LONDON session (hhmm-hhmm, New York)", "0200-0500");
		yes(IN_PD_ON, "03 PDH/PDL", 1);
		col(IN_PDH_COL, "03 PDH", GREY);
		col(IN_PDL_COL, "03 PDL", GREY);

		yes(IN_MNO_ON, "04 M.N.O", 1);
		col(IN_MNO_COL, "04 M.N.O color", GREY);
		yes(IN_O830_ON, "04 8:30", 1);
		col(IN_O830_COL, "04 8:30 color", GREY);
		list(IN_KO_W, "04 Key open width", WIDTHS, 0);
		list(IN_KO_S, "04 Key open style", STYLES, 2);
		list(IN_KO_LBL, "04 Key open label", SIZE5, 0);

		yes(IN_DATA_ON, "02 Show Data High/Low", 1);
		col(IN_DATA_COL, "02 Data color", GREY);
		list(IN_DATA_W, "02 Data width", WIDTHS, 0);
		list(IN_DATA_S, "02 Data style", STYLES, 2);
		list(IN_DATA_LBL, "02 Data label", SIZE4, 0);

		yes(IN_HTF_ON, "05 Show HTF FVGs", 1);
		yes(IN_HTF_BORDER, "05 HTF Show Border", 0);
		col(IN_HTF_LBL_COL, "05 HTF Label Color", GREY);
		list(IN_HTF_LBL_SIZE, "05 HTF Label Size", SIZE4, 0);
		col(IN_HTF_BULL, "05 HTF Bullish Color", LIQ);
		col(IN_HTF_BEAR, "05 HTF Bearish Color", LIQ);
		num(IN_HTF_TR, "05 HTF transparency", 80, 0, 100);
		yes(IN_HTF_INCL, "05 Include Current TF in HTF PDAs", 0);

		yes(IN_CTF_ON, "06 Show CTF FVGs", 1);
		yes(IN_CTF_BORDER, "06 CTF Show Border", 0);
		col(IN_CTF_BULL, "06 CTF Bullish Color", LIQ);
		col(IN_CTF_BEAR, "06 CTF Bearish Color", LIQ);
		num(IN_CTF_TR, "06 CTF transparency (also Silver Bullet fill)", 80, 0, 100);

		yes(IN_SMT_ON, "07 Enable SMT Detection", 1);
		num(IN_SMT_CHART, "07 SMT comparison chart number (0 = none)", 0, 0, 1000);
		txt(IN_SMT_NAME, "07 SMT asset name (blank = automatic ES / NQ)", "");
		yes(IN_SMT_SHOW_CORR, "07 Display Correlated Asset", 1);
		col(IN_SMT_COL, "07 SMT color", GREY);
		list(IN_SMT_W, "07 SMT width", WIDTHS, 0);
		list(IN_SMT_S, "07 SMT style", STYLES, 0);
		list(IN_SMT_LBL, "07 SMT label", SIZE4, 0);

		yes(IN_PD_LINE, "08 Show 50% Line", 0);
		col(IN_PD_COL, "08 50% Line Color", RGB(54, 58, 69));
		list(IN_PD_W, "08 50% Line width", WIDTHS, 0);
		list(IN_PD_S, "08 50% Line style", STYLES, 2);

		yes(IN_BRK_ON, "09 Show Breaker Blocks", 1);
		yes(IN_BRK_BORDER, "09 Breaker Show Border", 0);
		col(IN_BRK_BULL, "09 Breaker Bullish Color", RGB(102, 187, 106));
		col(IN_BRK_BEAR, "09 Breaker Bearish Color", RGB(242, 54, 69));
		num(IN_BRK_TR, "09 Breaker transparency", 85, 0, 100);

		list(IN_ENTRY_PLACE, "10 Unicorn Entry Placement", "FVG;Breaker Block;Optimal", 0);
		col(IN_ZONE_COL, "10 Silver Bullet FVG fill", RGB(54, 58, 69));
		col(IN_LONG_COL, "10 Long Color", RGB(0x29, 0x62, 0xFF));
		col(IN_SHORT_COL, "10 Short Color", RGB(0xF2, 0x36, 0x45));
		list(IN_ENTRY_W, "10 Entry width", WIDTHS, 1);
		list(IN_ENTRY_LBL, "10 Entry label size", SIZE4, 0);
		yes(IN_MSS_ON, "10 Show MSS", 1);
		col(IN_MSS_COL, "10 MSS color", GREY);
		list(IN_MSS_W, "10 MSS width", WIDTHS, 0);
		list(IN_MSS_S, "10 MSS style", STYLES, 0);
		list(IN_MSS_LBL, "10 MSS label", SIZE4, 0);

		yes(IN_SHOW_PRICES, "11 Show Prices", 0);
		yes(IN_TP1_ON, "11 Take Profit 1", 1);
		col(IN_TP1_COL, "11 TP1 color", GREY);
		list(IN_TP1_W, "11 TP1 width", WIDTHS, 0);
		list(IN_TP1_S, "11 TP1 style", STYLES, 2);
		yes(IN_TP2_ON, "11 Take Profit 2", 1);
		col(IN_TP2_COL, "11 TP2 color", GREY);
		list(IN_TP2_W, "11 TP2 width", WIDTHS, 0);
		list(IN_TP2_S, "11 TP2 style", STYLES, 2);
		yes(IN_SL_ON, "11 Stop Loss", 1);
		col(IN_SL_COL, "11 SL color", GREY);
		list(IN_SL_W, "11 SL width", WIDTHS, 0);
		list(IN_SL_S, "11 SL style", STYLES, 2);
		yes(IN_TRAIL, "11 Trail Stop Loss", 1);
		sc.Input[IN_SL_BASE].Name = "11 Baseline Stop (points)";
		sc.Input[IN_SL_BASE].SetFloat(35.0); sc.Input[IN_SL_BASE].SetFloatLimits(1.0, 1000000.0);

		yes(IN_SIZE_ON, "12 Show Contract Sizing", 0);
		sc.Input[IN_RISK_USD].Name = "12 Risk ($)";
		sc.Input[IN_RISK_USD].SetFloat(500.0); sc.Input[IN_RISK_USD].SetFloatLimits(1.0, 100000000.0);

		yes(IN_AL_ON, "13 Enable Alerts", 1);
		yes(IN_AL_M1, "13 First A.M. Macro (09:45 - 10:15 ET)", 1);
		yes(IN_AL_M2, "13 Second A.M. Macro (10:45 - 11:15 ET)", 1);
		yes(IN_AL_M3, "13 Lunch Macro (11:45 - 12:15 ET)", 0);
		yes(IN_AL_M4, "13 P.M. Macro (13:45 - 14:15 ET)", 0);
		yes(IN_AL_MACRO, "13 Alert on Macro Open", 0);
		yes(IN_AL_SB, "13 Alert on Silver Bullet Open", 0);
		yes(IN_AL_UL, "13 Alert on Bullish Unicorn Setups", 1);
		yes(IN_AL_US, "13 Alert on Bearish Unicorn Setups", 1);
		yes(IN_AL_SL, "13 Alert on Bullish Silver Bullet Setups", 1);
		yes(IN_AL_SS, "13 Alert on Bearish Silver Bullet Setups", 1);
		yes(IN_AL_NY, "13 Alert on NYAM Liquidity Sweep", 0);
		yes(IN_AL_AS, "13 Alert on Asia Liquidity Sweep", 0);
		yes(IN_AL_LO, "13 Alert on London Liquidity Sweep", 0);

		yes(IN_WM_ON, "14 Display Watermark", 1);
		col(IN_WM_COL, "14 Watermark Text Color", RGB(54, 58, 69));

		yes(IN_CHK_ON, "15 Show Strategy Checklist", 1);
		yes(IN_GRADE_ON, "15 Show Setup Grade", 0);
		list(IN_CHK_SIZE, "15 Table Text Size", SIZE4, 0);
		col(IN_CHK_CELL, "15 Checklist text color (Pine Cell Normal)", RGB(255, 255, 255));
		return;
	}

	// sc.TransparencyLevel does not exist in ACSIL. The study transparency level
	// (used by the transparent background shading) is set with
	// sc.SetChartStudyTransparencyLevel once per load of the study (persistent int
	// 9871 starts at 0 each time the chartbook is opened), so a change made in
	// Study Settings lasts until the chartbook is reopened.
	if (!sc.LastCallToFunction && sc.GetPersistentInt(9871) == 0)
	{
		sc.SetChartStudyTransparencyLevel(sc.ChartNumber, sc.StudyGraphInstanceID, 85);
		sc.GetPersistentInt(9871) = 1;
	}

	if (sc.LastCallToFunction)
	{
		if (r_Persist != nullptr)
		{
			delete static_cast<Persist*>(r_Persist);
			r_Persist = nullptr;
		}
		return;
	}

	// ---- inputs read once ----
	static const int SIZES[] = { 7, 9, 11, 14, 20 };
	auto sz = [&](int idx) { return SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[idx].GetIndex()))]; };
	auto wd = [&](int idx) { return (std::min)(2, (std::max)(0, (int)sc.Input[idx].GetIndex())) + 1; };
	auto st = [&](int idx) { int k = (int)sc.Input[idx].GetIndex(); return k == 0 ? LS_SOLID : k == 1 ? LS_DASHED : LS_DOTTED; };
	auto yn = [&](int idx) { return sc.Input[idx].GetYesNo() != 0; };
	auto cl = [&](int idx) { return sc.Input[idx].GetColor(); };
	In in;
	in.bias = (int)sc.Input[IN_BIAS].GetIndex();
	in.model = (int)sc.Input[IN_MODEL].GetIndex();
	in.removeLoss = yn(IN_REMOVE_LOSS);
	in.minGrade = (int)sc.Input[IN_MIN_GRADE].GetIndex() + 1;   // B+ = 1 ... A+ = 4 (Pine gradeRank)
	in.onlyAligned = yn(IN_ONLY_ALIGNED);
	in.alignTf = sc.Input[IN_ALIGN_TF].GetInt();
	in.showLiq = yn(IN_SHOW_LIQ); in.liqBuy = cl(IN_LIQ_BUY); in.liqSell = cl(IN_LIQ_SELL);
	in.liqW = wd(IN_LIQ_W); in.liqS = st(IN_LIQ_S); in.liqLbl = sz(IN_LIQ_LBL);
	in.showSweeps = yn(IN_SHOW_SWEEPS); in.sweepCol = cl(IN_SWEEP_COL); in.sweepTxt = sc.Input[IN_SWEEP_TXT].GetString();
	in.sweepW = wd(IN_SWEEP_W); in.sweepS = st(IN_SWEEP_S); in.sweepLbl = sz(IN_SWEEP_LBL);
	in.sessLiq = yn(IN_SESS_LIQ); in.sessW = wd(IN_SESS_W); in.sessS = st(IN_SESS_S); in.sessLbl = sz(IN_SESS_LBL);
	in.showMit = yn(IN_SHOW_MIT); in.mitCol = cl(IN_MIT_COL); in.mitStyle = st(IN_MIT_STYLE);
	in.nyamOn = yn(IN_NYAM_ON); in.nyamCol = cl(IN_NYAM_COL);
	in.asiaOn = yn(IN_ASIA_ON); in.asiaCol = cl(IN_ASIA_COL);
	in.lonOn = yn(IN_LON_ON); in.lonCol = cl(IN_LON_COL);
	if (!ParseSess(sc.Input[IN_NYAM_SESS].GetString(), in.nyS, in.nyE)) { in.nyS = 540; in.nyE = 690; }
	if (!ParseSess(sc.Input[IN_ASIA_SESS].GetString(), in.asS, in.asE)) { in.asS = 1200; in.asE = 0; }
	if (!ParseSess(sc.Input[IN_LON_SESS].GetString(), in.loS, in.loE)) { in.loS = 120; in.loE = 300; }
	in.pdOn = yn(IN_PD_ON); in.pdhCol = cl(IN_PDH_COL); in.pdlCol = cl(IN_PDL_COL);
	in.mnoOn = yn(IN_MNO_ON); in.mnoCol = cl(IN_MNO_COL); in.o830On = yn(IN_O830_ON); in.o830Col = cl(IN_O830_COL);
	in.koW = wd(IN_KO_W); in.koS = st(IN_KO_S); in.koLbl = sz(IN_KO_LBL);
	in.dataOn = yn(IN_DATA_ON); in.dataCol = cl(IN_DATA_COL); in.dataW = wd(IN_DATA_W); in.dataS = st(IN_DATA_S); in.dataLbl = sz(IN_DATA_LBL);
	in.htfOn = yn(IN_HTF_ON); in.htfBorder = yn(IN_HTF_BORDER); in.htfLblCol = cl(IN_HTF_LBL_COL); in.htfLblSize = sz(IN_HTF_LBL_SIZE);
	in.htfBull = cl(IN_HTF_BULL); in.htfBear = cl(IN_HTF_BEAR); in.htfTr = sc.Input[IN_HTF_TR].GetInt(); in.htfInclCur = yn(IN_HTF_INCL);
	in.ctfOn = yn(IN_CTF_ON); in.ctfBorder = yn(IN_CTF_BORDER); in.ctfBull = cl(IN_CTF_BULL); in.ctfBear = cl(IN_CTF_BEAR); in.ctfTr = sc.Input[IN_CTF_TR].GetInt();
	in.smtOn = yn(IN_SMT_ON); in.smtChart = sc.Input[IN_SMT_CHART].GetInt(); in.smtName = sc.Input[IN_SMT_NAME].GetString();
	in.smtShowCorr = yn(IN_SMT_SHOW_CORR); in.smtCol = cl(IN_SMT_COL); in.smtW = wd(IN_SMT_W); in.smtS = st(IN_SMT_S); in.smtLbl = sz(IN_SMT_LBL);
	in.pdLineOn = yn(IN_PD_LINE); in.pdCol = cl(IN_PD_COL); in.pdW = wd(IN_PD_W); in.pdS = st(IN_PD_S);
	in.brkOn = yn(IN_BRK_ON); in.brkBorder = yn(IN_BRK_BORDER); in.brkBull = cl(IN_BRK_BULL); in.brkBear = cl(IN_BRK_BEAR); in.brkTr = sc.Input[IN_BRK_TR].GetInt();
	in.entryPlace = (int)sc.Input[IN_ENTRY_PLACE].GetIndex(); in.zoneCol = cl(IN_ZONE_COL); in.longCol = cl(IN_LONG_COL); in.shortCol = cl(IN_SHORT_COL);
	in.entryW = wd(IN_ENTRY_W); in.entryLbl = sz(IN_ENTRY_LBL);
	in.mssOn = yn(IN_MSS_ON); in.mssCol = cl(IN_MSS_COL); in.mssW = wd(IN_MSS_W); in.mssS = st(IN_MSS_S); in.mssLbl = sz(IN_MSS_LBL);
	in.showPrices = yn(IN_SHOW_PRICES);
	in.tp1On = yn(IN_TP1_ON); in.tp1Col = cl(IN_TP1_COL); in.tp1W = wd(IN_TP1_W); in.tp1S = st(IN_TP1_S);
	in.tp2On = yn(IN_TP2_ON); in.tp2Col = cl(IN_TP2_COL); in.tp2W = wd(IN_TP2_W); in.tp2S = st(IN_TP2_S);
	in.slOn = yn(IN_SL_ON); in.slCol = cl(IN_SL_COL); in.slW = wd(IN_SL_W); in.slS = st(IN_SL_S);
	in.trailSL = yn(IN_TRAIL); in.slBase = sc.Input[IN_SL_BASE].GetFloat();
	in.sizeOn = yn(IN_SIZE_ON); in.riskUsd = sc.Input[IN_RISK_USD].GetFloat();
	in.alOn = yn(IN_AL_ON); in.alM1 = yn(IN_AL_M1); in.alM2 = yn(IN_AL_M2); in.alM3 = yn(IN_AL_M3); in.alM4 = yn(IN_AL_M4);
	in.alMacro = yn(IN_AL_MACRO); in.alSb = yn(IN_AL_SB); in.alUL = yn(IN_AL_UL); in.alUS = yn(IN_AL_US);
	in.alSL = yn(IN_AL_SL); in.alSS = yn(IN_AL_SS); in.alNy = yn(IN_AL_NY); in.alAs = yn(IN_AL_AS); in.alLo = yn(IN_AL_LO);
	in.wmOn = yn(IN_WM_ON); in.wmCol = cl(IN_WM_COL);
	in.chkOn = yn(IN_CHK_ON); in.gradeOn = yn(IN_GRADE_ON); in.chkSize = sz(IN_CHK_SIZE); in.chkCell = cl(IN_CHK_CELL);

	if (r_Persist == nullptr)
		r_Persist = new Persist();
	Persist& PS = *static_cast<Persist*>(r_Persist);
	if (sc.UpdateStartIndex == 0)
		PS = Persist();

	const int chartSecs = sc.SecondsPerBar;
	const bool timeChart = chartSecs > 0;
	const int lastBar = sc.ArraySize - 1;
	const int lastClosed = sc.ArraySize - 2;
	PS.Ser.Size(sc.ArraySize);

	Eng E(sc, PS.Ser, in);
	E.tfSec = timeChart ? chartSecs : 60;
	E.tfMin = E.tfSec / 60.0;
	E.legBars = (std::max)(8, (std::min)(400, (int)(7200.0 / E.tfSec)));
	E.n90 = (std::max)(3, (int)(5400.0 / E.tfSec));
	const double alignMin = in.alignTf == 0 ? (E.tfSec < 300 ? 15.0 : E.tfSec < 900 ? 60.0 : E.tfSec < 3600 ? 240.0 : 1440.0) : (double)in.alignTf;
	E.swL = (std::max)(2, (std::min)(200, (int)std::floor(alignMin / E.tfMin + 0.5) * 2));
	E.mintick = sc.TickSize;
	E.pointValue = sc.TickSize > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 1.0;

	// correlated asset (Pine request.security on ES1! / NQ1!) from another chart
	SCGraphData esData;
	int esSize = 0;
	if (in.smtChart > 0)
	{
		sc.GetChartBaseData(in.smtChart, esData);
		esSize = esData[SC_HIGH].GetArraySize();
	}
	E.esAvail = esSize > 0;

	// per-bar series: UTC ms, New York minute and date, correlated OHLC
	auto fillSeries = [&](int i) {
		const double dt = sc.BaseDateTimeIn[i].GetAsDouble();
		const int64_t hourKey = (int64_t)std::floor(dt * 24.0);
		if (hourKey != PS.cacheHour)
		{
			PS.cacheHour = hourKey;
			PS.offUtc = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC).GetAsDouble() - dt;
			PS.offNy = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK).GetAsDouble() - dt;
		}
		PS.Ser.tms[i] = UtcMs(dt + PS.offUtc);
		// round to whole seconds first, then split into date and time of day, so a bar
		// at 00:00 New York cannot land on the previous date through float error
		const int64_t nySec = (int64_t)std::llround((dt + PS.offNy) * 86400.0);
		const int64_t nyDay = nySec / 86400;
		PS.Ser.nyDate[i] = (int)nyDay;
		PS.Ser.nyMin[i] = (int)((nySec - nyDay * 86400) / 60);
		double o = NA_D, h = NA_D, l = NA_D, c = NA_D;
		if (E.esAvail)
		{
			int j = sc.GetContainingIndexForDateTimeIndex(in.smtChart, i);
			if (j >= 0 && j < esSize)
			{
				o = esData[SC_OPEN][j]; h = esData[SC_HIGH][j]; l = esData[SC_LOW][j]; c = esData[SC_LAST][j];
			}
		}
		PS.Ser.eO[i] = o; PS.Ser.eH[i] = h; PS.Ser.eL[i] = l; PS.Ser.eC[i] = c;
	};

	const bool firstPass = PS.lastDone < 0;
	Alerts fired;
	if (timeChart)
	{
		E.S = &PS.S;
		for (int i = PS.lastDone + 1; i <= lastClosed; ++i)
		{
			PS.lastDone = i;
			fillSeries(i);
			Alerts al;
			E.Step(i, &al);
			if (i == lastClosed && !firstPass)
				fired = al;
		}
	}

	// ---- forming bar on a copy of the state (Pine realtime rollback) ----
	State T;
	const State* view = &PS.S;
	if (timeChart && lastBar >= 0 && lastBar > PS.lastDone)
	{
		fillSeries(lastBar);
		T = PS.S;
		E.S = &T;
		E.Step(lastBar, nullptr);
		view = &T;
	}

	// ---- macro shading (Pine bgcolor), every bar including the forming one ----
	for (int i = (std::max)(0, (std::min)(sc.UpdateStartIndex, lastBar)); i <= lastBar; ++i)
	{
		float v = 0;
		if (timeChart && i <= PS.lastDone + 1)
		{
			int m = PS.Ser.nyMin[i];
			bool mac = (m >= 585 && m < 615) || (m >= 645 && m < 675) || (m >= 705 && m < 735) || (m >= 825 && m < 855);
			v = mac ? 1.0f : 0.0f;
		}
		sc.Subgraph[SG_MACRO][i] = v;
	}

	// ---- alerts (bar close) ----
	// manual looping: the alert names its bar (the newest closed bar)
	if (in.alOn && lastClosed >= 0)
	{
		if (fired.ul) sc.SetAlert(3, lastClosed, "A bullish unicorn setup has formed.");
		if (fired.us) sc.SetAlert(4, lastClosed, "A bearish unicorn setup has formed.");
		if (fired.sl) sc.SetAlert(5, lastClosed, "A bullish silver bullet setup has formed.");
		if (fired.ss) sc.SetAlert(6, lastClosed, "A bearish silver bullet setup has formed.");
		if (fired.macro) sc.SetAlert(1, lastClosed, "The next macro has started.");
		if (fired.sb) sc.SetAlert(2, lastClosed, "The silver bullet hour has started.");
		if (fired.ny) sc.SetAlert(7, lastClosed, "An NYAM session high/low was just swept.");
		if (fired.as) sc.SetAlert(8, lastClosed, "An Asia session high/low was just swept.");
		if (fired.lo) sc.SetAlert(9, lastClosed, "A London session high/low was just swept.");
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
		r_UsedLines = r_UsedLabels = r_UsedBoxes = r_UsedBoxText = r_UsedWm = r_UsedChk = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;
	if (lastBar < 0)
		return;

	State& V = *const_cast<State*>(view);
	auto xTime = [&](int x) -> SCDateTime {
		if (x <= 0) return sc.BaseDateTimeIn[0];
		if (x <= lastBar) return sc.BaseDateTimeIn[x];
		return SCDateTime(sc.BaseDateTimeIn[lastBar].GetAsDouble() + (double)(x - lastBar) * (timeChart ? chartSecs : 60) / 86400.0);
	};
	auto lineStyle = [](int s) { return s == LS_SOLID ? LINESTYLE_SOLID : s == LS_DASHED ? LINESTYLE_DASH : LINESTYLE_DOT; };

	// ---- emit the drawing table ----
	int usedLines = 0;
	for (int64_t id : V.R.order[K_LINE])
	{
		const VObj* o = V.R.Get(id);
		if (o == nullptr || usedLines >= MAX_LINES || naD(o->y1) || naD(o->y2) || o->x1 == NA_I || o->x2 == NA_I) continue;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_LINE;
		t.LineNumber = lineBase + SLOT_LINES + usedLines;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = xTime(o->x1);
		t.EndDateTime = xTime(o->x2);
		t.BeginValue = o->y1;
		t.EndValue = o->y2;
		t.Color = o->col;
		t.LineWidth = o->width;
		t.LineStyle = (SubgraphLineStyles)(lineStyle(o->lstyle));
		sc.UseTool(t);
		++usedLines;
	}

	int usedBoxes = 0, usedBoxText = 0;
	for (int64_t id : V.R.order[K_BOX])
	{
		const VObj* o = V.R.Get(id);
		if (o == nullptr || usedBoxes >= MAX_BOXES || naD(o->y1) || naD(o->y2) || o->x1 == NA_I) continue;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = xTime(o->x1);
		t.EndDateTime = xTime(o->x2);
		t.BeginValue = o->y1;
		t.EndValue = o->y2;
		t.Color = o->col;   // Pine border is the fill colour at 0% transparency when shown
		t.SecondaryColor = o->fill;
		t.TransparencyLevel = o->fillTr;
		t.LineWidth = o->border ? 1 : 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
		if (!o->text.empty())
		{
			// Pine box text, text_halign right, text_valign bottom
			s_UseTool x;
			x.Clear();
			x.ChartNumber = sc.ChartNumber;
			x.DrawingType = DRAWING_TEXT;
			x.LineNumber = lineBase + SLOT_BOXTEXT + usedBoxText;
			x.AddMethod = UTAM_ADD_OR_ADJUST;
			x.AddAsUserDrawnDrawing = 0;
			x.Region = sc.GraphRegion;
			x.BeginDateTime = xTime(o->x2);
			x.BeginValue = (std::min)(o->y1, o->y2);
			x.Text = o->text.c_str();
			x.Color = o->textCol;
			x.FontSize = o->size;
			x.FontFace = "Consolas";
			x.TransparentLabelBackground = 1;
			x.TextAlignment = DT_RIGHT | DT_BOTTOM;
			sc.UseTool(x);
			++usedBoxText;
		}
	}

	int usedLabels = 0;
	for (int64_t id : V.R.order[K_LABEL])
	{
		const VObj* o = V.R.Get(id);
		if (o == nullptr || usedLabels >= MAX_LABELS || o->text.empty() || naD(o->y1) || o->x1 == NA_I) continue;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = xTime(o->x1);
		t.BeginValue = o->y1;
		t.Text = o->text.c_str();
		t.Color = o->textCol;
		t.FontSize = o->size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		// Pine label_left: text right of the point; label_up: below; label_down: above
		t.TextAlignment = o->lbStyle == LB_LEFT ? (DT_LEFT | DT_VCENTER) : o->lbStyle == LB_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	auto fixedText = [&](int slot, const std::string& text, COLORREF c, int size, double hx, double vy, int align) {
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + slot;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		t.BeginDateTime = hx;   // horizontal position in % of the chart width
		t.BeginValue = vy;      // vertical position in % of the region height
		t.TextAlignment = align;
		t.Text = text.c_str();
		t.Color = c;
		t.FontSize = size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
	};

	// ---- watermark (Pine table at bottom_center, barstate.islast) ----
	int usedWm = 0;
	if (in.wmOn && timeChart)
	{
		const int m = E.tfSec / 60;
		// Pine: minutes charts give "Nh" / "Nm", other charts timeframe.period ("30S", "D", "2D")
		std::string tfLabel = E.tfSec % 60 != 0 ? std::to_string(E.tfSec) + "S"
			: E.tfSec % 86400 == 0 ? (E.tfSec == 86400 ? std::string("D") : std::to_string(E.tfSec / 86400) + "D")
			: m % 60 == 0 ? std::to_string(m / 60) + "h" : std::to_string(m) + "m";
		SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[lastBar], TIMEZONE_NEW_YORK);
		static const char* MON[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
		int mo = (std::min)(12, (std::max)(1, ny.GetMonth()));
		char date[32];
		snprintf(date, sizeof(date), "%d %s %d", ny.GetDay(), MON[mo - 1], ny.GetYear());
		std::string wm = "2022 Model Pro+ | ICTKESIK(" + tfLabel + ")\n" + std::string(sc.Symbol.GetChars()) + "\n" + date;
		fixedText(SLOT_WM, wm, in.wmCol, 11, 50.0, 2.0, DT_CENTER | DT_BOTTOM);
		usedWm = 1;
	}

	// ---- checklist (Pine table at bottom_right, barstate.islast) ----
	int usedChk = 0;
	if (in.chkOn && timeChart)
	{
		bool show = false;
		bool uniRows = in.model != 1;
		bool cSweep = false, cMss = false, cFvg = false, cBrk = false, cDisc = false, cPda = false, cPd = false, cSmt = false;
		std::string gr;
		const double lastC = sc.Close[lastBar];
		if (V.lastS.valid)
		{
			show = true;
			uniRows = V.lastS.uni;
			cSweep = cMss = cFvg = true;
			cBrk = V.lastS.ckBrk; cDisc = V.lastS.ckDisc; cPda = V.lastS.ckPda; cPd = V.lastS.ckPd; cSmt = V.lastS.ckSmt;
			gr = V.lastS.grade;
		}
		else
		{
			bool useL = V.legL.active && (!V.legS.active || V.legL.swBar >= V.legS.swBar);
			bool useS = V.legS.active && !useL;
			if (useL || useS)
			{
				const Leg& gv = useL ? V.legL : V.legS;
				show = true;
				cSweep = true;
				cMss = gv.mss; cFvg = gv.fvg; cBrk = gv.brk;
				cDisc = useL ? lastC < E.eq90 : lastC > E.eq90;
				E.S = &V;
				cPda = E.PdaFor(gv, useL);
				cPd = gv.src == "PDL" || gv.src == "PDH";
				cSmt = in.smtOn && V.lastSmtBar != NA_I && lastBar - V.lastSmtBar <= E.legBars / 2.0;
				gr = GradeOf((cDisc ? 1 : 0) + (cPda ? 1 : 0) + (cPd ? 1 : 0) + (cSmt ? 1 : 0));
			}
		}
		if (show)
		{
			std::string corrName = in.smtName;
			if (corrName.empty())
			{
				std::string sym = sc.Symbol.GetChars();
				corrName = (sym.compare(0, 2, "ES") == 0 || sym.compare(0, 3, "MES") == 0) ? "CME_MINI:NQ1!" : "CME_MINI:ES1!";
			}
			size_t colon = corrName.rfind(':');
			if (colon != std::string::npos) corrName = corrName.substr(colon + 1);
			for (size_t p = corrName.find("1!"); p != std::string::npos; p = corrName.find("1!"))
				corrName.erase(p, 2);
			const std::string smtTxt = in.smtShowCorr ? "SMT w/ " + corrName : "SMT";
			std::vector<std::string> names;
			std::vector<bool> vals;
			names.push_back("Liquidity Sweep"); vals.push_back(cSweep);
			names.push_back("Structure Shift"); vals.push_back(cMss);
			names.push_back("Fair Value Gap"); vals.push_back(cFvg);
			if (uniRows) { names.push_back("Breaker Block"); vals.push_back(cBrk); }
			names.push_back("Within Discount"); vals.push_back(cDisc);
			names.push_back("PDA Delivery"); vals.push_back(cPda);
			names.push_back("Prev Day Sweep"); vals.push_back(cPd);
			names.push_back(smtTxt); vals.push_back(cSmt);
			auto pad = [](std::string s, size_t w) { while (s.size() < w) s += ' '; return s; };
			std::string txt = pad("Checklist", 18) + "Status\n";
			for (size_t r = 0; r < names.size(); ++r)
				txt += pad(names[r], 18) + (vals[r] ? "Yes" : "No") + "\n";
			if (in.gradeOn)
				txt += pad("Grade", 18) + gr + "\n";
			fixedText(SLOT_CHK, txt, in.chkCell, in.chkSize, 98.0, 2.0, DT_RIGHT | DT_BOTTOM);
			usedChk = 1;
		}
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
	sweep(SLOT_WM, usedWm, r_UsedWm, 1);
	sweep(SLOT_CHK, usedChk, r_UsedChk, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedBoxes = usedBoxes;
	r_UsedBoxText = usedBoxText;
	r_UsedWm = usedWm;
	r_UsedChk = usedChk;
}
