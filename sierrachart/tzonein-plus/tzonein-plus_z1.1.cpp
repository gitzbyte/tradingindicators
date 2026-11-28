#include "sierrachart.h"
SCDLLName("TZoneIN+ z1.1")

/*
  TZoneIN+  -  Sierra Chart ACSIL port, version z1.1

  Original: "TZoneIN+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/tzonein-plus/tzonein-plus.pine in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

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

  How the port maps the Pine script
    - The `barstate.isconfirmed` block (zone updates, cleanup, volume profile
      every 10th bar) runs once per closed bar on a persistent state.
    - Frozen and held zone copies are stored as records when Pine creates their
      boxes; the `barstate.islast` pass (live zones, tags, panel) is rebuilt on
      every update from the last bar's price, like Pine.
    - Each zone is four stacked transparent rectangles, as in Pine f_grad().

  Differences from the Pine version
    - syminfo.root is read from the Sierra symbol: the leading letters, minus a
      trailing futures month code when digits follow (NQZ25 -> NQ, MNQH6 ->
      MNQ). If a symbol is not recognised, choose the instrument by hand.
    - Daily ATR(14)[1] (request.security "D") is built from the chart's own
      bars by trading day; it is na until 15 trading days are loaded.
    - The profile runs when bar_index % 10 == 0. Sierra's bar index counts from
      the first loaded bar, like Pine, but the two platforms load different
      history, so the bars on which the profile refreshes can differ.
    - Zone ordering uses a stable sort (Pine's sort_indices tie order is not
      documented).
    - Tooltips are not available; zone, frozen and held tooltips are dropped.
    - Text cannot be transparent: zone tags (Pine 20% transparent) are drawn
      at full colour.
    - The panel (Pine table) is one fixed-position monospace text drawing; its
      text colour is an input (Pine used the chart foreground colour) and cell
      backgrounds are not drawn.
    - Bar-index coordinates in the future (zone right edges, tags) are turned
      into times by extending the last bar time by the chart bar length.
    - The invisible zero-width watermark characters are not drawn.
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <climits>
#include <algorithm>
#include <limits>

namespace tzn_z11 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

// Fixed Pine settings (constants in the original)
const double iMergeGap = 0.5;
const int iPLook = 300;
const int iPRef = 10;
const int iBins = 60;
const int iVaPct = 70;
const bool iPoc = true, iVa = true, iHvn = true, iLvn = true;
const double iHeight = 9;
const double iVolK = 1.5;
const bool iFade = false;
const bool iPx = false;
const bool iCompact = true;

struct Zone
{
	int tf = 0;
	double c = 0, top = 0, bot = 0;
	bool hi = false;
	int born = 0;
	bool prim = false, strong = false;
	double vr = NA_D;
	int side = 0;
	int taps = 0, breaks = 0, reacts = 0;
	bool inZ = false;
	int cdir = 0;
	double ext = NA_D;
	int extBar = INT_MIN;
	bool clean = false;
	int waitDir = 0;
	int tapBar = INT_MIN;
	std::string kind;
};

// Pine Frozen: geometry of its four boxes and optional tag
struct Frozen { int bar; double top, bot; int x1, x2; double c, h; bool tag; std::string text; };

// daily candles for request.security("D", ta.atr(14)[1], lookahead_on)
struct DailyAtr
{
	int curDay = INT_MIN;
	double dH = 0, dL = 0, dC = 0;
	double prevDC = NA_D, atr = NA_D, trSum = 0; int trCount = 0;
	double dAtr = NA_D;   // ATR of the last completed trading day
	void Step(int day, double H, double L, double C)
	{
		if (day != curDay)
		{
			if (curDay != INT_MIN)
			{
				const double tr = naD(prevDC) ? dH - dL : (std::max)(dH - dL, (std::max)(std::fabs(dH - prevDC), std::fabs(dL - prevDC)));
				prevDC = dC;
				if (naD(atr))
				{
					trSum += tr; trCount += 1;
					if (trCount == 14) atr = trSum / 14.0;
				}
				else
					atr = (atr * 13.0 + tr) / 14.0;
				dAtr = atr;
			}
			curDay = day; dH = H; dL = L; dC = C;
		}
		else
		{
			if (H > dH) dH = H;
			if (L < dL) dL = L;
			dC = C;
		}
	}
};

struct State
{
	int lastDone = -1;
	std::deque<Zone> zs;
	std::deque<Frozen> frz, held;
	DailyAtr daily;
	void Reset() { *this = State(); }
};

struct Inputs
{
	bool prim, sec, hideWeak; double mult;
	int brkN, brkS; bool rmBrk, rmNext, replace; int maxTf;
	bool freeze; double bounce; int maxFrz, frzW;
	bool keep; int maxHeld; bool hTags;
	int inst; double rootK; bool rootKnown;
	bool tags;
	int opac;
	int chartMin;
	int tagSize;
};

inline std::string TfTxt(int m) { return m >= 240 ? std::string("4H") : std::to_string(m) + "m"; }
inline int TfRank(int m) { return m >= 240 ? 4 : m >= 30 ? 3 : m >= 15 ? 2 : m >= 5 ? 1 : 0; }

struct Bar { int i; double H, L, C; };

static bool Freeze(State& S, const Inputs& in, const Zone& z)
{
	bool dup = false;
	for (const Frozen& f : S.frz)
		if (std::abs(f.bar - z.extBar) <= 1 && f.top >= z.bot && f.bot <= z.top)
			dup = true;
	if (!dup && in.maxFrz > 0)
	{
		const int half = in.frzW / 2;
		const int x1 = z.extBar - half;
		const int x2 = z.extBar + in.frzW - half;
		Frozen f{ z.extBar, z.top, z.bot, x1, x2, z.c, (z.top - z.bot) / 2, in.tags, TfTxt(z.tf) + " held" };
		S.frz.push_back(f);
		if ((int)S.frz.size() > in.maxFrz)
			S.frz.pop_front();
	}
	return dup;
}

static void Hold(State& S, const Inputs& in, const Zone& z, int barIndex)
{
	const int x1 = z.tapBar;
	const int x2 = (std::max)(barIndex, x1 + 3);
	Frozen f{ z.extBar, z.top, z.bot, x1, x2, z.c, (z.top - z.bot) / 2, in.hTags, TfTxt(z.tf) + " held \xC2\xB7" + std::to_string(z.taps) };
	S.held.push_back(f);
	if ((int)S.held.size() > in.maxHeld)
		S.held.pop_front();
}

static bool Update(State& S, const Inputs& in, Zone& z, double bnc, const Bar& b)
{
	const bool ov = b.H >= z.bot && b.L <= z.top;
	if (ov && !z.inZ)
	{
		z.taps += 1;
		if (z.cdir == 0)
		{
			z.cdir = z.side == -1 ? -1 : 1;
			z.ext = z.cdir == -1 ? b.H : b.L;
			z.extBar = b.i;
			z.tapBar = b.i;
			z.clean = true;
		}
	}
	z.inZ = ov;
	bool reacted = false;
	if (z.cdir == -1)
	{
		if (b.H > z.ext) { z.ext = b.H; z.extBar = b.i; }
		if (z.ext > z.top) z.clean = false;
		if (z.ext - b.L >= bnc) reacted = true;
	}
	else if (z.cdir == 1)
	{
		if (b.L < z.ext) { z.ext = b.L; z.extBar = b.i; }
		if (z.ext < z.bot) z.clean = false;
		if (b.H - z.ext >= bnc) reacted = true;
	}
	if (reacted)
	{
		z.reacts += 1;
		if (z.clean && in.keep) Hold(S, in, z, b.i);
		else if (z.clean && in.freeze) Freeze(S, in, z);
		z.waitDir = z.cdir;
		z.cdir = 0;
	}
	bool brk = false;
	if (z.side == -1 && b.C > z.top) { z.side = 1; brk = true; }
	else if (z.side == 1 && b.C < z.bot) { z.side = -1; brk = true; }
	bool rm = false;
	if (brk)
	{
		z.breaks += 1;
		z.cdir = 0;
		rm = z.breaks >= (z.strong ? in.brkS : in.brkN) || (in.rmBrk && z.reacts > 0);
	}
	return rm;
}

static bool Node(State& S, const Inputs& in, const char* kind, double px, bool prim, bool strong, double vr, double kk, const Bar& b)
{
	bool ok = (prim ? in.prim : in.sec) && !naD(px);
	if (ok)
	{
		const double h = iHeight * kk * in.mult / 2;
		for (const Zone& z : S.zs)
			if (z.kind == kind && std::fabs(z.c - px) <= h)
				ok = false;
		if (ok)
		{
			const int sd = b.C > px + h ? 1 : b.C < px - h ? -1 : b.C >= px ? 1 : -1;
			if (in.replace && !S.zs.empty())
			{
				for (int j = (int)S.zs.size() - 1; j >= 0; --j)
				{
					const Zone& o = S.zs[j];
					if (o.tf == in.chartMin && o.top >= px - h && o.bot <= px + h)
						S.zs.erase(S.zs.begin() + j);
				}
			}
			Zone nd;
			nd.tf = in.chartMin; nd.c = px; nd.top = px + h; nd.bot = px - h;
			nd.hi = px > b.C; nd.born = b.i; nd.prim = prim; nd.strong = strong; nd.vr = vr; nd.side = sd;
			nd.kind = kind;
			S.zs.push_back(nd);
			int cnt = 0, oi = -1;
			for (int j = 0; j < (int)S.zs.size(); ++j)
			{
				if (S.zs[j].tf == in.chartMin)
				{
					cnt += 1;
					if (oi == -1) oi = j;
				}
			}
			if (cnt > in.maxTf && oi >= 0)
				S.zs.erase(S.zs.begin() + oi);
		}
	}
	return ok;
}

static void Profile(SCStudyInterfaceRef sc, State& S, const Inputs& in, double kk, const Bar& b)
{
	const int L = (std::min)(iPLook, b.i);
	if (L < 30) return;
	double hiP = b.H, loP = b.L;
	for (int k = 0; k < L; ++k)
	{
		if (sc.High[b.i - k] > hiP) hiP = sc.High[b.i - k];
		if (sc.Low[b.i - k] < loP) loP = sc.Low[b.i - k];
	}
	const double step = (hiP - loP) / iBins;
	if (!(step > 0)) return;
	std::vector<double> v(iBins, 0.0);
	for (int k = 0; k < L; ++k)
	{
		const int b0 = (std::max)(0, (std::min)(iBins - 1, (int)((sc.Low[b.i - k] - loP) / step)));
		const int b1 = (std::max)(0, (std::min)(iBins - 1, (int)((sc.High[b.i - k] - loP) / step)));
		const double part = (double)sc.Volume[b.i - k] / (b1 - b0 + 1);
		for (int q = b0; q <= b1; ++q) v[q] += part;
	}
	std::vector<double> sm(iBins, 0.0);
	for (int q = 0; q < iBins; ++q)
	{
		const double a = v[(std::max)(0, q - 1)];
		const double c = v[(std::min)(iBins - 1, q + 1)];
		sm[q] = (a + 2 * v[q] + c) / 4;
	}
	double tot = 0;
	for (double x : v) tot += x;
	const double mean = tot / iBins;
	if (!(mean > 0)) return;
	int poc = 0;
	for (int q = 1; q < iBins; ++q) if (sm[q] > sm[poc]) poc = q;   // first index of the max
	if (iPoc)
		Node(S, in, "POC", loP + (poc + 0.5) * step, true, true, sm[poc] / mean, kk, b);
	if (iVa)
	{
		int lo = poc, hi = poc;
		double acc = v[poc];
		while (acc < tot * iVaPct / 100 && (lo > 0 || hi < iBins - 1))
		{
			const double up = hi < iBins - 1 ? v[hi + 1] : -1.0;
			const double dn = lo > 0 ? v[lo - 1] : -1.0;
			if (up >= dn) { hi += 1; acc += up; }
			else { lo -= 1; acc += dn; }
		}
		Node(S, in, "VAH", loP + (hi + 1) * step, true, false, NA_D, kk, b);
		Node(S, in, "VAL", loP + lo * step, true, false, NA_D, kk, b);
	}
	const int w = (std::max)(2, iBins / 20);
	if (iHvn || iLvn)
	{
		for (int q = w; q <= iBins - 1 - w; ++q)
		{
			const double x = sm[q];
			double mx = x, mn = x;
			for (int j = q - w; j <= q + w; ++j)
			{
				mx = (std::max)(mx, sm[j]);
				mn = (std::min)(mn, sm[j]);
			}
			if (iHvn && x == mx && q != poc && x >= 1.25 * mean)
				Node(S, in, "HVN", loP + (q + 0.5) * step, false, x >= iVolK * mean * 1.5, x / mean, kk, b);
			if (iLvn && x == mn && x <= 0.5 * mean)
				Node(S, in, "LVN", loP + (q + 0.5) * step, false, x <= 0.25 * mean, x / mean, kk, b);
		}
	}
}

static double ScaleK(const Inputs& in, double dAtr, double close)
{
	const double autoK = in.rootKnown ? in.rootK : !naD(dAtr) ? dAtr / 400.0 : close / 30000.0;
	switch (in.inst)
	{
	case 1: return 1.0;
	case 2: return 0.25;
	case 3: return 0.2;
	case 4: return 0.005;
	case 5: return 0.004;
	default: return autoK;
	}
}

static void ProcessBar(SCStudyInterfaceRef sc, State& S, const Inputs& in, int i)
{
	const Bar b{ i, (double)sc.High[i], (double)sc.Low[i], (double)sc.Close[i] };

	// daily ATR(14)[1] from chart bars (trading day)
	S.daily.Step(sc.GetTradingDayDate(sc.BaseDateTimeIn[i]), b.H, b.L, b.C);

	const double k = ScaleK(in, S.daily.dAtr, b.C);
	const double bnc = in.bounce * k;

	// ---- Pine: if barstate.isconfirmed ----
	for (int j = (int)S.zs.size() - 1; j >= 0; --j)
		if (Update(S, in, S.zs[j], bnc, b))
			S.zs.erase(S.zs.begin() + j);
	if (in.rmNext && S.zs.size() > 1)
	{
		for (int j = (int)S.zs.size() - 1; j >= 0; --j)
		{
			if (j >= (int)S.zs.size()) continue;
			const Zone& z = S.zs[j];
			if (z.waitDir != 0)
			{
				bool hit = false;
				for (int m = 0; m < (int)S.zs.size(); ++m)
				{
					if (m == j) continue;
					const Zone& o = S.zs[m];
					const bool beyond = z.waitDir == -1 ? o.top < z.bot : o.bot > z.top;
					if (beyond && b.H >= o.bot && b.L <= o.top)
						hit = true;
				}
				if (hit)
					S.zs.erase(S.zs.begin() + j);
			}
		}
	}
	if (i % iPRef == 0)
		Profile(sc, S, in, k, b);
}

// Root symbol: leading letters, minus a futures month code followed by digits.
static std::string RootOf(const char* sym)
{
	std::string s = sym ? sym : "";
	std::string up;
	for (char ch : s) up += (char)((ch >= 'a' && ch <= 'z') ? ch - 32 : ch);
	if (up.compare(0, 5, "F.US.") == 0) up = up.substr(5);
	size_t n = 0;
	while (n < up.size() && up[n] >= 'A' && up[n] <= 'Z') ++n;
	std::string letters = up.substr(0, n);
	const bool digitNext = n < up.size() && up[n] >= '0' && up[n] <= '9';
	const std::string months = "FGHJKMNQUVXZ";
	if (digitNext && letters.size() >= 3 && months.find(letters.back()) != std::string::npos)
		letters.pop_back();
	return letters;
}

struct DBox { int x1, x2; double top, bot; COLORREF fill; int transp; };
struct DText { int x; double y; std::string s; COLORREF c; };

} // namespace tzn_z11

enum InputIndex
{
	IN_PRIM = 0, IN_SEC, IN_HIDE_WEAK, IN_MULT,
	IN_PER_SIDE, IN_HIDE_FAR, IN_MAX_DIST, IN_BACK, IN_FRONT,
	IN_BRK_N, IN_BRK_S, IN_RM_BRK, IN_RM_NEXT, IN_REPLACE, IN_MAX_TF, IN_MERGE,
	IN_FREEZE, IN_BOUNCE, IN_MAX_FRZ, IN_FRZ_W,
	IN_KEEP, IN_MAX_HELD, IN_H_TAGS,
	IN_INST,
	IN_COL, IN_F_COL, IN_H_COL, IN_OPAC, IN_TAGS, IN_TAG_SZ,
	IN_PANEL, IN_CORNER, IN_PANEL_COLOR,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits: max_boxes_count = 500, max_labels_count = 200
const int MAX_BOXES = 500;
const int MAX_LABELS = 200;
const int SLOT_BOXES = 0;
const int SLOT_LABELS = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANEL = SLOT_LABELS + MAX_LABELS;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 13;

SCSFExport scsf_TZoneINPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace tzn_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedBoxes = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedPanel = sc.GetPersistentInt(4);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "TZoneIN+ z1.1";
		sc.StudyDescription = "Port of TZoneIN+ (Pine v6) by arleay (@arleaynt). Volume profile zones (POC, value area, HVN / LVN) with taps, breaks, frozen and held copies.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_PRIM].Name = "01 Primary zones";
		sc.Input[IN_PRIM].SetYesNo(1);
		sc.Input[IN_SEC].Name = "01 Secondary zones";
		sc.Input[IN_SEC].SetYesNo(1);
		sc.Input[IN_HIDE_WEAK].Name = "01 Hide light zones";
		sc.Input[IN_HIDE_WEAK].SetYesNo(0);
		sc.Input[IN_MULT].Name = "01 Zone width multiplier";
		sc.Input[IN_MULT].SetFloat(1.0); sc.Input[IN_MULT].SetFloatLimits(0.25, 5.0);

		sc.Input[IN_PER_SIDE].Name = "02 Live zones per side (0 = all)";
		sc.Input[IN_PER_SIDE].SetInt(1); sc.Input[IN_PER_SIDE].SetIntLimits(0, 10);
		sc.Input[IN_HIDE_FAR].Name = "02 Hide zones far from price";
		sc.Input[IN_HIDE_FAR].SetYesNo(1);
		sc.Input[IN_MAX_DIST].Name = "02 Max distance (NQ points)";
		sc.Input[IN_MAX_DIST].SetFloat(500); sc.Input[IN_MAX_DIST].SetFloatLimits(1, 1000000);
		sc.Input[IN_BACK].Name = "02 Zone length behind price (candles)";
		sc.Input[IN_BACK].SetInt(10); sc.Input[IN_BACK].SetIntLimits(1, 200);
		sc.Input[IN_FRONT].Name = "02 Zone length in front of price (candles)";
		sc.Input[IN_FRONT].SetInt(10); sc.Input[IN_FRONT].SetIntLimits(1, 200);

		sc.Input[IN_BRK_N].Name = "03 Breaks before removal (normal)";
		sc.Input[IN_BRK_N].SetInt(3); sc.Input[IN_BRK_N].SetIntLimits(1, 20);
		sc.Input[IN_BRK_S].Name = "03 Breaks before removal (strong)";
		sc.Input[IN_BRK_S].SetInt(5); sc.Input[IN_BRK_S].SetIntLimits(1, 20);
		sc.Input[IN_RM_BRK].Name = "03 Remove reacted zone when it breaks";
		sc.Input[IN_RM_BRK].SetYesNo(1);
		sc.Input[IN_RM_NEXT].Name = "03 Remove reacted zone at the next zone";
		sc.Input[IN_RM_NEXT].SetYesNo(0);
		sc.Input[IN_REPLACE].Name = "03 Replace overlapped zones";
		sc.Input[IN_REPLACE].SetYesNo(0);
		sc.Input[IN_MAX_TF].Name = "03 Max zones kept per timeframe";
		sc.Input[IN_MAX_TF].SetInt(15); sc.Input[IN_MAX_TF].SetIntLimits(1, 30);
		sc.Input[IN_MERGE].Name = "03 Merge overlapping zones (keep higher timeframe)";
		sc.Input[IN_MERGE].SetYesNo(1);

		sc.Input[IN_FREEZE].Name = "04 Freeze zones that price tops or bottoms";
		sc.Input[IN_FREEZE].SetYesNo(1);
		sc.Input[IN_BOUNCE].Name = "04 Min bounce to freeze (NQ points)";
		sc.Input[IN_BOUNCE].SetFloat(40); sc.Input[IN_BOUNCE].SetFloatLimits(1, 1000000);
		sc.Input[IN_MAX_FRZ].Name = "04 Max frozen zones kept";
		sc.Input[IN_MAX_FRZ].SetInt(10); sc.Input[IN_MAX_FRZ].SetIntLimits(0, 25);
		sc.Input[IN_FRZ_W].Name = "04 Frozen zone width (candles)";
		sc.Input[IN_FRZ_W].SetInt(10); sc.Input[IN_FRZ_W].SetIntLimits(2, 100);

		sc.Input[IN_KEEP].Name = "05 Keep zones that held";
		sc.Input[IN_KEEP].SetYesNo(0);
		sc.Input[IN_MAX_HELD].Name = "05 Max held zones kept";
		sc.Input[IN_MAX_HELD].SetInt(10); sc.Input[IN_MAX_HELD].SetIntLimits(1, 30);
		sc.Input[IN_H_TAGS].Name = "05 Held zone tags";
		sc.Input[IN_H_TAGS].SetYesNo(0);

		sc.Input[IN_INST].Name = "06 Instrument";
		sc.Input[IN_INST].SetCustomInputStrings("Auto;NQ;ES;GC;CL;SI");
		sc.Input[IN_INST].SetCustomInputIndex(0);

		sc.Input[IN_COL].Name = "07 Zone color";
		sc.Input[IN_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_F_COL].Name = "07 Frozen zone color";
		sc.Input[IN_F_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_H_COL].Name = "07 Held zone color";
		sc.Input[IN_H_COL].SetColor(RGB(0, 0, 0));
		sc.Input[IN_OPAC].Name = "07 Layer opacity";
		sc.Input[IN_OPAC].SetInt(14); sc.Input[IN_OPAC].SetIntLimits(2, 40);
		sc.Input[IN_TAGS].Name = "07 Zone tags";
		sc.Input[IN_TAGS].SetYesNo(0);
		sc.Input[IN_TAG_SZ].Name = "07 Tag size";
		sc.Input[IN_TAG_SZ].SetCustomInputStrings("Tiny;Small;Normal;Large;Huge");
		sc.Input[IN_TAG_SZ].SetCustomInputIndex(0);

		sc.Input[IN_PANEL].Name = "08 Show panel";
		sc.Input[IN_PANEL].SetYesNo(1);
		sc.Input[IN_CORNER].Name = "08 Corner";
		sc.Input[IN_CORNER].SetCustomInputStrings("Top right;Bottom right;Bottom left;Top left");
		sc.Input[IN_CORNER].SetCustomInputIndex(0);
		sc.Input[IN_PANEL_COLOR].Name = "08 Panel text color (Sierra only)";
		sc.Input[IN_PANEL_COLOR].SetColor(RGB(0x78, 0x7B, 0x86));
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
	in.prim = sc.Input[IN_PRIM].GetYesNo() != 0;
	in.sec = sc.Input[IN_SEC].GetYesNo() != 0;
	in.hideWeak = sc.Input[IN_HIDE_WEAK].GetYesNo() != 0;
	in.mult = sc.Input[IN_MULT].GetFloat();
	const int iPerSide = sc.Input[IN_PER_SIDE].GetInt();
	const bool iHideFar = sc.Input[IN_HIDE_FAR].GetYesNo() != 0;
	const double iMaxDist = sc.Input[IN_MAX_DIST].GetFloat();
	const int iBack = sc.Input[IN_BACK].GetInt();
	const int iFront = sc.Input[IN_FRONT].GetInt();
	in.brkN = sc.Input[IN_BRK_N].GetInt();
	in.brkS = sc.Input[IN_BRK_S].GetInt();
	in.rmBrk = sc.Input[IN_RM_BRK].GetYesNo() != 0;
	in.rmNext = sc.Input[IN_RM_NEXT].GetYesNo() != 0;
	in.replace = sc.Input[IN_REPLACE].GetYesNo() != 0;
	in.maxTf = sc.Input[IN_MAX_TF].GetInt();
	const bool iMerge = sc.Input[IN_MERGE].GetYesNo() != 0;
	in.freeze = sc.Input[IN_FREEZE].GetYesNo() != 0;
	in.bounce = sc.Input[IN_BOUNCE].GetFloat();
	in.maxFrz = sc.Input[IN_MAX_FRZ].GetInt();
	in.frzW = sc.Input[IN_FRZ_W].GetInt();
	in.keep = sc.Input[IN_KEEP].GetYesNo() != 0;
	in.maxHeld = sc.Input[IN_MAX_HELD].GetInt();
	in.hTags = sc.Input[IN_H_TAGS].GetYesNo() != 0;
	in.inst = (int)sc.Input[IN_INST].GetIndex();
	const COLORREF iCol = sc.Input[IN_COL].GetColor();
	const COLORREF iFCol = sc.Input[IN_F_COL].GetColor();
	const COLORREF iHCol = sc.Input[IN_H_COL].GetColor();
	in.opac = sc.Input[IN_OPAC].GetInt();
	in.tags = sc.Input[IN_TAGS].GetYesNo() != 0;
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	in.tagSize = FONT_SIZES[(std::min)(4, (std::max)(0, (int)sc.Input[IN_TAG_SZ].GetIndex()))];
	const bool iPanel = sc.Input[IN_PANEL].GetYesNo() != 0;
	const int iCorner = (int)sc.Input[IN_CORNER].GetIndex();
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();
	in.chartMin = sc.SecondsPerBar / 60;

	const std::string root = RootOf(sc.Symbol.GetChars());
	in.rootKnown = true;
	if (root == "NQ" || root == "MNQ") in.rootK = 1.0;
	else if (root == "ES" || root == "MES") in.rootK = 0.25;
	else if (root == "GC" || root == "MGC") in.rootK = 0.2;
	else if (root == "CL" || root == "MCL") in.rootK = 0.005;
	else if (root == "SI" || root == "SIL") in.rootK = 0.004;
	else { in.rootK = NA_D; in.rootKnown = false; }
	static const char* INST_NAME[] = { "Auto", "NQ", "ES", "GC", "CL", "SI" };
	const std::string kTxt = in.inst == 0 ? (in.rootKnown ? root : std::string("daily range")) : std::string(INST_NAME[(std::min)(5, (std::max)(0, in.inst))]);

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();

	// ---- closed bars (Pine barstate.isconfirmed), processed once ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		ProcessBar(sc, S, in, i);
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
		r_UsedBoxes = r_UsedLabels = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	// ---- Pine: if barstate.islast ----
	const double close = sc.Close[last];
	DailyAtr dLast = S.daily;   // the forming bar's daily ATR, without committing it
	if (last > S.lastDone)
		dLast.Step(sc.GetTradingDayDate(sc.BaseDateTimeIn[last]), sc.High[last], sc.Low[last], close);
	const double k = ScaleK(in, dLast.dAtr, close);
	std::vector<DBox> boxes;
	std::vector<DText> labels;
	auto grad = [&](int x1, int x2, double c, double h, COLORREF col, int tr) {
		const double f[4] = { 1.0, 0.68, 0.4, 0.16 };
		for (int q = 0; q < 4; ++q)
			boxes.push_back(DBox{ x1, x2, c + h * f[q], c - h * f[q], col, tr });
	};

	// frozen and held copies (created on earlier bars in Pine)
	for (const Frozen& f : S.frz)
	{
		grad(f.x1, f.x2, f.c, f.h, iFCol, 100 - in.opac);
		if (f.tag) labels.push_back(DText{ f.x2, f.c, f.text, iFCol });
	}
	for (const Frozen& f : S.held)
	{
		grad(f.x1, f.x2, f.c, f.h, iHCol, 100 - in.opac);
		if (f.tag) labels.push_back(DText{ f.x2, f.c, f.text, iHCol });
	}

	const double farV = iMaxDist * k;
	std::vector<double> keys;
	std::vector<int> idx;
	for (int j = 0; j < (int)S.zs.size(); ++j)
	{
		const Zone& z = S.zs[j];
		if ((!iHideFar || std::fabs(z.c - close) <= farV) && !(in.hideWeak && ((!z.prim && !z.strong) || (iFade && z.taps >= 3))))
		{
			keys.push_back(iPerSide > 0 ? -std::fabs(z.c - close) : TfRank(z.tf) * 1e8 + (z.strong ? 1e7 : 0) + (z.prim ? 1e6 : 0) + (std::min)(last - z.born, 999999));
			idx.push_back(j);
		}
	}
	std::vector<double> accT, accB;
	const int budget = (int)((480 - (int)(S.frz.size() + S.held.size()) * 4) / 4);
	int shown = 0, upN = 0, dnN = 0;
	double upD = NA_D, dnD = NA_D;
	std::string upTxt = "none", dnTxt = "none";
	auto fmt = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	const std::string DOT = " \xC2\xB7 ";
	if (!keys.empty())
	{
		std::vector<int> ord(keys.size());
		for (size_t q = 0; q < ord.size(); ++q) ord[q] = (int)q;
		std::stable_sort(ord.begin(), ord.end(), [&](int a, int b) { return keys[a] > keys[b]; });
		for (int o : ord)
		{
			const Zone& z = S.zs[idx[o]];
			bool clash = false;
			if (iMerge && !accT.empty())
			{
				const double gp = iMergeGap * (z.top - z.bot);
				for (size_t m = 0; m < accT.size(); ++m)
					if (z.bot <= accT[m] + gp && z.top >= accB[m] - gp)
						clash = true;
			}
			const bool fullSide = iPerSide > 0 && (z.c > close ? upN >= iPerSide : dnN >= iPerSide);
			if (!clash && !fullSide && shown < budget)
			{
				if (z.c > close) upN += 1; else dnN += 1;
				accT.push_back(z.top);
				accB.push_back(z.bot);
				shown += 1;
				const int tr = (std::max)(0, (std::min)(98, 100 - in.opac + (z.strong ? -4 : 0) + (z.prim ? 0 : 4) + (iFade ? (std::min)(z.taps, 4) * 2 : 0)));
				grad(last - iBack, last + iFront, z.c, (z.top - z.bot) / 2, iCol, tr);
				if (in.tags)
				{
					// Pine f_tag(); colour 20% transparent drawn at full colour
					std::string tag = TfTxt(z.tf) + (!z.kind.empty() ? " " + z.kind : (z.prim ? std::string("") : std::string(" s"))) + (z.strong ? " +" : "") + " \xC2\xB7" + std::to_string(z.taps) + (iPx ? " " + fmt(z.c) : std::string(""));
					labels.push_back(DText{ last + iFront, z.c, tag, iCol });
				}
				const std::string rowTxt = TfTxt(z.tf) + " " + fmt(z.c) + DOT + std::to_string(z.taps) + (z.taps == 1 ? " tap" : " taps");
				const double d = z.c - close;
				if (d > 0 && (naD(upD) || d < upD)) { upD = d; upTxt = rowTxt; }
				if (d <= 0 && (naD(dnD) || -d < dnD)) { dnD = -d; dnTxt = rowTxt; }
			}
		}
	}

	// ---- emit drawings ----
	const SCDateTime lastDT = sc.BaseDateTimeIn[last];
	auto idxTime = [&](int x) -> SCDateTime {
		if (x <= 0) return sc.BaseDateTimeIn[0];
		if (x <= last) return sc.BaseDateTimeIn[x];
		return SCDateTime(lastDT.GetAsDouble() + (double)(x - last) * sc.SecondsPerBar / 86400.0);
	};

	int usedBoxes = 0;
	for (int q = (std::max)(0, (int)boxes.size() - MAX_BOXES); q < (int)boxes.size(); ++q)
	{
		const DBox& b = boxes[q];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = idxTime(b.x1);
		t.EndDateTime = idxTime(b.x2);
		t.BeginValue = b.top;
		t.EndValue = b.bot;
		t.Color = b.fill;            // Pine border_color = na
		t.SecondaryColor = b.fill;
		t.TransparencyLevel = b.transp;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	}

	int usedLabels = 0;
	for (int q = (std::max)(0, (int)labels.size() - MAX_LABELS); q < (int)labels.size(); ++q)
	{
		const DText& g = labels[q];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = idxTime(g.x);
		t.BeginValue = g.y;
		t.Text = g.s.c_str();
		t.Color = g.c;
		t.FontSize = in.tagSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = DT_LEFT | DT_VCENTER;   // label_style_label_left
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (iPanel)
	{
		auto row = [](const std::string& kk, const std::string& v) -> std::string {
			std::string key = kk;
			while (key.size() < 8) key += ' ';
			return key + v + "\n";
		};
		std::string txt = row("TZN+", "Profile");
		txt += row("Zones", std::to_string(shown) + " shown" + DOT + std::to_string(S.zs.size()) + " tracked");
		txt += row("Above", upTxt);
		txt += row("Below", dnTxt);
		if (!iCompact)
		{
			txt += row("Frozen", std::to_string(S.frz.size()) + " frozen" + DOT + std::to_string(S.held.size()) + " held");
			char kb[32];
			snprintf(kb, sizeof(kb), "%.5g", k);
			txt += row("Scale", kTxt + " \xC3\x97" + kb);
		}
		txt += row("Credit", "free" + DOT + "@arleaynt on X");

		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANEL;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		const bool right = iCorner == 0 || iCorner == 1;
		const bool top = iCorner == 0 || iCorner == 3;
		t.BeginDateTime = right ? 98.0 : 2.0;
		t.BeginValue = top ? 98.0 : 2.0;
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = 7;   // Pine size.tiny
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedPanel = 1;
	}

	// ---- incremental deletion of slots no longer used ----
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int q = used; q < to; ++q)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + q);
	};
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_LABELS);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedBoxes = usedBoxes;
	r_UsedLabels = usedLabels;
	r_UsedPanel = usedPanel;
}
