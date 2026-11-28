#include "sierrachart.h"
SCDLLName("Delivered iFVG+ z1.1")

/*
  Delivered iFVG+  -  Sierra Chart ACSIL port, version z1.1

  Original: "Delivered iFVG+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/delivered-ifvg-plus/delivered-ifvg-plus.pine in this repository.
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
                         transparency (93, as in Pine) is now set with
                         sc.SetChartStudyTransparencyLevel when the study
                         loads or the chartbook opens.
                       - Alerts now pass the bar index to sc.SetAlert, so
                         they fire on the bar that triggered them (the study
                         loops over bars itself, and the short form uses
                         sc.Index).
                       - Position sizing falls back to a point value of 1
                         when Sierra reports no currency value per tick or
                         no tick size, instead of dividing by zero; the
                         contract count is capped.

  How the port maps the Pine script
    - Everything in the Pine `barstate.isconfirmed` block runs once per closed
      bar, in order, with a persistent last-processed index; a full
      recalculation rebuilds from the first bar.
    - Pine creates, moves and deletes its drawings while it walks the bars. The
      port keeps the same objects in a virtual drawing table (same handles, same
      "na" checks, same garbage collection of the oldest object past 500 lines,
      500 labels, 200 boxes) and copies the table to Sierra drawings after the
      bar loop. Handles of collected objects stay non-na, as in Pine.
    - Gap timeframes, the LRL timeframe and the 5m bounce timeframe are rebuilt
      from the chart bars with UTC-epoch buckets (`time / period`), as the Pine
      script itself does for the gap timeframes.
    - ta.atr, ta.pivothigh/low and the window sessions are computed per bar.

  Differences from the Pine version
    - Pine `timenow` (lookback filter) is the time of the chart's last bar.
    - The 5m bounce data (Pine request.security with [1] and lookahead) is the
      previous bucket built from chart bars; the first bucket on the chart is
      missing, and buckets follow UTC-epoch boundaries.
    - ta.pivothigh/low: the centre bar must be strictly higher (lower) than every
      other bar of the window. Tie handling of TradingView is undocumented.
    - Timeframe inputs are numbers: gap timeframes in seconds, LRL / bounce /
      hide-above timeframes in minutes (0 = chart timeframe). Sessions are
      hhmm integers in New York time, all days of the week.
    - Tooltips (entry tag notes, panel notes) do not exist in Sierra; dropped.
    - Box border transparency is not available: a border with transparency
      below 100 is drawn opaque; "Box borders" off draws no border. Lines have
      no alpha. Window shading uses the transparent background draw style at
      93% (study Transparency Level, set to 93 when the study is added or the
      chartbook is opened).
    - The panel is one fixed-position text drawing in Consolas; the key column
      fade and the "Panel cells" background colour are not reproduced.
    - The touch dots (label.style_circle) are drawn as a "●" text glyph.
    - Alerts: Sierra alert 1 / 2 on the bar close where Pine's alertcondition
      would trigger, only for the newest closed bar (input to enable).
    - Contract sizing uses Sierra's currency value per point
      (sc.CurrencyValuePerTick / sc.TickSize) for syminfo.pointvalue, or 1
      when Sierra reports no currency value per tick.
    - The chart must be time-based (seconds per bar > 0).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <climits>
#include <limits>
#include <memory>
#include <unordered_map>

namespace difvg_z11 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
const int64_t NA_T = INT64_MIN;
const int NA_I = INT_MIN;
const int64_t NO_ID = -1;
inline bool naD(double v) { return std::isnan(v); }

// ---------- virtual drawing table (Pine line / label / box objects) ----------

enum { K_LINE = 0, K_LABEL = 1, K_BOX = 2 };
enum { LS_SOLID = 0, LS_DASHED = 1, LS_DOTTED = 2 };
enum { LB_LEFT = 0, LB_RIGHT, LB_UP, LB_DOWN, LB_CIRCLE };

struct VObj
{
	int kind = K_LINE;
	int x1 = 0, x2 = 0;
	double y1 = 0, y2 = 0;
	COLORREF col = 0;        // line colour, box border colour, label background
	int borderTr = 0;        // box border transparency (100 = none)
	int lstyle = LS_SOLID;
	int width = 1;
	COLORREF fill = 0;       // box fill
	int fillTr = 0;
	std::string text;
	COLORREF textCol = 0;
	int lbStyle = LB_LEFT;
	int size = 9;
};

struct Registry
{
	std::unordered_map<int64_t, VObj> objs;
	std::deque<int64_t> order[3];
	int alive[3] = { 0, 0, 0 };
	int maxN[3] = { 500, 500, 200 };   // Pine max_lines_count / max_labels_count / max_boxes_count
	int64_t next = 0;

	void Clear()
	{
		objs.clear();
		for (int k = 0; k < 3; ++k) { order[k].clear(); alive[k] = 0; }
		next = 0;
	}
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

struct Gap
{
	int slot = 0, secs = 0, dir = 0;
	double top = NA_D, bot = NA_D, ext = NA_D;
	int born = 0;
	int64_t bt = 0;
	int state = 0;
	int invBar = NA_I;
	double invBody = NA_D;
	int64_t bx = NO_ID, lb = NO_ID, ln = NO_ID;
};

struct Zone   // Pine type Ctx (5m FVG bounce zone)
{
	int dir = 0;
	double top = NA_D, bot = NA_D;
	int born = 0;
	int64_t bt = 0;
	int64_t bx = NO_ID, lb = NO_ID;
	bool used = false;
	bool arm = false;
	int xr = NA_I;
};

struct Lrl
{
	bool above = false;
	int x1 = 0;
	double y1 = 0, slope = 0;
	int xLast = 0;
	int64_t tLast = 0;
	int touches = 0;
	int state = 0;
	bool used = false;
	int64_t ln = NO_ID, lb = NO_ID;
	std::vector<int64_t> tm;
};

typedef std::shared_ptr<Gap> GapP;
typedef std::shared_ptr<Zone> ZoneP;
typedef std::shared_ptr<Lrl> LrlP;

struct Trade
{
	int dir = 0;
	double entry = 0, sl = 0, sl0 = 0, tp = 0, risk = 0;
	int contracts = 0;
	int bar0 = 0;
	int64_t t0 = 0;
	int endBar = 0;
	int status = 0;
	bool beDone = false;
	int beBar = NA_I;
	bool drawn = false;
	double res = NA_D;
	std::string tfName;
	bool aplus = false;
	double xp = NA_D;
	int64_t eln = NO_ID, sln = NO_ID, tln = NO_ID, bln = NO_ID, trk = NO_ID;
	int64_t bxR = NO_ID, bxG = NO_ID, bxC = NO_ID;
	int64_t tag = NO_ID, slL = NO_ID, tpL = NO_ID, bLb = NO_ID, cxL = NO_ID;
	GapP gp;
	ZoneP cz;
	LrlP lr;
};
typedef std::shared_ptr<Trade> TradeP;

struct In
{
	int w1s, w1e; bool useWin2; int w2s, w2e; int maxDay;
	int rules, dirMode; bool vShape; int vBars; double vBody; bool hiRule; int gapAge; double maxFar, roomR;
	int secs[5]; bool on[5]; int minGap, maxTrack;
	bool ctxOn; int ctxTf; bool ctxReq; int ctxTol, ctxAge;
	bool lrlReq; int lrlTf, minTouch, lrlStr, swingMin, lookMin; double touchAtr; int brkTicks; double brkAtr, maxSlope; int maxLrl, lrlLife;
	int stopMode, stopBuf, minStop; double maxStopPts, tpR; bool beOn; double beR; int holdMin; double riskUsd;
	int detail, tfLimit, lookback, planStyle, entryLen, pastTrades; bool delStop, oldRisk;
	bool showWin, showTrig, showLrl, showLive, showPending, showBounce, showTouch; int lrlTail; bool lrlToPrice; int maxGapsShown, maxLrlShown;
	bool showLabels, showPrices; int riskText; bool sizeText; int textSize, ctxSize;
	bool showTable; int tableSpot; bool compact; int panelSize;
	COLORREF longCol, shortCol, slCol, tpCol, beCol, lrlCol, fvgCol, ctxCol, zoneCol, trkCol, stopBoxCol, tgtBoxCol, panelTxt;
	int entryW, slW, lrlW, fvgTr, zoneTr, boxTr; bool showBorder;
	bool alerts;
};

struct State
{
	Registry R;
	std::deque<GapP> gapList;
	std::deque<LrlP> lrlList;
	std::deque<TradeP> tradeList;
	std::deque<ZoneP> ctxList;
	std::deque<int> phX, plX, cpHX, cpLX, lkHb, lkLb;
	std::deque<double> phP, plP, cpHP, cpLP, lkH, lkL, cxH, cxL;
	double sRO[5], sRH[5], sRL[5], sP1H[5], sP1L[5], sP2H[5], sP2L[5];
	int64_t sCid[5];
	double rH = NA_D; int rHb = 0; double rL = NA_D; int rLb = 0;
	double lastPH = NA_D, lastPL = NA_D;
	int tradesToday = 0;
	bool hasAbove = false, hasBelow = false;
	double lastRes = NA_D;
	int lastSt = -1;
	int nNoLrl = 0, nRoom = 0, nStop = 0, nDay = 0, nAge = 0, nExp = 0, nCap = 0, nLrlCap = 0, nSwept = 0, nV = 0;
	std::string lastBlk = "none";
	int nBnc = 0, nFar = 0, nTr = 0, nWin = 0, nLoss = 0, nBE = 0, nTimed = 0;
	double sumR = 0.0;

	// series kept by the port
	int lastDone = -1;
	std::vector<int64_t> barTime;
	double prevClose = NA_D, atr = NA_D, trSum = 0; int trCount = 0;
	bool prevInW1 = false, prevInW2 = false, prevInWin = false;
	int64_t prevLBucket = NA_T;
	int64_t cxBucket = NA_T; double cxBH = NA_D, cxBL = NA_D, cxBC = NA_D; int64_t cxBT = NA_T;
	double cxHi = NA_D, cxLo = NA_D, cxCl = NA_D; int64_t cxTm = NA_T, prevCxTm = NA_T;
	// time conversion cache (offsets are constant within one chart-time hour)
	int64_t cacheHour = NA_T; double offUtc = 0, offNy = 0;

	void Reset()
	{
		*this = State();
		for (int k = 0; k < 5; ++k)
		{
			sRO[k] = sRH[k] = sRL[k] = sP1H[k] = sP1L[k] = sP2H[k] = sP2L[k] = NA_D;
			sCid[k] = 0;
		}
	}
};

// ---------- formatting ----------

static std::string Fmt(double v, int dec)
{
	if (!std::isfinite(v)) return "NaN";
	char b[48];
	snprintf(b, sizeof(b), "%.*f", dec, v);
	return b;
}
// Pine format "0.0#"
static std::string Fmt01(double v)
{
	std::string s = Fmt(v, 2);
	if (s.size() > 3 && s.back() == '0' && s[s.size() - 3] == '.') s.pop_back();
	return s;
}
static std::string TfName(int s)   // Pine f_tf
{
	if (s < 60) return std::to_string(s) + "S";
	if (s % 3600 == 0) return std::to_string(s / 3600) + "H";
	return std::to_string(s / 60) + "M";
}
static std::string Lower(std::string s)
{
	for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	return s;
}
inline bool InSess(int m, int s, int e)   // [start, end) in minutes, overnight when start >= end
{
	return s < e ? (m >= s && m < e) : (m >= s || m < e);
}

const char* const DOT = " \xC2\xB7 ";   // " · "
const char* const CR = "free script by @arleaynt \xC2\xB7 if you paid for this, you were scammed :(";

// ---------- the engine: Pine functions working on one closed bar ----------

struct Eng
{
	SCStudyInterfaceRef sc;
	State& S;
	const In& in;
	int chartSecs = 60;
	double mintick = 0.25;
	double pointValue = 1.0;
	int ctxSecs = 0, lrlSecs = 0;
	bool aL = false, aC = false;
	int swBars = 1, lookBars = 10, tailBars = 1;
	// per bar
	int bar = 0;
	double O = 0, H = 0, L = 0, C = 0;
	int64_t time = 0, timeClose = 0;
	bool inLook = true, inWin = false;
	double atrV = NA_D, atrL = 0, tolU = 0;

	Eng(SCStudyInterfaceRef s, State& st, const In& i) : sc(s), S(st), in(i) {}

	double Hi(int b) { return sc.High[b]; }
	double Lo(int b) { return sc.Low[b]; }
	std::string P(double p) { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); }

	// --- drawing primitives (Pine f_lbl / f_lbs / f_ln / box.new) ---
	int64_t Lbl(int x, double y, const std::string& txt, COLORREF col, int sz, bool keep)
	{
		VObj o; o.kind = K_LABEL; o.x1 = x; o.y1 = y;
		o.text = (in.showLabels || keep) ? txt : "";
		o.textCol = col; o.col = col; o.lbStyle = LB_LEFT; o.size = sz;
		return S.R.Add(o);
	}
	int64_t Lbs(int x, double y, const std::string& txt, COLORREF col, int sz, int sty)
	{
		VObj o; o.kind = K_LABEL; o.x1 = x; o.y1 = y;
		o.text = in.showLabels ? txt : "";
		o.textCol = col; o.col = col; o.lbStyle = sty; o.size = sz;
		return S.R.Add(o);
	}
	int64_t Ln(int x1, double y1, int x2, double y2, COLORREF col, int sty, int w)
	{
		VObj o; o.kind = K_LINE; o.x1 = x1; o.y1 = y1; o.x2 = x2; o.y2 = y2;
		o.col = col; o.lstyle = sty; o.width = w;
		return S.R.Add(o);
	}
	// f_bc(): border transparency is 100 when borders are off
	int Bc(int tr) const { return in.showBorder ? tr : 100; }
	int64_t Box(int left, double top, int right, double bottom, COLORREF bcol, int btr, int bsty, COLORREF fill, int ftr)
	{
		VObj o; o.kind = K_BOX; o.x1 = left; o.y1 = top; o.x2 = right; o.y2 = bottom;
		o.col = bcol; o.borderTr = btr; o.lstyle = bsty; o.width = 1; o.fill = fill; o.fillTr = ftr;
		return S.R.Add(o);
	}
	void SetX2(int64_t id, int x) { if (VObj* o = S.R.Get(id)) o->x2 = x; }
	void SetLX(int64_t id, int x) { if (VObj* o = S.R.Get(id)) o->x1 = x; }

	// --- LRL helpers ---
	double Lv(const Lrl& l, int x) const { return l.y1 + l.slope * (x - l.x1); }
	int LrlX(const Lrl& l) const { return in.lrlToPrice ? bar : (std::min)(bar, l.xLast + tailBars); }
	int LrlMid(const Lrl& l, int xe) const { return (int)std::floor((l.x1 + xe) / 2.0 + 0.5); }

	void Touch(Lrl& l, int x, double p)
	{
		if (in.showTouch && in.showLrl && inLook)
		{
			VObj o; o.kind = K_LABEL; o.x1 = x; o.y1 = p; o.text = "";
			o.col = in.lrlCol; o.textCol = in.lrlCol; o.lbStyle = LB_CIRCLE; o.size = 7;
			l.tm.push_back(S.R.Add(o));
		}
	}
	void LrlDraw(Lrl& l, bool force)
	{
		if (in.showLrl && inLook && (in.showLive || force || in.detail == 2))
		{
			int xe = LrlX(l);
			double lv = Lv(l, xe);
			l.ln = Ln(l.x1, l.y1, xe, lv, in.lrlCol, LS_SOLID, in.lrlW);
			int xm = LrlMid(l, xe);
			l.lb = Lbs(xm, Lv(l, xm), "LRLR", in.lrlCol, in.ctxSize, l.above ? LB_DOWN : LB_UP);
		}
	}
	void LrlDel(Lrl& l)
	{
		S.R.Del(l.ln);
		S.R.Del(l.lb);
		for (int64_t m : l.tm) S.R.Del(m);
		l.tm.clear();
		l.ln = NO_ID;
		l.lb = NO_ID;
	}
	void LrlSweptLook(Lrl& l)
	{
		if (VObj* o = S.R.Get(l.ln)) { o->col = in.fvgCol; o->lstyle = LS_DOTTED; }
		if (VObj* o = S.R.Get(l.lb)) { o->text = in.showLabels ? "LRLR \xE2\x9C\x95" : ""; o->textCol = in.fvgCol; }
		for (int64_t m : l.tm)
			if (VObj* o = S.R.Get(m)) o->col = in.fvgCol;
	}
	int CapLrl(bool above)
	{
		int act = 0;
		for (const LrlP& l : S.lrlList)
			if (l->state == 0 && l->above == above) act += 1;
		int cut = 0;
		size_t i = 0;
		while (act > in.maxLrl && i < S.lrlList.size())
		{
			Lrl& o = *S.lrlList[i];
			if (o.state == 0 && o.above == above)
			{
				o.state = 2;
				LrlDel(o);
				act -= 1;
				cut += 1;
			}
			i += 1;
		}
		return cut;
	}
	bool OnBand(bool above, double p, double lv, double tolD) const
	{
		return above ? (p <= lv + tolU && p >= lv - tolD) : (p >= lv - tolU && p <= lv + tolD);
	}
	void LrlPivot(bool above, std::deque<int>& xs, std::deque<double>& ps)
	{
		const int n = (int)xs.size() - 1;
		const int xn = xs[n];
		const double pn = ps[n];
		const int64_t tPiv = S.barTime[xn];
		const double tolD = in.touchAtr * atrL;
		bool extended = false;
		for (const LrlP& lp : S.lrlList)
		{
			Lrl& l = *lp;
			if (l.state == 0 && l.above == above && !extended && xn > l.xLast)
			{
				double lv = Lv(l, xn);
				if (OnBand(above, pn, lv, tolD))
				{
					l.touches += 1;
					l.xLast = xn;
					l.tLast = tPiv;
					Touch(l, xn, pn);
					extended = true;
				}
			}
		}
		if (!extended && n >= 1)
		{
			int bestM = -1, bestCnt = 0, bestSpan = 0;
			for (int m = 0; m <= n - 1; ++m)
			{
				int xm = xs[m];
				double pm = ps[m];
				if (bar - xm <= lookBars && xn > xm)
				{
					double sm = (pn - pm) / (xn - xm);
					bool slopeOk = in.maxSlope <= 0 || std::fabs(sm) * 3600.0 / chartSecs <= in.maxSlope * atrL;
					if (slopeOk)
					{
						int cnt = 0;
						for (int k = m; k <= n; ++k)
						{
							double lk = pm + sm * (xs[k] - xm);
							if (OnBand(above, ps[k], lk, tolD)) cnt += 1;
						}
						if (cnt >= in.minTouch && (cnt > bestCnt || (cnt == bestCnt && xn - xm > bestSpan)))
						{
							bool clean = true;
							int b = xm;
							while (clean && b <= xn)
							{
								double lb = pm + sm * (b - xm);
								bool brk = above ? Hi(b) > lb + tolU : Lo(b) < lb - tolU;
								if (brk) clean = false;
								b += 1;
							}
							if (clean)
							{
								bestM = m;
								bestCnt = cnt;
								bestSpan = xn - xm;
							}
						}
					}
				}
			}
			if (bestM >= 0)
			{
				int xm2 = xs[bestM];
				double pm2 = ps[bestM];
				double sb = (pn - pm2) / (xn - xm2);
				LrlP nl = std::make_shared<Lrl>();
				nl->above = above; nl->x1 = xm2; nl->y1 = pm2; nl->slope = sb;
				nl->xLast = xn; nl->tLast = tPiv; nl->touches = bestCnt;
				for (int k = bestM; k <= n; ++k)
				{
					double lk2 = pm2 + sb * (xs[k] - xm2);
					if (OnBand(above, ps[k], lk2, tolD))
						Touch(*nl, xs[k], ps[k]);
				}
				S.lrlList.push_back(nl);
				LrlDraw(*nl, false);
				bool gone = false;
				int bk = xn + 1;
				while (!gone && bk <= bar)
				{
					double lbk = pm2 + sb * (bk - xm2);
					bool brk2 = above ? Hi(bk) > lbk + tolU : Lo(bk) < lbk - tolU;
					if (brk2) gone = true;
					bk += 1;
				}
				if (gone)
				{
					nl->state = 1;
					if (in.detail != 0 && nl->ln != NO_ID)
						LrlSweptLook(*nl);
					else
						LrlDel(*nl);
				}
			}
		}
	}
	void TrimLrl()
	{
		int c = 0;
		for (int i = (int)S.lrlList.size() - 1; i >= 0; --i)
		{
			Lrl& l = *S.lrlList[i];
			if (l.ln != NO_ID)
			{
				c += 1;
				if (c > in.maxLrlShown) LrlDel(l);
			}
		}
	}
	void PruneLrl()
	{
		for (int i = (int)S.lrlList.size() - 1; i >= 0; --i)
		{
			Lrl& l = *S.lrlList[i];
			if (l.state != 0 && l.ln == NO_ID)
			{
				LrlDel(l);
				S.lrlList.erase(S.lrlList.begin() + i);
			}
		}
	}
	int LtfTouches(const Lrl& l)
	{
		double tolD = in.touchAtr * (naD(atrV) ? 0.0 : atrV);
		int c = 0;
		const std::deque<int>& ax = l.above ? S.cpHX : S.cpLX;
		const std::deque<double>& ap = l.above ? S.cpHP : S.cpLP;
		for (size_t i = 0; i < ax.size(); ++i)
		{
			int xk = ax[i];
			double pk = ap[i];
			if (xk >= l.x1 && xk <= bar)
			{
				double lk = Lv(l, xk);
				if (OnBand(l.above, pk, lk, tolD)) c += 1;
			}
		}
		return c;
	}

	// --- bounce zones ---
	ZoneP Bounce(int td, const Gap& g)
	{
		ZoneP r;
		double tol = in.ctxTol * mintick;
		for (const ZoneP& z : S.ctxList)
		{
			if (z->dir == td && z->born < g.born)
			{
				bool tap = td == 1 ? (g.ext <= z->top && g.ext >= z->bot - tol) : (g.ext >= z->bot && g.ext <= z->top + tol);
				if (tap) r = z;
			}
		}
		return r;
	}
	void CtxShow(Zone& z, bool want)
	{
		if (want && z.bx == NO_ID)
		{
			int left = z.born - (int)(3.0 * ctxSecs / chartSecs);
			int xr0 = z.xr == NA_I ? bar + in.entryLen : z.xr;
			z.bx = Box(left, z.top, xr0, z.bot, in.zoneCol, Bc(20), LS_SOLID, in.zoneCol, in.zoneTr);
			z.lb = Lbs(xr0, (z.top + z.bot) / 2, Lower(TfName(ctxSecs)) + " fvg", in.ctxCol, in.ctxSize, LB_RIGHT);
		}
		else if (!want && z.bx != NO_ID)
		{
			S.R.Del(z.bx);
			S.R.Del(z.lb);
			z.bx = NO_ID;
			z.lb = NO_ID;
		}
		if (z.bx != NO_ID)
		{
			int xr1 = z.xr == NA_I ? bar + in.entryLen : z.xr;
			SetX2(z.bx, xr1);
			SetLX(z.lb, xr1);
		}
	}

	// --- gaps ---
	std::string GapTxt(const Gap& g)
	{
		std::string kind = g.dir == 1 ? "bull" : "bear";
		double lvl = g.dir == 1 ? g.bot : g.top;
		return TfName(g.secs) + " " + kind + " fvg" + (in.showPrices ? " " + P(lvl) : "");
	}
	void GapDel(Gap& g)
	{
		S.R.Del(g.bx);
		S.R.Del(g.lb);
		S.R.Del(g.ln);
		g.bx = NO_ID;
		g.lb = NO_ID;
		g.ln = NO_ID;
	}
	int GapLeft(const Gap& g) const { return g.born - (std::max)(2, (int)(3.0 * g.secs / chartSecs) - 1); }
	void GapShow(Gap& g, bool want)
	{
		if (want && g.bx == NO_ID)
		{
			g.bx = Box(GapLeft(g), g.top, bar, g.bot, in.fvgCol, Bc(15), LS_DASHED, in.fvgCol, in.fvgTr);
			g.lb = Lbl(bar, g.dir == 1 ? g.bot : g.top, GapTxt(g), in.ctxCol, in.ctxSize, false);
		}
		else if (!want && g.bx != NO_ID)
			GapDel(g);
		if (g.bx != NO_ID && g.state == 0)
		{
			SetX2(g.bx, bar);
			SetLX(g.lb, bar);
		}
	}
	void GapDone(Gap& g)
	{
		g.state = 4;
		if (in.detail != 2)
			GapDel(g);
		else if (g.bx != NO_ID)
		{
			if (VObj* o = S.R.Get(g.bx)) { o->x2 = bar; o->lstyle = LS_DOTTED; o->col = in.fvgCol; o->borderTr = Bc(50); }
			if (VObj* o = S.R.Get(g.lb)) { o->x1 = bar; o->text = in.showLabels ? TfName(g.secs) + " FVG" : ""; }
		}
	}
	void GapInv(Gap& g, int td, COLORREF col)
	{
		double edge = td == -1 ? g.bot : g.top;
		int xr = bar + in.entryLen;
		if (in.showTrig && inLook)
		{
			if (g.bx == NO_ID)
				g.bx = Box(GapLeft(g), g.top, xr, g.bot, RGB(0x21, 0x96, 0xF3), 0, LS_SOLID, RGB(0x21, 0x96, 0xF3), 90);   // Pine defaults, restyled below
			if (VObj* o = S.R.Get(g.bx))
			{
				o->x2 = xr; o->lstyle = LS_SOLID; o->col = in.zoneCol; o->borderTr = Bc(20);
				o->fill = in.zoneCol; o->fillTr = in.zoneTr;
			}
			S.R.Del(g.lb);
			g.lb = NO_ID;
			g.ln = Ln(g.born, edge, bar, edge, col, LS_SOLID, 1);
		}
		else
			GapDel(g);
	}
	void GapWait(Gap& g, const std::string& up)
	{
		double edge = g.dir == 1 ? g.bot : g.top;
		if (in.showTrig && inLook)
		{
			if (g.bx == NO_ID)
				g.bx = Box(GapLeft(g), g.top, bar, g.bot, RGB(0x21, 0x96, 0xF3), 0, LS_SOLID, RGB(0x21, 0x96, 0xF3), 90);
			if (VObj* o = S.R.Get(g.bx))
			{
				o->x2 = bar; o->lstyle = LS_DOTTED; o->col = in.fvgCol; o->borderTr = Bc(40);
				o->fill = in.fvgCol; o->fillTr = 94;
			}
			std::string txt = TfName(g.secs) + " IFVG" + DOT + "wait " + up;
			if (g.lb == NO_ID)
				g.lb = Lbl(bar, edge, txt, in.ctxCol, in.ctxSize, false);
			else if (VObj* o = S.R.Get(g.lb))
			{
				o->x1 = bar; o->y1 = edge; o->text = in.showLabels ? txt : "";
			}
		}
		else
			GapDel(g);
	}
	void TrimGaps()
	{
		int c = 0;
		for (int i = (int)S.gapList.size() - 1; i >= 0; --i)
		{
			Gap& g = *S.gapList[i];
			if ((g.state == 2 || g.state == 4 || g.state == 5) && g.bx != NO_ID)
			{
				c += 1;
				if (c > in.maxGapsShown)
				{
					GapDel(g);
					g.state = 3;
				}
			}
		}
	}
	void PruneGaps()
	{
		for (int i = (int)S.gapList.size() - 1; i >= 0; --i)
		{
			Gap& g = *S.gapList[i];
			if (g.state == 3 || ((g.state == 2 || g.state == 4 || g.state == 5) && g.bx == NO_ID))
			{
				GapDel(g);
				S.gapList.erase(S.gapList.begin() + i);
			}
		}
	}
	// Pine f_slot(): one gap timeframe rebuilt from the chart bars
	void Slot(int idx, int secs, bool act)
	{
		if (!act) return;
		const int64_t ms = (int64_t)secs * 1000;
		int64_t cid = time / ms;
		if (cid != S.sCid[idx])
		{
			S.sCid[idx] = cid;
			S.sRO[idx] = O; S.sRH[idx] = H; S.sRL[idx] = L;
		}
		else
		{
			// Pine math.max/min with an na operand returns na
			S.sRH[idx] = naD(S.sRH[idx]) ? NA_D : (std::max)(S.sRH[idx], H);
			S.sRL[idx] = naD(S.sRL[idx]) ? NA_D : (std::min)(S.sRL[idx], L);
		}
		if (timeClose % ms == 0)
		{
			double ch = S.sRH[idx], cl = S.sRL[idx];
			double p1h = S.sP1H[idx], p1l = S.sP1L[idx], p2h = S.sP2H[idx], p2l = S.sP2L[idx];
			for (const GapP& gp : S.gapList)
			{
				Gap& g = *gp;
				if (g.state == 0 && g.slot == idx && g.born < bar)
				{
					bool inv = g.dir == 1 ? C < g.bot : C > g.top;
					if (inv)
					{
						g.state = 1;
						g.invBar = bar;
						g.invBody = std::fabs(C - S.sRO[idx]);
					}
				}
			}
			bool bull = cl > p2h && cl - p2h >= in.minGap * mintick;
			bool bear = ch < p2l && p2l - ch >= in.minGap * mintick;
			if (bull || bear)
			{
				GapP ng = std::make_shared<Gap>();
				ng->slot = idx; ng->secs = secs; ng->dir = bull ? 1 : -1;
				ng->top = bull ? cl : p2l;
				ng->bot = bull ? p2h : ch;
				if (bull)
					ng->ext = (naD(p1h) || naD(ch)) ? NA_D : (std::max)(p2h, (std::max)(p1h, ch));
				else
					ng->ext = (naD(p1l) || naD(cl)) ? NA_D : (std::min)(p2l, (std::min)(p1l, cl));
				ng->born = bar; ng->bt = time;
				S.gapList.push_back(ng);
			}
			S.sP2H[idx] = p1h; S.sP2L[idx] = p1l;
			S.sP1H[idx] = ch; S.sP1L[idx] = cl;
		}
	}

	// --- trades ---
	COLORREF TCol(const Trade& t) const { return t.status == 2 || t.status == 3 ? RGB(0x8D, 0x94, 0x9F) : (t.dir == 1 ? in.longCol : in.shortCol); }
	std::string Sig(const Trade& t)
	{
		std::string nm = !t.cz ? "LRIFVG" : "DINV";
		std::string s = nm + (t.dir == 1 ? "+" : "-") + " " + t.tfName + (t.aplus ? " \xE2\x97\x8F" : "");
		if (in.sizeText)
			s += " " + std::to_string(t.contracts) + " contracts = $" + Fmt(t.contracts * t.risk * pointValue, 0);
		return s;
	}
	std::string SlTxt(const Trade& t)
	{
		return in.riskText == 2 ? "" : in.riskText == 1 ? "SL" : "SL" + (in.showPrices ? " " + P(t.sl0) : std::string());
	}
	std::string TpTxt(const Trade& t)
	{
		std::string rs = Fmt01(in.tpR) + "R";
		return in.riskText == 2 ? "" : in.riskText == 1 ? "TP " + rs : "TP " + rs + (in.showPrices ? " " + P(t.tp) : std::string());
	}
	void TradeMake(Trade& t, const ZoneP& bz)
	{
		COLORREF c = t.dir == 1 ? in.longCol : in.shortCol;
		int xr = bar + in.entryLen;
		t.eln = Ln(bar, t.entry, xr, t.entry, c, LS_SOLID, in.entryW);
		t.tag = Lbl(xr, t.entry, Sig(t), c, in.textSize, true);
		if (in.planStyle == 0)
		{
			t.bxR = Box(bar, t.dir == 1 ? t.entry : t.sl, xr, t.dir == 1 ? t.sl : t.entry, in.stopBoxCol, Bc(30), LS_SOLID, in.stopBoxCol, in.boxTr);
			t.bxG = Box(bar, t.dir == 1 ? t.tp : t.entry, xr, t.dir == 1 ? t.entry : t.tp, in.tgtBoxCol, Bc(30), LS_SOLID, in.tgtBoxCol, in.boxTr);
		}
		else if (in.planStyle == 1)
		{
			t.sln = Ln(bar, t.sl, xr, t.sl, in.slCol, LS_DOTTED, in.slW);
			t.tln = Ln(bar, t.tp, xr, t.tp, in.tpCol, LS_DOTTED, in.slW);
		}
		if (in.planStyle != 2)
		{
			t.slL = Lbl(xr, t.sl, SlTxt(t), in.slCol, in.ctxSize, false);
			t.tpL = Lbl(xr, t.tp, TpTxt(t), in.tpCol, in.ctxSize, false);
		}
		if (in.planStyle == 0)
			t.trk = Ln(bar, t.entry, bar, t.entry, in.trkCol, LS_DASHED, 1);
		if (bz)
		{
			bz->used = true;
			if (bz->xr == NA_I)
				bz->xr = bar + in.entryLen;
			CtxShow(*bz, true);
		}
		t.drawn = true;
	}
	void TradeUpd(Trade& t)
	{
		if (t.drawn && (t.status == 0 || bar - t.endBar < 5))
		{
			int x2 = t.status == 0 ? (std::max)(bar, t.bar0 + in.entryLen) : (std::max)(t.endBar, t.bar0 + 1);
			SetX2(t.sln, x2);
			SetLX(t.slL, x2);
			SetX2(t.tln, x2);
			SetLX(t.tpL, x2);
			int xb = t.status == 0 ? (std::max)(bar, t.bar0 + in.entryLen) : (std::max)(t.endBar, t.bar0 + in.entryLen);
			SetX2(t.bxR, xb);
			SetX2(t.bxG, xb);
			SetX2(t.bxC, xb);
			if (VObj* o = S.R.Get(t.trk))
			{
				o->x2 = t.status == 0 ? bar : t.endBar;
				o->y2 = t.status == 0 ? C : t.xp;
			}
			if (t.beDone && t.bln == NO_ID)
			{
				t.bln = Ln(t.beBar, t.entry, x2, t.entry, in.beCol, LS_DOTTED, in.slW);
				t.bLb = Lbl(x2, t.entry, "BE", in.beCol, in.ctxSize, false);
			}
			SetX2(t.bln, x2);
			SetLX(t.bLb, x2);
			COLORREF c = TCol(t);
			if (VObj* o = S.R.Get(t.eln)) o->col = c;
			if (VObj* o = S.R.Get(t.tag)) o->textCol = c;
			if (t.status != 0 && !in.oldRisk)
			{
				S.R.Del(t.sln); S.R.Del(t.tln); S.R.Del(t.bln);
				S.R.Del(t.bxR); S.R.Del(t.bxG);
				S.R.Del(t.slL); S.R.Del(t.tpL); S.R.Del(t.bLb);
				t.sln = t.tln = t.bln = t.bxR = t.bxG = t.slL = t.tpL = t.bLb = NO_ID;
			}
		}
	}
	void DelTrade(Trade& t)
	{
		S.R.Del(t.eln); S.R.Del(t.sln); S.R.Del(t.tln); S.R.Del(t.bln); S.R.Del(t.trk);
		S.R.Del(t.bxR); S.R.Del(t.bxG); S.R.Del(t.bxC);
		S.R.Del(t.tag); S.R.Del(t.slL); S.R.Del(t.tpL); S.R.Del(t.bLb); S.R.Del(t.cxL);
		if (t.gp)
			GapDel(*t.gp);
		if (t.cz)
		{
			bool shared = false;
			for (const TradeP& o : S.tradeList)
				if (o->cz && o->cz->bt == t.cz->bt && o->cz->dir == t.cz->dir && (o->bar0 != t.bar0 || o->dir != t.dir))
					shared = true;
			if (!shared)
			{
				t.cz->used = false;
				CtxShow(*t.cz, false);
			}
		}
		if (t.lr && t.lr->state != 0)
		{
			bool shl = false;
			for (const TradeP& o : S.tradeList)
				if (o->lr && o->lr->x1 == t.lr->x1 && o->lr->y1 == t.lr->y1 && (o->bar0 != t.bar0 || o->dir != t.dir))
					shl = true;
			if (!shl)
				LrlDel(*t.lr);
		}
	}
	void TrimTrades()
	{
		int c = 0;
		for (int i = (int)S.tradeList.size() - 1; i >= 0; --i)
		{
			Trade& t = *S.tradeList[i];
			if (t.status == 2 && in.delStop)
			{
				DelTrade(t);
				S.tradeList.erase(S.tradeList.begin() + i);
			}
			else if (t.status != 0)
			{
				c += 1;
				if (c > in.pastTrades)
				{
					DelTrade(t);
					S.tradeList.erase(S.tradeList.begin() + i);
				}
			}
		}
	}
	std::string Bt(const std::string& why, const Gap& g, int td)
	{
		// Pine str.format_time(time_close, "HH:mm", NY)
		SCDateTime closeDT(sc.BaseDateTimeIn[bar].GetAsDouble() + chartSecs / 86400.0);
		SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(closeDT, TIMEZONE_NEW_YORK);
		int secOfDay = ny.GetTimeInSeconds();
		char b[16];
		snprintf(b, sizeof(b), "%02d:%02d", (secOfDay / 3600) % 24, (secOfDay / 60) % 60);
		return std::string(b) + " " + (td == 1 ? "long " : "short ") + TfName(g.secs) + DOT + why;
	}
};

inline int64_t UtcMs(double utcDays)
{
	return (int64_t)std::llround((utcDays - 25569.0) * 86400.0) * 1000;
}

} // namespace difvg_z11

// ---------- inputs / subgraphs / slots ----------

enum InputIndex
{
	IN_W1_START = 0, IN_W1_END, IN_USE_W2, IN_W2_START, IN_W2_END, IN_MAX_DAY,
	IN_RULES, IN_DIR, IN_VSHAPE, IN_VBARS, IN_VBODY, IN_HIRULE, IN_GAP_AGE, IN_MAX_FAR, IN_ROOM_R,
	IN_TF_A, IN_ON_A, IN_TF_B, IN_ON_B, IN_TF_C, IN_ON_C, IN_TF_D, IN_ON_D, IN_TF_E, IN_ON_E, IN_MIN_GAP, IN_MAX_TRACK,
	IN_CTX_ON, IN_CTX_TF, IN_CTX_REQ, IN_CTX_TOL, IN_CTX_AGE,
	IN_LRL_REQ, IN_LRL_TF, IN_MIN_TOUCH, IN_LRL_STR, IN_SWING_MIN, IN_LOOK_MIN, IN_TOUCH_ATR, IN_BRK_TICKS, IN_BRK_ATR, IN_MAX_SLOPE, IN_MAX_LRL, IN_LRL_LIFE,
	IN_STOP_MODE, IN_STOP_BUF, IN_MIN_STOP, IN_MAX_STOP, IN_TP_R, IN_BE_ON, IN_BE_R, IN_HOLD_MIN, IN_RISK_USD,
	IN_DETAIL, IN_TF_LIMIT, IN_LOOKBACK, IN_PLAN, IN_ENTRY_LEN, IN_PAST_TRADES, IN_DEL_STOP, IN_OLD_RISK,
	IN_SHOW_WIN, IN_SHOW_TRIG, IN_SHOW_LRL, IN_SHOW_LIVE, IN_SHOW_PENDING, IN_SHOW_BOUNCE, IN_SHOW_TOUCH, IN_LRL_TAIL, IN_LRL_TO_PRICE, IN_MAX_GAPS_SHOWN, IN_MAX_LRL_SHOWN,
	IN_SHOW_LABELS, IN_SHOW_PRICES, IN_RISK_TEXT, IN_SIZE_TEXT, IN_TEXT_SIZE, IN_CTX_SIZE,
	IN_SHOW_TABLE, IN_TABLE_SPOT, IN_COMPACT, IN_PANEL_SIZE,
	IN_LONG_COL, IN_SHORT_COL, IN_SL_COL, IN_TP_COL, IN_BE_COL, IN_LRL_COL, IN_FVG_COL, IN_CTX_COL, IN_ZONE_COL, IN_TRK_COL, IN_STOP_BOX_COL, IN_TGT_BOX_COL, IN_PANEL_TXT,
	IN_ENTRY_W, IN_SL_W, IN_LRL_W, IN_FVG_TR, IN_ZONE_TR, IN_BOX_TR, IN_SHOW_BORDER,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

enum SubgraphIndex { SG_WIN = 0, SG_COUNT };
static_assert(SG_COUNT <= SC_SUBGRAPHS_AVAILABLE, "too many subgraphs");

const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int MAX_BOXES = 200;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_BOXES + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 37;

SCSFExport scsf_DeliveredIFVGPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace difvg_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "Delivered iFVG+ z1.1";
		sc.StudyDescription = "Port of Delivered iFVG+ (Pine v6) by arleay (@arleaynt). Inverted fair value gaps traded into stacked-highs / stacked-lows liquidity lines.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Subgraph[SG_WIN].Name = "Window shading";
		sc.Subgraph[SG_WIN].DrawStyle = DRAWSTYLE_BACKGROUND_TRANSPARENT;
		sc.Subgraph[SG_WIN].PrimaryColor = RGB(0x8D, 0x94, 0x9F);
		sc.Subgraph[SG_WIN].DrawZeros = 0;

		sc.Input[IN_W1_START].Name = "01 NY window start (hhmm, New York)";
		sc.Input[IN_W1_START].SetInt(930); sc.Input[IN_W1_START].SetIntLimits(0, 2359);
		sc.Input[IN_W1_END].Name = "01 NY window end (hhmm, New York)";
		sc.Input[IN_W1_END].SetInt(1100); sc.Input[IN_W1_END].SetIntLimits(0, 2359);
		sc.Input[IN_USE_W2].Name = "01 Asia window";
		sc.Input[IN_USE_W2].SetYesNo(1);
		sc.Input[IN_W2_START].Name = "01 Asia window start (hhmm, New York)";
		sc.Input[IN_W2_START].SetInt(2000); sc.Input[IN_W2_START].SetIntLimits(0, 2359);
		sc.Input[IN_W2_END].Name = "01 Asia window end (hhmm, New York)";
		sc.Input[IN_W2_END].SetInt(2200); sc.Input[IN_W2_END].SetIntLimits(0, 2359);
		sc.Input[IN_MAX_DAY].Name = "01 Max trades per window (0 = off)";
		sc.Input[IN_MAX_DAY].SetInt(0); sc.Input[IN_MAX_DAY].SetIntLimits(0, 10);

		sc.Input[IN_RULES].Name = "02 Rules";
		sc.Input[IN_RULES].SetCustomInputStrings("Core;Filtered");
		sc.Input[IN_RULES].SetCustomInputIndex(0);
		sc.Input[IN_DIR].Name = "02 Direction";
		sc.Input[IN_DIR].SetCustomInputStrings("Both;Long;Short");
		sc.Input[IN_DIR].SetCustomInputIndex(0);
		sc.Input[IN_VSHAPE].Name = "02 V-shape iFVG";
		sc.Input[IN_VSHAPE].SetYesNo(1);
		sc.Input[IN_VBARS].Name = "02 V max candles";
		sc.Input[IN_VBARS].SetInt(40); sc.Input[IN_VBARS].SetIntLimits(1, 120);
		sc.Input[IN_VBODY].Name = "02 V body (x ATR)";
		sc.Input[IN_VBODY].SetFloat(0.3); sc.Input[IN_VBODY].SetFloatLimits(0.0, 5.0);
		sc.Input[IN_HIRULE].Name = "02 Highest timeframe only";
		sc.Input[IN_HIRULE].SetYesNo(0);
		sc.Input[IN_GAP_AGE].Name = "02 Gap max age (min)";
		sc.Input[IN_GAP_AGE].SetInt(60); sc.Input[IN_GAP_AGE].SetIntLimits(5, 1440);
		sc.Input[IN_MAX_FAR].Name = "02 Max distance from gap (points, 0 = off)";
		sc.Input[IN_MAX_FAR].SetFloat(60.0); sc.Input[IN_MAX_FAR].SetFloatLimits(0.0, 1000000.0);
		sc.Input[IN_ROOM_R].Name = "02 Room to liquidity (R)";
		sc.Input[IN_ROOM_R].SetFloat(1.0); sc.Input[IN_ROOM_R].SetFloatLimits(0.0, 1000.0);

		const int tfDef[5] = { 30, 60, 120, 180, 300 };
		const char* tfName[5] = { "03 Timeframe 1 (seconds)", "03 Timeframe 2 (seconds)", "03 Timeframe 3 (seconds)", "03 Timeframe 4 (seconds)", "03 Timeframe 5 (seconds)" };
		const char* onName[5] = { "03 Timeframe 1 on", "03 Timeframe 2 on", "03 Timeframe 3 on", "03 Timeframe 4 on", "03 Timeframe 5 on" };
		for (int k = 0; k < 5; ++k)
		{
			sc.Input[IN_TF_A + 2 * k].Name = tfName[k];
			sc.Input[IN_TF_A + 2 * k].SetInt(tfDef[k]); sc.Input[IN_TF_A + 2 * k].SetIntLimits(1, 86400);
			sc.Input[IN_ON_A + 2 * k].Name = onName[k];
			sc.Input[IN_ON_A + 2 * k].SetYesNo(1);
		}
		sc.Input[IN_MIN_GAP].Name = "03 Min gap (ticks)";
		sc.Input[IN_MIN_GAP].SetInt(0); sc.Input[IN_MIN_GAP].SetIntLimits(0, 100000);
		sc.Input[IN_MAX_TRACK].Name = "03 Max tracked gaps";
		sc.Input[IN_MAX_TRACK].SetInt(40); sc.Input[IN_MAX_TRACK].SetIntLimits(10, 200);

		sc.Input[IN_CTX_ON].Name = "04 FVG bounce";
		sc.Input[IN_CTX_ON].SetYesNo(1);
		sc.Input[IN_CTX_TF].Name = "04 FVG bounce timeframe (min, 0 = chart)";
		sc.Input[IN_CTX_TF].SetInt(5); sc.Input[IN_CTX_TF].SetIntLimits(0, 1440);
		sc.Input[IN_CTX_REQ].Name = "04 Require FVG bounce";
		sc.Input[IN_CTX_REQ].SetYesNo(1);
		sc.Input[IN_CTX_TOL].Name = "04 Bounce tolerance (ticks)";
		sc.Input[IN_CTX_TOL].SetInt(2); sc.Input[IN_CTX_TOL].SetIntLimits(0, 40);
		sc.Input[IN_CTX_AGE].Name = "04 FVG life (hours)";
		sc.Input[IN_CTX_AGE].SetInt(8); sc.Input[IN_CTX_AGE].SetIntLimits(1, 72);

		sc.Input[IN_LRL_REQ].Name = "05 Require liquidity line";
		sc.Input[IN_LRL_REQ].SetYesNo(1);
		sc.Input[IN_LRL_TF].Name = "05 LRL timeframe (min, 0 = chart)";
		sc.Input[IN_LRL_TF].SetInt(5); sc.Input[IN_LRL_TF].SetIntLimits(0, 1440);
		sc.Input[IN_MIN_TOUCH].Name = "05 Min touches";
		sc.Input[IN_MIN_TOUCH].SetInt(3); sc.Input[IN_MIN_TOUCH].SetIntLimits(3, 8);
		sc.Input[IN_LRL_STR].Name = "05 Swing size (candles)";
		sc.Input[IN_LRL_STR].SetInt(2); sc.Input[IN_LRL_STR].SetIntLimits(1, 6);
		sc.Input[IN_SWING_MIN].Name = "05 Chart swing (min)";
		sc.Input[IN_SWING_MIN].SetInt(3); sc.Input[IN_SWING_MIN].SetIntLimits(1, 60);
		sc.Input[IN_LOOK_MIN].Name = "05 Line lookback (min)";
		sc.Input[IN_LOOK_MIN].SetInt(180); sc.Input[IN_LOOK_MIN].SetIntLimits(15, 1440);
		sc.Input[IN_TOUCH_ATR].Name = "05 Touch band (x ATR)";
		sc.Input[IN_TOUCH_ATR].SetFloat(0.25); sc.Input[IN_TOUCH_ATR].SetFloatLimits(0.05, 2.0);
		sc.Input[IN_BRK_TICKS].Name = "05 Break tolerance (ticks)";
		sc.Input[IN_BRK_TICKS].SetInt(2); sc.Input[IN_BRK_TICKS].SetIntLimits(0, 40);
		sc.Input[IN_BRK_ATR].Name = "05 Break tolerance (x ATR)";
		sc.Input[IN_BRK_ATR].SetFloat(0.15); sc.Input[IN_BRK_ATR].SetFloatLimits(0.0, 1.0);
		sc.Input[IN_MAX_SLOPE].Name = "05 Max slope (ATR / hour, 0 = any)";
		sc.Input[IN_MAX_SLOPE].SetFloat(0.0); sc.Input[IN_MAX_SLOPE].SetFloatLimits(0.0, 1000.0);
		sc.Input[IN_MAX_LRL].Name = "05 Max lines per side";
		sc.Input[IN_MAX_LRL].SetInt(2); sc.Input[IN_MAX_LRL].SetIntLimits(1, 6);
		sc.Input[IN_LRL_LIFE].Name = "05 Line life (min)";
		sc.Input[IN_LRL_LIFE].SetInt(360); sc.Input[IN_LRL_LIFE].SetIntLimits(30, 2880);

		sc.Input[IN_STOP_MODE].Name = "06 Stop at";
		sc.Input[IN_STOP_MODE].SetCustomInputStrings("Move extreme;Last swing");
		sc.Input[IN_STOP_MODE].SetCustomInputIndex(0);
		sc.Input[IN_STOP_BUF].Name = "06 Stop buffer (ticks)";
		sc.Input[IN_STOP_BUF].SetInt(2); sc.Input[IN_STOP_BUF].SetIntLimits(0, 50);
		sc.Input[IN_MIN_STOP].Name = "06 Min stop (ticks)";
		sc.Input[IN_MIN_STOP].SetInt(4); sc.Input[IN_MIN_STOP].SetIntLimits(1, 100);
		sc.Input[IN_MAX_STOP].Name = "06 Max stop (points, 0 = off)";
		sc.Input[IN_MAX_STOP].SetFloat(0.0); sc.Input[IN_MAX_STOP].SetFloatLimits(0.0, 1000000.0);
		sc.Input[IN_TP_R].Name = "06 Target (R)";
		sc.Input[IN_TP_R].SetFloat(1.0); sc.Input[IN_TP_R].SetFloatLimits(0.25, 1000.0);
		sc.Input[IN_BE_ON].Name = "06 Stop to entry";
		sc.Input[IN_BE_ON].SetYesNo(0);
		sc.Input[IN_BE_R].Name = "06 Stop to entry at (R)";
		sc.Input[IN_BE_R].SetFloat(0.5); sc.Input[IN_BE_R].SetFloatLimits(0.1, 1000.0);
		sc.Input[IN_HOLD_MIN].Name = "06 Max hold (min, 0 = off)";
		sc.Input[IN_HOLD_MIN].SetInt(120); sc.Input[IN_HOLD_MIN].SetIntLimits(0, 100000);
		sc.Input[IN_RISK_USD].Name = "06 Risk per trade $";
		sc.Input[IN_RISK_USD].SetFloat(500.0); sc.Input[IN_RISK_USD].SetFloatLimits(1.0, 100000000.0);

		sc.Input[IN_DETAIL].Name = "07 Detail";
		sc.Input[IN_DETAIL].SetCustomInputStrings("Minimal;Minimal + LRL;Full");
		sc.Input[IN_DETAIL].SetCustomInputIndex(0);
		sc.Input[IN_TF_LIMIT].Name = "07 Hide above timeframe (min)";
		sc.Input[IN_TF_LIMIT].SetInt(5); sc.Input[IN_TF_LIMIT].SetIntLimits(1, 1440);
		sc.Input[IN_LOOKBACK].Name = "07 Lookback";
		sc.Input[IN_LOOKBACK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOKBACK].SetCustomInputIndex(1);
		sc.Input[IN_PLAN].Name = "07 Trade plan";
		sc.Input[IN_PLAN].SetCustomInputStrings("Boxes;Lines;Off");
		sc.Input[IN_PLAN].SetCustomInputIndex(0);
		sc.Input[IN_ENTRY_LEN].Name = "07 Entry line length (bars)";
		sc.Input[IN_ENTRY_LEN].SetInt(8); sc.Input[IN_ENTRY_LEN].SetIntLimits(2, 100);
		sc.Input[IN_PAST_TRADES].Name = "07 Past trades shown";
		sc.Input[IN_PAST_TRADES].SetInt(10); sc.Input[IN_PAST_TRADES].SetIntLimits(1, 40);
		sc.Input[IN_DEL_STOP].Name = "07 Delete stopped trades";
		sc.Input[IN_DEL_STOP].SetYesNo(1);
		sc.Input[IN_OLD_RISK].Name = "07 SL / TP on closed trades";
		sc.Input[IN_OLD_RISK].SetYesNo(1);

		sc.Input[IN_SHOW_WIN].Name = "08 Window shading";
		sc.Input[IN_SHOW_WIN].SetYesNo(0);
		sc.Input[IN_SHOW_TRIG].Name = "08 Inverted gaps";
		sc.Input[IN_SHOW_TRIG].SetYesNo(1);
		sc.Input[IN_SHOW_LRL].Name = "08 LRL lines";
		sc.Input[IN_SHOW_LRL].SetYesNo(1);
		sc.Input[IN_SHOW_LIVE].Name = "08 Live LRL lines";
		sc.Input[IN_SHOW_LIVE].SetYesNo(0);
		sc.Input[IN_SHOW_PENDING].Name = "08 Waiting gaps";
		sc.Input[IN_SHOW_PENDING].SetYesNo(1);
		sc.Input[IN_SHOW_BOUNCE].Name = "08 FVG zones";
		sc.Input[IN_SHOW_BOUNCE].SetYesNo(1);
		sc.Input[IN_SHOW_TOUCH].Name = "08 Touches";
		sc.Input[IN_SHOW_TOUCH].SetYesNo(0);
		sc.Input[IN_LRL_TAIL].Name = "08 Line past last touch (min)";
		sc.Input[IN_LRL_TAIL].SetInt(15); sc.Input[IN_LRL_TAIL].SetIntLimits(0, 240);
		sc.Input[IN_LRL_TO_PRICE].Name = "08 Line to price";
		sc.Input[IN_LRL_TO_PRICE].SetYesNo(0);
		sc.Input[IN_MAX_GAPS_SHOWN].Name = "08 Max gaps drawn";
		sc.Input[IN_MAX_GAPS_SHOWN].SetInt(8); sc.Input[IN_MAX_GAPS_SHOWN].SetIntLimits(1, 40);
		sc.Input[IN_MAX_LRL_SHOWN].Name = "08 Max lines drawn";
		sc.Input[IN_MAX_LRL_SHOWN].SetInt(6); sc.Input[IN_MAX_LRL_SHOWN].SetIntLimits(1, 20);

		sc.Input[IN_SHOW_LABELS].Name = "09 Labels";
		sc.Input[IN_SHOW_LABELS].SetYesNo(1);
		sc.Input[IN_SHOW_PRICES].Name = "09 Prices";
		sc.Input[IN_SHOW_PRICES].SetYesNo(1);
		sc.Input[IN_RISK_TEXT].Name = "09 SL / TP text";
		sc.Input[IN_RISK_TEXT].SetCustomInputStrings("Full;R only;Off");
		sc.Input[IN_RISK_TEXT].SetCustomInputIndex(0);
		sc.Input[IN_SIZE_TEXT].Name = "09 Sizing on entry label";
		sc.Input[IN_SIZE_TEXT].SetYesNo(0);
		sc.Input[IN_TEXT_SIZE].Name = "09 Text";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_CTX_SIZE].Name = "09 Context text";
		sc.Input[IN_CTX_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_CTX_SIZE].SetCustomInputIndex(0);

		sc.Input[IN_SHOW_TABLE].Name = "10 Panel";
		sc.Input[IN_SHOW_TABLE].SetYesNo(1);
		sc.Input[IN_TABLE_SPOT].Name = "10 Panel position";
		sc.Input[IN_TABLE_SPOT].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_TABLE_SPOT].SetCustomInputIndex(0);
		sc.Input[IN_COMPACT].Name = "10 Compact panel";
		sc.Input[IN_COMPACT].SetYesNo(1);
		sc.Input[IN_PANEL_SIZE].Name = "10 Panel text size";
		sc.Input[IN_PANEL_SIZE].SetCustomInputStrings("Tiny;Small;Normal");
		sc.Input[IN_PANEL_SIZE].SetCustomInputIndex(0);

		sc.Input[IN_LONG_COL].Name = "11 Long";
		sc.Input[IN_LONG_COL].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_SHORT_COL].Name = "11 Short";
		sc.Input[IN_SHORT_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_SL_COL].Name = "11 SL";
		sc.Input[IN_SL_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_TP_COL].Name = "11 TP";
		sc.Input[IN_TP_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_BE_COL].Name = "11 Break even";
		sc.Input[IN_BE_COL].SetColor(RGB(0xFF, 0x98, 0x00));
		sc.Input[IN_LRL_COL].Name = "11 Liquidity line";
		sc.Input[IN_LRL_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_FVG_COL].Name = "11 Gap";
		sc.Input[IN_FVG_COL].SetColor(RGB(0x8D, 0x94, 0x9F));
		sc.Input[IN_CTX_COL].Name = "11 Gap text";
		sc.Input[IN_CTX_COL].SetColor(RGB(0x36, 0x3A, 0x45));
		sc.Input[IN_ZONE_COL].Name = "11 iFVG / FVG zone";
		sc.Input[IN_ZONE_COL].SetColor(RGB(0x00, 0xBC, 0xD4));
		sc.Input[IN_TRK_COL].Name = "11 Trade path";
		sc.Input[IN_TRK_COL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_STOP_BOX_COL].Name = "11 Risk box";
		sc.Input[IN_STOP_BOX_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_TGT_BOX_COL].Name = "11 Reward box";
		sc.Input[IN_TGT_BOX_COL].SetColor(RGB(0x08, 0x99, 0x81));
		sc.Input[IN_PANEL_TXT].Name = "11 Panel text";
		sc.Input[IN_PANEL_TXT].SetColor(RGB(0, 0, 0));
		sc.Input[IN_ENTRY_W].Name = "11 Entry width";
		sc.Input[IN_ENTRY_W].SetInt(2); sc.Input[IN_ENTRY_W].SetIntLimits(1, 4);
		sc.Input[IN_SL_W].Name = "11 SL / TP width";
		sc.Input[IN_SL_W].SetInt(1); sc.Input[IN_SL_W].SetIntLimits(1, 4);
		sc.Input[IN_LRL_W].Name = "11 Liquidity width";
		sc.Input[IN_LRL_W].SetInt(1); sc.Input[IN_LRL_W].SetIntLimits(1, 4);
		sc.Input[IN_FVG_TR].Name = "11 Gap transparency";
		sc.Input[IN_FVG_TR].SetInt(88); sc.Input[IN_FVG_TR].SetIntLimits(0, 100);
		sc.Input[IN_ZONE_TR].Name = "11 Zone transparency";
		sc.Input[IN_ZONE_TR].SetInt(85); sc.Input[IN_ZONE_TR].SetIntLimits(0, 100);
		sc.Input[IN_BOX_TR].Name = "11 Box transparency";
		sc.Input[IN_BOX_TR].SetInt(80); sc.Input[IN_BOX_TR].SetIntLimits(0, 100);
		sc.Input[IN_SHOW_BORDER].Name = "11 Box borders";
		sc.Input[IN_SHOW_BORDER].SetYesNo(0);

		sc.Input[IN_ALERTS].Name = "12 Enable alerts (Sierra only)";
		sc.Input[IN_ALERTS].SetYesNo(1);
		return;
	}

	// z1.1: sc.TransparencyLevel does not exist in ACSIL. The study transparency
	// level (used by the transparent background shading) is set with
	// sc.SetChartStudyTransparencyLevel once per load of the study (persistent ints
	// are not saved with the chartbook), so a change in Study Settings lasts until
	// the chartbook is reopened.
	if (!sc.LastCallToFunction && sc.GetPersistentInt(9871) == 0)
	{
		sc.SetChartStudyTransparencyLevel(sc.ChartNumber, sc.StudyGraphInstanceID, 93);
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
	static const int SIZES[] = { 7, 9, 11, 14 };
	auto sizeOf = [&](int idx, int maxIdx) { return SIZES[(std::min)(maxIdx, (std::max)(0, idx))]; };
	auto hhmm = [](int v) { return (v / 100) * 60 + (v % 100); };
	In in;
	in.w1s = hhmm(sc.Input[IN_W1_START].GetInt());
	in.w1e = hhmm(sc.Input[IN_W1_END].GetInt());
	in.useWin2 = sc.Input[IN_USE_W2].GetYesNo() != 0;
	in.w2s = hhmm(sc.Input[IN_W2_START].GetInt());
	in.w2e = hhmm(sc.Input[IN_W2_END].GetInt());
	in.maxDay = sc.Input[IN_MAX_DAY].GetInt();
	in.rules = (int)sc.Input[IN_RULES].GetIndex();
	in.dirMode = (int)sc.Input[IN_DIR].GetIndex();
	in.vShape = sc.Input[IN_VSHAPE].GetYesNo() != 0;
	in.vBars = sc.Input[IN_VBARS].GetInt();
	in.vBody = sc.Input[IN_VBODY].GetFloat();
	in.hiRule = sc.Input[IN_HIRULE].GetYesNo() != 0;
	in.gapAge = sc.Input[IN_GAP_AGE].GetInt();
	in.maxFar = sc.Input[IN_MAX_FAR].GetFloat();
	in.roomR = sc.Input[IN_ROOM_R].GetFloat();
	for (int k = 0; k < 5; ++k)
	{
		in.secs[k] = sc.Input[IN_TF_A + 2 * k].GetInt();
		in.on[k] = sc.Input[IN_ON_A + 2 * k].GetYesNo() != 0;
	}
	in.minGap = sc.Input[IN_MIN_GAP].GetInt();
	in.maxTrack = sc.Input[IN_MAX_TRACK].GetInt();
	in.ctxOn = sc.Input[IN_CTX_ON].GetYesNo() != 0;
	in.ctxTf = sc.Input[IN_CTX_TF].GetInt();
	in.ctxReq = sc.Input[IN_CTX_REQ].GetYesNo() != 0;
	in.ctxTol = sc.Input[IN_CTX_TOL].GetInt();
	in.ctxAge = sc.Input[IN_CTX_AGE].GetInt();
	in.lrlReq = sc.Input[IN_LRL_REQ].GetYesNo() != 0;
	in.lrlTf = sc.Input[IN_LRL_TF].GetInt();
	in.minTouch = sc.Input[IN_MIN_TOUCH].GetInt();
	in.lrlStr = sc.Input[IN_LRL_STR].GetInt();
	in.swingMin = sc.Input[IN_SWING_MIN].GetInt();
	in.lookMin = sc.Input[IN_LOOK_MIN].GetInt();
	in.touchAtr = sc.Input[IN_TOUCH_ATR].GetFloat();
	in.brkTicks = sc.Input[IN_BRK_TICKS].GetInt();
	in.brkAtr = sc.Input[IN_BRK_ATR].GetFloat();
	in.maxSlope = sc.Input[IN_MAX_SLOPE].GetFloat();
	in.maxLrl = sc.Input[IN_MAX_LRL].GetInt();
	in.lrlLife = sc.Input[IN_LRL_LIFE].GetInt();
	in.stopMode = (int)sc.Input[IN_STOP_MODE].GetIndex();
	in.stopBuf = sc.Input[IN_STOP_BUF].GetInt();
	in.minStop = sc.Input[IN_MIN_STOP].GetInt();
	in.maxStopPts = sc.Input[IN_MAX_STOP].GetFloat();
	in.tpR = sc.Input[IN_TP_R].GetFloat();
	in.beOn = sc.Input[IN_BE_ON].GetYesNo() != 0;
	in.beR = sc.Input[IN_BE_R].GetFloat();
	in.holdMin = sc.Input[IN_HOLD_MIN].GetInt();
	in.riskUsd = sc.Input[IN_RISK_USD].GetFloat();
	in.detail = (int)sc.Input[IN_DETAIL].GetIndex();
	in.tfLimit = sc.Input[IN_TF_LIMIT].GetInt();
	in.lookback = (int)sc.Input[IN_LOOKBACK].GetIndex();
	in.planStyle = (int)sc.Input[IN_PLAN].GetIndex();
	in.entryLen = sc.Input[IN_ENTRY_LEN].GetInt();
	in.pastTrades = sc.Input[IN_PAST_TRADES].GetInt();
	in.delStop = sc.Input[IN_DEL_STOP].GetYesNo() != 0;
	in.oldRisk = sc.Input[IN_OLD_RISK].GetYesNo() != 0;
	in.showWin = sc.Input[IN_SHOW_WIN].GetYesNo() != 0;
	in.showTrig = sc.Input[IN_SHOW_TRIG].GetYesNo() != 0;
	in.showLrl = sc.Input[IN_SHOW_LRL].GetYesNo() != 0;
	in.showLive = sc.Input[IN_SHOW_LIVE].GetYesNo() != 0;
	in.showPending = sc.Input[IN_SHOW_PENDING].GetYesNo() != 0;
	in.showBounce = sc.Input[IN_SHOW_BOUNCE].GetYesNo() != 0;
	in.showTouch = sc.Input[IN_SHOW_TOUCH].GetYesNo() != 0;
	in.lrlTail = sc.Input[IN_LRL_TAIL].GetInt();
	in.lrlToPrice = sc.Input[IN_LRL_TO_PRICE].GetYesNo() != 0;
	in.maxGapsShown = sc.Input[IN_MAX_GAPS_SHOWN].GetInt();
	in.maxLrlShown = sc.Input[IN_MAX_LRL_SHOWN].GetInt();
	in.showLabels = sc.Input[IN_SHOW_LABELS].GetYesNo() != 0;
	in.showPrices = sc.Input[IN_SHOW_PRICES].GetYesNo() != 0;
	in.riskText = (int)sc.Input[IN_RISK_TEXT].GetIndex();
	in.sizeText = sc.Input[IN_SIZE_TEXT].GetYesNo() != 0;
	in.textSize = sizeOf((int)sc.Input[IN_TEXT_SIZE].GetIndex(), 3);
	in.ctxSize = sizeOf((int)sc.Input[IN_CTX_SIZE].GetIndex(), 3);
	in.showTable = sc.Input[IN_SHOW_TABLE].GetYesNo() != 0;
	in.tableSpot = (int)sc.Input[IN_TABLE_SPOT].GetIndex();
	in.compact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	in.panelSize = sizeOf((int)sc.Input[IN_PANEL_SIZE].GetIndex(), 2);
	in.longCol = sc.Input[IN_LONG_COL].GetColor();
	in.shortCol = sc.Input[IN_SHORT_COL].GetColor();
	in.slCol = sc.Input[IN_SL_COL].GetColor();
	in.tpCol = sc.Input[IN_TP_COL].GetColor();
	in.beCol = sc.Input[IN_BE_COL].GetColor();
	in.lrlCol = sc.Input[IN_LRL_COL].GetColor();
	in.fvgCol = sc.Input[IN_FVG_COL].GetColor();
	in.ctxCol = sc.Input[IN_CTX_COL].GetColor();
	in.zoneCol = sc.Input[IN_ZONE_COL].GetColor();
	in.trkCol = sc.Input[IN_TRK_COL].GetColor();
	in.stopBoxCol = sc.Input[IN_STOP_BOX_COL].GetColor();
	in.tgtBoxCol = sc.Input[IN_TGT_BOX_COL].GetColor();
	in.panelTxt = sc.Input[IN_PANEL_TXT].GetColor();
	in.entryW = sc.Input[IN_ENTRY_W].GetInt();
	in.slW = sc.Input[IN_SL_W].GetInt();
	in.lrlW = sc.Input[IN_LRL_W].GetInt();
	in.fvgTr = sc.Input[IN_FVG_TR].GetInt();
	in.zoneTr = sc.Input[IN_ZONE_TR].GetInt();
	in.boxTr = sc.Input[IN_BOX_TR].GetInt();
	in.showBorder = sc.Input[IN_SHOW_BORDER].GetYesNo() != 0;
	in.alerts = sc.Input[IN_ALERTS].GetYesNo() != 0;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	const int chartSecs = sc.SecondsPerBar;
	const bool timeChart = chartSecs > 0;
	const int64_t barMs = (int64_t)chartSecs * 1000;
	const bool tfOk = timeChart && chartSecs <= in.tfLimit * 60;
	const int64_t lookMs = in.lookback == 0 ? 86400000LL : in.lookback == 1 ? 604800000LL : in.lookback == 2 ? 2592000000LL : 0;

	Eng E(sc, S, in);
	E.chartSecs = timeChart ? chartSecs : 60;
	E.mintick = sc.TickSize;
	E.pointValue = sc.TickSize > 0 && sc.CurrencyValuePerTick > 0 ? sc.CurrencyValuePerTick / sc.TickSize : 1.0;
	E.swBars = (std::max)(1, (int)std::floor(in.swingMin * 60.0 / E.chartSecs + 0.5));
	E.lookBars = (std::min)(900, (std::max)(10, (int)(in.lookMin * 60.0 / E.chartSecs)));
	E.tailBars = (std::max)(1, (int)(in.lrlTail * 60.0 / E.chartSecs));
	E.lrlSecs = in.lrlTf == 0 ? E.chartSecs : in.lrlTf * 60;
	E.ctxSecs = in.ctxTf == 0 ? E.chartSecs : in.ctxTf * 60;
	E.aL = E.lrlSecs > E.chartSecs && E.lrlSecs % E.chartSecs == 0;
	E.aC = in.ctxOn && E.ctxSecs > E.chartSecs;
	bool okTf[5];
	for (int k = 0; k < 5; ++k)
		okTf[k] = in.on[k] && in.secs[k] >= E.chartSecs && in.secs[k] % E.chartSecs == 0;

	// chart time -> UTC / New York with a per-hour cache of the offsets
	auto convert = [&](int i, int64_t& utcMs, int& nyMin) {
		const double dt = sc.BaseDateTimeIn[i].GetAsDouble();
		const int64_t hourKey = (int64_t)std::floor(dt * 24.0);
		if (hourKey != S.cacheHour)
		{
			S.cacheHour = hourKey;
			S.offUtc = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC).GetAsDouble() - dt;
			S.offNy = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_NEW_YORK).GetAsDouble() - dt;
		}
		utcMs = UtcMs(dt + S.offUtc);
		const double ny = dt + S.offNy;
		const int secOfDay = (int)std::llround((ny - std::floor(ny)) * 86400.0) % 86400;
		nyMin = secOfDay / 60;
	};

	const int lastBar = sc.ArraySize - 1;
	const int lastClosed = sc.ArraySize - 2;
	int64_t nowMs = 0;
	if (lastBar >= 0)
	{
		int dummy;
		convert(lastBar, nowMs, dummy);
	}
	if ((int)S.barTime.size() < sc.ArraySize)
		S.barTime.resize(sc.ArraySize, 0);

	const bool firstPass = S.lastDone < 0;
	bool fireLong = false, fireShort = false;

	// ---- closed bars (Pine: gate = barstate.isconfirmed and tfOk) ----
	for (int i = S.lastDone + 1; i <= lastClosed && timeChart; ++i)
	{
		S.lastDone = i;
		int64_t time; int nyMin;
		convert(i, time, nyMin);
		S.barTime[i] = time;
		E.bar = i;
		E.O = sc.Open[i]; E.H = sc.High[i]; E.L = sc.Low[i]; E.C = sc.Close[i];
		E.time = time;
		E.timeClose = time + barMs;
		E.inLook = lookMs == 0 || time >= nowMs - lookMs;
		const double H = E.H, L = E.L, C = E.C;

		// ta.atr(14)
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
		E.atrV = S.atr;

		// ta.pivothigh / ta.pivotlow(swBars, swBars)
		double ph = NA_D, pl = NA_D;
		{
			const int sw = E.swBars;
			if (i >= 2 * sw)
			{
				const int c = i - sw;
				const double vh = sc.High[c], vl = sc.Low[c];
				bool isH = true, isL = true;
				for (int k = c - sw; k <= c + sw; ++k)
				{
					if (k == c) continue;
					if (sc.High[k] >= vh) isH = false;
					if (sc.Low[k] <= vl) isL = false;
				}
				if (isH) ph = vh;
				if (isL) pl = vl;
			}
		}

		const bool inW1 = InSess(nyMin, in.w1s, in.w1e);
		const bool inW2 = in.useWin2 && InSess(nyMin, in.w2s, in.w2e);
		const bool inWin = inW1 || inW2;
		const bool openBar = (inW1 && !S.prevInW1) || (inW2 && !S.prevInW2);
		const bool winEnd = !inWin && S.prevInWin;
		E.inWin = inWin;

		// LRL timeframe bucket (Pine time(lrlTf))
		bool nLc = false;
		if (E.aL)
		{
			const int64_t b = time / ((int64_t)E.lrlSecs * 1000);
			nLc = S.prevLBucket == NA_T || b != S.prevLBucket;
			S.prevLBucket = b;
		}
		// bounce timeframe: previous completed bucket (Pine request.security [1], lookahead on)
		bool nCx = false;
		if (E.aC)
		{
			const int64_t b = time / ((int64_t)E.ctxSecs * 1000);
			if (S.cxBucket == NA_T || b != S.cxBucket)
			{
				if (S.cxBucket != NA_T)
				{
					S.cxHi = S.cxBH; S.cxLo = S.cxBL; S.cxCl = S.cxBC; S.cxTm = S.cxBT;
				}
				S.cxBucket = b; S.cxBH = H; S.cxBL = L; S.cxBC = C; S.cxBT = time;
			}
			else
			{
				if (H > S.cxBH) S.cxBH = H;
				if (L < S.cxBL) S.cxBL = L;
				S.cxBC = C;
			}
			nCx = S.cxTm != NA_T && (S.prevCxTm == NA_T || S.cxTm != S.prevCxTm);
			S.prevCxTm = S.cxTm;
		}
		E.atrL = (naD(E.atrV) ? 0.0 : E.atrV) * (E.aL ? std::sqrt((double)E.lrlSecs / E.chartSecs) : 1.0);
		E.tolU = (std::max)(in.brkTicks * sc.TickSize, in.brkAtr * E.atrL);

		const int bar = i;
		const double tick = sc.TickSize;

		if (tfOk)
		{
			bool eL = false, eS = false;
			if (openBar)
				S.tradesToday = 0;

			for (const GapP& g : S.gapList)
				if (g->state == 0)
					g->ext = g->dir == 1 ? (std::max)(g->ext, H) : (std::min)(g->ext, L);

			if (!naD(ph))
			{
				S.lastPH = ph;
				S.cpHX.push_back(bar - E.swBars); S.cpHP.push_back(ph);
				if (S.cpHX.size() > 60) { S.cpHX.pop_front(); S.cpHP.pop_front(); }
				if (!E.aL)
				{
					S.phX.push_back(bar - E.swBars); S.phP.push_back(ph);
					if (S.phX.size() > 30) { S.phX.pop_front(); S.phP.pop_front(); }
					E.LrlPivot(true, S.phX, S.phP);
					S.nLrlCap += E.CapLrl(true);
				}
			}
			if (!naD(pl))
			{
				S.lastPL = pl;
				S.cpLX.push_back(bar - E.swBars); S.cpLP.push_back(pl);
				if (S.cpLX.size() > 60) { S.cpLX.pop_front(); S.cpLP.pop_front(); }
				if (!E.aL)
				{
					S.plX.push_back(bar - E.swBars); S.plP.push_back(pl);
					if (S.plX.size() > 30) { S.plX.pop_front(); S.plP.pop_front(); }
					E.LrlPivot(false, S.plX, S.plP);
					S.nLrlCap += E.CapLrl(false);
				}
			}

			if (E.aL)
			{
				if (nLc)
				{
					if (!naD(S.rH))
					{
						S.lkH.push_back(S.rH); S.lkHb.push_back(S.rHb);
						S.lkL.push_back(S.rL); S.lkLb.push_back(S.rLb);
						const size_t win = (size_t)(2 * in.lrlStr + 1);
						if (S.lkH.size() > win)
						{
							S.lkH.pop_front(); S.lkHb.pop_front(); S.lkL.pop_front(); S.lkLb.pop_front();
						}
						if (S.lkH.size() == win)
						{
							bool isH = true, isL = true;
							const double vH = S.lkH[in.lrlStr], vL = S.lkL[in.lrlStr];
							for (int k = 0; k <= 2 * in.lrlStr; ++k)
							{
								if (k != in.lrlStr)
								{
									if (S.lkH[k] >= vH) isH = false;
									if (S.lkL[k] <= vL) isL = false;
								}
							}
							if (isH)
							{
								S.phX.push_back(S.lkHb[in.lrlStr]); S.phP.push_back(vH);
								if (S.phX.size() > 30) { S.phX.pop_front(); S.phP.pop_front(); }
								E.LrlPivot(true, S.phX, S.phP);
								S.nLrlCap += E.CapLrl(true);
							}
							if (isL)
							{
								S.plX.push_back(S.lkLb[in.lrlStr]); S.plP.push_back(vL);
								if (S.plX.size() > 30) { S.plX.pop_front(); S.plP.pop_front(); }
								E.LrlPivot(false, S.plX, S.plP);
								S.nLrlCap += E.CapLrl(false);
							}
						}
					}
					S.rH = H; S.rHb = bar; S.rL = L; S.rLb = bar;
				}
				else
				{
					if (naD(S.rH) || H > S.rH) { S.rH = H; S.rHb = bar; }
					if (naD(S.rL) || L < S.rL) { S.rL = L; S.rLb = bar; }
				}
			}

			if (E.aC && nCx)
			{
				S.cxH.push_back(S.cxHi); S.cxL.push_back(S.cxLo);
				if (S.cxH.size() > 3) { S.cxH.pop_front(); S.cxL.pop_front(); }
				for (int cxi = (int)S.ctxList.size() - 1; cxi >= 0; --cxi)
				{
					Zone& cz = *S.ctxList[cxi];
					bool zdead = cz.dir == 1 ? S.cxCl < cz.bot : S.cxCl > cz.top;
					if (zdead || time - cz.bt > (int64_t)in.ctxAge * 3600000)
					{
						E.CtxShow(cz, false);
						S.ctxList.erase(S.ctxList.begin() + cxi);
					}
				}
				if (S.cxH.size() == 3)
				{
					double h0 = S.cxH[0], l0 = S.cxL[0], h2 = S.cxH[2], l2 = S.cxL[2];
					if (l2 > h0)
					{
						ZoneP z = std::make_shared<Zone>();
						z->dir = 1; z->top = l2; z->bot = h0; z->born = bar; z->bt = time;
						S.ctxList.push_back(z);
					}
					else if (h2 < l0)
					{
						ZoneP z = std::make_shared<Zone>();
						z->dir = -1; z->top = l0; z->bot = h2; z->born = bar; z->bt = time;
						S.ctxList.push_back(z);
					}
					if (S.ctxList.size() > 20)
					{
						E.CtxShow(*S.ctxList[0], false);
						S.ctxList.pop_front();
					}
				}
			}

			for (const LrlP& lp : S.lrlList)
			{
				Lrl& l = *lp;
				if (l.state != 0) continue;
				double lv = E.Lv(l, bar);
				int xe = E.LrlX(l);
				double ye = E.Lv(l, xe);
				bool swept = l.above ? H > lv + E.tolU : L < lv - E.tolU;
				if (swept)
				{
					l.state = 1;
					S.nSwept += 1;
					if ((in.detail != 0 || l.used) && l.ln != NO_ID && bar - xe < 400)
					{
						if (VObj* o = S.R.Get(l.ln)) { o->x2 = xe; o->y2 = ye; }
						int xm = E.LrlMid(l, xe);
						if (VObj* o = S.R.Get(l.lb)) { o->x1 = xm; o->y1 = E.Lv(l, xm); }
						E.LrlSweptLook(l);
					}
					else
						E.LrlDel(l);
				}
				else if (time - l.tLast > (int64_t)in.lrlLife * 60000)
				{
					l.state = 2;
					E.LrlDel(l);
				}
				else if (l.ln != NO_ID && bar - xe < 400)
				{
					if (VObj* o = S.R.Get(l.ln)) { o->x2 = xe; o->y2 = ye; }
					int xm = E.LrlMid(l, xe);
					if (VObj* o = S.R.Get(l.lb)) { o->x1 = xm; o->y1 = E.Lv(l, xm); o->text = in.showLabels ? "LRLR" : ""; }
				}
			}
			E.TrimLrl();
			E.PruneLrl();
			S.hasAbove = false;
			S.hasBelow = false;
			for (const LrlP& l : S.lrlList)
				if (l->state == 0) { if (l->above) S.hasAbove = true; else S.hasBelow = true; }

			if (winEnd)
			{
				for (const GapP& g : S.gapList)
				{
					if (g->state == 0) { g->state = 3; S.nExp += 1; }
					else if (g->state == 5) g->state = 3;
				}
			}
			for (const GapP& g : S.gapList)
			{
				if ((g->state == 0 || g->state == 5) && time - g->bt > (int64_t)in.gapAge * 60000)
				{
					if (g->state == 0 && inWin) S.nAge += 1;
					g->state = 3;
				}
			}

			for (int k = 0; k < 5; ++k)
				E.Slot(k, in.secs[k], okTf[k]);
			while ((int)S.gapList.size() > in.maxTrack)
			{
				E.GapDel(*S.gapList[0]);
				S.gapList.pop_front();
				S.nCap += 1;
			}

			for (const TradeP& tp : S.tradeList)
			{
				Trade& t = *tp;
				if (t.status == 0 && bar > t.bar0)
				{
					bool stopHit = t.dir == 1 ? L <= t.sl : H >= t.sl;
					bool tpHit = t.dir == 1 ? H >= t.tp : L <= t.tp;
					int st = 0;
					double ex = NA_D;
					if (stopHit) { st = t.beDone ? 4 : 2; ex = t.sl; }
					else if (tpHit) { st = 1; ex = t.tp; }
					else if (in.holdMin > 0 && time - t.t0 >= (int64_t)in.holdMin * 60000) { st = 3; ex = C; }
					if (st != 0)
					{
						t.status = st;
						t.endBar = bar;
						t.xp = ex;
						t.res = t.dir * (ex - t.entry) / t.risk;
						S.nTr += 1;
						S.sumR += t.res;
						S.lastRes = t.res;
						S.lastSt = st;
						if (st == 1) S.nWin += 1;
						else if (st == 2) S.nLoss += 1;
						else if (st == 3) S.nTimed += 1;
						else S.nBE += 1;
					}
					else if (in.beOn && !t.beDone && (t.dir == 1 ? H >= t.entry + in.beR * t.risk : L <= t.entry - in.beR * t.risk))
					{
						t.beDone = true;
						t.beBar = bar;
						t.sl = t.entry;
					}
				}
			}

			for (int side = 0; side <= 1; ++side)
			{
				const int td = side == 0 ? -1 : 1;
				GapP cand;
				for (const GapP& g : S.gapList)
					if (g->state == 1 && g->invBar == bar && g->dir == -td)
						if (!cand || g->secs > cand->secs || (g->secs == cand->secs && g->born > cand->born))
							cand = g;
				if (!cand)
					continue;
				int upSecs = 0;
				if (in.hiRule)
					for (const GapP& h : S.gapList)
						if (h->state == 0 && h->dir == cand->dir && h->secs > cand->secs && h->secs > upSecs)
							upSecs = h->secs;
				int outcome = 2;
				if (upSecs > 0)
					outcome = 1;
				else
				{
					bool dirOk = in.dirMode == 0 || (in.dirMode == 2 && td == -1) || (in.dirMode == 1 && td == 1);
					bool dayOk = in.maxDay == 0 || S.tradesToday < in.maxDay;
					double atrS = (naD(E.atrV) ? 0.0 : E.atrV) * std::sqrt((double)cand->secs / E.chartSecs);
					int vCnt = (int)std::floor((double)(bar - cand->born) * E.chartSecs / cand->secs + 0.5);
					bool vOk = !in.vShape || (vCnt <= in.vBars && cand->invBody >= in.vBody * atrS);
					if (inWin && dirOk && !vOk)
					{
						S.nV += 1;
						S.lastBlk = E.Bt("v-shape " + std::to_string(vCnt) + " of " + std::to_string(in.vBars) + " candles, body " + Fmt01(cand->invBody / atrS) + " of " + Fmt01(in.vBody) + " ATR", *cand, td);
					}
					if (!inWin && dirOk)
						S.lastBlk = E.Bt("outside window", *cand, td);
					if (inWin && dirOk && vOk)
					{
						if (!dayOk)
						{
							S.nDay += 1;
							S.lastBlk = E.Bt("window limit", *cand, td);
						}
						else
						{
							LrlP tl;
							double lv2 = NA_D;
							for (const LrlP& l : S.lrlList)
							{
								if (l->state == 0 && l->above == (td == 1))
								{
									double v = E.Lv(*l, bar);
									bool ahead = td == -1 ? v < C : v > C;
									if (ahead && (naD(lv2) || (td == -1 ? v > lv2 : v < lv2)))
									{
										lv2 = v;
										tl = l;
									}
								}
							}
							if (!tl && in.lrlReq)
							{
								S.nNoLrl += 1;
								S.lastBlk = E.Bt("no liquidity line", *cand, td);
							}
							else
							{
								double swp = td == -1 ? S.lastPH : S.lastPL;
								bool useSw = in.stopMode == 1 && !naD(swp) && (td == -1 ? swp > C : swp < C);
								double base = useSw ? swp : cand->ext;
								double buf = in.stopBuf * tick;
								double sl = td == -1 ? base + buf : base - buf;
								double risk = std::fabs(sl - C);
								bool sideOk = !naD(base) && (td == -1 ? sl > C : sl < C);
								ZoneP bz;
								if (in.ctxOn)
									bz = E.Bounce(td, *cand);
								bool bnc = (bool)bz;
								if (!sideOk || risk < in.minStop * tick || (in.maxStopPts > 0 && risk > in.maxStopPts))
								{
									S.nStop += 1;
									S.lastBlk = E.Bt("stop size", *cand, td);
								}
								else if (in.maxFar > 0 && std::fabs(C - (td == -1 ? cand->bot : cand->top)) > in.maxFar)
								{
									S.nFar += 1;
									S.lastBlk = E.Bt("too far from gap", *cand, td);
								}
								else if (in.ctxReq && !bnc)
								{
									S.nBnc += 1;
									S.lastBlk = E.Bt("no fvg bounce", *cand, td);
								}
								else if (in.rules == 1 && (naD(lv2) || std::fabs(lv2 - C) < in.roomR * risk))
								{
									S.nRoom += 1;
									S.lastBlk = E.Bt("room to liquidity", *cand, td);
								}
								else
								{
									double tpx = td == -1 ? C - in.tpR * risk : C + in.tpR * risk;
									// int(math.max(0, math.floor(..))), clamped so the cast cannot overflow
									const double ctrD = std::floor(in.riskUsd / (risk * E.pointValue));
									int ctr = !(ctrD > 0) ? 0 : ctrD >= (double)INT_MAX ? INT_MAX : (int)ctrD;
									int ltfT = !tl ? 0 : E.LtfTouches(*tl);
									bool more = tl && E.aL && ltfT > tl->touches;
									bool aplus = bnc || more;
									TradeP nt = std::make_shared<Trade>();
									nt->dir = td; nt->entry = C; nt->sl = sl; nt->sl0 = sl; nt->tp = tpx; nt->risk = risk;
									nt->contracts = ctr; nt->bar0 = bar; nt->t0 = time; nt->endBar = bar;
									nt->tfName = TfName(cand->secs); nt->aplus = aplus;
									nt->gp = cand; nt->cz = bz; nt->lr = tl;
									S.tradeList.push_back(nt);
									if (tl)
									{
										tl->used = true;
										if (tl->ln == NO_ID)
											E.LrlDraw(*tl, true);
									}
									if (E.inLook)
										E.TradeMake(*nt, bz);
									S.tradesToday += 1;
									// Quirk kept: both flags are reassigned, so a long on the second
									// pass of the loop clears a short alert from the first pass.
									eL = td == 1;
									eS = td == -1;
									S.lastSt = 0;
									S.lastRes = NA_D;
									outcome = 3;
								}
							}
						}
					}
				}
				const COLORREF col = td == 1 ? in.longCol : in.shortCol;
				for (const GapP& g : S.gapList)
				{
					if (g->state == 1 && g->invBar == bar && g->dir == -td)
					{
						if (outcome == 1 && inWin)
						{
							E.GapWait(*g, TfName(upSecs));
							g->state = 5;
						}
						else if (outcome == 3 && g->slot == cand->slot && g->born == cand->born)
						{
							E.GapInv(*g, td, col);
							g->state = 2;
						}
						else
							g->state = 3;
					}
				}
				if (outcome == 3)
				{
					for (const GapP& g : S.gapList)
					{
						if (g->state == 0 && g->dir == cand->dir)
							E.GapDone(*g);
						else if (g->state == 5 && g->dir == cand->dir)
							g->state = 3;
					}
				}
			}

			for (const ZoneP& zp : S.ctxList)
			{
				Zone& z = *zp;
				z.arm = false;
				if (in.showBounce && inWin)
				{
					double tz = in.ctxTol * tick;
					for (const GapP& ag : S.gapList)
					{
						if (ag->state == 0 && ag->dir == -z.dir && ag->born > z.born)
						{
							bool tapd = z.dir == 1 ? (ag->ext <= z.top && ag->ext >= z.bot - tz) : (ag->ext >= z.bot && ag->ext <= z.top + tz);
							if (tapd) z.arm = true;
						}
					}
				}
			}
			int shown = 0;
			for (int gi = (int)S.gapList.size() - 1; gi >= 0; --gi)
			{
				Gap& g = *S.gapList[gi];
				if (g.state == 0)
				{
					bool dirOk2 = in.dirMode == 0 || (in.dirMode == 2 && g.dir == 1) || (in.dirMode == 1 && g.dir == -1);
					bool want = in.showPending && E.inLook && dirOk2 && in.detail == 2 && shown < in.maxGapsShown;
					if (want) shown += 1;
					E.GapShow(g, want);
				}
			}
			int cxn = 0;
			for (int cxj = (int)S.ctxList.size() - 1; cxj >= 0; --cxj)
			{
				Zone& cw = *S.ctxList[cxj];
				bool cwant = cw.used || (in.showBounce && E.inLook && bar - cw.born < 400 && (cw.arm || in.detail == 2)
					&& (in.dirMode == 0 || (in.dirMode == 1 && cw.dir == 1) || (in.dirMode == 2 && cw.dir == -1)) && cxn < in.maxGapsShown);
				if (cwant) cxn += 1;
				E.CtxShow(cw, cwant);
			}
			E.TrimGaps();
			E.PruneGaps();
			for (const TradeP& t : S.tradeList)
				E.TradeUpd(*t);
			E.TrimTrades();

			if (i == lastClosed && !firstPass)
			{
				fireLong = eL;
				fireShort = eS;
			}
		}

		S.prevInW1 = inW1;
		S.prevInW2 = inW2;
		S.prevInWin = inWin;
	}

	// ---- window shading (Pine bgcolor), every bar including the forming one ----
	sc.Subgraph[SG_WIN].PrimaryColor = in.fvgCol;
	for (int i = (std::max)(0, (std::min)(sc.UpdateStartIndex, lastBar)); i <= lastBar; ++i)
	{
		float v = 0;
		if (in.showWin && tfOk)
		{
			int64_t t; int nyMin;
			convert(i, t, nyMin);
			bool w = InSess(nyMin, in.w1s, in.w1e) || (in.useWin2 && InSess(nyMin, in.w2s, in.w2e));
			v = w ? 1.0f : 0.0f;
		}
		sc.Subgraph[SG_WIN][i] = v;
	}

	// ---- alerts (Pine alertcondition, bar close) ----
	if (in.alerts)
	{
		const std::string credit = std::string(DOT) + CR;
		// explicit bar index (manual looping: sc.Index is not the bar)
		if (fireLong) sc.SetAlert(1, lastClosed, ("Delivered iFVG+ long" + credit).c_str());
		if (fireShort) sc.SetAlert(2, lastClosed, ("Delivered iFVG+ short" + credit).c_str());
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
	if (lastBar < 0)
		return;

	// bar index (Pine xloc.bar_index, may point into the future) -> chart date-time
	auto xTime = [&](int x) -> SCDateTime {
		if (x <= 0) return sc.BaseDateTimeIn[0];
		if (x <= lastBar) return sc.BaseDateTimeIn[x];
		return SCDateTime(sc.BaseDateTimeIn[lastBar].GetAsDouble() + (double)(x - lastBar) * (timeChart ? chartSecs : 60) / 86400.0);
	};
	auto lineStyle = [](int st) { return st == LS_SOLID ? LINESTYLE_SOLID : st == LS_DASHED ? LINESTYLE_DASH : LINESTYLE_DOT; };

	// ---- emit the drawing table ----
	int usedLines = 0;
	for (int64_t id : S.R.order[K_LINE])
	{
		const VObj* o = S.R.Get(id);
		if (o == nullptr || usedLines >= MAX_LINES) continue;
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

	int usedBoxes = 0;
	for (int64_t id : S.R.order[K_BOX])
	{
		const VObj* o = S.R.Get(id);
		if (o == nullptr || usedBoxes >= MAX_BOXES) continue;
		const bool noBorder = o->borderTr >= 100;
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
		t.Color = noBorder ? o->fill : o->col;
		t.SecondaryColor = o->fill;
		t.TransparencyLevel = o->fillTr;
		t.LineWidth = noBorder ? 0 : o->width;
		t.LineStyle = (SubgraphLineStyles)(lineStyle(o->lstyle));
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	}

	int usedLabels = 0;
	for (int64_t id : S.R.order[K_LABEL])
	{
		const VObj* o = S.R.Get(id);
		if (o == nullptr || usedLabels >= MAX_LABELS) continue;
		const bool dot = o->lbStyle == LB_CIRCLE;
		if (!dot && o->text.empty()) continue;   // an empty Pine label shows nothing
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
		t.Text = dot ? "\xE2\x97\x8F" : o->text.c_str();
		t.Color = dot ? o->col : o->textCol;
		t.FontSize = o->size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		// Pine label_left: text to the right of the point; label_right: to the left;
		// label_up: text below the point; label_down: text above the point.
		t.TextAlignment = dot ? (DT_CENTER | DT_VCENTER)
			: o->lbStyle == LB_LEFT ? (DT_LEFT | DT_VCENTER)
			: o->lbStyle == LB_RIGHT ? (DT_RIGHT | DT_VCENTER)
			: o->lbStyle == LB_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table, barstate.islast) ----
	int usedPanel = 0;
	if (in.showTable)
	{
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 9) key += ' ';
			return key + v + "\n";
		};
		int nAbove = 0, nBelow = 0;
		for (const LrlP& l : S.lrlList)
			if (l->state == 0) { if (l->above) nAbove += 1; else nBelow += 1; }
		int nPend = 0;
		std::string pendTxt;
		for (int gi = (int)S.gapList.size() - 1; gi >= 0; --gi)
		{
			const Gap& g = *S.gapList[gi];
			if (g.state == 0)
			{
				nPend += 1;
				if (nPend <= 4)
					pendTxt += TfName(g.secs) + (g.dir == 1 ? " bull " : " bear ");
			}
		}
		bool open1 = false;
		for (const TradeP& t : S.tradeList)
			if (t->status == 0) open1 = true;
		// Pine inWin of the last bar
		bool inWinNow = false;
		{
			int64_t t; int nyMin;
			convert(lastBar, t, nyMin);
			inWinNow = InSess(nyMin, in.w1s, in.w1e) || (in.useWin2 && InSess(nyMin, in.w2s, in.w2e));
		}
		const std::string ARROW = "\xE2\x86\x90";   // ←
		const std::string CHECK = "\xE2\x9C\x93";   // ✓
		std::string stg = !tfOk ? "HIDDEN" : !inWinNow ? "WAIT WINDOW" : open1 ? "IN TRADE"
			: !(S.hasAbove || S.hasBelow) ? "LRL " + ARROW + " GAP IFVG ENTRY"
			: nPend == 0 ? "LRL " + CHECK + " GAP " + ARROW + " IFVG ENTRY"
			: "LRL " + CHECK + " GAP " + CHECK + " IFVG " + ARROW + " ENTRY";
		std::string todayTxt = S.tradesToday == 0 ? "no trade" : S.lastSt == 0 ? "open"
			: S.lastSt == 1 ? "target " + Fmt01(S.lastRes) + "R"
			: S.lastSt == 2 ? "stopped " + Fmt01(S.lastRes) + "R"
			: S.lastSt == 3 ? "timed out " + Fmt01(S.lastRes) + "R" : "break even";
		std::string tfTxt;
		for (int k = 0; k < 5; ++k)
			if (okTf[k]) tfTxt += TfName(in.secs[k]) + (k < 4 ? " " : "");
		const std::string D = DOT;

		std::string txt = "Delivered iFVG+\n";
		txt += row("LRL", "highs " + std::to_string(nAbove) + D + "lows " + std::to_string(nBelow) + D + "swept " + std::to_string(S.nSwept));
		txt += row("Stage", stg);
		if (!in.compact)
		{
			txt += row("TFs", "LRL " + (E.aL ? TfName(E.lrlSecs) : std::string("chart")) + D + "FVG " + (E.aC ? TfName(E.ctxSecs) : std::string("off")) + D + (tfTxt.empty() ? std::string("none") : tfTxt));
			txt += row("Gaps", nPend == 0 ? std::string("none") : pendTxt + (nPend > 4 ? "+" + std::to_string(nPend - 4) : std::string()));
			txt += row("Today", std::to_string(S.tradesToday) + D + todayTxt);
			txt += row("Dropped", "lrl " + std::to_string(S.nNoLrl) + D + "room " + std::to_string(S.nRoom) + D + "stop " + std::to_string(S.nStop)
				+ D + "age " + std::to_string(S.nAge) + D + "exp " + std::to_string(S.nExp) + D + "day " + std::to_string(S.nDay)
				+ D + "v " + std::to_string(S.nV) + D + "bnc " + std::to_string(S.nBnc) + D + "far " + std::to_string(S.nFar)
				+ D + "cap " + std::to_string(S.nCap + S.nLrlCap));
			txt += row("Record", "n " + std::to_string(S.nTr) + D + std::to_string(S.nWin) + "W " + std::to_string(S.nLoss) + "L "
				+ std::to_string(S.nTimed) + "T " + std::to_string(S.nBE) + "BE" + D + Fmt01(S.sumR) + "R");
			txt += row("Blocked", S.lastBlk);
		}
		txt += row("free", "@arleaynt on X");

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = in.tableSpot == 0 || in.tableSpot == 1;
		const bool top = in.tableSpot == 0 || in.tableSpot == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;   // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;        // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = in.panelTxt;
		t.FontSize = in.panelSize;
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
