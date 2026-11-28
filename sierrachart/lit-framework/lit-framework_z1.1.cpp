#include "sierrachart.h"
SCDLLName("LIT Framework z1.1")

/*
  LIT Framework  -  Sierra Chart ACSIL port, version z1.1

  Original: "LIT Framework" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/lit-framework/lit-framework.pine in this repository
            (https://stopgettingscammed.vercel.app/indicators/lit-framework/).
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

  Changelog
    z1.0 (2026-11-28)  First port. Logic follows the Pine source block by block,
                       including its quirks (see notes below).
    z1.1 (2026-11-28)  Fixes the z1.0 build errors on Sierra's remote build
                       server, plus fixes from a full review against the Pine
                       source and the ACSIL headers:
                       - Renamed the variable far to farV: sierrachart.h
                         includes windows.h, which defines far as an empty
                         macro.
                       - Cast sc.Input[].GetIndex() to int: it returns an
                         unsigned value, so std::max / std::min with an int
                         did not build.
                       - Cast drawing line styles to SubgraphLineStyles,
                         which the current headers require.
                       - Removed the unused SideName helper (it only built
                         tooltip text, and Sierra labels have no tooltips).

  How the port maps the Pine script
    - All state (aggregated 1/3/5/15/30/60 minute candles, liquidity pools,
      zones, swings, protected levels, setups) is updated only on closed bars,
      like the Pine `barstate.isconfirmed` gate. Closed bars are processed once,
      in order; a full recalculation rebuilds everything from the first bar.
    - Times are kept as UTC milliseconds, like Pine `time`, so the candle
      aggregation (`time % ms == 0`) and every time comparison behave the same.
    - The drawing pass runs on every update of the last bar, like the Pine
      `barstate.islast` block. When a pass would create more objects than the
      Pine limits (400 lines, 400 labels, 50 boxes), the oldest ones of that pass
      are dropped, as Pine's drawing garbage collection does.

  Differences from the Pine version (Sierra has no direct equivalent)
    - Previous day / week high and low (Pine request.security "D"/"W") are built
      from the chart's own bars, using Sierra's trading-day date (chart session
      times) and Monday-based weeks. TradingView uses the exchange session. The
      first day (and week) loaded on the chart therefore has no PD (PW) level.
    - Label tooltips do not exist in Sierra; tooltip text is not drawn.
    - The panel (Pine table) is one fixed-position text drawing in a monospace
      font. Its text colour is an input (Pine used the chart foreground colour).
    - Pine line colours with transparency (the 45% faded accumulation sketch) are
      drawn at full colour; Sierra line drawings have no alpha. Box fills keep
      their transparency through the transparency inputs.
    - The invisible zero-width watermark characters in the Pine strings are not
      drawn. The credit row of the panel is kept.
    - "Hide above timeframe" is an input in minutes (Pine used a timeframe input).
    - The chart must be a time-based intraday chart whose bar length is a whole
      number of minutes (Pine: chart.is_standard and timeframe.isminutes).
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

namespace lit_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t MIN_MS = 60000;
const int64_t HR_MS = 3600000;

enum { K_EXT = 0, K_INT, K_PD, K_PW };
static const char* KIND_NAME[] = { "EXT", "INT", "PD", "PW" };

// label placement (Pine label styles)
enum { ST_LEFT = 0, ST_RIGHT, ST_UP, ST_DOWN };

struct Agg
{
	int mins = 0;
	int64_t ms = 0;
	bool ok = false;
	bool live = false;
	int64_t pid = 0;
	int64_t lastClose = 0;
	double o = 0, h = 0, l = 0, c = 0;
	int64_t t = 0;
	std::deque<double> ao, ah, al, ac;
	std::deque<int64_t> at;

	void Init(int m, int chartSec)
	{
		mins = m;
		ms = (int64_t)(std::max)(m * 60, chartSec) * 1000;
		ok = chartSec > 0 && m * 60 >= chartSec && (m * 60) % chartSec == 0;
		live = false; pid = 0; lastClose = 0;
		o = h = l = c = 0; t = 0;
		ao.clear(); ah.clear(); al.clear(); ac.clear(); at.clear();
	}
	void Keep()
	{
		ao.push_back(o); ah.push_back(h); al.push_back(l); ac.push_back(c); at.push_back(t);
		if (at.size() > 150)
		{
			ao.pop_front(); ah.pop_front(); al.pop_front(); ac.pop_front(); at.pop_front();
		}
		live = false;
	}
	// Pine: method feed(Agg a). Quirk kept: a bucket only starts on a bar that
	// opens exactly on the boundary, and a gap inside the bucket drops it.
	bool Feed(int64_t time, int64_t timeClose, double O, double H, double L, double C)
	{
		bool closed = false;
		int64_t p = time / ms;
		if (live && (p != pid || time != lastClose))
			live = false;
		if (time % ms == 0)
		{
			o = O; h = H; l = L; t = time; pid = p; live = true;
		}
		if (live)
		{
			if (H > h) h = H;
			if (L < l) l = L;
			c = C;
			lastClose = timeClose;
			if (timeClose % ms == 0)
			{
				Keep();
				closed = true;
			}
		}
		return closed;
	}
};

struct Pool { int dir; double p; int64_t t; int64_t t0; int kind; bool zone; double farV; int64_t farT; int64_t takenT; };
struct Zone { int tf; int kind; int dir; double top; double bot; int64_t t; };
struct Piv { double p; int64_t t; int tf; };
struct Prot { int dir; double p; int64_t t; double opp; double farV; int state; int64_t endT; double lift; };

struct Setup
{
	int dir = 0;
	int state = 0;
	double lvl = NA_D;
	int64_t lvlT = NA_T;
	int kind = K_EXT;
	int64_t armT = NA_T;
	int armBar = 0;
	double ext = NA_D;
	int64_t extT = NA_T;
	double peak = NA_D;
	double run = NA_D;
	int64_t runT = NA_T;
	double farV = NA_D;
	int64_t farT = NA_T;
	int64_t rangeEndT = NA_T;
	int64_t confT = NA_T;
	int64_t endT = NA_T;
	std::string why;
	double poiTop = NA_D;
	double poiBot = NA_D;
	int64_t poiT = NA_T;
	int poiTf = 0;
	double closeLvl = NA_D;
	int closeTf = 0;
	double oteLo = NA_D;
	double oteHi = NA_D;
	bool tapped = false;
	bool live = true;
};

struct Ctx
{
	int raw = 0, armed = 0, broken = 0, capped = 0, bias = 0;
	std::string blocked;
	double lastLH = NA_D;
	double lastLL = NA_D;
};

struct State
{
	Agg a1, a3, a5, a15, a30, a60;
	std::deque<Pool> pools;
	std::deque<Zone> zones;
	std::deque<Piv> sHi, sLo, msnr;
	std::deque<Prot> prots;
	std::deque<Setup> setups;
	Ctx X;
	int lastDone = -1;
	// ATR(14) (Pine ta.atr: RMA of true range, seeded with an SMA)
	double prevClose = NA_D;
	double atr = NA_D;
	double trSum = 0;
	int trCount = 0;
	// previous day / week built from chart bars
	int curDay = INT_MIN, curWeek = INT_MIN;
	double dH = NA_D, dL = NA_D, wH = NA_D, wL = NA_D;
	int64_t dT = NA_T, wT = NA_T;
	double pdh = NA_D, pdl = NA_D, pwh = NA_D, pwl = NA_D;
	int64_t pdt = NA_T, pwt = NA_T;

	void Reset(int chartSec)
	{
		a1.Init(1, chartSec); a3.Init(3, chartSec); a5.Init(5, chartSec);
		a15.Init(15, chartSec); a30.Init(30, chartSec); a60.Init(60, chartSec);
		pools.clear(); zones.clear(); sHi.clear(); sLo.clear(); msnr.clear();
		prots.clear(); setups.clear();
		X = Ctx();
		lastDone = -1;
		prevClose = NA_D; atr = NA_D; trSum = 0; trCount = 0;
		curDay = INT_MIN; curWeek = INT_MIN;
		dH = dL = wH = wL = NA_D; dT = wT = NA_T;
		pdh = pdl = pwh = pwl = NA_D; pdt = pwt = NA_T;
	}
};

struct Inputs
{
	int structTf, structSw, wait, maxSetups, liqTf, liqSw, extBars, age;
	bool needZone; int zoneHrs; bool pd, pw;
	int poiTf; double minBlock; int pend; bool msnrOn;
	bool full; int tfLimit; int look; int keep;
	bool ctx; int poolShow; bool prot, pending, zonesOn, rangeOn, sketch, labels, prices; int merge;
};

// ---------- helpers that mirror the Pine functions ----------

// Pine pivotOf(Agg a, int k, int kind): kind 1 = high, -1 = low, +-2 = close line
static void PivotOf(const Agg& a, int k, int kind, double& p, int64_t& pt)
{
	p = NA_D; pt = NA_T;
	int n = (int)a.at.size();
	if (n >= 2 * k + 1)
	{
		const std::deque<double>& src = kind == 1 ? a.ah : kind == -1 ? a.al : a.ac;
		int m = n - 1 - k;
		double v = src[m];
		bool ok = true;
		for (int i = m - k; i <= m + k; ++i)
		{
			if (i != m)
			{
				double w = src[i];
				if (kind > 0 ? w > v : w < v)
					ok = false;
			}
		}
		if (ok) { p = v; pt = a.at[m]; }
	}
}

static bool InZone(const State& S, int zdir, double p, int64_t t)
{
	bool hit = false;
	for (const Zone& z : S.zones)
		if (z.dir == zdir && z.t < t && p <= z.top && p >= z.bot)
			hit = true;
	return hit;
}

static void AddZones(State& S, const Agg& a)
{
	int n = (int)a.at.size();
	if (n >= 3)
	{
		double o2 = a.ao[n - 2], h2 = a.ah[n - 2], l2 = a.al[n - 2], c2 = a.ac[n - 2];
		double c1 = a.ac[n - 1], h1 = a.ah[n - 1], l1 = a.al[n - 1];
		double h3 = a.ah[n - 3], l3 = a.al[n - 3];
		int64_t t2 = a.at[n - 2];
		if (c2 < o2 && c1 > h2) S.zones.push_back(Zone{ a.mins, 0, 1, h2, l2, t2 });
		if (c2 > o2 && c1 < l2) S.zones.push_back(Zone{ a.mins, 0, -1, h2, l2, t2 });
		if (l1 > h3) S.zones.push_back(Zone{ a.mins, 1, 1, l1, h3, t2 });
		if (h1 < l3) S.zones.push_back(Zone{ a.mins, 1, -1, l3, h1, t2 });
	}
}

static void AddPools(State& S, const Agg& a, const Inputs& in)
{
	int n = (int)a.at.size();
	int m = n - 1 - in.liqSw;
	int i0 = (std::max)(0, m - in.extBars);
	double ph, pl; int64_t pht, plt;
	PivotOf(a, in.liqSw, 1, ph, pht);
	PivotOf(a, in.liqSw, -1, pl, plt);
	if (!naD(ph))
	{
		bool outer = m >= in.extBars;
		if (m > i0)
			for (int i = i0; i <= m - 1; ++i)
				if (a.ah[i] > ph) outer = false;
		double back = a.al[m];
		int64_t backT = pht;
		for (int i = m; i <= n - 1; ++i)
			if (a.al[i] < back) { back = a.al[i]; backT = a.at[i]; }
		S.pools.push_back(Pool{ 1, ph, pht, pht, outer ? K_EXT : K_INT, InZone(S, -1, ph, pht), back, backT, NA_T });
		S.X.lastLH = ph;
	}
	if (!naD(pl))
	{
		bool outer = m >= in.extBars;
		if (m > i0)
			for (int i = i0; i <= m - 1; ++i)
				if (a.al[i] < pl) outer = false;
		double back = a.ah[m];
		int64_t backT = plt;
		for (int i = m; i <= n - 1; ++i)
			if (a.ah[i] > back) { back = a.ah[i]; backT = a.at[i]; }
		S.pools.push_back(Pool{ -1, pl, plt, plt, outer ? K_EXT : K_INT, InZone(S, 1, pl, plt), back, backT, NA_T });
		S.X.lastLL = pl;
	}
}

static void AddCloseLevels(State& S, const Agg& a)
{
	double ch, cl; int64_t cht, clt;
	PivotOf(a, 2, 2, ch, cht);
	PivotOf(a, 2, -2, cl, clt);
	if (!naD(ch)) S.msnr.push_back(Piv{ ch, cht, a.mins });
	if (!naD(cl)) S.msnr.push_back(Piv{ cl, clt, a.mins });
}

static void DropKind(State& S, int k)
{
	for (int i = (int)S.pools.size() - 1; i >= 0; --i)
		if (S.pools[i].kind == k)
			S.pools.erase(S.pools.begin() + i);
}

static const Piv* LastPiv(const std::deque<Piv>& arr, int64_t t)
{
	const Piv* out = nullptr;
	for (int i = (int)arr.size() - 1; i >= 0; --i)
		if (out == nullptr && arr[i].t < t)
			out = &arr[i];
	return out;
}

static void SetRun(const State& S, Setup& s)
{
	const Piv* q = LastPiv(s.dir == 1 ? S.sHi : S.sLo, s.extT);
	if (q != nullptr)
	{
		bool newer = naT(s.runT) || q->t > s.runT;
		bool side = s.dir == 1 ? q->p > s.ext : q->p < s.ext;
		if (newer && side) { s.run = q->p; s.runT = q->t; }
	}
}

static void FindPoi(const Agg& a, const Setup& s, double& top, double& bot, int64_t& pt)
{
	top = NA_D; bot = NA_D; pt = NA_T;
	int n = (int)a.at.size();
	bool busy = a.live && a.t <= s.extT;
	if (a.ok && n > 0 && !busy)
	{
		int idx = -1;
		int lo = (std::max)(0, n - 60);
		for (int i = n - 1; i >= lo; --i)
			if (idx == -1 && a.at[i] <= s.extT) idx = i;
		if (idx >= 0)
		{
			int j0 = (std::max)(0, idx - 2);
			for (int j = idx; j >= j0; --j)
			{
				bool opp = s.dir == 1 ? a.ac[j] < a.ao[j] : a.ac[j] > a.ao[j];
				if (naT(pt) && opp)
				{
					if (s.dir == 1)
					{
						top = a.ah[j];
						bot = a.al[j] < s.ext ? a.al[j] : s.ext;
					}
					else
					{
						top = a.ah[j] > s.ext ? a.ah[j] : s.ext;
						bot = a.al[j];
					}
					pt = a.at[j];
				}
			}
		}
	}
}

static bool TryPoi(const Agg& a, Setup& s, const Inputs& in)
{
	bool got = false;
	if (naT(s.poiT))
	{
		double zt, zb; int64_t zi;
		FindPoi(a, s, zt, zb, zi);
		if (!naT(zi))
		{
			if (zt > zb && zt - zb >= in.minBlock)
			{
				s.poiTop = zt; s.poiBot = zb; s.poiT = zi; s.poiTf = a.mins;
				got = true;
			}
		}
	}
	return got;
}

static void NoteSetup(const State& S, Setup& s, const Inputs& in)
{
	int d = s.dir;
	double mid = (s.poiTop + s.poiBot) / 2;
	if (in.msnrOn)
	{
		for (const Piv& q : S.msnr)
		{
			bool inside = q.p <= s.poiTop && q.p >= s.poiBot;
			bool deeper = (q.p - mid) * d < 0;
			bool better = naD(s.closeLvl) || (q.p - s.closeLvl) * d > 0;
			if (inside && deeper && better) { s.closeLvl = q.p; s.closeTf = q.tf; }
		}
	}
	const Prot* ref = nullptr;
	for (int i = (int)S.prots.size() - 1; i >= 0; --i)
	{
		const Prot& q = S.prots[i];
		if (ref == nullptr && q.dir == d && q.state != 2 && q.t < s.lvlT && (q.p - s.ext) * d < 0)
			ref = &q;
	}
	if (ref != nullptr) { s.oteLo = ref->p; s.oteHi = ref->farV; }
}

static std::string ConfirmSetup(State& S, Setup& s, const Inputs& in, int64_t time, double arcLift)
{
	s.state = 1;
	s.confT = time;
	if ((s.peak - s.farV) * s.dir >= 0)
		s.rangeEndT = time;
	bool scan = in.poiTf == 0;
	if (scan || in.poiTf == 1) TryPoi(S.a1, s, in);
	if (scan || in.poiTf == 2) TryPoi(S.a3, s, in);
	if (scan || in.poiTf == 3) TryPoi(S.a5, s, in);
	if (scan || in.poiTf == 4) TryPoi(S.a15, s, in);
	if (naT(s.poiT))
	{
		s.why = "NO BLOCK";
		s.state = 4;
		s.endT = time;
	}
	else
		NoteSetup(S, s, in);
	S.X.broken += 1;
	bool sameExtreme = false;
	for (const Prot& q : S.prots)
		if (q.dir == s.dir && q.t == s.extT && q.p == s.ext)
			sameExtreme = true;
	if (!sameExtreme)
	{
		int protection = (s.peak - s.farV) * s.dir > 0 ? 1 : 0;
		S.prots.push_back(Prot{ s.dir, s.ext, s.extT, s.farV, s.peak, protection, NA_T, arcLift });
		if (S.prots.size() > 24)
			S.prots.pop_front();
	}
	return s.why;
}

// ---------- time helpers ----------

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}

static std::string Clock(SCStudyInterfaceRef sc, int64_t t)
{
	if (naT(t)) return "--:--";
	SCDateTime chartDT = sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(t), TIMEZONE_UTC);
	SCDateTime ny = sc.ConvertDateTimeFromChartTimeZone(chartDT, TIMEZONE_NEW_YORK);
	char buf[16];
	snprintf(buf, sizeof(buf), "%02d:%02d", ny.GetHour(), ny.GetMinute());
	return buf;
}

static std::string TfName(int m)
{
	return m == 60 ? std::string("1H") : std::to_string(m) + "m";
}

// ---------- drawing collection ----------

struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; };
struct DBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; };
struct Tag { int64_t anchor; double level; std::string caption; COLORREF ink; int style; };

struct Drawer
{
	std::vector<DLine> lines;
	std::vector<DBox> boxes;
	std::vector<Tag> tags;   // labels after merging (Pine chartTags)
	int64_t barMs = 60000;
	double mintick = 0.25;
	int merge = 40;
	bool labelsOn = true;

	void Seg(int64_t x1, int64_t x2, double y, COLORREF c, int st, int w)
	{
		lines.push_back(DLine{ x1, x2, y, y, c, st, w });
	}
	void Arc(int64_t x, double y, int dir, double lift, COLORREF c, int64_t right)
	{
		int64_t half = (std::max)((int64_t)1, barMs / 2);
		for (int arcStep = -2; arcStep <= 1; ++arcStep)
		{
			int64_t x1 = x + arcStep * half;
			int64_t x2 = x + (arcStep + 1) * half;
			if (x2 <= right)
			{
				double y1 = y - dir * lift * (1.0 - 0.15 * arcStep * arcStep);
				double y2 = y - dir * lift * (1.0 - 0.15 * (arcStep + 1) * (arcStep + 1));
				lines.push_back(DLine{ x1, x2, y1, y2, c, 0, 1 });
			}
		}
	}
	// Pine tag(): merges nearby labels with the same placement
	void TagAt(int64_t x, double y, const std::string& t, COLORREF c, int style = ST_LEFT)
	{
		if (!labelsOn || t.empty()) return;
		Tag* existing = nullptr;
		for (Tag& item : tags)
		{
			if (style == item.style && std::llabs(x - item.anchor) <= 8 * barMs && std::fabs(y - item.level) <= merge * mintick)
			{
				existing = &item;
				break;
			}
		}
		if (existing == nullptr)
			tags.push_back(Tag{ x, y, t, c, style });
		else
		{
			std::string hay = " \xC2\xB7 " + existing->caption + " \xC2\xB7 ";
			std::string needle = " \xC2\xB7 " + t + " \xC2\xB7 ";
			if (hay.find(needle) == std::string::npos)
				existing->caption += " \xC2\xB7 " + t;
		}
	}
	void TagMid(int64_t xa, int64_t xb, double y, const std::string& t, COLORREF c, bool under)
	{
		TagAt((xa + xb) / 2, y, t, c, under ? ST_UP : ST_DOWN);
	}
	void ZoneBox(int64_t x1, int64_t x2, double top, double bot, COLORREF fill, int transp)
	{
		boxes.push_back(DBox{ x1, x2, top, bot, fill, transp });
	}
};

} // namespace lit_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_STRUCT_TF = 0, IN_STRUCT_SW, IN_WAIT, IN_MAX_SETUPS,
	IN_LIQ_TF, IN_LIQ_SW, IN_EXT_BARS, IN_AGE, IN_NEED_ZONE, IN_ZONE_HRS, IN_PD, IN_PW,
	IN_POI_TF, IN_MIN_BLOCK, IN_PEND, IN_MSNR,
	IN_MODE, IN_TF_LIMIT, IN_LOOK, IN_KEEP, IN_CTX, IN_POOL_SHOW, IN_PROT, IN_PENDING,
	IN_ZONES, IN_RANGE, IN_SKETCH, IN_LABELS, IN_PRICES, IN_MERGE,
	IN_INK, IN_BULL_FILL, IN_BULL_TRANSP, IN_BEAR_FILL, IN_BEAR_TRANSP, IN_BORDER, IN_BORDER_TRANSP,
	IN_TEXT_SIZE, IN_CTX_STYLE,
	IN_PANEL, IN_PANEL_POS, IN_COMPACT, IN_PANEL_COLOR,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 400, max_labels_count = 400, max_boxes_count = 50
const int MAX_LINES = 400;
const int MAX_LABELS = 400;
const int MAX_BOXES = 50;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_BOXES = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_BOXES + MAX_BOXES;
const int SLOT_TOTAL = SLOT_PANEL + 1;

SCSFExport scsf_LITFramework_z11(SCStudyInterfaceRef sc)
{
	using namespace lit_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedBoxes = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "LIT Framework z1.1";
		sc.StudyDescription = "Port of LIT Framework (Pine v6) by arleay (@arleaynt). Liquidity sweeps, breaks of structure, protected swings and order blocks.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_STRUCT_TF].Name = "01 Break of structure timeframe (min)";
		sc.Input[IN_STRUCT_TF].SetCustomInputStrings("3;5;15");
		sc.Input[IN_STRUCT_TF].SetCustomInputIndex(0);
		sc.Input[IN_STRUCT_SW].Name = "01 Structure swing (bars)";
		sc.Input[IN_STRUCT_SW].SetInt(2); sc.Input[IN_STRUCT_SW].SetIntLimits(1, 6);
		sc.Input[IN_WAIT].Name = "01 Wait for the break (min)";
		sc.Input[IN_WAIT].SetInt(120); sc.Input[IN_WAIT].SetIntLimits(5, 1440);
		sc.Input[IN_MAX_SETUPS].Name = "01 Max active annotations";
		sc.Input[IN_MAX_SETUPS].SetInt(8); sc.Input[IN_MAX_SETUPS].SetIntLimits(1, 20);

		sc.Input[IN_LIQ_TF].Name = "02 Liquidity timeframe (min)";
		sc.Input[IN_LIQ_TF].SetCustomInputStrings("15;30;60");
		sc.Input[IN_LIQ_TF].SetCustomInputIndex(1);
		sc.Input[IN_LIQ_SW].Name = "02 Liquidity swing (bars)";
		sc.Input[IN_LIQ_SW].SetInt(3); sc.Input[IN_LIQ_SW].SetIntLimits(1, 10);
		sc.Input[IN_EXT_BARS].Name = "02 External lookback (bars)";
		sc.Input[IN_EXT_BARS].SetInt(48); sc.Input[IN_EXT_BARS].SetIntLimits(5, 140);
		sc.Input[IN_AGE].Name = "02 Level age (min)";
		sc.Input[IN_AGE].SetInt(0); sc.Input[IN_AGE].SetIntLimits(0, 2880);
		sc.Input[IN_NEED_ZONE].Name = "02 Require a zone for internal liquidity";
		sc.Input[IN_NEED_ZONE].SetYesNo(1);
		sc.Input[IN_ZONE_HRS].Name = "02 Zone life (hours)";
		sc.Input[IN_ZONE_HRS].SetInt(72); sc.Input[IN_ZONE_HRS].SetIntLimits(1, 240);
		sc.Input[IN_PD].Name = "02 Prev day high / low";
		sc.Input[IN_PD].SetYesNo(1);
		sc.Input[IN_PW].Name = "02 Prev week high / low";
		sc.Input[IN_PW].SetYesNo(1);

		sc.Input[IN_POI_TF].Name = "03 Order block timeframe";
		sc.Input[IN_POI_TF].SetCustomInputStrings("Smallest first;1m;3m;5m;15m");
		sc.Input[IN_POI_TF].SetCustomInputIndex(0);
		sc.Input[IN_MIN_BLOCK].Name = "03 Min block size (points)";
		sc.Input[IN_MIN_BLOCK].SetFloat(0); sc.Input[IN_MIN_BLOCK].SetFloatLimits(0, 1000000);
		sc.Input[IN_PEND].Name = "03 Block life (hours)";
		sc.Input[IN_PEND].SetInt(24); sc.Input[IN_PEND].SetIntLimits(1, 120);
		sc.Input[IN_MSNR].Name = "03 Close levels (15m and 1H)";
		sc.Input[IN_MSNR].SetYesNo(1);

		sc.Input[IN_MODE].Name = "04 Detail level";
		sc.Input[IN_MODE].SetCustomInputStrings("Minimal;Full");
		sc.Input[IN_MODE].SetCustomInputIndex(0);
		sc.Input[IN_TF_LIMIT].Name = "04 Hide above timeframe (min)";
		sc.Input[IN_TF_LIMIT].SetInt(15); sc.Input[IN_TF_LIMIT].SetIntLimits(1, 1440);
		sc.Input[IN_LOOK].Name = "04 How far back";
		sc.Input[IN_LOOK].SetCustomInputStrings("1 Day;1 Week;1 Month;Max");
		sc.Input[IN_LOOK].SetCustomInputIndex(1);
		sc.Input[IN_KEEP].Name = "04 Past sweeps shown";
		sc.Input[IN_KEEP].SetInt(4); sc.Input[IN_KEEP].SetIntLimits(1, 18);
		sc.Input[IN_CTX].Name = "04 Liquidity levels";
		sc.Input[IN_CTX].SetYesNo(1);
		sc.Input[IN_POOL_SHOW].Name = "04 Liquidity levels per side";
		sc.Input[IN_POOL_SHOW].SetInt(3); sc.Input[IN_POOL_SHOW].SetIntLimits(1, 8);
		sc.Input[IN_PROT].Name = "04 Protected levels";
		sc.Input[IN_PROT].SetYesNo(1);
		sc.Input[IN_PENDING].Name = "04 Pending sweeps";
		sc.Input[IN_PENDING].SetYesNo(1);
		sc.Input[IN_ZONES].Name = "04 Order block box";
		sc.Input[IN_ZONES].SetYesNo(1);
		sc.Input[IN_RANGE].Name = "04 Range extreme";
		sc.Input[IN_RANGE].SetYesNo(1);
		sc.Input[IN_SKETCH].Name = "04 Accumulation span sketch";
		sc.Input[IN_SKETCH].SetYesNo(1);
		sc.Input[IN_LABELS].Name = "04 Chart labels";
		sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_PRICES].Name = "04 Prices";
		sc.Input[IN_PRICES].SetYesNo(0);
		sc.Input[IN_MERGE].Name = "04 Merge labels within (ticks)";
		sc.Input[IN_MERGE].SetInt(40); sc.Input[IN_MERGE].SetIntLimits(0, 400);

		sc.Input[IN_INK].Name = "05 Lines";
		sc.Input[IN_INK].SetColor(RGB(0, 0, 0));
		sc.Input[IN_BULL_FILL].Name = "05 Bullish POI";
		sc.Input[IN_BULL_FILL].SetColor(RGB(0x42, 0x6E, 0xA1));
		sc.Input[IN_BULL_TRANSP].Name = "05 Bullish POI transparency (0-100)";
		sc.Input[IN_BULL_TRANSP].SetInt(79); sc.Input[IN_BULL_TRANSP].SetIntLimits(0, 100);
		sc.Input[IN_BEAR_FILL].Name = "05 Bearish POI";
		sc.Input[IN_BEAR_FILL].SetColor(RGB(0xA7, 0x44, 0x53));
		sc.Input[IN_BEAR_TRANSP].Name = "05 Bearish POI transparency (0-100)";
		sc.Input[IN_BEAR_TRANSP].SetInt(79); sc.Input[IN_BEAR_TRANSP].SetIntLimits(0, 100);
		sc.Input[IN_BORDER].Name = "05 Border";
		sc.Input[IN_BORDER].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_BORDER_TRANSP].Name = "05 Border transparency (100 = no border)";
		sc.Input[IN_BORDER_TRANSP].SetInt(100); sc.Input[IN_BORDER_TRANSP].SetIntLimits(0, 100);
		sc.Input[IN_TEXT_SIZE].Name = "05 Text size";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_CTX_STYLE].Name = "05 Level line style";
		sc.Input[IN_CTX_STYLE].SetCustomInputStrings("Dotted;Dashed;Solid");
		sc.Input[IN_CTX_STYLE].SetCustomInputIndex(0);

		sc.Input[IN_PANEL].Name = "06 Show panel";
		sc.Input[IN_PANEL].SetYesNo(1);
		sc.Input[IN_PANEL_POS].Name = "06 Panel position";
		sc.Input[IN_PANEL_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_PANEL_POS].SetCustomInputIndex(0);
		sc.Input[IN_COMPACT].Name = "06 Compact panel";
		sc.Input[IN_COMPACT].SetYesNo(0);
		sc.Input[IN_PANEL_COLOR].Name = "06 Panel text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0xB2, 0xB5, 0xBE));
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
	static const int STRUCT_TF[] = { 3, 5, 15 };
	static const int LIQ_TF[] = { 15, 30, 60 };
	Inputs in;
	in.structTf = STRUCT_TF[(std::min)(2, (std::max)(0, (int)sc.Input[IN_STRUCT_TF].GetIndex()))];
	in.structSw = sc.Input[IN_STRUCT_SW].GetInt();
	in.wait = sc.Input[IN_WAIT].GetInt();
	in.maxSetups = sc.Input[IN_MAX_SETUPS].GetInt();
	in.liqTf = LIQ_TF[(std::min)(2, (std::max)(0, (int)sc.Input[IN_LIQ_TF].GetIndex()))];
	in.liqSw = sc.Input[IN_LIQ_SW].GetInt();
	in.extBars = sc.Input[IN_EXT_BARS].GetInt();
	in.age = sc.Input[IN_AGE].GetInt();
	in.needZone = sc.Input[IN_NEED_ZONE].GetYesNo() != 0;
	in.zoneHrs = sc.Input[IN_ZONE_HRS].GetInt();
	in.pd = sc.Input[IN_PD].GetYesNo() != 0;
	in.pw = sc.Input[IN_PW].GetYesNo() != 0;
	in.poiTf = (int)sc.Input[IN_POI_TF].GetIndex();
	in.minBlock = sc.Input[IN_MIN_BLOCK].GetFloat();
	in.pend = sc.Input[IN_PEND].GetInt();
	in.msnrOn = sc.Input[IN_MSNR].GetYesNo() != 0;
	in.full = (int)sc.Input[IN_MODE].GetIndex() == 1;
	in.tfLimit = sc.Input[IN_TF_LIMIT].GetInt();
	in.look = (int)sc.Input[IN_LOOK].GetIndex();
	in.keep = sc.Input[IN_KEEP].GetInt();
	in.ctx = sc.Input[IN_CTX].GetYesNo() != 0;
	in.poolShow = sc.Input[IN_POOL_SHOW].GetInt();
	in.prot = sc.Input[IN_PROT].GetYesNo() != 0;
	in.pending = sc.Input[IN_PENDING].GetYesNo() != 0;
	in.zonesOn = sc.Input[IN_ZONES].GetYesNo() != 0;
	in.rangeOn = sc.Input[IN_RANGE].GetYesNo() != 0;
	in.sketch = sc.Input[IN_SKETCH].GetYesNo() != 0;
	in.labels = sc.Input[IN_LABELS].GetYesNo() != 0;
	in.prices = sc.Input[IN_PRICES].GetYesNo() != 0;
	in.merge = sc.Input[IN_MERGE].GetInt();
	const COLORREF ink = sc.Input[IN_INK].GetColor();
	const COLORREF bullFill = sc.Input[IN_BULL_FILL].GetColor();
	const int bullTransp = sc.Input[IN_BULL_TRANSP].GetInt();
	const COLORREF bearFill = sc.Input[IN_BEAR_FILL].GetColor();
	const int bearTransp = sc.Input[IN_BEAR_TRANSP].GetInt();
	const COLORREF boxBorder = sc.Input[IN_BORDER].GetColor();
	const int borderTransp = sc.Input[IN_BORDER_TRANSP].GetInt();
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	const int fontSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	const int ctxIdx = (int)sc.Input[IN_CTX_STYLE].GetIndex();
	const int ctxSt = ctxIdx == 2 ? 0 : ctxIdx == 1 ? 1 : 2;   // 0 solid, 1 dashed, 2 dotted
	const bool panelOn = sc.Input[IN_PANEL].GetYesNo() != 0;
	const int panelPos = (int)sc.Input[IN_PANEL_POS].GetIndex();
	const bool compact = sc.Input[IN_COMPACT].GetYesNo() != 0;
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	const COLORREF grey = RGB(0x78, 0x7B, 0x86);

	const int chartSec = sc.SecondsPerBar;
	const int structSec = in.structTf * 60;
	const int liqSec = in.liqTf * 60;
	const bool chartOk = chartSec > 0 && chartSec % 60 == 0 && chartSec <= structSec && structSec % chartSec == 0 && liqSec % chartSec == 0;
	const bool showDraw = chartOk && chartSec <= in.tfLimit * 60;
	const int64_t barMs = (int64_t)chartSec * 1000;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset(chartSec);

	// ---- closed-bar processing (Pine: if chartOk and barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i], C = sc.Close[i];
		const SCDateTime utc = sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC);
		const int64_t time = UtcMsFromSC(utc);
		const int64_t timeClose = time + barMs;

		// ATR(14) for arcLift, computed on every bar like Pine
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
		const double atrNz = naD(S.atr) ? 0.0 : S.atr;
		const double arcLift = (std::max)(atrNz * 0.33, sc.TickSize * 4);

		// previous day / week from chart bars (Pine request.security D / W, [1], lookahead on)
		bool freshD = false, freshW = false;
		{
			const int day = sc.GetTradingDayDate(sc.BaseDateTimeIn[i]);
			const int dow = SCDateTime((double)day).GetDayOfWeek();   // 0 = Sunday
			const int week = day - ((dow + 6) % 7);                    // Monday of that week
			if (day != S.curDay)
			{
				if (S.curDay != INT_MIN)
				{
					S.pdh = S.dH; S.pdl = S.dL; S.pdt = S.dT;
					freshD = true;
				}
				S.curDay = day; S.dH = H; S.dL = L; S.dT = time;
			}
			else
			{
				if (H > S.dH) S.dH = H;
				if (L < S.dL) S.dL = L;
			}
			if (week != S.curWeek)
			{
				if (S.curWeek != INT_MIN)
				{
					S.pwh = S.wH; S.pwl = S.wL; S.pwt = S.wT;
					freshW = true;
				}
				S.curWeek = week; S.wH = H; S.wL = L; S.wT = time;
			}
			else
			{
				if (H > S.wH) S.wH = H;
				if (L < S.wL) S.wL = L;
			}
		}

		if (!chartOk)
			continue;

		Agg& aS = in.structTf == 3 ? S.a3 : in.structTf == 5 ? S.a5 : S.a15;
		Agg& aL = in.liqTf == 15 ? S.a15 : in.liqTf == 30 ? S.a30 : S.a60;

		bool c1 = false, c3 = false, c5 = false, c15 = false, c30 = false, c60 = false;
		if (S.a1.ok) c1 = S.a1.Feed(time, timeClose, O, H, L, C);
		if (S.a3.ok) c3 = S.a3.Feed(time, timeClose, O, H, L, C);
		if (S.a5.ok) c5 = S.a5.Feed(time, timeClose, O, H, L, C);
		if (S.a15.ok) c15 = S.a15.Feed(time, timeClose, O, H, L, C);
		if (S.a30.ok) c30 = S.a30.Feed(time, timeClose, O, H, L, C);
		if (S.a60.ok) c60 = S.a60.Feed(time, timeClose, O, H, L, C);
		(void)c1;
		const bool sClosed = in.structTf == 3 ? c3 : in.structTf == 5 ? c5 : c15;
		const bool lClosed = in.liqTf == 15 ? c15 : in.liqTf == 30 ? c30 : c60;

		if (c5) AddZones(S, S.a5);
		if (c15) AddZones(S, S.a15);
		if (c30) AddZones(S, S.a30);
		if (c60) AddZones(S, S.a60);
		for (int z = (int)S.zones.size() - 1; z >= 0; --z)
		{
			const Zone& zz = S.zones[z];
			bool gone = zz.dir == 1 ? C < zz.bot : C > zz.top;
			if (gone || time - zz.t > in.zoneHrs * HR_MS)
				S.zones.erase(S.zones.begin() + z);
		}
		while (S.zones.size() > 80) S.zones.pop_front();

		if (in.msnrOn)
		{
			if (c15) AddCloseLevels(S, S.a15);
			if (c60) AddCloseLevels(S, S.a60);
			while (S.msnr.size() > 80) S.msnr.pop_front();
		}

		if (sClosed)
		{
			double sph, spl; int64_t spt, slt;
			PivotOf(aS, in.structSw, 1, sph, spt);
			PivotOf(aS, in.structSw, -1, spl, slt);
			if (!naD(sph)) S.sHi.push_back(Piv{ sph, spt, 0 });
			if (!naD(spl)) S.sLo.push_back(Piv{ spl, slt, 0 });
			while (S.sHi.size() > 40) S.sHi.pop_front();
			while (S.sLo.size() > 40) S.sLo.pop_front();
		}

		if (lClosed)
		{
			double liqClose = aL.ac[aL.ac.size() - 1];
			if (!naD(S.X.lastLH) && liqClose > S.X.lastLH) { S.X.bias = 1; S.X.lastLH = NA_D; }
			if (!naD(S.X.lastLL) && liqClose < S.X.lastLL) { S.X.bias = -1; S.X.lastLL = NA_D; }
			AddPools(S, aL, in);
		}

		if (in.pd && freshD && !naD(S.pdh))
		{
			DropKind(S, K_PD);
			S.pools.push_back(Pool{ 1, S.pdh, time, S.pdt, K_PD, false, L, time, NA_T });
			S.pools.push_back(Pool{ -1, S.pdl, time, S.pdt, K_PD, false, H, time, NA_T });
		}
		if (in.pw && freshW && !naD(S.pwh))
		{
			DropKind(S, K_PW);
			S.pools.push_back(Pool{ 1, S.pwh, time, S.pwt, K_PW, false, L, time, NA_T });
			S.pools.push_back(Pool{ -1, S.pwl, time, S.pwt, K_PW, false, H, time, NA_T });
		}

		for (Prot& q : S.prots)
		{
			if (q.state != 2)
			{
				bool broke = q.dir == 1 ? L < q.p : H > q.p;
				if (broke) { q.state = 2; q.endT = time; }
				else
				{
					if (q.dir == 1) { if (H > q.farV) q.farV = H; }
					else { if (L < q.farV) q.farV = L; }
					bool taken = q.dir == 1 ? H > q.opp : L < q.opp;
					if (q.state == 0 && !naD(q.opp) && taken)
						q.state = 1;
				}
			}
		}

		for (Setup& s : S.setups)
		{
			if (s.state == 0 && i > s.armBar)
			{
				bool newExt = s.dir == 1 ? L < s.ext : H > s.ext;
				if (newExt)
				{
					s.ext = s.dir == 1 ? L : H;
					s.extT = time;
					s.peak = s.dir == 1 ? H : L;
				}
				else
				{
					if (s.dir == 1) { if (H > s.peak) s.peak = H; }
					else { if (L < s.peak) s.peak = L; }
				}
				if (newExt || sClosed)
					SetRun(S, s);
				bool brk = false;
				int closedBars = (int)aS.ac.size();
				if (sClosed && !newExt && !naD(s.run) && closedBars >= 2)
				{
					double structureClose = aS.ac[closedBars - 1];
					double priorClose = aS.ac[closedBars - 2];
					bool adjacent = aS.at[closedBars - 1] - aS.at[closedBars - 2] == aS.ms;
					brk = adjacent && (structureClose - s.run) * s.dir > 0 && (priorClose - s.run) * s.dir <= 0;
				}
				if (timeClose - s.armT > in.wait * MIN_MS)
				{
					s.state = 3;
					s.why = "NO BREAK";
					s.endT = time;
				}
				else if (brk)
				{
					std::string note = ConfirmSetup(S, s, in, time, arcLift);
					if (!note.empty())
						S.X.blocked = note + " " + Clock(sc, time);
				}
			}
			else if (s.state == 1 && time > s.confT)
			{
				double mid = (s.poiTop + s.poiBot) / 2;
				bool broke = s.dir == 1 ? L < s.poiBot : H > s.poiTop;
				bool tap = s.dir == 1 ? L <= mid : H >= mid;
				if (naT(s.rangeEndT) && (s.dir == 1 ? H >= s.farV : L <= s.farV))
					s.rangeEndT = time;
				std::string done = time - s.confT >= in.pend * HR_MS ? "EXPIRED" : broke ? "TAKEN OUT" : tap ? "TAPPED 50%" : "";
				if (!done.empty())
				{
					s.state = 4;
					s.why = done;
					s.endT = time;
					s.tapped = done == "TAPPED 50%";
				}
			}
			s.live = s.state <= 1;
		}

		int liveCount = 0;
		for (const Setup& s : S.setups)
			if (s.live) liveCount += 1;

		for (size_t pi = 0; pi < S.pools.size(); ++pi)
		{
			Pool& p = S.pools[pi];
			if (naT(p.takenT))
			{
				int d = -p.dir;
				bool taken = d == 1 ? L < p.p : H > p.p;
				if (taken)
				{
					p.takenT = time;
					bool touched = d == 1 ? H >= p.p : L <= p.p;
					if (touched) S.X.raw += 1;
					if (!touched)
						S.X.blocked = "GAP THROUGH";
					else if (time - p.t0 < in.age * MIN_MS)
						S.X.blocked = "YOUNG LEVEL";
					else if (in.needZone && p.kind == K_INT && !p.zone)
						S.X.blocked = "NO ZONE";
					else if (liveCount >= in.maxSetups)
					{
						S.X.capped += 1;
						S.X.blocked = "SWEEP CAP";
					}
					else
					{
						Setup s;
						s.dir = d; s.lvl = p.p; s.lvlT = p.t; s.kind = p.kind;
						s.armT = time; s.armBar = i;
						s.ext = d == 1 ? L : H; s.extT = time;
						s.peak = d == 1 ? H : L;
						s.farV = p.farV; s.farT = p.farT;
						SetRun(S, s);
						S.setups.push_back(s);
						S.X.armed += 1;
						liveCount += 1;
					}
				}
				else
				{
					double farther = d == 1 ? H : L;
					if ((farther - p.farV) * d > 0) { p.farV = farther; p.farT = time; }
				}
			}
		}

		size_t oldest = 0;
		while (S.setups.size() > 80 && oldest < S.setups.size())
		{
			if (S.setups[oldest].live) oldest += 1;
			else S.setups.erase(S.setups.begin() + oldest);
		}
		for (int k = (int)S.pools.size() - 1; k >= 0; --k)
		{
			const Pool& p = S.pools[k];
			if (!naT(p.takenT) && time - p.takenT > 24 * HR_MS)
				S.pools.erase(S.pools.begin() + k);
		}
		while (S.pools.size() > 60)
		{
			size_t discard = 0;
			for (size_t k = 0; k < S.pools.size(); ++k)
			{
				if (S.pools[k].kind != K_PD && S.pools[k].kind != K_PW) { discard = k; break; }
			}
			S.pools.erase(S.pools.begin() + discard);
		}
	}

	// ---- HideStudy: calculation above keeps running, drawings removed once ----
	const int lineBase = 74100000 + sc.StudyGraphInstanceID * 1000;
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

	// ---- build the drawing pass (Pine: if barstate.islast and showDraw) ----
	Drawer D;
	D.barMs = barMs > 0 ? barMs : 60000;
	D.mintick = sc.TickSize;
	D.merge = in.merge;
	D.labelsOn = in.labels;

	const int64_t lastTime = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[last], TIMEZONE_UTC));
	const double lastClose = sc.Close[last];
	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	const std::string DOT = " \xC2\xB7 ";   // " · "

	if (showDraw)
	{
		const int64_t now = lastTime + barMs;   // Pine time_close of the last bar
		const int64_t cut = in.look == 0 ? lastTime - 24 * HR_MS : in.look == 1 ? lastTime - 168 * HR_MS : in.look == 2 ? lastTime - 744 * HR_MS : 0;
		const bool full = in.full;

		if (in.ctx)
		{
			int k = full ? in.poolShow * 2 : in.poolShow;
			const int sides[2] = { 1, -1 };
			for (int side : sides)
			{
				// Pine nearest(side, k): untaken pools sorted by distance to close
				std::vector<int> cand;
				std::vector<double> ds;
				for (int pi = 0; pi < (int)S.pools.size(); ++pi)
				{
					const Pool& p = S.pools[pi];
					if (p.dir == side && naT(p.takenT))
					{
						cand.push_back(pi);
						ds.push_back(std::fabs(p.p - lastClose));
					}
				}
				std::vector<int> ix(cand.size());
				for (size_t q = 0; q < ix.size(); ++q) ix[q] = (int)q;
				std::stable_sort(ix.begin(), ix.end(), [&](int a, int b) { return ds[a] < ds[b]; });
				int lastK = (std::min)(k, (int)cand.size());
				for (int q = 0; q < lastK; ++q)
				{
					const Pool& p = S.pools[cand[ix[q]]];
					D.Seg((std::max)(p.t, cut), now, p.p, ink, ctxSt, 1);
					std::string name = std::string(KIND_NAME[p.kind]) + (p.dir == 1 ? " H" : " L") + (p.zone ? " \xE2\x97\xA6" : "");
					D.TagAt(now, p.p, name + (in.prices ? " " + price(p.p) : ""), ink);
				}
			}
		}

		if (in.prot && !S.prots.empty())
		{
			int nL = 0, nH = 0;
			for (int k = (int)S.prots.size() - 1; k >= 0; --k)
			{
				const Prot& q = S.prots[k];
				bool room = q.dir == 1 ? nL < 2 : nH < 2;
				bool vis = q.t >= cut && (q.state != 2 || full);
				if (room && vis)
				{
					if (q.dir == 1) nL += 1; else nH += 1;
					std::string sd = q.dir == 1 ? " L" : " H";
					if (q.state == 0)
					{
						D.Arc(q.t, q.p, q.dir, q.lift, ink, now);
						D.TagAt(q.t, q.p - q.dir * q.lift * 1.55, "PROT" + sd + (in.prices ? " " + price(q.p) : ""), ink);
					}
					else if (q.state == 1)
					{
						D.Seg(q.t, now, q.p, grey, 2, 1);
						D.TagAt(now, q.p, "WEAK" + sd + (in.prices ? " " + price(q.p) : ""), grey);
					}
					else
					{
						D.Seg(q.t, q.endT, q.p, grey, 2, 1);
						D.TagAt(q.endT, q.p, "\xC3\x97 PROT" + sd, grey);
					}
				}
			}
		}

		int shownDone = 0;
		for (int k = (int)S.setups.size() - 1; k >= 0; --k)
		{
			const Setup& s = S.setups[k];
			bool want = s.armT >= cut && s.live && (s.state == 1 || in.pending);
			if (!s.live)
			{
				bool past = s.state == 4 || full;
				if (past && s.armT >= cut && shownDone < in.keep)
				{
					want = true;
					shownDone += 1;
				}
			}
			if (!want)
				continue;
			bool dead = s.state == 3;
			COLORREF c = dead ? grey : ink;
			int64_t xEnd = s.state == 0 ? now : s.state == 3 ? s.endT : s.confT;
			std::string lv = std::string(KIND_NAME[s.kind]) + (s.dir == 1 ? " L" : " H");
			if (in.sketch && s.farT < s.armT && (s.farV - s.lvl) * s.dir > 0)
			{
				// Pine color.new(c, 45): drawn at full colour (no line alpha in Sierra)
				D.Seg(s.farT, s.armT, s.farV, c, 2, 1);
				D.TagMid(s.farT, s.armT, s.farV, "A?", c, s.dir != 1);
			}
			D.Seg(s.lvlT, s.armT, s.lvl, c, 0, 1);
			{
				std::string sfx = s.state == 0 ? "?" : s.state == 3 ? " \xC3\x97" : (s.kind == K_INT || s.kind == K_EXT) ? "/FBOS" : "";
				D.TagMid(s.lvlT, s.armT, s.lvl, "M" + DOT + "IDM" + sfx + (full ? " " + lv : "") + (in.prices ? " " + price(s.lvl) : ""), c, s.dir == 1);
			}
			if (!naD(s.run))
			{
				D.Seg(s.runT, xEnd, s.run, c, s.state == 0 ? 1 : 0, 1);
				std::string cap = s.state == 0 ? "RBOS?" : s.state == 3 ? "RBOS \xC3\x97" : "D" + DOT + "RBOS";
				D.TagMid(s.runT, xEnd, s.run, cap + (full ? " " + TfName(in.structTf) : "") + (in.prices ? " " + price(s.run) : ""), c, s.dir != 1);
			}
			if (naT(s.poiT) && s.state == 4)
				D.TagAt(s.confT, s.ext, "\xC3\x97 " + s.why, grey);
			if (!naT(s.poiT))
			{
				int64_t pEnd = s.state == 1 ? now : s.endT;
				double mid = (s.poiTop + s.poiBot) / 2;
				if (in.zonesOn)
				{
					if (s.state == 1)
						D.ZoneBox(s.poiT, pEnd, s.poiTop, s.poiBot, s.dir == 1 ? bullFill : bearFill, s.dir == 1 ? bullTransp : bearTransp);
					else
						D.ZoneBox(s.poiT, pEnd, s.poiTop, s.poiBot, grey, 92);
					D.Seg(s.poiT, pEnd, mid, grey, 1, 1);
					std::string poiCaption = "POI " + TfName(s.poiTf) + " " + (s.state == 1 ? std::string("50%") : s.tapped ? std::string("50% tapped") : "\xC3\x97 " + s.why);
					D.TagAt(pEnd, mid, poiCaption + (in.prices ? " " + price(mid) : ""), c, s.state == 1 ? ST_LEFT : ST_RIGHT);
				}
				if (in.zonesOn && !naD(s.closeLvl))
				{
					D.Seg(s.poiT, pEnd, s.closeLvl, c, 2, 1);
					if (s.state == 1)
						D.TagAt(now, s.closeLvl, "MSNR " + TfName(s.closeTf) + (in.prices ? " " + price(s.closeLvl) : ""), c);
				}
				if (in.rangeOn && !naD(s.farV))
				{
					int64_t rangeEnd = naT(s.rangeEndT) ? pEnd : (std::min)(s.rangeEndT, pEnd);
					if (rangeEnd > s.confT)
					{
						D.Seg(s.confT, rangeEnd, s.farV, ink, 2, 1);
						D.TagAt(rangeEnd, s.farV, std::string("RANGE") + (s.dir == 1 ? " H" : " L") + (in.prices ? " " + price(s.farV) : ""), ink);
					}
				}
				if (full && !naD(s.oteLo) && !naD(s.oteHi))
				{
					const double ratios[3] = { 0.62, 0.705, 0.79 };
					const char* ratioText[3] = { "0.62", "0.705", "0.79" };
					for (int r = 0; r < 3; ++r)
					{
						double y = s.oteHi + (s.oteLo - s.oteHi) * ratios[r];
						int64_t fibEnd = (std::min)(pEnd, s.confT + 20 * barMs);
						D.Seg(s.confT, fibEnd, y, grey, 2, 1);
						D.TagAt(fibEnd, y, ratioText[r], grey);
					}
				}
			}
		}
	}

	// ---- emit drawings (keep the newest ones when a Pine limit is exceeded) ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

	const int lineFirst = (std::max)(0, (int)D.lines.size() - MAX_LINES);
	int usedLines = 0;
	for (int k = lineFirst; k < (int)D.lines.size(); ++k)
	{
		const DLine& l = D.lines[k];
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

	const int boxFirst = (std::max)(0, (int)D.boxes.size() - MAX_BOXES);
	int usedBoxes = 0;
	for (int k = boxFirst; k < (int)D.boxes.size(); ++k)
	{
		const DBox& b = D.boxes[k];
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
		// Pine border default is 100% transparent: then the border takes the fill colour.
		t.Color = borderTransp >= 100 ? b.fill : boxBorder;
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = borderTransp >= 100 ? 0 : 1;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	}

	const int tagFirst = (std::max)(0, (int)D.tags.size() - MAX_LABELS);
	int usedLabels = 0;
	for (int k = tagFirst; k < (int)D.tags.size(); ++k)
	{
		const Tag& g = D.tags[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(g.anchor);
		t.BeginValue = g.level;
		t.Text = g.caption.c_str();
		t.Color = g.ink;
		t.FontSize = fontSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		// Pine label_left: text to the right of the point; label_right: to the left;
		// label_up: text below the point; label_down: text above the point.
		t.TextAlignment = g.style == ST_LEFT ? (DT_LEFT | DT_VCENTER) : g.style == ST_RIGHT ? (DT_RIGHT | DT_VCENTER) : g.style == ST_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (panelOn)
	{
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 12) key += ' ';
			return key + v + "\n";
		};
		auto stageText = [&](int d) -> std::string {
			std::string out = "-";
			for (const Setup& s : S.setups)
			{
				if (s.dir == d && s.live)
				{
					if (s.state == 0)
						out = "IDM " + std::string(KIND_NAME[s.kind]) + " " + price(s.lvl) + DOT + (naD(s.run) ? std::string("no swing to break yet") : TfName(in.structTf) + " close " + (d == 1 ? "above " : "below ") + price(s.run));
					else
						out = "RBOS" + DOT + "POI " + TfName(s.poiTf) + " 50% " + price((s.poiTop + s.poiBot) / 2);
				}
			}
			return out;
		};
		std::string txt = row("LIT AMD", showDraw ? "Concepts" : "Use a standard 1m chart");
		if (showDraw)
		{
			std::string htf = S.X.bias == 1 ? " up" : S.X.bias == -1 ? " down" : " unset";
			txt += row("Structure", TfName(in.liqTf) + htf + DOT + TfName(in.structTf) + " RBOS");
			txt += row("Low side", stageText(1));
			txt += row("High side", stageText(-1));
			txt += row("Raw \xE2\x86\x92 RBOS", std::to_string(S.X.raw) + " \xE2\x86\x92 " + std::to_string(S.X.armed) + " \xE2\x86\x92 " + std::to_string(S.X.broken));
			if (!compact)
				txt += row("Skipped", std::to_string(S.X.capped) + " cap" + DOT + (S.X.blocked.empty() ? std::string("-") : S.X.blocked));
			else
				txt += row("Cap", std::to_string(S.X.capped));
		}
		txt += row("Credit", "free" + DOT + "@arleaynt");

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
		t.FontSize = 8;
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
