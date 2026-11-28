#include "sierrachart.h"
SCDLLName("Quarter Sequence Stacks+ z1.1")

/*
  Quarter Sequence Stacks+  -  Sierra Chart ACSIL port, version z1.1

  Original: "Quarter Sequence Stacks+ | @arleay" Pine Script v6 indicator by
            arleay (X: @arleaynt).
  Source:   pinescript/quarter-sequence-stacks-plus/quarter-sequence-stacks-plus.pine
            in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.
    z1.1 (2026-11-28)  Fixes the z1.0 build errors on Sierra's remote build
                       server, plus fixes from a full review against the Pine
                       source and the ACSIL headers:
                       - Store the study interface pointer as s_sc*;
                         SCStudyInterface is not a type.
                       - Cast drawing line styles to SubgraphLineStyles,
                         which the current headers require.

  How the port maps the Pine script
    - The study sits in its own region (Pine overlay = false) with a fixed
      0-100 scale (Pine's transparent floor / ceiling plots). Quarter lanes are
      drawn there; divergence lines, stage markers, the true 90m open and the
      prior 90m levels go to the price region (Pine force_overlay).
    - All Pine drawing objects are created and changed only on closed bars,
      so the port keeps them as retained objects with fixed drawing slots:
      each update re-sends only objects that changed and deletes those Pine
      deleted (full re-send on a full recalculation or after un-hiding).
    - f_bounds / f_seq / f_root / f_mark and the timestamp() arithmetic are
      rebuilt with civil-date maths on New York wall time; the New York UTC
      offset comes from Sierra's time zone conversion, cached per UTC hour.

  Differences from the Pine version
    - Peers (Pine request.security on ES / NQ / YM, auto-matched by root):
      Sierra studies cannot request another symbol, so each peer is another
      chart in the chartbook ("Peer A / B chart number", same bar period).
      Bars are matched by exact bar time (Pine gaps_on). There is no automatic
      peer matching; the peer caption is the chart symbol unless a name is set.
    - Lane names use the first visible bar of the latest update (Pine
      chart.left_visible_bar_time) and the "Lane name color" input (Pine
      chart.fg_color).
    - Transparent line / text colours (lane borders 35 %, minor-tier
      divergence lines 17 %) are drawn at full colour; lane fills keep their
      73 / 10 % transparency.
    - Box text is a separate text drawing centred in the box. Tooltips are not
      drawn.
    - alertcondition(): one Sierra alert (sc.SetAlert) per live bar close that
      has a bullish stage, bearish stage or sequence of sequences, when
      "Alerts" is on; never on history.
    - The chart must be time-based intraday. Pine timestamp() in a DST gap or
      overlap may resolve differently by an hour.
*/

#include <deque>
#include <vector>
#include <string>
#include <unordered_map>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace qss_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }
const int64_t SEC_MS = 1000, MIN_MS = 60000, HR_MS = 3600000, DAY_MS = 86400000;

enum { MONTH = 1, WEEK = 2, DAY = 3, M90 = 4, MICRO = 5, NANO = 6 };

inline int64_t FloorDiv(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) --q; return q; }
inline int64_t Mod(int64_t a, int64_t b) { return a - FloorDiv(a, b) * b; }

// Howard Hinnant's civil date algorithms
inline int64_t DaysFromCivil(int64_t y, int m, int d)
{
	y -= m <= 2;
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const int64_t yoe = y - era * 400;
	const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}
inline void CivilFromDays(int64_t z, int& y, int& m, int& d)
{
	z += 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const int64_t doe = z - era * 146097;
	const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t yy = yoe + era * 400;
	const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const int64_t mp = (5 * doy + 2) / 153;
	d = (int)(doy - (153 * mp + 2) / 5 + 1);
	m = (int)(mp < 10 ? mp + 3 : mp - 9);
	y = (int)(yy + (m <= 2));
}

inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}
inline SCDateTime SCFromUtcMs(int64_t ms) { return SCDateTime(25569.0 + (double)ms / 86400000.0); }

struct Civil { int y, m, d, hh, mi, ss, ms, dow; };   // dow: Pine dayofweek, Sunday = 1

// New York clock: Pine year()/month()/.../timestamp() with TZ = "America/New_York"
struct Ny
{
	s_sc* sc = nullptr;
	std::unordered_map<int64_t, int64_t>* cache = nullptr;

	int64_t Off(int64_t u)   // NY wall - UTC, ms
	{
		const int64_t h = FloorDiv(u, HR_MS);
		auto it = cache->find(h);
		if (it != cache->end()) return it->second;
		const int64_t hs = h * HR_MS;
		SCDateTime chartDT = sc->ConvertDateTimeToChartTimeZone(SCFromUtcMs(hs), TIMEZONE_UTC);
		SCDateTime nyDT = sc->ConvertDateTimeFromChartTimeZone(chartDT, TIMEZONE_NEW_YORK);
		int64_t off = UtcMsFromSC(nyDT) - hs;
		off = (int64_t)std::floor(off / 60000.0 + 0.5) * 60000;
		(*cache)[h] = off;
		return off;
	}
	Civil Fields(int64_t stamp)
	{
		const int64_t w = stamp + Off(stamp);
		const int64_t days = FloorDiv(w, DAY_MS);
		const int64_t rem = w - days * DAY_MS;
		Civil c;
		CivilFromDays(days, c.y, c.m, c.d);
		c.hh = (int)(rem / HR_MS);
		c.mi = (int)((rem % HR_MS) / MIN_MS);
		c.ss = (int)((rem % MIN_MS) / SEC_MS);
		c.ms = (int)(rem % SEC_MS);
		c.dow = (int)Mod(days + 4, 7) + 1;   // 1970-01-01 was a Thursday
		return c;
	}
	// Pine timestamp(TZ, y, m, d, hh, mi, ss): out-of-range fields roll over
	int64_t Timestamp(int64_t y, int64_t m, int64_t d, int64_t hh, int64_t mi, int64_t ss = 0)
	{
		int64_t m0 = m - 1;
		y += FloorDiv(m0, 12);
		m0 = Mod(m0, 12);
		const int64_t days = DaysFromCivil(y, (int)m0 + 1, 1) + (d - 1);
		const int64_t wall = days * DAY_MS + hh * HR_MS + mi * MIN_MS + ss * SEC_MS;
		int64_t u = wall - Off(wall);
		u = wall - Off(u);
		return u;
	}
	int64_t DateOffset(int64_t stamp, int days, int hh, int mi)
	{
		Civil f = Fields(stamp);
		return Timestamp(f.y, f.m, f.d + days, hh, mi);
	}
	int64_t Wall(int64_t stamp, int64_t wallMillis)
	{
		Civil f = Fields(stamp);
		const int64_t totalSeconds = FloorDiv(wallMillis, 1000);
		return Timestamp(f.y, f.m, f.d, FloorDiv(totalSeconds, 3600), FloorDiv(Mod(totalSeconds, 3600), 60), Mod(totalSeconds, 60)) + Mod(wallMillis, 1000);
	}
	int64_t Monday(int yr, int mo)
	{
		const int64_t first = Timestamp(yr, mo, 1, 12, 0);
		const int delta = (2 - Fields(first).dow + 7) % 7;
		return Timestamp(yr, mo, 1 + delta, 12, 0);
	}
};

