#include "sierrachart.h"
SCDLLName("HTF Power of Three+ z1.1")

/*
  HTF Power of Three+  -  Sierra Chart ACSIL port, version z1.1

  Original: "HTF Power of Three+" (short title "HTF PO3+") Pine Script v6
            indicator by arleay (X: @arleaynt).
  Source:   pinescript/htf-power-of-three/htf-power-of-three.pine in this repository.
  License:  No license notice in the original; credit to arleay (@arleaynt).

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
                       - On charts that use Sierra's evening session, the
                         higher-timeframe candles now start at the evening
                         session start, where Sierra begins the trading day.
                         Charts without an evening session are unchanged.

  How the port maps the Pine script
    - Closed chart bars are ingested once each into the PO3, weekly and intra
      candle lists (Pine `ingest`). The forming last bar is ingested on a copy on
      every update, like Pine's realtime rollback, so it never commits twice.
    - The drawing pass (Pine `barstate.islast` canvas) rebuilds all candles,
      projections, dealing range, volume bars and info text on every update.
      Bar-index coordinates to the right of the last bar become times of
      future bars (last bar time + n * bar length), as Pine's f_at does.
    - Pine's own canvas caps are kept (480 lines, 280 boxes, 480 labels; the
      invisible tooltip anchor labels still count toward the label cap).

  Differences from the Pine version
    - Timeframes are picked from a list (Pine input.timeframe). Without "Use NY
      midnight", Pine takes the exchange periods time(tf) / time_close(tf); the
      port builds them from Sierra's trading day and the chart session times
      (Session Times in Chart Settings): intraday periods start at the session
      start, a day is one trading day, a week runs Monday..Friday trading days
      (finish = Friday session end), a month is its calendar trading days. For
      day / week / month periods in that mode a bar is always taken as inside
      (the "cross PO3 boundaries" warning only covers intraday periods).
      The evening session (second session times) is not considered.
    - Time zone is a list (New York, Chicago, UTC) instead of free text.
    - Intra candles below the chart timeframe (Pine request.security_lower_tf)
      cannot be built from the chart's own bars; they are not drawn and the
      Pine warning "No lower-timeframe history available" is shown. Use a chart
      timeframe at or below the intra timeframe.
    - Colours with transparency on lines and text (projection, open, range
      quarter, weekly open colours) are drawn at full colour; Sierra lines and
      text have no alpha. Box fills keep transparency: one input for both
      session gap colours and one for both volume colours (the input limit of
      128 does not leave room for one per colour; Pine defaults are equal).
    - Weekday groups are text inputs ("Mon,Tue,Wed,Thu" style) instead of ten
      check boxes, for the same input limit.
    - Tooltips (candle OHLC notes) are dropped; the invisible anchor labels are
      not drawn.
    - Info table and warning are fixed-position monospace text drawings: one
      text size (the larger countdown size is not available), no frame, no
      background (Pine default background is fully transparent). The warning
      uses the info text colour (Pine used chart.fg_color).
    - Countdown uses the last bar's close time (Pine's historical branch); in
      realtime Pine uses the clock, so it can differ by up to one bar.
    - Range units: "Pips" uses 10 x tick size (Pine's non-forex rule; the forex
      0.0001 / 0.01 rule needs syminfo.type). "Price" shows a currency label
      input (Pine syminfo.currency).
    - Volume is always available in Sierra (Pine "missing volume" never true).
    - Drawings to the right of the last bar need enough right side fill space
      (Chart Settings) to be visible.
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
#include <cctype>

namespace po3_z11 {

const int64_t NA_T = INT64_MIN;
const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naT(int64_t t) { return t == NA_T; }
inline bool naD(double v) { return std::isnan(v); }

const int64_t SEC = 1000;
const int64_t MIN_MS = 60000;
const int64_t HOUR_MS = 3600000;
const int64_t DAY_MS = 86400000;

inline int64_t FloorDiv(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) --q; return q; }
inline int64_t Mod(int64_t a, int64_t b) { int64_t m = a % b; return m < 0 ? m + b : m; }

// ---------- civil calendar on "local ms" (milliseconds as if the local clock were UTC) ----------
static int64_t DaysFromCivil(int64_t y, int m, int d)
{
	y -= m <= 2;
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const int64_t yoe = y - era * 400;
	const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
	const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}
static void CivilFromDays(int64_t z, int& y, int& m, int& d)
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
// Pine dayofweek: 1 = Sunday ... 7 = Saturday
inline int PineDow(int64_t localMs) { return (int)Mod(FloorDiv(localMs, DAY_MS) + 4, 7) + 1; }

inline int64_t MsFromSerial(double v) { return (int64_t)std::llround((v - 25569.0) * 86400000.0); }
inline SCDateTime SCFromUtcMs(int64_t ms) { return SCDateTime(25569.0 + (double)ms / 86400000.0); }
inline int64_t UtcMsFromSC(const SCDateTime& utc)
{
	return ((int64_t)(utc.GetDate() - 25569) * 86400 + utc.GetTimeInSeconds()) * 1000;
}

// UTC offset caches. Offsets only change on whole hours, so one conversion per hour is exact.
struct TzCache { int64_t key = INT64_MIN; int64_t off = 0; };

struct Clock
{
	SCStudyInterfaceRef sc;
	TimeZonesEnum tz;
	TzCache& zc;   // display / calendar zone
	TzCache& cc;   // chart zone

	int64_t ZoneOff(int64_t utc)
	{
		const int64_t k = FloorDiv(utc, HOUR_MS);
		if (k != zc.key)
		{
			SCDateTime ch = sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(utc), TIMEZONE_UTC);
			SCDateTime loc = sc.ConvertDateTimeFromChartTimeZone(ch, tz);
			zc.off = std::llround((double)(MsFromSerial(loc.GetAsDouble()) - utc) / 1000.0) * 1000;
			zc.key = k;
		}
		return zc.off;
	}
	int64_t ChartOff(int64_t utc)
	{
		const int64_t k = FloorDiv(utc, HOUR_MS);
		if (k != cc.key)
		{
			SCDateTime ch = sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(utc), TIMEZONE_UTC);
			cc.off = std::llround((double)(MsFromSerial(ch.GetAsDouble()) - utc) / 1000.0) * 1000;
			cc.key = k;
		}
		return cc.off;
	}
	int64_t Local(int64_t utc) { return utc + ZoneOff(utc); }
	int64_t FromLocal(int64_t loc) { int64_t u = loc - ZoneOff(loc); return loc - ZoneOff(u); }
	int64_t FromChartLocal(int64_t loc) { int64_t u = loc - ChartOff(loc); return loc - ChartOff(u); }
	// Pine timestamp(zone, y, m, d, hh, mm); day overflow rolls over like Pine
	int64_t Stamp(int y, int m, int d, int hh, int mm)
	{
		int64_t days = DaysFromCivil(y, m, 1) + (d - 1);
		return FromLocal(days * DAY_MS + hh * HOUR_MS + mm * MIN_MS);
	}
	int64_t LocalDays(int64_t utc) { return FloorDiv(Local(utc), DAY_MS); }
	// Pine f_midnight(stamp, dayShift)
	int64_t Midnight(int64_t stamp, int shift) { return FromLocal((LocalDays(stamp) + shift) * DAY_MS); }
};

// ---------- timeframes ----------
enum { TK_MIN = 0, TK_DAY, TK_WEEK, TK_MONTH };
struct Tf { int kind = TK_DAY; int n = 1; double seconds = 86400; std::string raw = "D"; std::string label = "1D"; };

static const char* TF_LIST = "1;3;5;10;15;30;45;60;90;120;180;240;360;480;720;D;2D;3D;W;2W;M;3M;6M;12M";
static Tf TfFromIndex(int idx)
{
	static const char* RAW[] = { "1", "3", "5", "10", "15", "30", "45", "60", "90", "120", "180", "240", "360", "480", "720", "D", "2D", "3D", "W", "2W", "M", "3M", "6M", "12M" };
	const int n = (int)(sizeof(RAW) / sizeof(RAW[0]));
	idx = (std::min)(n - 1, (std::max)(0, idx));
	Tf t;
	t.raw = RAW[idx];
	const char last = t.raw.back();
	if (last >= '0' && last <= '9')
	{
		t.kind = TK_MIN; t.n = std::atoi(t.raw.c_str()); t.seconds = t.n * 60.0;
		t.label = t.n >= 60 && t.n % 60 == 0 ? std::to_string(t.n / 60) + "H" : t.raw + "m";
	}
	else
	{
		int k = t.raw.size() > 1 ? std::atoi(t.raw.substr(0, t.raw.size() - 1).c_str()) : 1;
		if (k <= 0) k = 1;
		t.n = k;
		t.kind = last == 'D' ? TK_DAY : last == 'W' ? TK_WEEK : TK_MONTH;
		t.seconds = t.kind == TK_DAY ? 86400.0 * k : t.kind == TK_WEEK ? 604800.0 * k : 2628000.0 * k;
		// Pine f_tf: "D" -> "1D", "W" -> "1W", "M" -> "1M", others as typed
		t.label = t.raw.size() == 1 ? "1" + t.raw : t.raw;
	}
	return t;
}

struct Candle
{
	int64_t key = 0, finish = 0, first = 0, last = 0, hiStamp = 0, loStamp = 0;
	int slot = 0;
	double o = 0, h = 0, l = 0, c = 0, v = 0;
	bool missingVolume = false, partial = false;
	std::string name;
};

// Pine method ingest
static void Ingest(std::deque<Candle>& cs, int64_t key, int64_t finish, int slot, const std::string& name, int64_t stamp, int64_t closeStamp,
	double op, double hi, double lo, double cl, double vol, bool partial, size_t capacity)
{
	int index = -1;
	if (!cs.empty())
	{
		const int lo_ = (std::max)(0, (int)cs.size() - 12);
		for (int i = (int)cs.size() - 1; i >= lo_; --i)
			if (cs[i].key == key && cs[i].slot == slot) { index = i; break; }
	}
	if (index < 0)
	{
		Candle c;
		c.key = key; c.finish = finish; c.first = stamp; c.last = closeStamp; c.hiStamp = stamp; c.loStamp = stamp; c.slot = slot;
		c.o = op; c.h = hi; c.l = lo; c.c = cl; c.v = naD(vol) ? 0 : vol; c.missingVolume = naD(vol); c.partial = partial; c.name = name;
		cs.push_back(c);
	}
	else
	{
		Candle c = cs[index];
		if (hi > c.h) { c.h = hi; c.hiStamp = stamp; }
		if (lo < c.l) { c.l = lo; c.loStamp = stamp; }
		c.c = cl;
		c.v += naD(vol) ? 0 : vol;
		c.missingVolume = c.missingVolume || naD(vol);
		c.last = closeStamp;
		c.partial = c.partial || partial;
		if (index != (int)cs.size() - 1)
		{
			cs.erase(cs.begin() + index);
			cs.push_back(c);
		}
		else
			cs[index] = c;
	}
	while (cs.size() > capacity) cs.pop_front();
}

struct State
{
	std::deque<Candle> mainC, intraC, weekC;
	int64_t firstLoaded = NA_T;
	bool cutBoundary = false;
	int lastDone = -1;
	TzCache zc, cc;
	void Reset()
	{
		mainC.clear(); intraC.clear(); weekC.clear();
		firstLoaded = NA_T; cutBoundary = false; lastDone = -1;
		zc = TzCache(); cc = TzCache();
	}
};

struct Period { int64_t first = 0, finish = 0; bool loose = false; };

struct Cfg
{
	Tf mainTf, intraTf, weekTf;
	bool nyMidnight;
	int mode;   // 0 Timeframe, 1 Macros, 2 Session, 3 Day of the week
	bool weeklyProfile, showIntra, validMain, validIntra;
	bool sUse[3]; int sH1[3], sM1[3], sH2[3], sM2[3];
	bool d1[7], d2[7];   // index by Pine dayofweek (2 = Mon .. 6 = Fri)
	int startTime1, endTime1;
	double chartSeconds;
};

// Exchange period (Pine time(tf) / time_close(tf)) from Sierra trading day + session times
static Period ExchPeriod(Clock& ck, const Cfg& g, const Tf& tf, int tradeDate, int64_t t)
{
	auto sessStart = [&](int64_t date) -> int64_t {
		double v = (double)date + g.startTime1 / 86400.0 - (g.startTime1 > g.endTime1 ? 1.0 : 0.0);
		return ck.FromChartLocal(MsFromSerial(v));
	};
	auto sessEnd = [&](int64_t date) -> int64_t {
		double v = (double)date + (g.endTime1 + 1) / 86400.0;
		return ck.FromChartLocal(MsFromSerial(v));
	};
	Period p;
	if (tf.kind == TK_MIN)
	{
		const int64_t s = sessStart(tradeDate), e = sessEnd(tradeDate);
		const int64_t len = (int64_t)tf.n * MIN_MS;
		p.first = s + FloorDiv(t - s, len) * len;
		p.finish = p.first + len;
		if (e > p.first && p.finish > e) p.finish = e;
	}
	else if (tf.kind == TK_DAY)
	{
		const int64_t base = tradeDate - Mod(tradeDate, tf.n);
		p.first = sessStart(base); p.finish = sessEnd(base + tf.n - 1); p.loose = true;
	}
	else if (tf.kind == TK_WEEK)
	{
		const int64_t unixDays = tradeDate - 25569;
		const int dow0 = (int)Mod(unixDays + 4, 7);   // 0 = Sunday
		const int64_t monday = tradeDate - ((dow0 + 6) % 7);
		const int64_t wk = FloorDiv(monday - 25569 - 4, 7);   // Monday-based week serial
		const int64_t m0 = monday - 7 * Mod(wk, tf.n);
		p.first = sessStart(m0); p.finish = sessEnd(m0 + 7 * (tf.n - 1) + 4); p.loose = true;
	}
	else
	{
		int y, m, d;
		CivilFromDays(tradeDate - 25569, y, m, d);
		const int64_t monthNumber = (int64_t)(y - 1970) * 12 + m - 1;
		const int64_t grp = FloorDiv(monthNumber, tf.n) * tf.n;
		const int64_t f0 = DaysFromCivil(1970 + FloorDiv(grp, 12), (int)Mod(grp, 12) + 1, 1) + 25569;
		const int64_t f1 = DaysFromCivil(1970 + FloorDiv(grp + tf.n, 12), (int)Mod(grp + tf.n, 12) + 1, 1) + 25569;
		p.first = sessStart(f0); p.finish = sessEnd(f1 - 1); p.loose = true;
	}
	return p;
}

// Pine f_period
static Period PeriodOf(Clock& ck, const Cfg& g, int64_t stamp, const Tf& tf, const Period& exch)
{
	Period p = exch;
	if (g.nyMidnight)
	{
		p.loose = false;
		if (tf.seconds < 86400)
		{
			const int64_t midnight = ck.Midnight(stamp, 0);
			const int64_t length = (int64_t)(tf.seconds * 1000);
			p.first = midnight + FloorDiv(stamp - midnight, length) * length;
			p.finish = (std::min)(p.first + length, ck.Midnight(stamp, 1));
		}
		else if (tf.kind == TK_MONTH)
		{
			int y, m, d;
			CivilFromDays(ck.LocalDays(stamp), y, m, d);
			const int64_t monthNumber = (int64_t)(y - 1970) * 12 + m - 1;
			const int64_t grp = FloorDiv(monthNumber, tf.n) * tf.n;
			p.first = ck.Stamp((int)(1970 + FloorDiv(grp, 12)), (int)Mod(grp, 12) + 1, 1, 0, 0);
			p.finish = ck.Stamp((int)(1970 + FloorDiv(grp + tf.n, 12)), (int)Mod(grp + tf.n, 12) + 1, 1, 0, 0);
		}
		else if (tf.kind == TK_WEEK)
		{
			const int weekday = PineDow(ck.Local(stamp));
			const int back = weekday == 1 ? 6 : weekday - 2;
			const int64_t monday = ck.Midnight(stamp, -back);
			const int64_t epochMonday = ck.Stamp(1970, 1, 5, 0, 0);
			const int64_t serial = std::llround((double)(monday - epochMonday) / 604800000.0);
			const int64_t offset = serial % tf.n;   // Pine % keeps the sign of the dividend
			p.first = ck.Midnight(stamp, (int)(-back - offset * 7));
			p.finish = ck.FromLocal((ck.LocalDays(p.first) + 7 * tf.n) * DAY_MS);
		}
		else
		{
			const int days = (std::max)(1, (int)std::llround(tf.seconds / 86400.0));
			const int64_t midnight = ck.Midnight(stamp, 0);
			const int64_t epochDay = ck.Stamp(1970, 1, 1, 0, 0);
			const int64_t serial = std::llround((double)(midnight - epochDay) / 86400000.0);
			const int64_t offset = serial % days;
			p.first = ck.Midnight(stamp, (int)(-offset));
			p.finish = ck.FromLocal((ck.LocalDays(p.first) + days) * DAY_MS);
		}
	}
	return p;
}

struct Window { int64_t first = 0, finish = 0; int slot = 0; std::string name; bool included = true; bool loose = false; };

// Pine f_window
static Window WindowOf(Clock& ck, const Cfg& g, int64_t stamp, const Period& exchMain)
{
	const Period pp = PeriodOf(ck, g, stamp, g.mainTf, exchMain);
	Window w;
	w.first = pp.first; w.finish = pp.finish; w.loose = pp.loose;
	w.name = g.mainTf.label;
	if (g.mode == 1)
	{
		const int64_t loc = ck.Local(stamp);
		const int minuteNow = (int)Mod(FloorDiv(loc, MIN_MS), 60);
		w.included = minuteNow >= 50 || minuteNow < 10;
		// Quirk kept: before xx:10 the window starts at xx:00, not at the previous xx:50
		w.first = FloorDiv(stamp, MIN_MS) * MIN_MS - (int64_t)(minuteNow >= 50 ? minuteNow - 50 : minuteNow) * MIN_MS;
		w.finish = w.first + 600000;
		w.name = "Macro";
		w.loose = false;
	}
	else if (g.mode == 2)
	{
		w.included = false;
		w.loose = false;
		const int64_t ld = ck.LocalDays(stamp);
		for (int i = 0; i < 3; ++i)
		{
			// Pine f_session
			int y, m, d;
			CivilFromDays(ld, y, m, d);
			int64_t first = ck.Stamp(y, m, d, g.sH1[i], g.sM1[i]);
			if (stamp < first) first = ck.Stamp(y, m, d - 1, g.sH1[i], g.sM1[i]);
			const bool overnight = g.sH2[i] * 60 + g.sM2[i] <= g.sH1[i] * 60 + g.sM1[i];
			int fy, fm, fd;
			CivilFromDays(ck.LocalDays(first), fy, fm, fd);
			const int64_t finish = ck.Stamp(fy, fm, fd + (overnight ? 1 : 0), g.sH2[i], g.sM2[i]);
			const bool inside = stamp >= first && stamp < finish;
			if (!w.included && g.sUse[i] && inside)
			{
				w.first = first; w.finish = finish; w.slot = i + 1;
				w.name = "Session " + std::to_string(w.slot);
				w.included = true;
			}
		}
	}
	else if (g.mode == 3)
	{
		w.loose = false;
		const int weekday = PineDow(ck.Local(stamp));
		auto sel = [&](int day, bool second) -> bool { return day >= 2 && day <= 6 ? (second ? g.d2[day] : g.d1[day]) : false; };
		w.slot = sel(weekday, false) ? 1 : sel(weekday, true) ? 2 : 0;
		w.included = w.slot != 0;
		const int back = weekday == 1 ? 6 : weekday - 2;
		int earliest = 6, latest = 0;
		for (int day = 2; day <= 6; ++day)
			if (sel(day, w.slot == 2)) { earliest = (std::min)(earliest, day); latest = (std::max)(latest, day); }
		w.first = ck.Midnight(stamp, -back + earliest - 2);
		w.finish = ck.Midnight(stamp, -back + latest - 1);
		w.name = "DOTW " + std::to_string(w.slot);
	}
	return w;
}

// Ingest one chart bar into the candle lists (body of `if validMain`)
static void IngestBar(State& S, Clock& ck, const Cfg& g, int tradeDate, int64_t t, int64_t tc, double O, double H, double L, double C, double V)
{
	if (!g.validMain) return;
	const Period exMain = ExchPeriod(ck, g, g.mainTf, tradeDate, t);
	const Window w = WindowOf(ck, g, t, exMain);
	if (w.included)
	{
		if (w.loose || (t >= w.first && tc <= w.finish))
			Ingest(S.mainC, w.first, w.finish, w.slot, w.name, t, tc, O, H, L, C, V, w.first < S.firstLoaded, 160);
		else
			S.cutBoundary = true;
	}
	if (g.weeklyProfile)
	{
		const Period wk = PeriodOf(ck, g, t, g.weekTf, ExchPeriod(ck, g, g.weekTf, tradeDate, t));
		if (wk.loose || (t >= wk.first && tc <= wk.finish))
			Ingest(S.weekC, wk.first, wk.finish, 0, "1W", t, tc, O, H, L, C, V, wk.first < S.firstLoaded, 8);
		else
			S.cutBoundary = true;
	}
	if (g.showIntra && g.validIntra)
	{
		if (g.intraTf.seconds >= g.chartSeconds)
		{
			const Period ip = PeriodOf(ck, g, t, g.intraTf, ExchPeriod(ck, g, g.intraTf, tradeDate, t));
			const int64_t first = (std::max)(ip.first, w.first);
			const int64_t finish = (std::min)(ip.finish, w.finish);
			const bool insideI = ip.loose || (t >= ip.first && tc <= ip.finish);
			const bool insideW = w.loose || (t >= w.first && tc <= w.finish);
			if (w.included && insideI && insideW)
				Ingest(S.intraC, first, finish, w.slot, g.intraTf.label, t, tc, O, H, L, C, V, first < S.firstLoaded, 256);
			else if (w.included)
				S.cutBoundary = true;
		}
		// else: request.security_lower_tf is not available (see header)
	}
}

// ---------- canvas (Pine Canvas with its caps) ----------
struct CLine { int64_t x1, x2; double y1, y2; COLORREF c; int st; int w; bool vertical; };
struct CBox { int64_t x1, x2; double top, bot; COLORREF fill; int transp; COLORREF border; bool hasBorder; };
struct CLabel { int64_t x; double y; std::string txt; COLORREF c; int align; int size; };

enum { LS_SOLID = 0, LS_DOTTED, LS_DASHED };
enum { AL_LEFT = 0, AL_UP };

struct Canvas
{
	std::vector<CLine> lines;
	std::vector<CBox> boxes;
	std::vector<CLabel> labels;
	int ln = 0, bx = 0, lb = 0;
};

static std::string Two(int v) { char b[8]; snprintf(b, sizeof(b), "%02d", v); return b; }

} // namespace po3_z11

// ---------- inputs / slots ----------

enum InputIndex
{
	IN_PO3_TF = 0, IN_NY_MIDNIGHT, IN_CANDLE_COUNT, IN_ZONE,
	IN_BAR_STYLE, IN_HIDE_PO3, IN_CANDLE_SIZE, IN_CANDLE_OFFSET, IN_CANDLE_GAP, IN_BULL_BODY, IN_BEAR_BODY, IN_BULL_BORDER, IN_BEAR_BORDER,
	IN_BULL_WICK, IN_BEAR_WICK, IN_BULL_BAR, IN_BEAR_BAR, IN_WICK_WIDTH, IN_SHOW_TIME, IN_TIME_FORMAT, IN_TIME_COLOR, IN_LABEL_SIZE,
	IN_SHOW_INTRA, IN_INTRA_TF, IN_INTRA_SIZE, IN_INTRA_SIDE, IN_INTRA_GAP, IN_MAX_INTRA, IN_INTRA_TIME, IN_INTRA_TIME_FMT, IN_INTRA_TIME_COLOR,
	IN_INTRA_OPEN, IN_INTRA_OPEN_COLOR, IN_INTRA_OPEN_STYLE, IN_INTRA_OPEN_WIDTH,
	IN_LIVE_PRICES, IN_PRICE_COLOR, IN_LIVE_OPEN, IN_LIVE_OPEN_COLOR, IN_LIVE_OPEN_STYLE, IN_LIVE_OPEN_WIDTH, IN_LIVE_HL, IN_LIVE_HL_COLOR, IN_LIVE_HL_STYLE, IN_LIVE_HL_WIDTH,
	IN_PAST_TIME, IN_PAST_TIME_COLOR, IN_PAST_TIME_STYLE, IN_PAST_TIME_WIDTH, IN_PAST_OPEN, IN_PAST_OPEN_COLOR, IN_PAST_OPEN_STYLE, IN_PAST_OPEN_WIDTH,
	IN_PAST_HL, IN_PAST_HL_COLOR, IN_PAST_HL_STYLE, IN_PAST_HL_WIDTH, IN_PAST_EQ, IN_PAST_EQ_COLOR, IN_PAST_EQ_STYLE, IN_PAST_EQ_WIDTH, IN_EQ_TYPE,
	IN_SHOW_RANGE, IN_RANGE_LABELS, IN_SYNC_RANGE, IN_RANGE_COUNT, IN_EXTEND_OPENS, IN_EXT_COLOR, IN_EXT_STYLE, IN_RH_COLOR, IN_RH_STYLE, IN_RL_COLOR, IN_RL_STYLE,
	IN_REQ_COLOR, IN_REQ_STYLE, IN_RQ_COLOR, IN_RQ_STYLE, IN_RANGE_WIDTH,
	IN_WEEKLY, IN_WEEKLY_SIZE, IN_WEEKLY_OFFSET, IN_WEEKLY_OPEN, IN_WO_COLOR, IN_WO_STYLE, IN_WO_WIDTH,
	IN_SHOW_VOLUME, IN_SHOW_INTRA_VOLUME, IN_SHOW_VOLUME_MA, IN_VOLUME_LENGTH, IN_VOLUME_MA_COLOR, IN_VOLUME_POS, IN_VOLUME_HEIGHT, IN_VOLUME_GAP,
	IN_BULL_VOL, IN_BEAR_VOL, IN_VOL_TRANSP,
	IN_USE_TP, IN_TP_MODE, IN_SESSION_GAPS, IN_GAP_TYPE, IN_GAP_UP_COLOR, IN_GAP_DN_COLOR, IN_GAP_TRANSP,
	IN_S1_USE, IN_S1_HOURS, IN_S1_BULL, IN_S1_BEAR, IN_S2_USE, IN_S2_HOURS, IN_S2_BULL, IN_S2_BEAR, IN_S3_USE, IN_S3_HOURS, IN_S3_BULL, IN_S3_BEAR,
	IN_DAYS1, IN_DAYS2,
	IN_SHOW_INFO, IN_INFO_MODE, IN_INFO_SIZE, IN_INFO_LOCATION, IN_INFO_TF, IN_INFO_COUNTDOWN, IN_INFO_RANGE, IN_RANGE_UNITS, IN_INFO_COLOR, IN_CURRENCY,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine canvas caps: 480 lines, 280 boxes, 480 labels
const int MAX_LINES = 480;
const int MAX_BOXES = 280;
const int MAX_LABELS = 480;
const int SLOT_LINES = 0;
const int SLOT_BOXES = SLOT_LINES + MAX_LINES;
const int SLOT_LABELS = SLOT_BOXES + MAX_BOXES;
const int SLOT_INFO = SLOT_LABELS + MAX_LABELS;
const int SLOT_WARN = SLOT_INFO + 1;
const int SLOT_TOTAL = SLOT_WARN + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");
const int SITE_INDEX = 25;

SCSFExport scsf_HTFPowerOfThreePlus_z11(SCStudyInterfaceRef sc)
{
	using namespace po3_z11;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedBoxes = sc.GetPersistentInt(3);
	int& r_UsedLabels = sc.GetPersistentInt(4);
	int& r_UsedInfo = sc.GetPersistentInt(5);
	int& r_UsedWarn = sc.GetPersistentInt(6);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "HTF Power of Three+ z1.1";
		sc.StudyDescription = "Port of HTF Power of Three+ (Pine v6) by arleay (@arleaynt). Higher-timeframe PO3 candles to the right of price, with projections, dealing range, weekly profile and volume.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		const char* LS = "Solid;Dotted;Dashed";
		const char* SZ3 = "Small;Medium;Large";
		const char* SZ5 = "Tiny;Small;Normal;Large;Huge";
		const COLORREF G = RGB(0x78, 0x7B, 0x86);
		auto col = [&](int idx, const char* name, COLORREF c) { sc.Input[idx].Name = name; sc.Input[idx].SetColor(c); };
		auto yn = [&](int idx, const char* name, int v) { sc.Input[idx].Name = name; sc.Input[idx].SetYesNo(v); };
		auto lst = [&](int idx, const char* name, const char* items, int v) { sc.Input[idx].Name = name; sc.Input[idx].SetCustomInputStrings(items); sc.Input[idx].SetCustomInputIndex(v); };
		auto num = [&](int idx, const char* name, int v, int lo, int hi) { sc.Input[idx].Name = name; sc.Input[idx].SetInt(v); sc.Input[idx].SetIntLimits(lo, hi); };

		lst(IN_PO3_TF, "01 Timeframe", TF_LIST, 15);
		yn(IN_NY_MIDNIGHT, "01 Use NY midnight", 0);
		num(IN_CANDLE_COUNT, "01 HTF candles", 3, 1, 20);
		lst(IN_ZONE, "01 Time zone", "America/New_York;America/Chicago;UTC", 0);

		lst(IN_BAR_STYLE, "02 Bar style", "Candle;Bar", 0);
		yn(IN_HIDE_PO3, "02 Hide PO3", 0);
		lst(IN_CANDLE_SIZE, "02 Size", SZ3, 1);
		num(IN_CANDLE_OFFSET, "02 Offset", 10, -100, 300);
		num(IN_CANDLE_GAP, "02 Candle spacing", 1, 0, 10);
		col(IN_BULL_BODY, "02 Body bull", RGB(0x4C, 0xAF, 0x50));
		col(IN_BEAR_BODY, "02 Body bear", RGB(0, 0, 0));
		col(IN_BULL_BORDER, "02 Border bull", G);
		col(IN_BEAR_BORDER, "02 Border bear", RGB(0, 0, 0));
		col(IN_BULL_WICK, "02 Wick bull", G);
		col(IN_BEAR_WICK, "02 Wick bear", G);
		col(IN_BULL_BAR, "02 Bar bull", G);
		col(IN_BEAR_BAR, "02 Bar bear", G);
		num(IN_WICK_WIDTH, "02 Wick / bar width", 1, 1, 3);
		yn(IN_SHOW_TIME, "02 Time labels", 0);
		lst(IN_TIME_FORMAT, "02 Time format", "24h;AM/PM", 0);
		col(IN_TIME_COLOR, "02 Time color", G);
		lst(IN_LABEL_SIZE, "02 Label size", SZ5, 0);

		yn(IN_SHOW_INTRA, "03 Show intra candles", 0);
		lst(IN_INTRA_TF, "03 Intra timeframe", TF_LIST, 7);
		lst(IN_INTRA_SIZE, "03 Size", SZ3, 0);
		lst(IN_INTRA_SIDE, "03 Side", "Left;Right", 0);
		num(IN_INTRA_GAP, "03 Gap", 4, 0, 30);
		num(IN_MAX_INTRA, "03 Visible intra candles", 24, 1, 40);
		yn(IN_INTRA_TIME, "03 Time labels", 0);
		lst(IN_INTRA_TIME_FMT, "03 Time format", "24h;AM/PM", 0);
		col(IN_INTRA_TIME_COLOR, "03 Time color", G);
		yn(IN_INTRA_OPEN, "03 Open line", 0);
		col(IN_INTRA_OPEN_COLOR, "03 Open line color", G);
		lst(IN_INTRA_OPEN_STYLE, "03 Open line style", LS, 1);
		num(IN_INTRA_OPEN_WIDTH, "03 Open line width", 1, 1, 3);

		yn(IN_LIVE_PRICES, "04 OHLC prices", 1);
		col(IN_PRICE_COLOR, "04 OHLC prices color", G);
		yn(IN_LIVE_OPEN, "04 Open line", 1);
		col(IN_LIVE_OPEN_COLOR, "04 Open line color", G);
		lst(IN_LIVE_OPEN_STYLE, "04 Open line style", LS, 1);
		num(IN_LIVE_OPEN_WIDTH, "04 Open line width", 1, 1, 3);
		yn(IN_LIVE_HL, "04 High / low", 1);
		col(IN_LIVE_HL_COLOR, "04 High / low color", G);
		lst(IN_LIVE_HL_STYLE, "04 High / low style", LS, 1);
		num(IN_LIVE_HL_WIDTH, "04 High / low width", 1, 1, 3);

		yn(IN_PAST_TIME, "05 O / C time", 1);
		col(IN_PAST_TIME_COLOR, "05 O / C time color", G);
		lst(IN_PAST_TIME_STYLE, "05 O / C time style", LS, 1);
		num(IN_PAST_TIME_WIDTH, "05 O / C time width", 1, 1, 3);
		yn(IN_PAST_OPEN, "05 Open line", 1);
		col(IN_PAST_OPEN_COLOR, "05 Open line color", G);
		lst(IN_PAST_OPEN_STYLE, "05 Open line style", LS, 0);
		num(IN_PAST_OPEN_WIDTH, "05 Open line width", 1, 1, 3);
		yn(IN_PAST_HL, "05 High / low", 1);
		col(IN_PAST_HL_COLOR, "05 High / low color", G);
		lst(IN_PAST_HL_STYLE, "05 High / low style", LS, 1);
		num(IN_PAST_HL_WIDTH, "05 High / low width", 1, 1, 3);
		yn(IN_PAST_EQ, "05 Equilibrium", 0);
		col(IN_PAST_EQ_COLOR, "05 Equilibrium color", G);
		lst(IN_PAST_EQ_STYLE, "05 Equilibrium style", LS, 2);
		num(IN_PAST_EQ_WIDTH, "05 Equilibrium width", 1, 1, 3);
		lst(IN_EQ_TYPE, "05 Equilibrium type", "Wick;Body", 0);

		yn(IN_SHOW_RANGE, "06 Show dealing range", 0);
		yn(IN_RANGE_LABELS, "06 Labels", 1);
		yn(IN_SYNC_RANGE, "06 Sync with displayed candles", 1);
		num(IN_RANGE_COUNT, "06 Range candles", 5, 1, 100);
		yn(IN_EXTEND_OPENS, "06 Extend previous opens", 0);
		col(IN_EXT_COLOR, "06 Open color", RGB(0x9C, 0x6B, 0xAC));
		lst(IN_EXT_STYLE, "06 Open style", LS, 0);
		col(IN_RH_COLOR, "06 High", G);
		lst(IN_RH_STYLE, "06 High style", LS, 0);
		col(IN_RL_COLOR, "06 Low", G);
		lst(IN_RL_STYLE, "06 Low style", LS, 0);
		col(IN_REQ_COLOR, "06 Equilibrium", G);
		lst(IN_REQ_STYLE, "06 Equilibrium style", LS, 1);
		col(IN_RQ_COLOR, "06 Quarters", G);
		lst(IN_RQ_STYLE, "06 Quarters style", LS, 1);
		num(IN_RANGE_WIDTH, "06 Width", 1, 1, 3);

		yn(IN_WEEKLY, "07 Show weekly profile", 0);
		lst(IN_WEEKLY_SIZE, "07 Candle size", SZ3, 1);
		num(IN_WEEKLY_OFFSET, "07 Offset", 0, 0, 50);
		yn(IN_WEEKLY_OPEN, "07 Weekly open", 1);
		col(IN_WO_COLOR, "07 Weekly open color", G);
		lst(IN_WO_STYLE, "07 Weekly open style", LS, 1);
		num(IN_WO_WIDTH, "07 Weekly open width", 1, 1, 3);

		yn(IN_SHOW_VOLUME, "08 PO3 volume bars", 0);
		yn(IN_SHOW_INTRA_VOLUME, "08 Intra volume bars", 0);
		yn(IN_SHOW_VOLUME_MA, "08 Volume MA", 0);
		num(IN_VOLUME_LENGTH, "08 Volume MA length", 5, 1, 100);
		col(IN_VOLUME_MA_COLOR, "08 MA color", RGB(0xFF, 0xB7, 0x4D));
		lst(IN_VOLUME_POS, "08 Position", "Above;Below", 1);
		num(IN_VOLUME_HEIGHT, "08 Bar height (%)", 15, 5, 40);
		num(IN_VOLUME_GAP, "08 Gap from candles (%)", 15, 0, 100);
		col(IN_BULL_VOL, "08 Bullish", RGB(0x26, 0xA6, 0x9A));
		col(IN_BEAR_VOL, "08 Bearish", RGB(0xEF, 0x53, 0x50));
		num(IN_VOL_TRANSP, "08 Volume bar transparency (both colors)", 45, 0, 100);

		yn(IN_USE_TP, "09 Enable time & price", 0);
		lst(IN_TP_MODE, "09 Mode", "Macros;Session;Day of the week", 1);
		yn(IN_SESSION_GAPS, "09 Session gaps", 0);
		lst(IN_GAP_TYPE, "09 Gap type", "Close to open;Open to open", 0);
		col(IN_GAP_UP_COLOR, "09 Up gap", RGB(0x4C, 0xAF, 0x50));
		col(IN_GAP_DN_COLOR, "09 Down gap", RGB(0, 0, 0));
		num(IN_GAP_TRANSP, "09 Gap transparency (both colors)", 25, 0, 100);
		yn(IN_S1_USE, "09 Session 1", 1);
		sc.Input[IN_S1_HOURS].Name = "09 Session 1 hours (hhmm-hhmm)"; sc.Input[IN_S1_HOURS].SetString("0200-0500");
		col(IN_S1_BULL, "09 Session 1 bull", RGB(0x29, 0x62, 0xFF));
		col(IN_S1_BEAR, "09 Session 1 bear", RGB(0x29, 0x62, 0xFF));
		yn(IN_S2_USE, "09 Session 2", 1);
		sc.Input[IN_S2_HOURS].Name = "09 Session 2 hours (hhmm-hhmm)"; sc.Input[IN_S2_HOURS].SetString("0800-1100");
		col(IN_S2_BULL, "09 Session 2 bull", RGB(0xF2, 0x36, 0x45));
		col(IN_S2_BEAR, "09 Session 2 bear", RGB(0xF2, 0x36, 0x45));
		yn(IN_S3_USE, "09 Session 3", 1);
		sc.Input[IN_S3_HOURS].Name = "09 Session 3 hours (hhmm-hhmm)"; sc.Input[IN_S3_HOURS].SetString("1330-1600");
		col(IN_S3_BULL, "09 Session 3 bull", RGB(0x4C, 0xAF, 0x50));
		col(IN_S3_BEAR, "09 Session 3 bear", RGB(0, 0, 0));

		sc.Input[IN_DAYS1].Name = "10 Weekdays candle 1 (Mon,Tue,Wed,Thu,Fri)"; sc.Input[IN_DAYS1].SetString("Mon,Tue,Wed,Thu");
		sc.Input[IN_DAYS2].Name = "10 Weekdays candle 2 (Mon,Tue,Wed,Thu,Fri)"; sc.Input[IN_DAYS2].SetString("Fri");

		yn(IN_SHOW_INFO, "11 Show info", 1);
		lst(IN_INFO_MODE, "11 Info mode", "Table;On chart", 0);
		lst(IN_INFO_SIZE, "11 Size", SZ5, 1);
		lst(IN_INFO_LOCATION, "11 Table location", "Top Left;Top Center;Top Right;Middle Left;Middle Center;Middle Right;Bottom Left;Bottom Center;Bottom Right", 5);
		yn(IN_INFO_TF, "11 Timeframe", 1);
		yn(IN_INFO_COUNTDOWN, "11 Time to close", 1);
		yn(IN_INFO_RANGE, "11 Range", 1);
		lst(IN_RANGE_UNITS, "11 Range units", "Price;Pips;Ticks", 0);
		col(IN_INFO_COLOR, "11 Text", RGB(0x50, 0x53, 0x5C));
		sc.Input[IN_CURRENCY].Name = "11 Currency label (Sierra only)"; sc.Input[IN_CURRENCY].SetString("USD");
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
	auto styleOf = [&](int idx) -> int { int v = (int)sc.Input[idx].GetIndex(); return v == 1 ? LS_DOTTED : v == 2 ? LS_DASHED : LS_SOLID; };
	auto widthOf = [](int idx3) -> int { return idx3 == 0 ? 2 : idx3 == 1 ? 4 : 6; };   // Pine f_width
	static const int FONT_SIZES[] = { 7, 9, 11, 14, 20 };
	auto fsz = [&](int idx) -> int { return FONT_SIZES[(std::min)(4, (std::max)(0, idx))]; };

	const Tf po3Tf = TfFromIndex((int)sc.Input[IN_PO3_TF].GetIndex());
	const bool nyMidnight = sc.Input[IN_NY_MIDNIGHT].GetYesNo() != 0;
	const int candleCount = sc.Input[IN_CANDLE_COUNT].GetInt();
	const int zoneIdx = (int)sc.Input[IN_ZONE].GetIndex();
	const TimeZonesEnum tz = zoneIdx == 1 ? TIMEZONE_CHICAGO : zoneIdx == 2 ? TIMEZONE_UTC : TIMEZONE_NEW_YORK;
	const bool barStyleBar = (int)sc.Input[IN_BAR_STYLE].GetIndex() == 1;
	const bool hidePo3 = sc.Input[IN_HIDE_PO3].GetYesNo() != 0;
	const int candleSizeW = widthOf((int)sc.Input[IN_CANDLE_SIZE].GetIndex());
	const int candleOffset = sc.Input[IN_CANDLE_OFFSET].GetInt();
	const int candleGap = sc.Input[IN_CANDLE_GAP].GetInt();
	const COLORREF bullBody = sc.Input[IN_BULL_BODY].GetColor(), bearBody = sc.Input[IN_BEAR_BODY].GetColor();
	const COLORREF bullBorder = sc.Input[IN_BULL_BORDER].GetColor(), bearBorder = sc.Input[IN_BEAR_BORDER].GetColor();
	const COLORREF bullWick = sc.Input[IN_BULL_WICK].GetColor(), bearWick = sc.Input[IN_BEAR_WICK].GetColor();
	const COLORREF bullBar = sc.Input[IN_BULL_BAR].GetColor(), bearBar = sc.Input[IN_BEAR_BAR].GetColor();
	const int wickWidth = sc.Input[IN_WICK_WIDTH].GetInt();
	const bool showTime = sc.Input[IN_SHOW_TIME].GetYesNo() != 0;
	const bool time24 = (int)sc.Input[IN_TIME_FORMAT].GetIndex() == 0;
	const COLORREF timeColor = sc.Input[IN_TIME_COLOR].GetColor();
	const int labelSize = fsz((int)sc.Input[IN_LABEL_SIZE].GetIndex());
	const bool showIntra = sc.Input[IN_SHOW_INTRA].GetYesNo() != 0;
	const Tf intraTf = TfFromIndex((int)sc.Input[IN_INTRA_TF].GetIndex());
	const int intraSizeW = widthOf((int)sc.Input[IN_INTRA_SIZE].GetIndex());
	const bool intraLeft = (int)sc.Input[IN_INTRA_SIDE].GetIndex() == 0;
	const int intraGap = sc.Input[IN_INTRA_GAP].GetInt();
	const int maxIntra = sc.Input[IN_MAX_INTRA].GetInt();
	const bool intraTime = sc.Input[IN_INTRA_TIME].GetYesNo() != 0;
	const bool intraTime24 = (int)sc.Input[IN_INTRA_TIME_FMT].GetIndex() == 0;
	const COLORREF intraTimeColor = sc.Input[IN_INTRA_TIME_COLOR].GetColor();
	const bool intraOpen = sc.Input[IN_INTRA_OPEN].GetYesNo() != 0;
	const COLORREF intraOpenColor = sc.Input[IN_INTRA_OPEN_COLOR].GetColor();
	const int intraOpenStyle = styleOf(IN_INTRA_OPEN_STYLE);
	const int intraOpenWidth = sc.Input[IN_INTRA_OPEN_WIDTH].GetInt();
	const bool livePrices = sc.Input[IN_LIVE_PRICES].GetYesNo() != 0;
	const COLORREF priceColor = sc.Input[IN_PRICE_COLOR].GetColor();
	const bool liveOpen = sc.Input[IN_LIVE_OPEN].GetYesNo() != 0;
	const COLORREF liveOpenColor = sc.Input[IN_LIVE_OPEN_COLOR].GetColor();
	const int liveOpenStyle = styleOf(IN_LIVE_OPEN_STYLE);
	const int liveOpenWidth = sc.Input[IN_LIVE_OPEN_WIDTH].GetInt();
	const bool liveHL = sc.Input[IN_LIVE_HL].GetYesNo() != 0;
	const COLORREF liveHLColor = sc.Input[IN_LIVE_HL_COLOR].GetColor();
	const int liveHLStyle = styleOf(IN_LIVE_HL_STYLE);
	const int liveHLWidth = sc.Input[IN_LIVE_HL_WIDTH].GetInt();
	const bool pastTime = sc.Input[IN_PAST_TIME].GetYesNo() != 0;
	const COLORREF pastTimeColor = sc.Input[IN_PAST_TIME_COLOR].GetColor();
	const int pastTimeStyle = styleOf(IN_PAST_TIME_STYLE);
	const int pastTimeWidth = sc.Input[IN_PAST_TIME_WIDTH].GetInt();
	const bool pastOpen = sc.Input[IN_PAST_OPEN].GetYesNo() != 0;
	const COLORREF pastOpenColor = sc.Input[IN_PAST_OPEN_COLOR].GetColor();
	const int pastOpenStyle = styleOf(IN_PAST_OPEN_STYLE);
	const int pastOpenWidth = sc.Input[IN_PAST_OPEN_WIDTH].GetInt();
	const bool pastHL = sc.Input[IN_PAST_HL].GetYesNo() != 0;
	const COLORREF pastHLColor = sc.Input[IN_PAST_HL_COLOR].GetColor();
	const int pastHLStyle = styleOf(IN_PAST_HL_STYLE);
	const int pastHLWidth = sc.Input[IN_PAST_HL_WIDTH].GetInt();
	const bool pastEq = sc.Input[IN_PAST_EQ].GetYesNo() != 0;
	const COLORREF pastEqColor = sc.Input[IN_PAST_EQ_COLOR].GetColor();
	const int pastEqStyle = styleOf(IN_PAST_EQ_STYLE);
	const int pastEqWidth = sc.Input[IN_PAST_EQ_WIDTH].GetInt();
	const bool eqWick = (int)sc.Input[IN_EQ_TYPE].GetIndex() == 0;
	const bool showRange = sc.Input[IN_SHOW_RANGE].GetYesNo() != 0;
	const bool rangeLabels = sc.Input[IN_RANGE_LABELS].GetYesNo() != 0;
	const bool syncRange = sc.Input[IN_SYNC_RANGE].GetYesNo() != 0;
	const int rangeCount = sc.Input[IN_RANGE_COUNT].GetInt();
	const bool extendOpens = sc.Input[IN_EXTEND_OPENS].GetYesNo() != 0;
	const COLORREF extendedColor = sc.Input[IN_EXT_COLOR].GetColor();
	const int extendedStyle = styleOf(IN_EXT_STYLE);
	const COLORREF rangeHighColor = sc.Input[IN_RH_COLOR].GetColor();
	const int rangeHighStyle = styleOf(IN_RH_STYLE);
	const COLORREF rangeLowColor = sc.Input[IN_RL_COLOR].GetColor();
	const int rangeLowStyle = styleOf(IN_RL_STYLE);
	const COLORREF rangeEqColor = sc.Input[IN_REQ_COLOR].GetColor();
	const int rangeEqStyle = styleOf(IN_REQ_STYLE);
	const COLORREF rangeQuarterColor = sc.Input[IN_RQ_COLOR].GetColor();
	const int rangeQuarterStyle = styleOf(IN_RQ_STYLE);
	const int rangeWidth = sc.Input[IN_RANGE_WIDTH].GetInt();
	const bool weeklyProfile = sc.Input[IN_WEEKLY].GetYesNo() != 0;
	const int weeklySizeW = widthOf((int)sc.Input[IN_WEEKLY_SIZE].GetIndex());
	const int weeklyOffset = sc.Input[IN_WEEKLY_OFFSET].GetInt();
	const bool weeklyOpen = sc.Input[IN_WEEKLY_OPEN].GetYesNo() != 0;
	const COLORREF weeklyOpenColor = sc.Input[IN_WO_COLOR].GetColor();
	const int weeklyOpenStyle = styleOf(IN_WO_STYLE);
	const int weeklyOpenWidth = sc.Input[IN_WO_WIDTH].GetInt();
	const bool showVolume = sc.Input[IN_SHOW_VOLUME].GetYesNo() != 0;
	const bool showIntraVolume = sc.Input[IN_SHOW_INTRA_VOLUME].GetYesNo() != 0;
	const bool showVolumeMa = sc.Input[IN_SHOW_VOLUME_MA].GetYesNo() != 0;
	const int volumeLength = sc.Input[IN_VOLUME_LENGTH].GetInt();
	const COLORREF volumeMaColor = sc.Input[IN_VOLUME_MA_COLOR].GetColor();
	const bool volBelow = (int)sc.Input[IN_VOLUME_POS].GetIndex() == 1;
	const int volumeHeight = sc.Input[IN_VOLUME_HEIGHT].GetInt();
	const int volumeGap = sc.Input[IN_VOLUME_GAP].GetInt();
	const COLORREF bullVolume = sc.Input[IN_BULL_VOL].GetColor(), bearVolume = sc.Input[IN_BEAR_VOL].GetColor();
	const int volTransp = sc.Input[IN_VOL_TRANSP].GetInt();
	const bool useTimePrice = sc.Input[IN_USE_TP].GetYesNo() != 0;
	const int tpMode = (int)sc.Input[IN_TP_MODE].GetIndex();
	const bool sessionGaps = sc.Input[IN_SESSION_GAPS].GetYesNo() != 0;
	const bool gapCloseToOpen = (int)sc.Input[IN_GAP_TYPE].GetIndex() == 0;
	const COLORREF gapUpColor = sc.Input[IN_GAP_UP_COLOR].GetColor(), gapDownColor = sc.Input[IN_GAP_DN_COLOR].GetColor();
	const int gapTransp = sc.Input[IN_GAP_TRANSP].GetInt();
	const COLORREF sBull[3] = { sc.Input[IN_S1_BULL].GetColor(), sc.Input[IN_S2_BULL].GetColor(), sc.Input[IN_S3_BULL].GetColor() };
	const COLORREF sBear[3] = { sc.Input[IN_S1_BEAR].GetColor(), sc.Input[IN_S2_BEAR].GetColor(), sc.Input[IN_S3_BEAR].GetColor() };
	const bool showInfo = sc.Input[IN_SHOW_INFO].GetYesNo() != 0;
	const bool infoTable = (int)sc.Input[IN_INFO_MODE].GetIndex() == 0;
	const int infoSize = fsz((int)sc.Input[IN_INFO_SIZE].GetIndex());
	const int infoLocation = (int)sc.Input[IN_INFO_LOCATION].GetIndex();
	const bool infoTimeframe = sc.Input[IN_INFO_TF].GetYesNo() != 0;
	const bool infoCountdown = sc.Input[IN_INFO_COUNTDOWN].GetYesNo() != 0;
	const bool infoRange = sc.Input[IN_INFO_RANGE].GetYesNo() != 0;
	const int rangeUnits = (int)sc.Input[IN_RANGE_UNITS].GetIndex();   // 0 Price, 1 Pips, 2 Ticks
	const COLORREF infoColor = sc.Input[IN_INFO_COLOR].GetColor();
	const std::string currency = sc.Input[IN_CURRENCY].GetString();
	const double tick = sc.TickSize;

	Cfg g;
	g.weeklyProfile = weeklyProfile;
	g.mainTf = weeklyProfile ? TfFromIndex(15) : po3Tf;   // "D"
	g.intraTf = intraTf;
	g.weekTf = TfFromIndex(18);                           // "W"
	g.nyMidnight = nyMidnight;
	g.mode = useTimePrice && !weeklyProfile ? tpMode + 1 : 0;
	g.showIntra = showIntra;
	g.startTime1 = (sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1);
	g.endTime1 = sc.EndTime1;
	g.chartSeconds = sc.SecondsPerBar;
	const int sessIdx[3] = { IN_S1_HOURS, IN_S2_HOURS, IN_S3_HOURS };
	const int useIdx[3] = { IN_S1_USE, IN_S2_USE, IN_S3_USE };
	for (int k = 0; k < 3; ++k)
	{
		g.sUse[k] = sc.Input[useIdx[k]].GetYesNo() != 0;
		std::string h = sc.Input[sessIdx[k]].GetString();
		while (h.size() < 9) h += '0';
		// Pine f_session reads characters 0-1, 2-3, 5-6, 7-8
		g.sH1[k] = std::atoi(h.substr(0, 2).c_str()); g.sM1[k] = std::atoi(h.substr(2, 2).c_str());
		g.sH2[k] = std::atoi(h.substr(5, 2).c_str()); g.sM2[k] = std::atoi(h.substr(7, 2).c_str());
	}
	auto parseDays = [](const std::string& s, bool* out) {
		static const char* NAMES[] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
		for (int k = 0; k < 7; ++k) out[k] = false;
		std::string u;
		for (char ch : s) u += (char)std::toupper((unsigned char)ch);
		for (int k = 1; k <= 5; ++k)
			if (u.find(NAMES[k]) != std::string::npos) out[k + 1] = true;   // Pine dayofweek: Mon = 2
	};
	parseDays(sc.Input[IN_DAYS1].GetString(), g.d1);
	parseDays(sc.Input[IN_DAYS2].GetString(), g.d2);
	bool daysOverlap = false, anyDays = false;
	for (int day = 2; day <= 6; ++day)
	{
		if (g.d1[day] && g.d2[day]) daysOverlap = true;
		if (g.d1[day] || g.d2[day]) anyDays = true;
	}
	const double chartSeconds = sc.SecondsPerBar;
	const bool isStandard = sc.SecondsPerBar > 0;
	const double mainSeconds = g.mainTf.seconds;
	const bool isIntradayMain = mainSeconds < 86400;
	const bool dividesMain = !isIntradayMain || (isStandard && std::fmod(mainSeconds, chartSeconds) == 0);
	g.validMain = isStandard
		&& (g.mode == 0 ? chartSeconds <= mainSeconds && dividesMain : g.mode == 1 ? chartSeconds <= 600 && std::fmod(600.0, chartSeconds) == 0 : chartSeconds <= 3600)
		&& (g.mode != 3 || (!daysOverlap && anyDays));
	g.validIntra = !showIntra || intraTf.seconds < (g.mode == 1 ? 600.0 : g.mode == 0 ? mainSeconds : 86400.0);
	const int64_t chartMs = (int64_t)sc.SecondsPerBar * 1000;
	const double pipValue = tick * 10;
	const double rangeUnit = rangeUnits == 2 ? tick : rangeUnits == 1 ? pipValue : 1.0;

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	Clock ck{ sc, tz, S.zc, S.cc };
	auto barUtc = [&](int i) -> int64_t { return UtcMsFromSC(sc.ConvertDateTimeFromChartTimeZone(sc.BaseDateTimeIn[i], TIMEZONE_UTC)); };

	if (sc.ArraySize > 0 && naT(S.firstLoaded))
		S.firstLoaded = barUtc(0);   // var int firstLoadedStamp = time

	// ---- closed bars, committed once each ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const int64_t t = barUtc(i);
		IngestBar(S, ck, g, sc.GetTradingDayDate(sc.BaseDateTimeIn[i]), t, t + chartMs, sc.Open[i], sc.High[i], sc.Low[i], sc.Close[i], sc.Volume[i]);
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
		r_UsedLines = r_UsedBoxes = r_UsedLabels = r_UsedInfo = r_UsedWarn = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	// ---- forming bar on a copy (Pine realtime rollback) ----
	State V = S;
	const int64_t lastTime = barUtc(last);
	const int64_t lastClose = lastTime + chartMs;
	IngestBar(V, ck, g, sc.GetTradingDayDate(sc.BaseDateTimeIn[last]), lastTime, lastClose, sc.Open[last], sc.High[last], sc.Low[last], sc.Close[last], sc.Volume[last]);

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	// x of a bar-index offset from the last bar: a real bar time in the past, a projected time in the future
	auto xAt = [&](int rel) -> int64_t {
		const int idx = last + rel;
		if (rel <= 0 && idx >= 0) return barUtc(idx);
		return lastTime + (int64_t)rel * chartMs;
	};
	// Pine f_at: time + (index - bar_index) * chartMs
	auto fAt = [&](int rel) -> int64_t { return lastTime + (int64_t)rel * chartMs; };

	auto fmtTime = [&](int64_t utc, bool h24) -> std::string {
		const int64_t loc = ck.Local(utc);
		const int mins = (int)Mod(FloorDiv(loc, MIN_MS), 1440);
		const int hh = mins / 60, mm = mins % 60;
		if (h24) return Two(hh) + ":" + Two(mm);
		const int h12 = hh % 12 == 0 ? 12 : hh % 12;
		return std::to_string(h12) + ":" + Two(mm) + (hh < 12 ? " AM" : " PM");
	};
	auto fmtDow = [&](int64_t utc) -> std::string {
		static const char* D[] = { "", "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
		return D[PineDow(ck.Local(utc))];
	};
	auto rangeText = [&](const Candle& c) -> std::string {
		const double v = (c.h - c.l) / rangeUnit;
		std::string num;
		if (rangeUnits == 0) num = price(v);
		else
		{
			char b[48]; snprintf(b, sizeof(b), "%.2f", v);
			num = b;
			if (num.find('.') != std::string::npos) { while (num.back() == '0') num.pop_back(); if (num.back() == '.') num.pop_back(); }
		}
		return num + " " + (rangeUnits == 0 ? currency : rangeUnits == 1 ? std::string("pips") : std::string("ticks"));
	};
	auto countdown = [&](const Candle& c) -> std::string {
		const int64_t clockStamp = lastClose;   // Pine historical branch (see header)
		const int64_t seconds = (std::max)((int64_t)0, (int64_t)std::ceil((double)(c.finish - clockStamp) / 1000.0));
		const int64_t days = seconds / 86400, hours = seconds % 86400 / 3600, minutes = seconds % 3600 / 60, secs = seconds % 60;
		return (days > 0 ? std::to_string(days) + "d " : std::string()) + Two((int)hours) + ":" + Two((int)minutes) + ":" + Two((int)secs);
	};
	auto title = [&](const Candle& c) -> std::string { return c.name + (barStyleBar ? " BAR PO3" : " CANDLE PO3"); };

	// ---- canvas helpers (Pine segment / block / tag with their caps) ----
	Canvas cv;
	auto segment = [&](int64_t x1, double y1, int64_t x2, double y2, COLORREF c, int st, int w, bool fullHeight) {
		if (cv.ln < 480 && !naT(x1) && !naT(x2) && !naD(y1) && !naD(y2))
		{
			cv.lines.push_back(CLine{ x1, x2, y1, y2, c, st, w, fullHeight });
			cv.ln += 1;
		}
	};
	auto segI = [&](int r1, double y1, int r2, double y2, COLORREF c, int st, int w) { segment(xAt(r1), y1, xAt(r2), y2, c, st, w, false); };
	auto block = [&](int left, double top, int right, double bottom, COLORREF fill, int transp, COLORREF border, bool hasBorder) {
		if (cv.bx < 280 && !naD(top) && !naD(bottom))
		{
			cv.boxes.push_back(CBox{ xAt(left), xAt(right), top, bottom, fill, transp, border, hasBorder });
			cv.bx += 1;
		}
	};
	auto tag = [&](int rel, double y, const std::string& txt, COLORREF c, int align, int size, bool invisible) {
		if (cv.lb < 480 && !naD(y))
		{
			if (!invisible) cv.labels.push_back(CLabel{ xAt(rel), y, txt, c, align, size });
			cv.lb += 1;
		}
	};

	auto paintCandle = [&](const Candle& c, int center, int width, bool isIntra, bool isWeekly, double textGap) {
		const int left = center - width / 2;
		const int right = center + width / 2;
		const bool bullish = c.c >= c.o;
		const bool sessionPalette = g.mode == 2 && !isIntra && !isWeekly;
		const int si = c.slot == 1 ? 0 : c.slot == 2 ? 1 : 2;
		const COLORREF bodyCol = sessionPalette ? (bullish ? sBull[si] : sBear[si]) : bullish ? bullBody : bearBody;
		const COLORREF borderCol = bullish ? bullBorder : bearBorder;
		const COLORREF wickCol = bullish ? bullWick : bearWick;
		const COLORREF barCol = sessionPalette ? bodyCol : bullish ? bullBar : bearBar;
		if (barStyleBar)
		{
			segI(center, c.l, center, c.h, barCol, LS_SOLID, wickWidth);
			segI(left, c.o, center, c.o, barCol, LS_SOLID, wickWidth);
			segI(center, c.c, right, c.c, barCol, LS_SOLID, wickWidth);
		}
		else
		{
			segI(center, c.l, center, c.h, wickCol, LS_SOLID, wickWidth);
			if (std::fabs(c.c - c.o) < tick * 0.1)
				segI(left, c.o, right, c.o, borderCol, LS_SOLID, 1);
			else
				block(left, (std::max)(c.o, c.c), right, (std::min)(c.o, c.c), bodyCol, 0, sessionPalette ? bodyCol : borderCol, true);
		}
		// tooltip anchors (invisible, still use label slots like in Pine)
		tag(left, c.o, " ", infoColor, AL_LEFT, 9, true);
		tag(right, c.c, " ", infoColor, AL_LEFT, 9, true);
		tag(center, c.h, " ", infoColor, AL_LEFT, 9, true);
		tag(center, c.l, " ", infoColor, AL_LEFT, 9, true);
		const bool visibleTime = isIntra ? intraTime : showTime;
		if (visibleTime)
		{
			std::string stampText = fmtTime(c.first, isIntra ? intraTime24 : time24);
			if (!isIntra && (weeklyProfile || mainSeconds >= 86400 || g.mode == 3))
				stampText = isWeekly ? std::string("1W") : fmtDow(g.mode == 0 && !nyMidnight ? c.finish - 1 : c.first);
			tag(center, c.l - textGap, stampText, isIntra ? intraTimeColor : timeColor, AL_UP, labelSize, false);
		}
	};
	auto pastProjection = [&](const Candle& c) {
		const int64_t endStamp = (std::min)(c.finish, c.last);
		if (pastTime)
		{
			segment(c.first, c.l, c.first, (std::max)(c.h, c.l + tick), pastTimeColor, pastTimeStyle, pastTimeWidth, true);
			segment(endStamp, c.l, endStamp, (std::max)(c.h, c.l + tick), pastTimeColor, pastTimeStyle, pastTimeWidth, true);
		}
		if (pastOpen)
			segment(c.first, c.o, endStamp, c.o, pastOpenColor, pastOpenStyle, pastOpenWidth, false);
		if (pastHL)
		{
			segment(c.hiStamp, c.h, endStamp, c.h, pastHLColor, pastHLStyle, pastHLWidth, false);
			segment(c.loStamp, c.l, endStamp, c.l, pastHLColor, pastHLStyle, pastHLWidth, false);
		}
		if (pastEq)
		{
			const double eq = eqWick ? (c.h + c.l) / 2 : (c.o + c.c) / 2;
			segment(c.first, eq, endStamp, eq, pastEqColor, pastEqStyle, pastEqWidth, false);
		}
	};
	auto liveProjection = [&](const Candle& c, int center, int width) {
		const int64_t endStamp = fAt(center);
		if (liveOpen)
			segment(c.first, c.o, endStamp, c.o, liveOpenColor, liveOpenStyle, liveOpenWidth, false);
		if (liveHL)
		{
			segment(c.hiStamp, c.h, endStamp, c.h, liveHLColor, liveHLStyle, liveHLWidth, false);
			segment(c.loStamp, c.l, endStamp, c.l, liveHLColor, liveHLStyle, liveHLWidth, false);
		}
		if (livePrices)
		{
			const double levels[4] = { c.o, c.h, c.l, c.c };
			for (int k = 0; k < 4; ++k)
				tag(center + width / 2 + 3, levels[k], price(levels[k]), priceColor, AL_LEFT, labelSize, false);
		}
	};
	auto volumeMa = [&](const std::deque<Candle>& cs, int index) -> double {
		double sum = 0; int count = 0;
		for (int k = (std::max)(0, index - volumeLength + 1); k <= index; ++k)
			if (!cs[k].missingVolume) { sum += cs[k].v; count += 1; }
		return count == volumeLength ? sum / count : NA_D;
	};
	auto volumeBars = [&](const std::deque<Candle>& cs, const std::vector<int>& indexes, const std::vector<int>& centers, int width, double bandLow, double bandHigh) {
		double maximum = 0;
		for (int index : indexes)
		{
			const Candle& c = cs[index];
			if (!c.missingVolume) maximum = (std::max)(maximum, c.v);
			if (showVolumeMa) { double ma = volumeMa(cs, index); maximum = (std::max)(maximum, naD(ma) ? 0.0 : ma); }
		}
		const double span = (std::max)(tick * 10, bandHigh - bandLow);
		const double height = span * volumeHeight / 100.0;
		double base = volBelow ? bandLow - span * volumeGap / 100.0 : bandHigh + span * volumeGap / 100.0;
		const double direction = volBelow ? 1.0 : -1.0;
		if (volBelow) base -= height; else base += height;
		double lastMaPrice = NA_D;
		int lastMaX = 0;
		if (maximum > 0)
		{
			for (size_t k = 0; k < indexes.size(); ++k)
			{
				const int index = indexes[k];
				const int center = centers[k];
				const Candle& c = cs[index];
				if (!c.missingVolume)
				{
					const double endPrice = base + direction * c.v / maximum * height;
					const COLORREF vc = c.c >= c.o ? bullVolume : bearVolume;
					block(center - width / 2, (std::max)(base, endPrice), center + width / 2, (std::min)(base, endPrice), vc, volTransp, vc, false);
				}
				const double average = volumeMa(cs, index);
				if (showVolumeMa && !naD(average))
				{
					const double maPrice = base + direction * average / maximum * height;
					if (!naD(lastMaPrice))
						segI(lastMaX, lastMaPrice, center, maPrice, volumeMaColor, LS_SOLID, 1);
					lastMaPrice = maPrice;
					lastMaX = center;
				}
			}
		}
	};

	// ---- drawing pass (Pine: if barstate.islast) ----
	std::string issue = !isStandard ? "Use standard time-based candles"
		: !g.validMain ? (g.mode == 3 && daysOverlap ? "Weekday groups overlap" : "Use a lower, aligned chart timeframe")
		: !g.validIntra ? "Intra timeframe must be below PO3 timeframe" : "";
	std::vector<std::string> infoRows;
	if (issue.empty() && !V.mainC.empty())
	{
		const std::deque<Candle>& mainC = V.mainC;
		const std::deque<Candle>& intraC = V.intraC;
		const std::deque<Candle>& weekC = V.weekC;
		const int firstMain = (std::max)(0, (int)mainC.size() - candleCount);
		const int mainCount = (int)mainC.size() - firstMain;
		const Candle& current = mainC.back();
		std::vector<int> intraIndexes;
		if (showIntra && !intraC.empty())
		{
			for (int k = 0; k < (int)intraC.size(); ++k)
			{
				const Candle& c = intraC[k];
				if (c.first >= current.key && c.first < current.finish && c.slot == current.slot)
					intraIndexes.push_back(k);
			}
			while ((int)intraIndexes.size() > maxIntra)
				intraIndexes.erase(intraIndexes.begin());
		}
		const int intraCount = (int)intraIndexes.size();
		int mainWidth = candleSizeW;
		int subWidth = intraSizeW;
		const int weekWidth = weeklySizeW;
		const int base = (std::max)(1 - last, candleOffset);
		const int naturalMain = hidePo3 ? 0 : mainCount * (mainWidth + candleGap);
		const int naturalIntra = intraCount > 0 ? intraCount * (subWidth + 1) + intraGap : 0;
		const int naturalWeek = weeklyProfile && !hidePo3 ? weekWidth + weeklyOffset + 2 : 0;
		const int total = naturalMain + naturalIntra + naturalWeek + 8;
		const double fit = (std::min)(1.0, (480.0 - base) / (double)(std::max)(1, total));
		const int mainStep = (std::max)(2, (int)std::floor((mainWidth + candleGap) * fit));
		const int subStep = (std::max)(2, (int)std::floor((subWidth + 1) * fit));
		mainWidth = (std::max)(2, (std::min)(mainWidth, mainStep - 1));
		subWidth = (std::max)(2, (std::min)(subWidth, subStep - 1));
		const int subSpan = intraCount > 0 ? intraCount * subStep + (int)(intraGap * fit) : 0;
		const int mainStart = base + (intraLeft ? subSpan : 0);
		const int mainSpan = hidePo3 ? 0 : mainCount * mainStep;
		const int subStart = intraLeft ? base : mainStart + mainSpan + (int)(intraGap * fit);
		const int currentX = mainStart + (hidePo3 ? 0 : (mainCount - 1) * mainStep + mainWidth / 2);
		const int lastX = (std::max)(mainStart + mainSpan, intraCount > 0 ? subStart + intraCount * subStep : mainStart + mainSpan);
		const int weekX = (std::min)(490 - weekWidth / 2, lastX + (int)(weeklyOffset * fit) + weekWidth / 2 + 2);
		double hi = current.h, lo = current.l;
		for (int k = firstMain; k < (int)mainC.size(); ++k)
		{
			hi = (std::max)(hi, mainC[k].h);
			lo = (std::min)(lo, mainC[k].l);
		}
		if (weeklyProfile && !weekC.empty())
		{
			hi = (std::max)(hi, weekC.back().h);
			lo = (std::min)(lo, weekC.back().l);
		}
		const double textGap = (std::max)(tick * 5, (hi - lo) * 0.025);
		std::vector<int> mainIndexes, mainCenters, subCenters;
		for (int k = firstMain; k < (int)mainC.size(); ++k)
		{
			const Candle& c = mainC[k];
			const bool latest = k == (int)mainC.size() - 1;
			const int center = mainStart + (k - firstMain) * mainStep + mainWidth / 2;
			mainIndexes.push_back(k);
			mainCenters.push_back(center);
			if (!latest)
			{
				pastProjection(c);
				if (extendOpens)
				{
					segment(c.first, c.o, fAt(currentX + 3), c.o, extendedColor, extendedStyle, 1, false);
					tag(currentX + 4, c.o, fmtDow(g.mode == 0 && mainSeconds >= 86400 && !nyMidnight ? c.finish - 1 : c.first), extendedColor, AL_LEFT, labelSize, false);
				}
			}
			if (sessionGaps && g.mode != 0 && k > firstMain && !hidePo3)
			{
				const Candle& previous = mainC[k - 1];
				const double oldPrice = gapCloseToOpen ? previous.c : previous.o;
				const COLORREF gc = c.o >= oldPrice ? gapUpColor : gapDownColor;
				block(center - mainStep, (std::max)(oldPrice, c.o), center, (std::min)(oldPrice, c.o), gc, gapTransp, gc, false);
			}
			if (!hidePo3)
				paintCandle(c, center, mainWidth, false, false, textGap);
		}
		liveProjection(current, currentX, mainWidth);
		if (intraCount > 0)
		{
			for (int k = 0; k < intraCount; ++k)
			{
				const Candle& c = intraC[intraIndexes[k]];
				const int center = subStart + k * subStep + subWidth / 2;
				subCenters.push_back(center);
				paintCandle(c, center, subWidth, true, false, textGap);
			}
			if (intraOpen)
			{
				const Candle& sub = intraC[intraIndexes.back()];
				segment(sub.first, sub.o, fAt(subCenters.back() + 3), sub.o, intraOpenColor, intraOpenStyle, intraOpenWidth, false);
			}
		}
		if (weeklyProfile && !weekC.empty())
		{
			const Candle& week = weekC.back();
			if (!hidePo3)
				paintCandle(week, weekX, weekWidth, false, true, textGap);
			if (weeklyOpen)
				segment(week.first, week.o, fAt(weekX + 3), week.o, weeklyOpenColor, weeklyOpenStyle, weeklyOpenWidth, false);
		}
		if (showRange)
		{
			const int count = (std::min)((int)mainC.size(), syncRange ? candleCount : rangeCount);
			double rangeHigh = NA_D, rangeLow = NA_D;
			int64_t first = mainC[mainC.size() - count].first;
			for (int k = (int)mainC.size() - count; k < (int)mainC.size(); ++k)
			{
				const Candle& c = mainC[k];
				rangeHigh = naD(rangeHigh) ? c.h : (std::max)(rangeHigh, c.h);
				rangeLow = naD(rangeLow) ? c.l : (std::min)(rangeLow, c.l);
				first = (std::min)(first, c.first);
			}
			const double fractions[5] = { 1.0, 0.75, 0.5, 0.25, 0.0 };
			const char* names[5] = { "DRH", "DR75", "DREQ", "DR25", "DRL" };
			for (int k = 0; k < 5; ++k)
			{
				const double value = rangeLow + (rangeHigh - rangeLow) * fractions[k];
				const COLORREF rc = k == 0 ? rangeHighColor : k == 4 ? rangeLowColor : k == 2 ? rangeEqColor : rangeQuarterColor;
				const int rs = k == 0 ? rangeHighStyle : k == 4 ? rangeLowStyle : k == 2 ? rangeEqStyle : rangeQuarterStyle;
				segment(first, value, fAt(currentX + 3), value, rc, rs, rangeWidth, false);
				if (rangeLabels)
					tag(currentX + 4, value, current.name + " " + names[k], rc, AL_LEFT, labelSize, false);
			}
		}
		if (showVolume && !hidePo3)
			volumeBars(mainC, mainIndexes, mainCenters, mainWidth, lo, hi);
		if (showIntraVolume && intraCount > 0)
		{
			std::vector<int> idx(intraIndexes.begin(), intraIndexes.end());
			volumeBars(intraC, idx, subCenters, subWidth, lo, hi);
		}
		if (showInfo)
		{
			auto section = [&](const Candle& c, const std::string& prefix) {
				if (infoTimeframe) infoRows.push_back(prefix + title(c));
				if (infoCountdown) infoRows.push_back(countdown(c));
				if (infoRange) infoRows.push_back(rangeText(c));
			};
			auto onChart = [&](const Candle& c, int x, double y, const std::string& prefix) {
				std::string notice = infoTimeframe ? prefix + title(c) : prefix;
				if (infoCountdown) notice += (notice.empty() ? "" : "\n") + countdown(c);
				if (infoRange) notice += (notice.empty() ? "" : "\n") + rangeText(c);
				tag(x, y, notice, infoColor, AL_LEFT, infoSize, false);
			};
			if (infoTable)
			{
				section(current, "");
				if (intraCount > 0) section(intraC[intraIndexes.back()], "INTRA ");
				if (weeklyProfile && !weekC.empty()) section(weekC.back(), "WEEKLY ");
			}
			else
			{
				onChart(current, currentX + mainWidth / 2 + 6, current.l - textGap * 3, "");
				if (intraCount > 0)
				{
					const Candle& sub = intraC[intraIndexes.back()];
					onChart(sub, subCenters.back() + subWidth / 2 + 6, sub.l - textGap * 3, "INTRA ");
				}
				if (weeklyProfile && !weekC.empty())
				{
					const Candle& week = weekC.back();
					onChart(week, weekX + weekWidth / 2 + 6, week.l - textGap * 3, "WEEKLY ");
				}
			}
		}
		if (V.cutBoundary)
			issue = "Some chart candles cross PO3 boundaries; use a smaller aligned chart timeframe";
		else if (current.partial)
			issue = "First PO3 period is incomplete in loaded chart history";
		else if (showIntra && intraTf.seconds < chartSeconds && intraCount == 0)
			issue = "No lower-timeframe history available for this PO3 period";
	}
	else if (issue.empty())
		issue = "Waiting for an eligible PO3 period";

	// ---- emit drawings ----
	auto toChart = [&](int64_t ms) -> SCDateTime { return sc.ConvertDateTimeToChartTimeZone(SCFromUtcMs(ms), TIMEZONE_UTC); };

	int usedLines = 0;
	for (const CLine& l : cv.lines)
	{
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.LineNumber = lineBase + SLOT_LINES + usedLines;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		if (l.vertical)
		{
			// Pine extend.both on a vertical segment: full-height vertical line
			t.DrawingType = DRAWING_VERTICALLINE;
			t.BeginDateTime = toChart(l.x1);
		}
		else
		{
			t.DrawingType = DRAWING_LINE;
			t.BeginDateTime = toChart(l.x1);
			t.EndDateTime = toChart(l.x2);
			t.BeginValue = l.y1;
			t.EndValue = l.y2;
		}
		t.Color = l.c;
		t.LineWidth = l.w;
		t.LineStyle = (SubgraphLineStyles)(l.st == LS_SOLID ? LINESTYLE_SOLID : l.st == LS_DASHED ? LINESTYLE_DASH : LINESTYLE_DOT);
		sc.UseTool(t);
		++usedLines;
	}

	int usedBoxes = 0;
	for (const CBox& bx : cv.boxes)
	{
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(bx.x1);
		t.EndDateTime = toChart(bx.x2);
		t.BeginValue = bx.top;
		t.EndValue = bx.bot;
		t.Color = bx.hasBorder ? bx.border : bx.fill;
		t.SecondaryColor = bx.fill;
		t.TransparencyLevel = bx.transp;
		t.LineWidth = bx.hasBorder ? 1 : 0;
		sc.UseTool(t);
		++usedBoxes;
	}

	int usedLabels = 0;
	for (const CLabel& g2 : cv.labels)
	{
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = toChart(g2.x);
		t.BeginValue = g2.y;
		t.Text = g2.txt.c_str();
		t.Color = g2.c;
		t.FontSize = g2.size;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		// label_left: text right of the point; label_up: text below the point
		t.TextAlignment = g2.align == AL_LEFT ? (DT_LEFT | DT_VCENTER) : (DT_CENTER | DT_TOP);
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- info table ----
	int usedInfo = 0;
	if (!infoRows.empty())
	{
		std::string txt;
		for (size_t k = 0; k < infoRows.size(); ++k)
			txt += (k ? "\n" : "") + infoRows[k];
		const int col = infoLocation % 3;    // 0 left, 1 center, 2 right
		const int row = infoLocation / 3;    // 0 top, 1 middle, 2 bottom
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_INFO;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		t.BeginDateTime = col == 0 ? 2.0 : col == 1 ? 50.0 : 98.0;   // horizontal position in % of the chart width
		t.BeginValue = row == 0 ? 98.0 : row == 1 ? 50.0 : 2.0;      // vertical position in % of the region height
		t.TextAlignment = (col == 0 ? DT_LEFT : col == 1 ? DT_CENTER : DT_RIGHT) | (row == 0 ? DT_TOP : row == 1 ? DT_VCENTER : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = infoColor;
		t.FontSize = infoSize;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedInfo = 1;
	}

	// ---- warning (Pine table at top center) ----
	int usedWarn = 0;
	if (!issue.empty())
	{
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_WARN;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		t.BeginDateTime = 50.0;
		t.BeginValue = 98.0;
		t.TextAlignment = DT_CENTER | DT_TOP;
		t.Text = issue.c_str();
		t.Color = infoColor;
		t.FontSize = 9;
		t.FontFace = "Consolas";
		t.TransparentLabelBackground = 1;
		sc.UseTool(t);
		usedWarn = 1;
	}

	// ---- incremental deletion of slots no longer used (Pine endFrame) ----
	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_LINES);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_LABELS);
	sweep(SLOT_INFO, usedInfo, r_UsedInfo, 1);
	sweep(SLOT_WARN, usedWarn, r_UsedWarn, 1);
	r_UsedLines = usedLines;
	r_UsedBoxes = usedBoxes;
	r_UsedLabels = usedLabels;
	r_UsedInfo = usedInfo;
	r_UsedWarn = usedWarn;
}
