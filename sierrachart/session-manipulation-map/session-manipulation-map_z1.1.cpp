#include "sierrachart.h"
SCDLLName("Session Manipulation Map+ z1.1")

/*
  Session Manipulation Map+  -  Sierra Chart ACSIL port, version z1.1

  Original: "Session Manipulation Map+" Pine Script v6 indicator by arleay
            (X: @arleaynt).
  Source:   pinescript/session-manipulation-map/session-manipulation-map.pine
            in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.
  Attribution kept from the original: "Session Stat Map+ : replica of 'Session
            Statistical Mapping (Pro+) (Joshuuu)' by toodegrees. The original is
            invite-only (no source). Rebuilt from its description, update log
            and published screenshots."

  Changelog
    z1.0 (2026-11-28)  First port.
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
                       - Read the chart background colour with
                         sc.GetGraphicsSetting; sc.ChartBackgroundColor does
                         not exist.

  How the port maps the Pine script
    - The Pine engine runs on every bar and every realtime tick. Closed bars
      are processed once into a persistent state; the forming bar is processed
      on a copy of that state on each update (Pine rolls `var` state back per
      tick), and drawings come from that copy.
    - Each session's drawings (Pine Draw: level lines, level labels, other
      lines, other labels) are records kept per session, with the live x2 /
      colour / style changes applied to them; they are re-emitted every update.
    - Session times are evaluated in the chosen time zone; session start is
      the bar's UTC time minus its time of day past the session start.

  Differences from the Pine version
    - Sessions are pairs of hhmm inputs (Pine input.session). Time zone is a
      list (New York, Chicago, UTC) instead of free text.
    - Session start time (Pine timestamp(tz, ...)) assumes the same UTC offset
      at the session start and at the bar; on a daylight-saving change between
      the two (a few hours twice a year) the start can be off by one hour.
    - ta.pivothigh / ta.pivotlow: assumption that the centre bar must be
      strictly higher (lower) than every other bar in the window; TradingView's
      tie handling is not documented.
    - Dark / light theme (Pine chart.bg_color) is read from the Sierra chart
      background colour.
    - Drawing limits (500 lines, 500 labels) keep the newest objects that are
      still alive; Pine deletes the oldest at creation time for good.
    - The lookback table is one fixed-position monospace text drawing without
      cell borders or background.
    - alert() calls are Sierra alerts (sc.SetAlert), fired at most once per bar
      and message, only on live updates (never while history is recalculated).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <climits>
#include <algorithm>
#include <limits>

namespace smm_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }
inline bool naT(int64_t t) { return t == NA_T; }
// Pine math.min / math.max return na when an argument is na
inline double NaMin(double a, double b) { return (naD(a) || naD(b)) ? NA_D : (a < b ? a : b); }
inline double NaMax(double a, double b) { return (naD(a) || naD(b)) ? NA_D : (a > b ? a : b); }

inline int64_t UtcMs(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime FromUtcMs(int64_t ms)
{
	return SCDateTime(25569.0 + (double)ms / 86400000.0);
}
inline bool InSess(int m, int s, int e)
{
	if (s == e) return true;
	return s < e ? (m >= s && m < e) : (m >= s || m < e);
}
inline int HhmmToMin(int v)
{
	int h = (std::min)(23, (std::max)(0, v / 100));
	int m = (std::min)(59, (std::max)(0, v % 100));
	return h * 60 + m;
}

enum { ST_SOLID = 0, ST_DASH = 1, ST_DOT = 2 };
enum { AL_LEFT = 0, AL_RIGHT, AL_UP, AL_CENTER };

struct DLine { int64_t x1, x2; double y1, y2; COLORREF c; int style; int width; bool alive; int64_t seq; };
struct DLabel { int64_t x; double y; std::string s; COLORREF c; int align; int64_t seq; };
struct Draw { std::vector<DLine> hl; std::vector<DLabel> hb; std::vector<DLine> other; std::vector<DLabel> ob; };

struct Sess
{
	std::string name;
	int sm = 0, em = 0;
	bool on = false;
	bool inPrev = false, active = false;
	double o = NA_D, h = NA_D, l = NA_D, c = NA_D;
	int64_t st = NA_T, et = NA_T, hT = NA_T, lT = NA_T;
	double pH = NA_D, pL = NA_D;
	std::deque<double> upM, dnM, upD, dnD, mT, dT;
	std::deque<Draw> draws;
	double lUM = NA_D, lDM = NA_D, lUD = NA_D, lDD = NA_D;
	int64_t tM = NA_T, tD = NA_T;
	bool aUM = false, aDM = false, aUD = false, aDD = false, aTM = false, aTD = false;
	std::vector<int> lqL;          // index into draws.back().other
	std::vector<double> lqP;
	std::vector<bool> lqUp, lqHit;
};

struct State
{
	int lastDone = -1;
	bool built = false;
	std::vector<Sess> S;
	std::deque<double> phP, plP;
	std::deque<int64_t> phT, plT;
	std::deque<double> hh, ll;
	std::deque<int64_t> tt;
	int prevDom = INT_MIN;
	double dH = NA_D, dL = NA_D, pdH = NA_D, pdL = NA_D;
	int64_t pdT = NA_T, dSt = NA_T;
	int64_t seq = 0;
	void Reset() { *this = State(); }
};

struct Inputs
{
	bool sOn[4]; int sS[4], sE[4], sRaw[4][2];
	bool sbOn, mcOn;
	TimeZonesEnum tz;
	bool oOn, mOn, dOn, tOn;
	COLORREF cO, cM, cD, cT, cL, rdCol;
	int oSty, mSty, dSty, tSty, oW, mW, dW, tW;
	int histN; bool lRgt, extend, delOld, abbr;
	int calcLb; bool median; bool percent;
	bool lqOn, lqPiv; int lqLen; bool lqPD, lqPS, lqRoo; int lqMax;
	bool alLvl, alTime, alRaid;
	bool intraday;
};

struct Ctx
{
	SCStudyInterfaceRef sc;
	std::vector<std::string>* alerts;
};

static double Stat(const std::deque<double>& a, bool median)
{
	if (a.empty()) return NA_D;
	if (!median)
	{
		double s = 0;
		for (double x : a) s += x;
		return s / a.size();
	}
	std::vector<double> v(a.begin(), a.end());
	std::sort(v.begin(), v.end());
	const size_t n = v.size();
	return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}
inline double Apply(const Inputs& in, double o, double v) { return naD(v) ? NA_D : in.percent ? o * (1 + v / 100.0) : o + v; }
inline double Meas(const Inputs& in, double o, double x) { return in.percent ? (x - o) / o * 100.0 : x - o; }
inline void Push(const Inputs& in, std::deque<double>& a, double v) { a.push_back(v); if ((int)a.size() > in.calcLb) a.pop_front(); }

static std::string HHmm(SCStudyInterfaceRef sc, int64_t t, TimeZonesEnum tz)
{
	SCDateTime chartDT = sc.ConvertDateTimeToChartTimeZone(FromUtcMs(t), TIMEZONE_UTC);
	SCDateTime z = sc.ConvertDateTimeFromChartTimeZone(chartDT, tz);
	char b[16];
	snprintf(b, sizeof(b), "%02d:%02d", z.GetHour(), z.GetMinute());
	return b;
}

static void Level(State& G, Draw& d, const Inputs& in, double y, int64_t x1, int64_t x2, COLORREF c, int sty, int w, const std::string& txt)
{
	d.hl.push_back(DLine{ x1, x2, y, y, c, sty, w, true, G.seq++ });
	d.hb.push_back(DLabel{ in.lRgt ? x2 : x1, y, txt, c, in.lRgt ? AL_LEFT : AL_RIGHT, G.seq++ });
}

static void AddLiq(State& G, Sess& s, Draw& d, const Inputs& in, double p, int64_t t0, bool up, int64_t time)
{
	const double lo = up ? NaMin(s.lUM, s.lUD) : NaMin(s.lDM, s.lDD);
	const double hi = up ? NaMax(s.lUM, s.lUD) : NaMax(s.lDM, s.lDD);
	const bool side = up ? p > s.o : p < s.o;
	const bool ok = !naD(p) && !naT(t0) && side && (!in.lqRoo || (p >= lo && p <= hi));
	if (ok && std::find(s.lqP.begin(), s.lqP.end(), p) == s.lqP.end())
	{
		d.other.push_back(DLine{ t0, in.extend ? s.et : time, p, p, in.cL, ST_DASH, 1, true, G.seq++ });
		s.lqL.push_back((int)d.other.size() - 1);
		s.lqP.push_back(p); s.lqUp.push_back(up); s.lqHit.push_back(false);
	}
}

static void DrawSess(Ctx& X, State& G, Sess& s, const Inputs& in, int64_t time)
{
	Draw d;
	const int64_t x2 = in.extend ? s.et : time;
	if (in.oOn)
	{
		Level(G, d, in, s.o, s.st, x2, in.cO, in.oSty, in.oW, in.abbr ? "O" : "Open");
		d.hb.back().c = in.cT;   // quirk kept: the open label takes the Time colour
	}
	const std::string MINUS = "\xE2\x88\x92";
	if (in.mOn)
	{
		Level(G, d, in, s.lUM, s.st, x2, in.cM, in.mSty, in.mW, in.abbr ? MINUS + " M" : MINUS + " Manipulation");
		Level(G, d, in, s.lDM, s.st, x2, in.cM, in.mSty, in.mW, in.abbr ? "+ M" : "+ Manipulation");
	}
	if (in.dOn)
	{
		Level(G, d, in, s.lUD, s.st, x2, in.cD, in.dSty, in.dW, in.abbr ? MINUS + " D" : MINUS + " Distribution");
		Level(G, d, in, s.lDD, s.st, x2, in.cD, in.dSty, in.dW, in.abbr ? "+ D" : "+ Distribution");
	}
	if (in.tOn)
	{
		const double bot = in.dOn ? s.lDD : s.lDM;
		if (!naT(s.tM))
		{
			d.other.push_back(DLine{ s.tM, s.tM, s.lUM, s.lDM, in.cT, in.tSty, in.tW, true, G.seq++ });
			d.ob.push_back(DLabel{ s.tM, bot, HHmm(X.sc, s.tM, in.tz), in.cT, AL_UP, G.seq++ });
		}
		if (!naT(s.tD))
		{
			d.other.push_back(DLine{ s.tD, s.tD, s.lUD, s.lDD, in.cT, in.tSty, in.tW, true, G.seq++ });
			d.ob.push_back(DLabel{ s.tD, bot, HHmm(X.sc, s.tD, in.tz), in.cT, AL_UP, G.seq++ });
		}
	}
	s.lqL.clear(); s.lqP.clear(); s.lqUp.clear(); s.lqHit.clear();
	if (in.lqOn)
	{
		if (in.lqPiv)
		{
			for (int k = (int)G.phP.size() - 1; k >= 0; --k)
				AddLiq(G, s, d, in, G.phP[k], G.phT[k], true, time);
			for (int k = (int)G.plP.size() - 1; k >= 0; --k)
				AddLiq(G, s, d, in, G.plP[k], G.plT[k], false, time);
		}
		if (in.lqPD)
		{
			AddLiq(G, s, d, in, G.pdH, G.pdT, true, time);
			AddLiq(G, s, d, in, G.pdL, G.pdT, false, time);
		}
		if (in.lqPS)
		{
			const int64_t t0 = naT(s.st) ? NA_T : s.st - 86400000;
			AddLiq(G, s, d, in, s.pH, t0, true, time);
			AddLiq(G, s, d, in, s.pL, t0, false, time);
		}
		const bool sides[2] = { true, false };
		for (bool side : sides)
		{
			int n = 0;
			for (bool u : s.lqUp) if (u == side) ++n;
			while (n > in.lqMax)
			{
				int farV = -1;
				double fd = -1.0;
				for (int k = 0; k < (int)s.lqP.size(); ++k)
				{
					if (s.lqUp[k] == side && std::fabs(s.lqP[k] - s.o) > fd)
					{
						fd = std::fabs(s.lqP[k] - s.o);
						farV = k;
					}
				}
				d.other[s.lqL[farV]].alive = false;
				s.lqL.erase(s.lqL.begin() + farV); s.lqP.erase(s.lqP.begin() + farV);
				s.lqUp.erase(s.lqUp.begin() + farV); s.lqHit.erase(s.lqHit.begin() + farV);
				--n;
			}
		}
	}
	if (in.delOld && !s.draws.empty())
	{
		Draw& p = s.draws.back();
		p.hb.clear();
		p.ob.clear();
	}
	s.draws.push_back(d);
	while ((int)s.draws.size() > in.histN + 1)
		s.draws.pop_front();
}

static void Final(const Inputs& in, Sess& s)
{
	if (!s.active) return;
	const bool bull = s.c >= s.o;
	const double up = Meas(in, s.o, s.h);
	const double dn = -Meas(in, s.o, s.l);
	const double hm = (s.hT - s.st) / 60000.0;
	const double lm = (s.lT - s.st) / 60000.0;
	if (bull) { Push(in, s.dnM, dn); Push(in, s.upD, up); Push(in, s.mT, lm); Push(in, s.dT, hm); }
	else { Push(in, s.upM, up); Push(in, s.dnD, dn); Push(in, s.mT, hm); Push(in, s.dT, lm); }
	s.pH = s.h; s.pL = s.l;
	s.active = false;
}

static void Build(State& G, const Inputs& in)
{
	auto mk = [&](int sm, int em, int rawS, int rawE, bool on) {
		Sess s;
		char b[16];
		snprintf(b, sizeof(b), "%04d-%04d", rawS, rawE);
		s.name = b; s.sm = sm; s.em = em; s.on = on;
		G.S.push_back(s);
	};
	for (int q = 0; q < 4; ++q)
		mk(in.sS[q], in.sE[q], in.sRaw[q][0], in.sRaw[q][1], in.sOn[q]);
	const int sb[3][2] = { { 300, 400 }, { 1000, 1100 }, { 1400, 1500 } };
	for (auto& x : sb) mk(HhmmToMin(x[0]), HhmmToMin(x[1]), x[0], x[1], in.sbOn);
	const int mc[8][2] = { { 233, 300 }, { 403, 430 }, { 850, 910 }, { 950, 1010 }, { 1050, 1110 }, { 1150, 1210 }, { 1310, 1340 }, { 1515, 1545 } };
	for (auto& x : mc) mk(HhmmToMin(x[0]), HhmmToMin(x[1]), x[0], x[1], in.mcOn);
	G.built = true;
}

static void ProcessBar(Ctx& X, State& G, const Inputs& in, int i)
{
	SCStudyInterfaceRef sc = X.sc;
	if (!G.built) Build(G, in);
	const double H = sc.High[i], L = sc.Low[i], C = sc.Close[i], O = sc.Open[i];
	const SCDateTime dt = sc.BaseDateTimeIn[i];
	const int64_t time = UtcMs(sc.ConvertDateTimeFromChartTimeZone(dt, TIMEZONE_UTC));
	const SCDateTime zt = sc.ConvertDateTimeFromChartTimeZone(dt, in.tz);

	// ---- liquidity sources: pivots ----
	G.hh.push_back(H); G.ll.push_back(L); G.tt.push_back(time);
	const size_t keep = (size_t)(2 * in.lqLen + 1);
	while (G.hh.size() > keep) { G.hh.pop_front(); G.ll.pop_front(); G.tt.pop_front(); }
	double ph = NA_D, pl = NA_D;
	int64_t pvT = NA_T;
	if (G.hh.size() == keep)
	{
		const int m = in.lqLen;
		bool okH = true, okL = true;
		for (int k = 0; k < (int)keep; ++k)
		{
			if (k == m) continue;
			if (!(G.hh[m] > G.hh[k])) okH = false;
			if (!(G.ll[m] < G.ll[k])) okL = false;
		}
		if (okH) ph = G.hh[m];
		if (okL) pl = G.ll[m];
		pvT = G.tt[m];
	}
	if (in.lqOn && in.lqPiv)
	{
		if (!naD(ph)) { G.phP.push_back(ph); G.phT.push_back(pvT); }
		if (!naD(pl)) { G.plP.push_back(pl); G.plT.push_back(pvT); }
		if (G.phP.size() > 60) { G.phP.pop_front(); G.phT.pop_front(); }
		if (G.plP.size() > 60) { G.plP.pop_front(); G.plT.pop_front(); }
		for (int k = (int)G.phP.size() - 1; k >= 0; --k)
			if (H > G.phP[k] && time > G.phT[k]) { G.phP.erase(G.phP.begin() + k); G.phT.erase(G.phT.begin() + k); }
		for (int k = (int)G.plP.size() - 1; k >= 0; --k)
			if (L < G.plP[k] && time > G.plT[k]) { G.plP.erase(G.plP.begin() + k); G.plT.erase(G.plT.begin() + k); }
	}

	// ---- previous day (calendar day in the chosen time zone) ----
	const int dom = zt.GetDay();
	const bool newDay = G.prevDom != INT_MIN && dom != G.prevDom;
	G.prevDom = dom;
	if (newDay)
	{
		G.pdH = G.dH; G.pdL = G.dL; G.pdT = G.dSt;
		G.dH = H; G.dL = L; G.dSt = time;
	}
	else
	{
		G.dH = (std::max)(naD(G.dH) ? H : G.dH, H);
		G.dL = (std::min)(naD(G.dL) ? L : G.dL, L);
	}

	// ---- engine ----
	if (!in.intraday) return;
	const int bm = zt.GetHour() * 60 + zt.GetMinute();
	const int lsec = zt.GetTimeInSeconds();
	const std::string sym = sc.Symbol.GetChars();
	for (Sess& s : G.S)
	{
		if (!s.on) continue;
		const bool inS = InSess(bm, s.sm, s.em);
		int dur = (s.em - s.sm + 1440) % 1440;
		dur = dur == 0 ? 1440 : dur;
		int64_t st = time - (int64_t)(lsec - s.sm * 60) * 1000;
		if (bm < s.sm && (bm - s.sm + 1440) % 1440 < dur)
			st -= 86400000;
		if (inS && (!s.inPrev || st != s.st))
		{
			Final(in, s);
			s.active = true;
			s.o = O; s.h = H; s.l = L; s.c = C;
			s.st = st; s.et = st + (int64_t)dur * 60000;
			s.hT = time; s.lT = time;
			s.aUM = s.aDM = s.aUD = s.aDD = s.aTM = s.aTD = false;
			const double mUM = Stat(s.upM, in.median);
			const double mDM = Stat(s.dnM, in.median);
			const double mUD = Stat(s.upD, in.median);
			const double mDD = Stat(s.dnD, in.median);
			s.lUM = Apply(in, s.o, mUM);
			s.lDM = Apply(in, s.o, naD(mDM) ? NA_D : -mDM);
			s.lUD = Apply(in, s.o, mUD);
			s.lDD = Apply(in, s.o, naD(mDD) ? NA_D : -mDD);
			const double tm = Stat(s.mT, in.median);
			const double td = Stat(s.dT, in.median);
			s.tM = naD(tm) ? NA_T : s.st + (int64_t)std::llround(tm * 60000);
			s.tD = naD(td) ? NA_T : s.st + (int64_t)std::llround(td * 60000);
			if (!s.mT.empty())
				DrawSess(X, G, s, in, time);
		}
		else if (inS && s.active)
		{
			if (H > s.h) { s.h = H; s.hT = time; }
			if (L < s.l) { s.l = L; s.lT = time; }
			s.c = C;
		}
		else if (!inS && s.inPrev)
			Final(in, s);
		s.inPrev = inS;

		// live updates for the running session
		if (inS && !s.draws.empty())
		{
			Draw& d = s.draws.back();
			if (!in.extend)
			{
				for (DLine& x : d.hl) x.x2 = time;
				if (in.lRgt)
					for (DLabel& b : d.hb) b.x = time;
			}
			for (size_t k = 0; k < s.lqL.size(); ++k)
			{
				if (s.lqHit[k]) continue;
				const double p = s.lqP[k];
				const bool hit = s.lqUp[k] ? H >= p : L <= p;
				DLine& ln = d.other[s.lqL[k]];
				if (hit)
				{
					s.lqHit[k] = true;
					ln.x2 = time; ln.c = in.rdCol; ln.style = ST_SOLID;
					d.ob.push_back(DLabel{ time, p, "\xC3\x97", in.rdCol, AL_CENTER, G.seq++ });
					if (in.alRaid && X.alerts)
						X.alerts->push_back(sym + " " + s.name + " liquidity raided at " + sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars());
				}
				else if (!in.extend)
					ln.x2 = time;
			}
			const std::string MINUS = "\xE2\x88\x92";
			if (in.alLvl && s.active)
			{
				if (!s.aUM && !naD(s.lUM) && H >= s.lUM) { s.aUM = true; if (X.alerts) X.alerts->push_back(sym + " " + s.name + " " + MINUS + " M reached"); }
				if (!s.aDM && !naD(s.lDM) && L <= s.lDM) { s.aDM = true; if (X.alerts) X.alerts->push_back(sym + " " + s.name + " + M reached"); }
				if (!s.aUD && !naD(s.lUD) && H >= s.lUD) { s.aUD = true; if (X.alerts) X.alerts->push_back(sym + " " + s.name + " " + MINUS + " D reached"); }
				if (!s.aDD && !naD(s.lDD) && L <= s.lDD) { s.aDD = true; if (X.alerts) X.alerts->push_back(sym + " " + s.name + " + D reached"); }
			}
			if (in.alTime && s.active)
			{
				if (!s.aTM && !naT(s.tM) && time >= s.tM) { s.aTM = true; if (X.alerts) X.alerts->push_back(sym + " " + s.name + " projected manipulation time " + HHmm(sc, s.tM, in.tz)); }
				if (!s.aTD && !naT(s.tD) && time >= s.tD) { s.aTD = true; if (X.alerts) X.alerts->push_back(sym + " " + s.name + " projected distribution time " + HHmm(sc, s.tD, in.tz)); }
			}
		}
	}
}

struct Holder
{
	State S;
	int memoBar = -1;                  // alert de-duplication: once per bar and message
	std::vector<std::string> memo;
};

} // namespace smm_z11

enum InputIndex
{
	IN_S1_ON = 0, IN_S1_START, IN_S1_END, IN_S2_ON, IN_S2_START, IN_S2_END,
	IN_S3_ON, IN_S3_START, IN_S3_END, IN_S4_ON, IN_S4_START, IN_S4_END,
	IN_SB_ON, IN_MC_ON, IN_TZ,
	IN_O_ON, IN_O_COL, IN_O_STY, IN_O_W,
	IN_M_ON, IN_M_COL, IN_M_STY, IN_M_W,
	IN_D_ON, IN_D_COL, IN_D_STY, IN_D_W,
	IN_T_ON, IN_T_COL, IN_T_STY, IN_T_W,
	IN_HIST_N, IN_SHOW_LB, IN_LBL_SIZE, IN_LBL_POS, IN_EXTEND, IN_DEL_OLD, IN_ABBR,
	IN_CALC_LB, IN_METHOD, IN_UNIT,
	IN_TB_SIZE, IN_TB_Y, IN_TB_X,
	IN_LQ_ON, IN_LQ_PIV, IN_LQ_LEN, IN_LQ_PD, IN_LQ_PS, IN_LQ_ROO, IN_LQ_MAX, IN_LQ_COL, IN_RD_COL,
	IN_AL_LVL, IN_AL_TIME, IN_AL_RAID,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_lines_count = 500, max_labels_count = 500
const int MAX_LINES = 500;
const int MAX_LABELS = 500;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_TABLE = SLOT_LABELS + MAX_LABELS;
const int SLOT_TOTAL = SLOT_TABLE + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 35;

SCSFExport scsf_SessionManipulationMapPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace smm_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedTable = sc.GetPersistentInt(4);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "Session Manipulation Map+ z1.1";
		sc.StudyDescription = "Port of Session Manipulation Map+ (Pine v6) by arleay (@arleaynt). Average manipulation / distribution levels and times per session.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		const int defS[4] = { 200, 830, 930, 1330 };
		const int defE[4] = { 500, 1100, 1030, 1600 };
		const int defOn[4] = { 1, 1, 0, 1 };
		for (int q = 0; q < 4; ++q)
		{
			char nm[64];
			snprintf(nm, sizeof(nm), "01 Session %d", q + 1);
			sc.Input[IN_S1_ON + 3 * q].Name = nm;
			sc.Input[IN_S1_ON + 3 * q].SetYesNo(defOn[q]);
			snprintf(nm, sizeof(nm), "01 Session %d start (hhmm)", q + 1);
			sc.Input[IN_S1_START + 3 * q].Name = nm;
			sc.Input[IN_S1_START + 3 * q].SetInt(defS[q]); sc.Input[IN_S1_START + 3 * q].SetIntLimits(0, 2359);
			snprintf(nm, sizeof(nm), "01 Session %d end (hhmm)", q + 1);
			sc.Input[IN_S1_END + 3 * q].Name = nm;
			sc.Input[IN_S1_END + 3 * q].SetInt(defE[q]); sc.Input[IN_S1_END + 3 * q].SetIntLimits(0, 2359);
		}
		sc.Input[IN_SB_ON].Name = "01 Silver Bullet Stat Map (03-04, 10-11, 14-15)";
		sc.Input[IN_SB_ON].SetYesNo(0);
		sc.Input[IN_MC_ON].Name = "01 Macro Stat Map (ICT macros)";
		sc.Input[IN_MC_ON].SetYesNo(0);
		sc.Input[IN_TZ].Name = "01 Time Zone";
		sc.Input[IN_TZ].SetCustomInputStrings("America/New_York;America/Chicago;UTC");
		sc.Input[IN_TZ].SetCustomInputIndex(0);

		const char* nm4[4] = { "Open", "Man.", "Dis.", "Time" };
		const COLORREF col4[4] = { RGB(0xFF, 0x98, 0x00), RGB(0x43, 0x46, 0x51), RGB(0x43, 0x46, 0x51), RGB(0x43, 0x46, 0x51) };
		for (int q = 0; q < 4; ++q)
		{
			char nm[64];
			snprintf(nm, sizeof(nm), "02 %s", nm4[q]);
			sc.Input[IN_O_ON + 4 * q].Name = nm;
			sc.Input[IN_O_ON + 4 * q].SetYesNo(1);
			snprintf(nm, sizeof(nm), "02 %s color", nm4[q]);
			sc.Input[IN_O_COL + 4 * q].Name = nm;
			sc.Input[IN_O_COL + 4 * q].SetColor(col4[q]);
			snprintf(nm, sizeof(nm), "02 %s style", nm4[q]);
			sc.Input[IN_O_STY + 4 * q].Name = nm;
			sc.Input[IN_O_STY + 4 * q].SetCustomInputStrings("Solid;Dotted;Dashed");
			sc.Input[IN_O_STY + 4 * q].SetCustomInputIndex(1);
			snprintf(nm, sizeof(nm), "02 %s width", nm4[q]);
			sc.Input[IN_O_W + 4 * q].Name = nm;
			sc.Input[IN_O_W + 4 * q].SetInt(1); sc.Input[IN_O_W + 4 * q].SetIntLimits(1, 4);
		}
		sc.Input[IN_HIST_N].Name = "02 Historical Sessions";
		sc.Input[IN_HIST_N].SetInt(0); sc.Input[IN_HIST_N].SetIntLimits(0, 50);
		sc.Input[IN_SHOW_LB].Name = "02 Show Available Lookback";
		sc.Input[IN_SHOW_LB].SetYesNo(1);
		sc.Input[IN_LBL_SIZE].Name = "02 Size";
		sc.Input[IN_LBL_SIZE].SetCustomInputStrings("Tiny;Small;Normal");
		sc.Input[IN_LBL_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_LBL_POS].Name = "02 Label Position";
		sc.Input[IN_LBL_POS].SetCustomInputStrings("Right;Left");
		sc.Input[IN_LBL_POS].SetCustomInputIndex(0);
		sc.Input[IN_EXTEND].Name = "02 Extend Lines until Session Close";
		sc.Input[IN_EXTEND].SetYesNo(1);
		sc.Input[IN_DEL_OLD].Name = "02 Delete old Labels";
		sc.Input[IN_DEL_OLD].SetYesNo(1);
		sc.Input[IN_ABBR].Name = "02 Abbreviate Labels";
		sc.Input[IN_ABBR].SetYesNo(1);

		sc.Input[IN_CALC_LB].Name = "03 Calculation Lookback";
		sc.Input[IN_CALC_LB].SetInt(1000); sc.Input[IN_CALC_LB].SetIntLimits(1, 5000);
		sc.Input[IN_METHOD].Name = "03 Method";
		sc.Input[IN_METHOD].SetCustomInputStrings("Mean;Median");
		sc.Input[IN_METHOD].SetCustomInputIndex(0);
		sc.Input[IN_UNIT].Name = "03 Measure";
		sc.Input[IN_UNIT].SetCustomInputStrings("Points;Percent");
		sc.Input[IN_UNIT].SetCustomInputIndex(0);

		sc.Input[IN_TB_SIZE].Name = "04 Table size";
		sc.Input[IN_TB_SIZE].SetCustomInputStrings("Tiny;Small;Normal");
		sc.Input[IN_TB_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_TB_Y].Name = "04 Table vertical position";
		sc.Input[IN_TB_Y].SetCustomInputStrings("Top;Middle;Bottom");
		sc.Input[IN_TB_Y].SetCustomInputIndex(2);
		sc.Input[IN_TB_X].Name = "04 Table horizontal position";
		sc.Input[IN_TB_X].SetCustomInputStrings("Left;Center;Right");
		sc.Input[IN_TB_X].SetCustomInputIndex(1);

		sc.Input[IN_LQ_ON].Name = "05 Show Liquidity";
		sc.Input[IN_LQ_ON].SetYesNo(0);
		sc.Input[IN_LQ_PIV].Name = "05 Swing Highs / Lows";
		sc.Input[IN_LQ_PIV].SetYesNo(1);
		sc.Input[IN_LQ_LEN].Name = "05 Strength";
		sc.Input[IN_LQ_LEN].SetInt(5); sc.Input[IN_LQ_LEN].SetIntLimits(1, 20);
		sc.Input[IN_LQ_PD].Name = "05 Previous Day High / Low";
		sc.Input[IN_LQ_PD].SetYesNo(1);
		sc.Input[IN_LQ_PS].Name = "05 Previous Session High / Low";
		sc.Input[IN_LQ_PS].SetYesNo(1);
		sc.Input[IN_LQ_ROO].Name = "05 Range of Opportunity only (between M and D)";
		sc.Input[IN_LQ_ROO].SetYesNo(1);
		sc.Input[IN_LQ_MAX].Name = "05 Max Pools per Side";
		sc.Input[IN_LQ_MAX].SetInt(3); sc.Input[IN_LQ_MAX].SetIntLimits(1, 10);
		sc.Input[IN_LQ_COL].Name = "05 Pool";
		sc.Input[IN_LQ_COL].SetColor(RGB(0x43, 0x46, 0x51));
		sc.Input[IN_RD_COL].Name = "05 Raid";
		sc.Input[IN_RD_COL].SetColor(RGB(0xF2, 0x36, 0x45));

		sc.Input[IN_AL_LVL].Name = "06 Alert: Level touched (M / D)";
		sc.Input[IN_AL_LVL].SetYesNo(1);
		sc.Input[IN_AL_TIME].Name = "06 Alert: Projected Time reached";
		sc.Input[IN_AL_TIME].SetYesNo(1);
		sc.Input[IN_AL_RAID].Name = "06 Alert: Liquidity raided";
		sc.Input[IN_AL_RAID].SetYesNo(0);
		return;
	}

	if (sc.LastCallToFunction)
	{
		if (r_State != nullptr)
		{
			delete static_cast<Holder*>(r_State);
			r_State = nullptr;
		}
		return;
	}

	// ---- inputs read once ----
	Inputs in;
	for (int q = 0; q < 4; ++q)
	{
		in.sOn[q] = sc.Input[IN_S1_ON + 3 * q].GetYesNo() != 0;
		in.sRaw[q][0] = sc.Input[IN_S1_START + 3 * q].GetInt();
		in.sRaw[q][1] = sc.Input[IN_S1_END + 3 * q].GetInt();
		in.sS[q] = HhmmToMin(in.sRaw[q][0]);
		in.sE[q] = HhmmToMin(in.sRaw[q][1]);
	}
	in.sbOn = sc.Input[IN_SB_ON].GetYesNo() != 0;
	in.mcOn = sc.Input[IN_MC_ON].GetYesNo() != 0;
	const int tzIdx = (int)sc.Input[IN_TZ].GetIndex();
	in.tz = tzIdx == 1 ? TIMEZONE_CHICAGO : tzIdx == 2 ? TIMEZONE_UTC : TIMEZONE_NEW_YORK;

	// Pine isDark / fc(): default grey becomes #B2B5BE on a dark background
	const COLORREF bg = [&]() { uint32_t c = 0, w = 0; SubgraphLineStyles ls = LINESTYLE_SOLID; sc.GetGraphicsSetting(sc.ChartNumber, n_ACSIL::GRAPHICS_SETTING_CHART_BACKGROUND, c, w, ls); return (COLORREF)c; }();
	const bool isDark = (GetRValue(bg) + GetGValue(bg) + GetBValue(bg)) / 3 < 128;
	const COLORREF DEF_GREY = RGB(0x43, 0x46, 0x51);
	auto fc = [&](COLORREF c) -> COLORREF { return isDark && c == DEF_GREY ? RGB(0xB2, 0xB5, 0xBE) : c; };
	auto sty = [](int idx) -> int { return idx == 0 ? ST_SOLID : idx == 2 ? ST_DASH : ST_DOT; };
	in.oOn = sc.Input[IN_O_ON].GetYesNo() != 0;
	in.cO = sc.Input[IN_O_COL].GetColor();
	in.oSty = sty((int)sc.Input[IN_O_STY].GetIndex());
	in.oW = sc.Input[IN_O_W].GetInt();
	in.mOn = sc.Input[IN_M_ON].GetYesNo() != 0;
	in.cM = fc(sc.Input[IN_M_COL].GetColor());
	in.mSty = sty((int)sc.Input[IN_M_STY].GetIndex());
	in.mW = sc.Input[IN_M_W].GetInt();
	in.dOn = sc.Input[IN_D_ON].GetYesNo() != 0;
	in.cD = fc(sc.Input[IN_D_COL].GetColor());
	in.dSty = sty((int)sc.Input[IN_D_STY].GetIndex());
	in.dW = sc.Input[IN_D_W].GetInt();
	in.tOn = sc.Input[IN_T_ON].GetYesNo() != 0;
	in.cT = fc(sc.Input[IN_T_COL].GetColor());
	in.tSty = sty((int)sc.Input[IN_T_STY].GetIndex());
	in.tW = sc.Input[IN_T_W].GetInt();
	in.histN = sc.Input[IN_HIST_N].GetInt();
	const bool showLb = sc.Input[IN_SHOW_LB].GetYesNo() != 0;
	static const int SIZES[] = { 7, 9, 11 };
	const int lSz = SIZES[(std::min)(2, (std::max)(0, (int)sc.Input[IN_LBL_SIZE].GetIndex()))];
	in.lRgt = (int)sc.Input[IN_LBL_POS].GetIndex() == 0;
	in.extend = sc.Input[IN_EXTEND].GetYesNo() != 0;
	in.delOld = sc.Input[IN_DEL_OLD].GetYesNo() != 0;
	in.abbr = sc.Input[IN_ABBR].GetYesNo() != 0;
	in.calcLb = sc.Input[IN_CALC_LB].GetInt();
	in.median = (int)sc.Input[IN_METHOD].GetIndex() == 1;
	in.percent = (int)sc.Input[IN_UNIT].GetIndex() == 1;
	const int tbSize = SIZES[(std::min)(2, (std::max)(0, (int)sc.Input[IN_TB_SIZE].GetIndex()))];
	const int tbY = (int)sc.Input[IN_TB_Y].GetIndex();
	const int tbX = (int)sc.Input[IN_TB_X].GetIndex();
	in.lqOn = sc.Input[IN_LQ_ON].GetYesNo() != 0;
	in.lqPiv = sc.Input[IN_LQ_PIV].GetYesNo() != 0;
	in.lqLen = sc.Input[IN_LQ_LEN].GetInt();
	in.lqPD = sc.Input[IN_LQ_PD].GetYesNo() != 0;
	in.lqPS = sc.Input[IN_LQ_PS].GetYesNo() != 0;
	in.lqRoo = sc.Input[IN_LQ_ROO].GetYesNo() != 0;
	in.lqMax = sc.Input[IN_LQ_MAX].GetInt();
	in.cL = fc(sc.Input[IN_LQ_COL].GetColor());
	in.rdCol = sc.Input[IN_RD_COL].GetColor();
	in.alLvl = sc.Input[IN_AL_LVL].GetYesNo() != 0;
	in.alTime = sc.Input[IN_AL_TIME].GetYesNo() != 0;
	in.alRaid = sc.Input[IN_AL_RAID].GetYesNo() != 0;
	in.intraday = sc.SecondsPerBar > 0 && sc.SecondsPerBar < 86400;

	if (r_State == nullptr)
		r_State = new Holder();
	Holder& Hd = *static_cast<Holder*>(r_State);
	State& S = Hd.S;
	if (sc.UpdateStartIndex == 0)
	{
		S.Reset();
		Hd.memoBar = -1;
		Hd.memo.clear();
	}

	const bool liveUpdate = !sc.IsFullRecalculation;
	auto fire = [&](int i, const std::vector<std::string>& msgs) {
		if (!liveUpdate) return;
		if (i != Hd.memoBar) { Hd.memoBar = i; Hd.memo.clear(); }
		for (const std::string& m : msgs)
		{
			if (std::find(Hd.memo.begin(), Hd.memo.end(), m) != Hd.memo.end()) continue;
			Hd.memo.push_back(m);
			sc.SetAlert(1, i, SCString(m.c_str()));
		}
	};

	// ---- closed bars: processed once ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		std::vector<std::string> msgs;
		Ctx X{ sc, &msgs };
		ProcessBar(X, S, in, i);
		fire(i, msgs);
	}

	const int last = sc.ArraySize - 1;

	// ---- forming bar on a copy (alerts may fire intrabar, once per bar) ----
	State T = S;
	if (last >= 0 && last > S.lastDone)
	{
		std::vector<std::string> msgs;
		Ctx X{ sc, &msgs };
		ProcessBar(X, T, in, last);
		fire(last, msgs);
	}

	// ---- HideStudy ----
	const int lineBase = 75000000 + SITE_INDEX * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
		{
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		}
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedLabels = r_UsedTable = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;
	if (last < 0)
		return;

	// ---- collect alive drawings, keep the newest (Pine limits) ----
	std::vector<const DLine*> lines;
	std::vector<const DLabel*> labels;
	for (const Sess& s : T.S)
	{
		for (const Draw& d : s.draws)
		{
			for (const DLine& l : d.hl) if (l.alive) lines.push_back(&l);
			for (const DLine& l : d.other) if (l.alive) lines.push_back(&l);
			for (const DLabel& b : d.hb) labels.push_back(&b);
			for (const DLabel& b : d.ob) labels.push_back(&b);
		}
	}
	std::sort(lines.begin(), lines.end(), [](const DLine* a, const DLine* b) { return a->seq < b->seq; });
	std::sort(labels.begin(), labels.end(), [](const DLabel* a, const DLabel* b) { return a->seq < b->seq; });

	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(FromUtcMs(ms), TIMEZONE_UTC); };

	int usedLines = 0;
	for (int k = (std::max)(0, (int)lines.size() - MAX_LINES); k < (int)lines.size(); ++k)
	{
		const DLine& l = *lines[k];
		if (naD(l.y1) || naD(l.y2) || naT(l.x1) || naT(l.x2))
			continue;   // Pine draws nothing for an na coordinate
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
		t.LineWidth = l.width;
		t.LineStyle = (SubgraphLineStyles)(l.style == ST_SOLID ? LINESTYLE_SOLID : l.style == ST_DASH ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
		++usedLines;
	}

	int usedLabels = 0;
	for (int k = (std::max)(0, (int)labels.size() - MAX_LABELS); k < (int)labels.size(); ++k)
	{
		const DLabel& g = *labels[k];
		if (naD(g.y) || naT(g.x))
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
		t.Text = g.s.c_str();
		t.Color = g.c;
		t.FontSize = lSz;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = g.align == AL_LEFT ? (DT_LEFT | DT_VCENTER) : g.align == AL_RIGHT ? (DT_RIGHT | DT_VCENTER) : g.align == AL_UP ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_VCENTER);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- lookback table ----
	int usedTable = 0;
	if (showLb && in.intraday)
	{
		std::string txt;
		int r = 0;
		for (const Sess& s : T.S)
		{
			if (s.on && r < 20)
			{
				txt += s.name + "  " + std::to_string(s.mT.size()) + "\n";
				++r;
			}
		}
		if (!txt.empty())
		{
			s_UseTool t;
			t.Clear();
			t.ChartNumber = sc.ChartNumber;
			t.DrawingType = DRAWING_TEXT;
			t.LineNumber = lineBase + SLOT_TABLE;
			t.AddMethod = UTAM_ADD_OR_ADJUST;
			t.AddAsUserDrawnDrawing = 0;
			t.Region = sc.GraphRegion;
			t.UseRelativeVerticalValues = 1;
			t.BeginDateTime = tbX == 0 ? 2.0 : tbX == 2 ? 98.0 : 50.0;
			t.BeginValue = tbY == 0 ? 98.0 : tbY == 1 ? 50.0 : 2.0;
			t.TextAlignment = (tbX == 0 ? DT_LEFT : tbX == 2 ? DT_RIGHT : DT_CENTER) | (tbY == 0 ? DT_TOP : tbY == 1 ? DT_VCENTER : DT_BOTTOM);
			t.Text = txt.c_str();
			t.Color = isDark ? RGB(0xB2, 0xB5, 0xBE) : RGB(0x43, 0x46, 0x51);
			t.FontSize = tbSize;
			t.FontFace = "Consolas";
			t.TransparentLabelBackground = 1;
			sc.UseTool(t);
			usedTable = 1;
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
	sweep(SLOT_TABLE, usedTable, r_UsedTable, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedTable = usedTable;
}