struct Bounds { int64_t start = NA_T, finish = NA_T, cycle = NA_T, trueT = NA_T; int phase = 0; };

// Pine f_bounds()
static Bounds GetBounds(Ny& ny, int64_t stamp, int idx, bool fridayAsQ4)
{
	Bounds b;
	const Civil s = ny.Fields(stamp);
	const int64_t tradeDate = ny.DateOffset(stamp, s.hh >= 18 ? 1 : 0, 12, 0);
	const Civil td = ny.Fields(tradeDate);
	if (idx == 0)
	{
		const int quarterMonth = ((s.m - 1) / 3) * 3 + 1;
		b.phase = (s.m - 1) / 3 + 1;
		b.start = ny.Timestamp(s.y, quarterMonth, 1, 0, 0);
		b.finish = ny.Timestamp(s.y, quarterMonth + 3, 1, 0, 0);
		b.cycle = ny.Timestamp(s.y, 1, 1, 0, 0);
		b.trueT = ny.Timestamp(s.y, 4, 1, 0, 0);
	}
	else if (idx == 1)
	{
		int64_t anchorDate = ny.Monday(td.y, td.m);
		if (tradeDate < anchorDate)
		{
			const Civil pm = ny.Fields(ny.Timestamp(td.y, td.m - 1, 15, 12, 0));
			anchorDate = ny.Monday(pm.y, pm.m);
		}
		const Civil an = ny.Fields(anchorDate);
		const Civil nm = ny.Fields(ny.Timestamp(an.y, an.m + 1, 15, 12, 0));
		const int64_t nextAnchor = ny.Monday(nm.y, nm.m);
		const int weekNumber = (int)std::floor((tradeDate - anchorDate + 43200000) / 604800000.0);
		b.phase = (std::min)(4, weekNumber + 1);
		b.start = ny.DateOffset(anchorDate, (b.phase - 1) * 7 - 1, 18, 0);
		b.finish = b.phase == 4 ? ny.DateOffset(nextAnchor, -1, 18, 0) : ny.DateOffset(anchorDate, b.phase * 7 - 1, 18, 0);
		b.cycle = ny.DateOffset(anchorDate, -1, 18, 0);
		b.trueT = ny.DateOffset(anchorDate, 6, 18, 0);
	}
	else if (idx == 2)
	{
		const int sinceMonday = (td.dow - 2 + 7) % 7;
		const int64_t monday = ny.DateOffset(tradeDate, -sinceMonday, 12, 0);
		b.cycle = ny.DateOffset(monday, -1, 18, 0);
		b.trueT = ny.DateOffset(monday, 0, 18, 0);
		b.phase = sinceMonday <= 3 ? sinceMonday + 1 : (sinceMonday == 4 && fridayAsQ4) ? 4 : 0;
		b.start = b.phase > 0 ? ny.DateOffset(monday, b.phase - 2, 18, 0) : ny.DateOffset(tradeDate, -1, 18, 0);
		b.finish = (b.phase == 4 && fridayAsQ4) ? ny.DateOffset(monday, 4, 18, 0) : ny.DateOffset(tradeDate, 0, 18, 0);
	}
	else
	{
		const int64_t span = idx == 3 ? 21600000 : idx == 4 ? 5400000 : idx == 5 ? 1350000 : 337500;
		const int64_t wallMs = s.hh * HR_MS + s.mi * MIN_MS + s.ss * SEC_MS + Mod(stamp, 1000);
		const int64_t offset = FloorDiv(wallMs, span) * span;
		b.start = ny.Wall(stamp, offset);
		b.finish = ny.Wall(stamp, offset + span);
		if (idx == 3)
		{
			b.cycle = ny.DateOffset(tradeDate, -1, 18, 0);
			b.trueT = ny.DateOffset(tradeDate, 0, 0, 0);
			b.phase = ((s.hh + 6) % 24) / 6 + 1;
		}
		else
		{
			const int64_t cycleSpan = span * 4;
			const int64_t cycleOffset = FloorDiv(wallMs, cycleSpan) * cycleSpan;
			b.cycle = ny.Wall(stamp, cycleOffset);
			b.trueT = ny.Wall(stamp, cycleOffset + span);
			b.phase = (int)(Mod(wallMs, cycleSpan) / span) + 1;
		}
	}
	return b;
}

static std::string Seq(Ny& ny, int64_t stamp, int idx, bool fq4)
{
	const int qa = GetBounds(ny, stamp, (std::max)(0, idx - 2), fq4).phase;
	const int qb = GetBounds(ny, stamp, (std::max)(0, idx - 1), fq4).phase;
	const int qc = GetBounds(ny, stamp, idx, fq4).phase;
	return idx >= 2 ? std::to_string(qa) + "-" + std::to_string(qb) + "-" + std::to_string(qc) : "Q" + std::to_string(qc);
}
static int Root(Ny& ny, int64_t stamp, int idx, bool fq4)
{
	const int qa = GetBounds(ny, stamp, (std::max)(0, idx - 2), fq4).phase;
	const int qb = GetBounds(ny, stamp, (std::max)(0, idx - 1), fq4).phase;
	const int qc = GetBounds(ny, stamp, idx, fq4).phase;
	return idx >= 2 && qa > 0 && qb > 0 && qc > 0 ? 1 + (qa + qb + qc - 1) % 9 : 0;
}
static std::string Mark(Ny& ny, int64_t stamp, int idx, bool fq4)
{
	const int root = Root(ny, stamp, idx, fq4);
	const bool selected = root == 3 || root == 6 || root == 9;
	std::string mark = selected ? std::to_string(root) : std::string();
	if (selected && idx > MONTH)
	{
		for (int parent = idx - 1; parent >= MONTH; --parent)
		{
			if (Root(ny, stamp, parent, fq4) != root || mark.size() == 3)
				break;
			mark += std::to_string(root);
		}
	}
	return mark;
}

inline const char* Name(int idx)
{
	return idx == MONTH ? "Monthly" : idx == WEEK ? "Weekly" : idx == DAY ? "Daily" : idx == M90 ? "90M" : idx == MICRO ? "Micro" : "Nano";
}

// ---------- retained drawing objects ----------
enum { OK_NONE = 0, OK_LINE, OK_LABEL, OK_BOX };
const int OBJ_MAX = 1200;

struct Obj
{
	int kind = OK_NONE;
	bool dirty = false;
	bool overlay = false;     // true: price region (Pine force_overlay)
	int64_t x1 = 0, x2 = 0;
	double y1 = 0, y2 = 0;
	COLORREF col = 0, fill = 0, textCol = 0;
	int style = 0;            // 0 solid, 1 dashed, 2 dotted
	int width = 1, transp = 0, align = 0;
	std::string text;
};

struct Store
{
	std::vector<Obj> o;
	std::vector<int> freeSlots;
	std::vector<int> pendingDel;
	void Reset()
	{
		o.assign(OBJ_MAX, Obj());
		freeSlots.clear();
		for (int s = OBJ_MAX - 1; s >= 0; --s) freeSlots.push_back(s);
		pendingDel.clear();
	}
	int Alloc(const Obj& v)
	{
		if (freeSlots.empty()) return -1;
		int s = freeSlots.back();
		freeSlots.pop_back();
		o[s] = v;
		o[s].dirty = true;
		return s;
	}
	void Free(int s)
	{
		if (s < 0) return;
		o[s] = Obj();
		pendingDel.push_back(s);
		freeSlots.push_back(s);
	}
	void SetX2(int s, int64_t x) { if (s >= 0 && o[s].x2 != x) { o[s].x2 = x; o[s].dirty = true; } }
	void SetX1(int s, int64_t x) { if (s >= 0 && o[s].x1 != x) { o[s].x1 = x; o[s].dirty = true; } }
	void SetLine(int s, int64_t x1, double y1, int64_t x2, double y2)
	{
		if (s < 0) return;
		Obj& b = o[s];
		if (b.x1 != x1 || b.x2 != x2 || b.y1 != y1 || b.y2 != y2) { b.x1 = x1; b.x2 = x2; b.y1 = y1; b.y2 = y2; b.dirty = true; }
	}
	void SetLabel(int s, int64_t x, double y, const std::string& t)
	{
		if (s < 0) return;
		Obj& b = o[s];
		if (b.x1 != x || b.y1 != y || b.text != t) { b.x1 = x; b.y1 = y; b.text = t; b.dirty = true; }
	}
};

inline Obj MakeLine(int64_t x1, double y1, int64_t x2, double y2, COLORREF c, int style, int width, bool overlay)
{
	Obj v; v.kind = OK_LINE; v.x1 = x1; v.y1 = y1; v.x2 = x2; v.y2 = y2; v.col = c; v.style = style; v.width = width; v.overlay = overlay;
	return v;
}
inline Obj MakeLabel(int64_t x, double y, const std::string& t, COLORREF c, int align, bool overlay)
{
	Obj v; v.kind = OK_LABEL; v.x1 = x; v.y1 = y; v.text = t; v.textCol = c; v.align = align; v.overlay = overlay;
	return v;
}

struct Ink { int seg = -1; int tag = -1; };

struct Cycle
{
	int64_t left = NA_T;
	bool seeded = false, prevReady = false;
	double hi = NA_D, lo = NA_D;
	int64_t hiAt = NA_T, loAt = NA_T;
	double aHi = NA_D, aLo = NA_D, bHi = NA_D, bLo = NA_D;
	double ph = NA_D, pl = NA_D;
	int64_t phAt = NA_T, plAt = NA_T;
	double paHi = NA_D, paLo = NA_D, pbHi = NA_D, pbLo = NA_D;
	std::string up, dn;
	Ink bullInk, bearInk;
};

struct Lane
{
	int64_t left = NA_T, finish = NA_T;
	int live = -1;
	std::deque<int> boxes;
};

struct State
{
	Store store;
	Cycle cycles[6];
	Lane lanes[6];
	std::deque<Ink> smtHistory, stageHistory;
	int trueOpen = -1, trueTag = -1, previousHigh = -1, previousLow = -1;
	int64_t openStamp = NA_T, priorQuarter = NA_T, lastBullAnchor = NA_T, lastBearAnchor = NA_T, lastNanoStart = NA_T;
	std::string lastBullStack, lastBearStack, lastNanoMark;
	std::unordered_map<int64_t, int64_t> nyOff;
	int lastDone = -1;

	void Reset()
	{
		store.Reset();
		for (int k = 0; k < 6; ++k) { cycles[k] = Cycle(); lanes[k] = Lane(); }
		smtHistory.clear(); stageHistory.clear();
		trueOpen = trueTag = previousHigh = previousLow = -1;
		openStamp = priorQuarter = lastBullAnchor = lastBearAnchor = lastNanoStart = NA_T;
		lastBullStack.clear(); lastBearStack.clear(); lastNanoMark.clear();
		lastDone = -1;
	}
};

inline void Erase(Store& st, Ink& item)
{
	if (item.seg >= 0) { st.Free(item.seg); item.seg = -1; }
	if (item.tag >= 0) { st.Free(item.tag); item.tag = -1; }
}

// Pine f_keep()
inline void Keep(Store& st, std::deque<Ink>& history, const Ink& item, int limit)
{
	if (item.seg >= 0 || item.tag >= 0)
	{
		history.push_back(item);
		if ((int)history.size() > limit)
		{
			Ink oldest = history.front();
			history.pop_front();
			Erase(st, oldest);
		}
	}
}

inline std::vector<std::string> SplitPlus(const std::string& s)
{
	std::vector<std::string> out;
	size_t pos = 0;
	const std::string sep = " + ";
	while (true)
	{
		size_t f = s.find(sep, pos);
		if (f == std::string::npos) { out.push_back(s.substr(pos)); break; }
		out.push_back(s.substr(pos, f - pos));
		pos = f + sep.size();
	}
	return out;
}

} // namespace qss_z11

enum InputIndex
{
	IN_FRIDAY_Q4 = 0, IN_BLOCK_LIMIT, IN_TRIPLETS, IN_ROOTS, IN_NAMES,
	IN_ROW_NANO, IN_ROW_MICRO, IN_ROW_90, IN_ROW_DAILY, IN_ROW_WEEKLY, IN_ROW_MONTHLY,
	IN_Q1, IN_Q2, IN_Q3, IN_Q4,
	IN_PEER_A_CHART, IN_PEER_A_NAME, IN_PEER_B_CHART, IN_PEER_B_NAME, IN_SHOW_SMT, IN_SHOW_STAGES,
	IN_SMT_NANO, IN_SMT_MICRO, IN_SMT_90, IN_SMT_DAILY,
	IN_MIN_STAGES, IN_SWING_TOL, IN_HISTORY, IN_BULL, IN_BEAR,
	IN_SHOW_OPEN, IN_STACK_NOTE, IN_LIQ,
	IN_NAME_COLOR, IN_ALERTS, IN_ALERT_NUM,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

enum SubgraphIndex { SG_FLOOR = 0, SG_CEILING, SG_COUNT };
static_assert(SG_COUNT <= SC_SUBGRAPHS_AVAILABLE, "too many subgraphs");

// Pine limits: 500 lines / labels / boxes. At most 6 x 70 lane boxes, 2 x 140 + 8 + 2 x 36 + 3
// lines and labels exist at once, so Pine never garbage-collects here.
const int SLOT_OBJ = 0;                                    // retained objects
const int SLOT_OBJ_TEXT = SLOT_OBJ + qss_z11::OBJ_MAX;     // text of retained boxes
const int SLOT_NAMES = SLOT_OBJ_TEXT + qss_z11::OBJ_MAX;   // lane names
const int SLOT_TOTAL = SLOT_NAMES + 6;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 8;

SCSFExport scsf_QuarterSequenceStacksPlus_z11(SCStudyInterfaceRef sc)
{
	using namespace qss_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedNames = sc.GetPersistentInt(2);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "Quarter Sequence Stacks+ z1.1";
		sc.StudyDescription = "Port of Quarter Sequence Stacks+ (Pine v6) by arleay (@arleaynt). Quarter clock lanes with 3-6-9 sequences and quarter SSMT against peer charts.";
		sc.GraphRegion = 1;
		sc.AutoLoop = 0;
		sc.ScaleRangeType = SCALE_USERDEFINED;
		sc.ScaleRangeTop = 100;
		sc.ScaleRangeBottom = 0;

		sc.Subgraph[SG_FLOOR].Name = "Pane floor";
		sc.Subgraph[SG_FLOOR].DrawStyle = DRAWSTYLE_IGNORE;
		sc.Subgraph[SG_CEILING].Name = "Pane ceiling";
		sc.Subgraph[SG_CEILING].DrawStyle = DRAWSTYLE_IGNORE;

		sc.Input[IN_FRIDAY_Q4].Name = "01 Friday as Q4"; sc.Input[IN_FRIDAY_Q4].SetYesNo(1);
		sc.Input[IN_BLOCK_LIMIT].Name = "01 Blocks per row"; sc.Input[IN_BLOCK_LIMIT].SetInt(55); sc.Input[IN_BLOCK_LIMIT].SetIntLimits(8, 70);
		sc.Input[IN_TRIPLETS].Name = "01 Sequence text"; sc.Input[IN_TRIPLETS].SetYesNo(1);
		sc.Input[IN_ROOTS].Name = "01 Highlight 3, 6 and 9"; sc.Input[IN_ROOTS].SetYesNo(1);
		sc.Input[IN_NAMES].Name = "01 Row names"; sc.Input[IN_NAMES].SetYesNo(1);

		sc.Input[IN_ROW_NANO].Name = "02 Row: Nano"; sc.Input[IN_ROW_NANO].SetYesNo(1);
		sc.Input[IN_ROW_MICRO].Name = "02 Row: Micro"; sc.Input[IN_ROW_MICRO].SetYesNo(1);
		sc.Input[IN_ROW_90].Name = "02 Row: 90m"; sc.Input[IN_ROW_90].SetYesNo(1);
		sc.Input[IN_ROW_DAILY].Name = "02 Row: Daily"; sc.Input[IN_ROW_DAILY].SetYesNo(1);
		sc.Input[IN_ROW_WEEKLY].Name = "02 Row: Weekly"; sc.Input[IN_ROW_WEEKLY].SetYesNo(1);
		sc.Input[IN_ROW_MONTHLY].Name = "02 Row: Monthly"; sc.Input[IN_ROW_MONTHLY].SetYesNo(1);

		sc.Input[IN_Q1].Name = "03 Q1"; sc.Input[IN_Q1].SetColor(RGB(0x45, 0x4A, 0x52));
		sc.Input[IN_Q2].Name = "03 Q2"; sc.Input[IN_Q2].SetColor(RGB(0xE5, 0x4F, 0x5E));
		sc.Input[IN_Q3].Name = "03 Q3"; sc.Input[IN_Q3].SetColor(RGB(0x60, 0xAE, 0x64));
		sc.Input[IN_Q4].Name = "03 Q4"; sc.Input[IN_Q4].SetColor(RGB(0x46, 0x77, 0xE5));

		sc.Input[IN_PEER_A_CHART].Name = "04 SSMT: Peer A chart number (0 = none)"; sc.Input[IN_PEER_A_CHART].SetInt(0); sc.Input[IN_PEER_A_CHART].SetIntLimits(0, 10000);
		sc.Input[IN_PEER_A_NAME].Name = "04 SSMT: Peer A name (empty = chart symbol)"; sc.Input[IN_PEER_A_NAME].SetString("");
		sc.Input[IN_PEER_B_CHART].Name = "04 SSMT: Peer B chart number (0 = none)"; sc.Input[IN_PEER_B_CHART].SetInt(0); sc.Input[IN_PEER_B_CHART].SetIntLimits(0, 10000);
		sc.Input[IN_PEER_B_NAME].Name = "04 SSMT: Peer B name (empty = chart symbol)"; sc.Input[IN_PEER_B_NAME].SetString("");
		sc.Input[IN_SHOW_SMT].Name = "04 SSMT: Divergence lines and tags"; sc.Input[IN_SHOW_SMT].SetYesNo(1);
		sc.Input[IN_SHOW_STAGES].Name = "04 SSMT: Stage markers"; sc.Input[IN_SHOW_STAGES].SetYesNo(1);

		sc.Input[IN_SMT_NANO].Name = "05 SSMT tier: Nano"; sc.Input[IN_SMT_NANO].SetYesNo(0);
		sc.Input[IN_SMT_MICRO].Name = "05 SSMT tier: Micro"; sc.Input[IN_SMT_MICRO].SetYesNo(1);
		sc.Input[IN_SMT_90].Name = "05 SSMT tier: 90m"; sc.Input[IN_SMT_90].SetYesNo(1);
		sc.Input[IN_SMT_DAILY].Name = "05 SSMT tier: Daily"; sc.Input[IN_SMT_DAILY].SetYesNo(1);

		sc.Input[IN_MIN_STAGES].Name = "06 SSMT: Minimum aligned tiers"; sc.Input[IN_MIN_STAGES].SetInt(1); sc.Input[IN_MIN_STAGES].SetIntLimits(1, 4);
		sc.Input[IN_SWING_TOL].Name = "06 SSMT: Stage swing tolerance (bars)"; sc.Input[IN_SWING_TOL].SetInt(2); sc.Input[IN_SWING_TOL].SetIntLimits(0, 12);
		sc.Input[IN_HISTORY].Name = "06 SSMT: Divergences retained"; sc.Input[IN_HISTORY].SetInt(70); sc.Input[IN_HISTORY].SetIntLimits(5, 140);
		sc.Input[IN_BULL].Name = "06 SSMT: Bullish"; sc.Input[IN_BULL].SetColor(RGB(0x14, 0x7D, 0x69));
		sc.Input[IN_BEAR].Name = "06 SSMT: Bearish"; sc.Input[IN_BEAR].SetColor(RGB(0xB9, 0x38, 0x47));

		sc.Input[IN_SHOW_OPEN].Name = "07 True 90m open"; sc.Input[IN_SHOW_OPEN].SetYesNo(1);
		sc.Input[IN_STACK_NOTE].Name = "07 Triple sequence tag"; sc.Input[IN_STACK_NOTE].SetYesNo(1);
		sc.Input[IN_LIQ].Name = "07 Prior 90m high and low"; sc.Input[IN_LIQ].SetYesNo(0);

		sc.Input[IN_NAME_COLOR].Name = "08 Lane name color (Sierra only)"; sc.Input[IN_NAME_COLOR].SetColor(RGB(0x13, 0x17, 0x22));
		sc.Input[IN_ALERTS].Name = "08 Alerts on stages (Sierra only)"; sc.Input[IN_ALERTS].SetYesNo(0);
		sc.Input[IN_ALERT_NUM].Name = "08 Alert sound number (Sierra only)"; sc.Input[IN_ALERT_NUM].SetInt(1); sc.Input[IN_ALERT_NUM].SetIntLimits(1, 150);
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
	const bool fridayAsQ4 = sc.Input[IN_FRIDAY_Q4].GetYesNo() != 0;
	const int blockLimit = sc.Input[IN_BLOCK_LIMIT].GetInt();
	const bool showTriplets = sc.Input[IN_TRIPLETS].GetYesNo() != 0;
	const bool showRoots = sc.Input[IN_ROOTS].GetYesNo() != 0;
	const bool showNames = sc.Input[IN_NAMES].GetYesNo() != 0;
	bool rowOn[7];
	rowOn[0] = false;
	rowOn[MONTH] = sc.Input[IN_ROW_MONTHLY].GetYesNo() != 0;
	rowOn[WEEK] = sc.Input[IN_ROW_WEEKLY].GetYesNo() != 0;
	rowOn[DAY] = sc.Input[IN_ROW_DAILY].GetYesNo() != 0;
	rowOn[M90] = sc.Input[IN_ROW_90].GetYesNo() != 0;
	rowOn[MICRO] = sc.Input[IN_ROW_MICRO].GetYesNo() != 0;
	rowOn[NANO] = sc.Input[IN_ROW_NANO].GetYesNo() != 0;
	const COLORREF qCol[5] = { RGB(0x78, 0x7B, 0x86), sc.Input[IN_Q1].GetColor(), sc.Input[IN_Q2].GetColor(), sc.Input[IN_Q3].GetColor(), sc.Input[IN_Q4].GetColor() };
	const int peerAChart = sc.Input[IN_PEER_A_CHART].GetInt();
	const std::string peerAName = sc.Input[IN_PEER_A_NAME].GetString();
	const int peerBChart = sc.Input[IN_PEER_B_CHART].GetInt();
	const std::string peerBName = sc.Input[IN_PEER_B_NAME].GetString();
	const bool showSmt = sc.Input[IN_SHOW_SMT].GetYesNo() != 0;
	const bool showStages = sc.Input[IN_SHOW_STAGES].GetYesNo() != 0;
	bool smtOn[7] = { false, false, false, false, false, false, false };
	smtOn[NANO] = sc.Input[IN_SMT_NANO].GetYesNo() != 0;
	smtOn[MICRO] = sc.Input[IN_SMT_MICRO].GetYesNo() != 0;
	smtOn[M90] = sc.Input[IN_SMT_90].GetYesNo() != 0;
	smtOn[DAY] = sc.Input[IN_SMT_DAILY].GetYesNo() != 0;
	const int minStages = sc.Input[IN_MIN_STAGES].GetInt();
	const int swingTolerance = sc.Input[IN_SWING_TOL].GetInt();
	const int historyLimit = sc.Input[IN_HISTORY].GetInt();
	const COLORREF bull = sc.Input[IN_BULL].GetColor();
	const COLORREF bear = sc.Input[IN_BEAR].GetColor();
	const bool showOpen = sc.Input[IN_SHOW_OPEN].GetYesNo() != 0;
	const bool showStackNote = sc.Input[IN_STACK_NOTE].GetYesNo() != 0;
	const bool showLiquidity = sc.Input[IN_LIQ].GetYesNo() != 0;
	const COLORREF nameColor = sc.Input[IN_NAME_COLOR].GetColor();
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;
	const int alertNum = sc.Input[IN_ALERT_NUM].GetInt();

	int rowCount = 0;
	for (int k = MONTH; k <= NANO; ++k) if (rowOn[k]) ++rowCount;
	const double rowHeight = 96.0 / (std::max)(1, rowCount);
	const int64_t chartMs = (int64_t)sc.SecondsPerBar * 1000;
	const bool clockOk = sc.SecondsPerBar > 0 && sc.SecondsPerBar < 86400;
	const bool drawSmtLayer = clockOk && (showSmt || showStages);
	const COLORREF minorCol = RGB(0x64, 0x6B, 0x74);   // Pine color.new(#646B74, 17)
	const COLORREF laneBorder = RGB(0x6C, 0x73, 0x80);  // Pine color.new(#6C7380, 35)
	const COLORREF openCol = RGB(0x62, 0x68, 0x71);

	if (r_State == nullptr)
	{
		r_State = new State();
		static_cast<State*>(r_State)->store.Reset();
	}
	State& S = *static_cast<State*>(r_State);
	if (sc.UpdateStartIndex == 0)
		S.Reset();
	Store& st = S.store;
	Ny ny;
	ny.sc = &sc;
	ny.cache = &S.nyOff;

	// ---- peers (Pine request.security on other symbols -> other charts) ----
	const std::string chartSym = sc.Symbol.GetChars();
	SCGraphData pa, pb;
	SCDateTimeArray pat, pbt;
	int paN = 0, pbN = 0;
	std::string symA, symB;
	if (peerAChart > 0 && peerAChart != sc.ChartNumber)
	{
		sc.GetChartBaseData(peerAChart, pa);
		sc.GetChartDateTimeArray(peerAChart, pat);
		paN = pat.GetArraySize();
		symA = sc.GetChartSymbol(peerAChart).GetChars();
	}
	if (peerBChart > 0 && peerBChart != sc.ChartNumber)
	{
		sc.GetChartBaseData(peerBChart, pb);
		sc.GetChartDateTimeArray(peerBChart, pbt);
		pbN = pbt.GetArraySize();
		symB = sc.GetChartSymbol(peerBChart).GetChars();
	}
	const bool peerAUsable = paN > 0 && symA != chartSym;
	const bool peerBUsable = pbN > 0 && symB != chartSym && symB != symA && peerBChart != peerAChart;
	const std::string nameA = !peerAName.empty() ? peerAName : symA;   // Pine f_symbol(peerA)
	const std::string nameB = !peerBName.empty() ? peerBName : symB;
	auto peerAt = [&](int chartNum, SCGraphData& gd, SCDateTimeArray& dt, int n, int i, double& h, double& l) -> bool {
		int j = sc.GetContainingIndexForDateTimeIndex(chartNum, i);
		if (j < 0 || j >= n) return false;
		if (std::fabs(dt[j].GetAsDouble() - sc.BaseDateTimeIn[i].GetAsDouble()) > 0.5 / 86400.0) return false;   // gaps_on: same bar time only
		h = gd[SC_HIGH][j];
		l = gd[SC_LOW][j];
		return h != 0 || l != 0;
	};

	// ---- closed bars (Pine: if clockOk and barstate.isconfirmed) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = (std::max)(0, sc.UpdateStartIndex); i < sc.ArraySize; ++i)
	{
		sc.Subgraph[SG_FLOOR][i] = 0;
		sc.Subgraph[SG_CEILING][i] = 100;
	}
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		if (!clockOk)
			continue;
		const int64_t time = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC));
		const int64_t timeClose = time + chartMs;
		const double O = sc.Open[i], H = sc.High[i], L = sc.Low[i];
		double ah = NA_D, al = NA_D, bh = NA_D, bl = NA_D;
		const bool validA = peerAUsable && peerAt(peerAChart, pa, pat, paN, i, ah, al);
		const bool validB = peerBUsable && peerAt(peerBChart, pb, pbt, pbN, i, bh, bl);

		bool bullStage = false, bearStage = false, tripleStage = false;
		int visibleSlot = 0;
		for (int idx = MONTH; idx <= NANO; ++idx)
		{
			const Bounds B = GetBounds(ny, time, idx, fridayAsQ4);
			if (rowOn[idx])
			{
				// Pine updateLane()
				visibleSlot += 1;
				Lane& lane = S.lanes[idx - MONTH];
				const double top = visibleSlot * rowHeight;
				const double bottom = top - rowHeight * 0.90625;
				if (naT(lane.left) || lane.left != B.start)
				{
					if (lane.live >= 0)
						st.SetX2(lane.live, (std::min)(lane.finish, B.start));
					lane.left = B.start;
					lane.finish = B.finish;
					const std::string digits = showRoots ? Mark(ny, B.start, idx, fridayAsQ4) : std::string();
					const std::string caption = !showTriplets ? std::string() : !digits.empty() ? digits : Seq(ny, B.start, idx, fridayAsQ4);
					Obj v;
					v.kind = OK_BOX; v.overlay = false;
					v.x1 = B.start; v.x2 = (std::min)(timeClose, B.finish);
					v.y1 = top; v.y2 = bottom;
					v.fill = qCol[B.phase >= 1 && B.phase <= 4 ? B.phase : 0];
					v.transp = digits.empty() ? 73 : 10;
					v.col = laneBorder;
					v.text = caption;
					v.textCol = digits.empty() ? RGB(0x59, 0x61, 0x6B) : RGB(0xFF, 0xFF, 0xFF);
					lane.live = st.Alloc(v);
					if (lane.live >= 0)
						lane.boxes.push_back(lane.live);
					if ((int)lane.boxes.size() > blockLimit)
					{
						st.Free(lane.boxes.front());
						lane.boxes.pop_front();
					}
				}
				else
					st.SetX2(lane.live, (std::min)(timeClose, B.finish));
			}
			const bool showTier = drawSmtLayer && smtOn[idx];
			if (showTier || (showLiquidity && idx == M90))
			{
				Cycle& cy = S.cycles[idx - MONTH];
				const bool layerOk = chartMs <= (idx == NANO ? 337500 : idx == MICRO ? 1350000 : idx == M90 ? 5400000 : 21600000);
				const bool phaseOn = layerOk && B.phase > 0;
				// Pine tick()
				if (naT(cy.left) || B.start != cy.left)
				{
					cy.prevReady = cy.seeded;
					cy.seeded = !naT(cy.left) || B.start == time;
					cy.left = B.start;
					cy.ph = cy.hi; cy.pl = cy.lo; cy.phAt = cy.hiAt; cy.plAt = cy.loAt;
					cy.paHi = cy.aHi; cy.paLo = cy.aLo; cy.pbHi = cy.bHi; cy.pbLo = cy.bLo;
					cy.hi = cy.lo = cy.aHi = cy.aLo = cy.bHi = cy.bLo = NA_D;
					Keep(st, S.smtHistory, cy.bullInk, historyLimit);
					Keep(st, S.smtHistory, cy.bearInk, historyLimit);
					cy.bullInk = Ink();
					cy.bearInk = Ink();
				}
				if (phaseOn)
				{
					if (naD(cy.hi) || H > cy.hi) { cy.hi = H; cy.hiAt = time; }
					if (naD(cy.lo) || L < cy.lo) { cy.lo = L; cy.loAt = time; }
					if (validA)
					{
						cy.aHi = naD(cy.aHi) ? ah : (std::max)(ah, cy.aHi);
						cy.aLo = naD(cy.aLo) ? al : (std::min)(al, cy.aLo);
					}
					if (validB)
					{
						cy.bHi = naD(cy.bHi) ? bh : (std::max)(bh, cy.bHi);
						cy.bLo = naD(cy.bLo) ? bl : (std::min)(bl, cy.bLo);
					}
				}
				// Pine divergence()
				auto divergence = [&](bool isBull) -> std::string {
					std::string a, b;
					if (cy.prevReady && !naD(cy.ph) && !naD(cy.hi))
					{
						const bool chartTook = isBull ? cy.lo < cy.pl : cy.hi > cy.ph;
						if (validA && !naD(cy.paHi) && !naD(cy.aHi))
						{
							const bool peerTook = isBull ? cy.aLo < cy.paLo : cy.aHi > cy.paHi;
							a = chartTook != peerTook ? nameA : std::string();
						}
						if (validB && !naD(cy.pbHi) && !naD(cy.bHi))
						{
							const bool peerTook = isBull ? cy.bLo < cy.pbLo : cy.bHi > cy.pbHi;
							b = chartTook != peerTook ? nameB : std::string();
						}
					}
					return a.empty() ? b : b.empty() ? a : a + " + " + b;
				};
				cy.up = showTier && phaseOn ? divergence(true) : std::string();
				cy.dn = showTier && phaseOn ? divergence(false) : std::string();
				if (showTier && showSmt)
				{
					// Pine paint()
					for (int side = 0; side < 2; ++side)
					{
						const bool isBull = side == 0;
						Ink& item = isBull ? cy.bullInk : cy.bearInk;
						const std::string& peers = isBull ? cy.up : cy.dn;
						if (peers.empty())
							Erase(st, item);
						else
						{
							const bool major = idx <= M90;
							const COLORREF col = major ? (isBull ? bull : bear) : minorCol;
							const int64_t x1 = isBull ? cy.plAt : cy.phAt;
							const int64_t x2 = isBull ? cy.loAt : cy.hiAt;
							const double p1 = isBull ? cy.pl : cy.ph;
							const double p2 = isBull ? cy.lo : cy.hi;
							const int64_t labelX = x1 + (x2 - x1) / 2;
							const double labelY = (p1 + p2) / 2;
							std::string caption = std::string(idx == M90 ? "90m" : Name(idx)) + "  " + peers;
							const std::string digits = showRoots ? Mark(ny, x2, idx, fridayAsQ4) : std::string();
							if (!digits.empty()) caption += "\n" + digits;
							if (item.seg < 0)
							{
								item.seg = st.Alloc(MakeLine(x1, p1, x2, p2, col, major ? 0 : 2, 1, true));
								item.tag = st.Alloc(MakeLabel(labelX, labelY, caption, col, isBull ? (DT_CENTER | DT_TOP) : (DT_CENTER | DT_BOTTOM), true));
							}
							else
							{
								st.SetLine(item.seg, x1, p1, x2, p2);
								st.SetLabel(item.tag, labelX, labelY, caption);
							}
						}
					}
				}
			}
		}

		if (showStages)
		{
			// Pine f_stage()
			auto stage = [&](bool isBull, int64_t& anchor, std::string& names, int& count) {
				anchor = NA_T;
				for (int idx = DAY; idx <= NANO; ++idx)
				{
					const Cycle& cy = S.cycles[idx - MONTH];
					if (!(isBull ? cy.up : cy.dn).empty())
					{
						const int64_t stamp = isBull ? cy.loAt : cy.hiAt;
						anchor = naT(anchor) ? stamp : (std::max)(stamp, anchor);
					}
				}
				names.clear();
				count = 0;
				if (!naT(anchor))
				{
					for (int idx = NANO; idx >= DAY; --idx)
					{
						const Cycle& cy = S.cycles[idx - MONTH];
						const int64_t stamp = isBull ? cy.loAt : cy.hiAt;
						const std::string& tierPeers = isBull ? cy.up : cy.dn;
						if (!tierPeers.empty() && std::llabs(stamp - anchor) <= swingTolerance * chartMs)
						{
							// (matched peer names feed only the Pine tooltip)
							const std::string tier = idx == MICRO ? "Mic" : idx == M90 ? "90m" : Name(idx);
							names += (names.empty() ? "" : "+") + tier;
							count += 1;
						}
					}
				}
			};
			int64_t upAt, dnAt; std::string upNames, dnNames; int upCount, dnCount;
			stage(true, upAt, upNames, upCount);
			stage(false, dnAt, dnNames, dnCount);
			bullStage = upCount >= minStages && (naT(S.lastBullAnchor) || upAt - S.lastBullAnchor > swingTolerance * chartMs || upNames != S.lastBullStack);
			bearStage = dnCount >= minStages && (naT(S.lastBearAnchor) || dnAt - S.lastBearAnchor > swingTolerance * chartMs || dnNames != S.lastBearStack);
			auto stagePaint = [&](bool isBull, const std::string& names, int count) {
				const double y = isBull ? L : H;
				const COLORREF col = isBull ? bull : bear;
				const int64_t edge = time + chartMs * 6;
				Ink item;
				item.seg = st.Alloc(MakeLine(time, y, edge, y, col, count >= 2 ? 0 : 1, 1, true));
				item.tag = st.Alloc(MakeLabel(edge, y, names + (isBull ? " \xE2\x96\xB2" : " \xE2\x96\xBC"), col, DT_LEFT | DT_VCENTER, true));
				Keep(st, S.stageHistory, item, 36);
			};
			if (bullStage) { stagePaint(true, upNames, upCount); S.lastBullAnchor = upAt; S.lastBullStack = upNames; }
			if (bearStage) { stagePaint(false, dnNames, dnCount); S.lastBearAnchor = dnAt; S.lastBearStack = dnNames; }
		}

		const Bounds B90 = GetBounds(ny, time, M90, fridayAsQ4);
		const int64_t to90 = B90.trueT;
		if (showOpen && time <= to90 && timeClose > to90 && (naT(S.openStamp) || S.openStamp != to90))
		{
			S.openStamp = to90;
			if (S.trueOpen >= 0) { st.Free(S.trueOpen); S.trueOpen = -1; }
			if (S.trueTag >= 0) { st.Free(S.trueTag); S.trueTag = -1; }
			S.trueOpen = st.Alloc(MakeLine(time, O, timeClose, O, openCol, 2, 1, true));
			S.trueTag = st.Alloc(MakeLabel(timeClose, O, "T90mO", openCol, DT_LEFT | DT_VCENTER, true));
		}
		if (S.trueOpen >= 0)
		{
			st.SetX2(S.trueOpen, timeClose + chartMs * 8);
			st.SetX1(S.trueTag, timeClose + chartMs * 8);
		}
		if (showLiquidity && chartMs <= 5400000 && (naT(S.priorQuarter) || B90.start != S.priorQuarter))
		{
			S.priorQuarter = B90.start;
			const Cycle& c90 = S.cycles[M90 - MONTH];
			if (S.previousHigh >= 0) { st.Free(S.previousHigh); S.previousHigh = -1; }
			if (S.previousLow >= 0) { st.Free(S.previousLow); S.previousLow = -1; }
			if (!naD(c90.ph))
			{
				S.previousHigh = st.Alloc(MakeLine(c90.phAt, c90.ph, B90.finish, c90.ph, bear, 2, 1, true));
				S.previousLow = st.Alloc(MakeLine(c90.plAt, c90.pl, B90.finish, c90.pl, bull, 2, 1, true));
			}
		}
		if (showStackNote && chartMs <= 337500)
		{
			const Bounds BN = GetBounds(ny, time, NANO, fridayAsQ4);
			if (naT(S.lastNanoStart) || BN.start != S.lastNanoStart)
			{
				S.lastNanoStart = BN.start;
				const std::string digits = Mark(ny, BN.start, NANO, fridayAsQ4);
				tripleStage = digits.size() == 3 && S.lastNanoMark != digits;
				S.lastNanoMark = digits;
				if (tripleStage)
				{
					const int64_t edge = time + chartMs * 14;
					Ink item;
					item.seg = st.Alloc(MakeLine(time, L, edge, L, bear, 0, 1, true));
					item.tag = st.Alloc(MakeLabel(edge, L, digits + "\nSequence Of Sequences", bear, DT_CENTER | DT_TOP, true));
					Keep(st, S.stageHistory, item, 36);
				}
			}
		}

		// alertcondition(): live bar closes only
		if (alertsOn && sc.UpdateStartIndex != 0 && i == lastClosed && (bullStage || bearStage || tripleStage))
		{
			std::string msg;
			const std::string sym = chartSym;
			if (bullStage) msg += "Bullish quarter SSMT stage on " + sym + ". ";
			if (bearStage) msg += "Bearish quarter SSMT stage on " + sym + ". ";
			if (tripleStage) msg += "Three adjacent clock tiers share a 3, 6 or 9 root on " + sym + ".";
			sc.SetAlert(alertNum, i, SCString(msg.c_str()));
		}
	}

	// ---- HideStudy ----
	const int lineBase = 75000000 + SITE_INDEX * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		r_PreviousHideState = 1;
		r_UsedNames = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };
	auto del = [&](int slot) { sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + slot); };
	auto textTool = [&](int slot, int64_t x, double y, const std::string& text, COLORREF c, int align, int region) {
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + slot;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = region;
		t.BeginDateTime = toChart(x);
		t.BeginValue = y;
		t.Text = text.c_str();
		t.Color = c;
		t.FontSize = 7;   // size.tiny
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		t.TextAlignment = align;
		sc.UseTool(t);
	};
	auto emit = [&](int s) {
		const Obj& v = st.o[s];
		const int region = v.overlay ? 0 : sc.GraphRegion;
		if (v.kind == OK_LINE)
		{
			s_UseTool t;
			t.Clear();
			t.ChartNumber = sc.ChartNumber;
			t.DrawingType = DRAWING_LINE;
			t.LineNumber = lineBase + SLOT_OBJ + s;
			t.AddMethod = UTAM_ADD_OR_ADJUST;
			t.AddAsUserDrawnDrawing = 0;
			t.Region = region;
			t.BeginDateTime = toChart(v.x1);
			t.EndDateTime = toChart(v.x2);
			t.BeginValue = v.y1;
			t.EndValue = v.y2;
			t.Color = v.col;
			t.LineWidth = v.width;
			t.LineStyle = (SubgraphLineStyles)(v.style == 0 ? LINESTYLE_SOLID : v.style == 1 ? LINESTYLE_DASH : LINESTYLE_DOT);
			sc.UseTool(t);
		}
		else if (v.kind == OK_LABEL)
			textTool(SLOT_OBJ + s, v.x1, v.y1, v.text, v.textCol, v.align, region);
		else if (v.kind == OK_BOX)
		{
			s_UseTool t;
			t.Clear();
			t.ChartNumber = sc.ChartNumber;
			t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
			t.LineNumber = lineBase + SLOT_OBJ + s;
			t.AddMethod = UTAM_ADD_OR_ADJUST;
			t.AddAsUserDrawnDrawing = 0;
			t.Region = region;
			t.BeginDateTime = toChart(v.x1);
			t.EndDateTime = toChart(v.x2);
			t.BeginValue = v.y1;
			t.EndValue = v.y2;
			t.Color = v.col;
			t.SecondaryColor = v.fill;
			t.TransparencyLevel = v.transp;
			t.LineWidth = 1;
			sc.UseTool(t);
			if (!v.text.empty())
				textTool(SLOT_OBJ_TEXT + s, v.x1 + (v.x2 - v.x1) / 2, (v.y1 + v.y2) / 2, v.text, v.textCol, DT_CENTER | DT_VCENTER, region);
			else
				del(SLOT_OBJ_TEXT + s);
		}
	};

	// ---- retained objects: full re-send or changes only ----
	const bool fullPass = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	if (fullPass)
	{
		for (int s = 0; s < OBJ_MAX; ++s)
		{
			if (st.o[s].kind != OK_NONE)
				emit(s);
			else
			{
				del(SLOT_OBJ + s);
				del(SLOT_OBJ_TEXT + s);
			}
			st.o[s].dirty = false;
		}
		st.pendingDel.clear();
	}
	else
	{
		for (int s : st.pendingDel)
		{
			del(SLOT_OBJ + s);
			del(SLOT_OBJ_TEXT + s);
		}
		st.pendingDel.clear();
		for (int s = 0; s < OBJ_MAX; ++s)
		{
			if (st.o[s].dirty)
			{
				if (st.o[s].kind != OK_NONE) emit(s);
				st.o[s].dirty = false;
			}
		}
	}

	// ---- lane names (Pine: label at max(first box left, left visible bar)) ----
	int usedNames = 0;
	if (clockOk && showNames && sc.ArraySize > 0)
	{
		const int firstVis = (std::min)(sc.ArraySize - 1, (std::max)(0, sc.IndexOfFirstVisibleBar));
		const int64_t leftVisible = UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[firstVis], TIMEZONE_UTC));
		int slot = 0;
		for (int idx = MONTH; idx <= NANO; ++idx)
		{
			if (!rowOn[idx]) continue;
			slot += 1;
			const Lane& lane = S.lanes[idx - MONTH];
			if (lane.boxes.empty()) continue;
			const double top = slot * rowHeight;
			const double bottom = top - rowHeight * 0.90625;
			const int64_t x = (std::max)(st.o[lane.boxes.front()].x1, leftVisible);
			textTool(SLOT_NAMES + usedNames, x, (top + bottom) / 2, Name(idx), nameColor, DT_LEFT | DT_VCENTER, sc.GraphRegion);
			++usedNames;
		}
	}
	{
		const int to = fullPass ? 6 : (std::min)(r_UsedNames, 6);
		for (int k = usedNames; k < to; ++k)
			del(SLOT_NAMES + k);
		r_UsedNames = usedNames;
	}
}
