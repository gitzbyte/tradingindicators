#include "sierrachart.h"
SCDLLName("Swift Algo X z1.0")

/*
  Swift Algo X  -  Sierra Chart ACSIL port, version z1.0

  Original: "Swift Algo X" (SAX) Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/swift-algo-x/swift-algo-x.pine in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - The series (volume pressure, its EMA spread and stdev, the ATR drift, the
      drift-shifted center EMA, trend EMA, sensitivity reference EMA, ATRs) are
      computed per bar exactly as the Pine ta.* functions define them (EMA / RMA
      seeded with an SMA, na propagation), and recomputed for the forming bar.
    - The regime band (Pine f_tick) and the trade bookkeeping run on closed bars
      only (Pine barstate.isconfirmed) inside the "Calculated bars" window; the
      144-run grid (12 ATR periods x multipliers 1..12) runs alongside it for the
      backtest panel.
    - Trade drawings follow Pine: entry / stop / target lines and risk / reward
      boxes from the signal bar, extended on every processed bar, exit label,
      at most "Visible trade history" trades kept.
    - Trend dashboard: timeframes above the chart use HTF candles built from the
      chart bars (EMA 20/50/100, ATR 14 on the last completed candle, Pine
      request.security f_metrics(1) with lookahead_on); the chart timeframe uses
      the last closed bar.

  Differences from the Pine version
    - Dashboard rows for timeframes below the chart timeframe (Pine
      request.security_lower_tf) cannot be built from the chart's own bars and
      show "—" (not counted in the overall row).
    - HTF candles: intraday periods are anchored at the chart session start time
      (TradingView anchors at the exchange session open); 1D = Sierra trading-day
      date, 1W = Monday-based week. The first candle on the chart is incomplete.
    - Tables are fixed-position multi-line text drawings (monospace font, panel
      background colour); per-cell colours (green / red trend cells, ranging
      cell) are not available, the cell texts carry the same information.
    - "Entry", "Stop Loss", "Take Profit" plots: Pine shows them on the price
      scale only; Sierra draws them as short dashes (change the draw style in the
      subgraph settings if wanted).
    - Tooltips (credit text on labels and panel) do not exist in Sierra; the
      visible credit text is kept, the zero-width watermark characters are not.
    - math.round_to_mintick rounds half away from zero (assumption).
    - Alerts: sc.SetAlert on the closed bar where Pine's alertcondition would be
      true (not on history), when "Enable alerts" is on.
    - The chart must be time based (Pine chart.is_standard).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <limits>

namespace sax_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

const char* const kHandle = "@arleaynt";
const char* const CR = "free script by @arleaynt \xC2\xB7 if you paid for this, you were scammed :(";

const COLORREF BULL = RGB(0x4C, 0xAF, 0x50);
const COLORREF BEAR = RGB(0xFF, 0x52, 0x52);
const COLORREF ENTRY_COLOR = RGB(0x29, 0x62, 0xFF);
const COLORREF RESULT_COLOR = RGB(0x9C, 0x27, 0xB0);
const COLORREF PANEL_BG = RGB(0x15, 0x19, 0x25);
const COLORREF WHITE = RGB(0xFF, 0xFF, 0xFF);

const int GRID_PERIODS[12] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 14, 18, 21 };

struct Run
{
	double upper = NA_D, lower = NA_D;
	int regime = 0, side = 0;
	double entry = NA_D, stop = NA_D, target = NA_D;
	int wins = 0, done = 0;
};

struct Art
{
	int x1 = 0, x2 = 0;
	double entry = NA_D, stop = NA_D, target = NA_D;
	bool hasBoxes = false;
	bool hasTag = false; int signal = 0; double tagY = NA_D;
	bool hasExit = false; int exitX = 0; double exitY = NA_D; std::string exitText; bool exitDown = false;
};

// higher-timeframe metrics (Pine f_metrics on request.security candles)
struct Htf
{
	int mins = 0;
	bool live = false;
	int64_t key = 0;
	double c = NA_D, h = NA_D, l = NA_D;
	std::deque<double> closes;      // for the EMA SMA seeds
	double e20 = NA_D, e50 = NA_D, e100 = NA_D;
	std::deque<double> e100Hist;    // longEma history ([5])
	double prevClose = NA_D, atr = NA_D, trSum = 0;
	int trN = 0;
	int dir = 0; double angle = NA_D;   // metrics of the last completed candle
};

struct State
{
	Run current;
	std::vector<Run> grid;
	std::deque<Art> trades;
	int active = -1;   // index into trades, -1 = na
	Htf htf[8];
	int lastDone = -1;
	int lastAlertBar = -1;
	void Reset(bool optPanel)
	{
		current = Run();
		grid.clear();
		if (optPanel) grid.assign(144, Run());
		trades.clear(); active = -1;
		static const int TFM[8] = { 1, 5, 15, 30, 60, 240, 1440, 10080 };
		for (int k = 0; k < 8; ++k) { htf[k] = Htf(); htf[k].mins = TFM[k]; }
		lastDone = -1; lastAlertBar = -1;
	}
};

struct Series
{
	std::vector<double> vol, volSum, pressure, e5, e13, spread, sigma, tr, drift, cin, center, emaT, ref, e20, e50, e100, atrP;
	std::vector<double> atrG[12];
	int computedTo = 0;   // first index to (re)compute on the next call
	void Reset() { *this = Series(); }
	void Resize(int n)
	{
		std::vector<double>* all[] = { &vol, &volSum, &pressure, &e5, &e13, &spread, &sigma, &tr, &drift, &cin, &center, &emaT, &ref, &e20, &e50, &e100, &atrP };
		for (auto* v : all) v->resize(n, NA_D);
		for (auto& v : atrG) v.resize(n, NA_D);
	}
};

// Pine ta.sma at i over a series accessor (na if not enough bars or any na)
template <class F>
static double SmaAt(F src, int i, int len)
{
	if (i < len - 1) return NA_D;
	double s = 0;
	for (int k = i - len + 1; k <= i; ++k)
	{
		const double v = src(k);
		if (naD(v)) return NA_D;
		s += v;
	}
	return s / len;
}

// pine_ema / pine_rma: seeded with ta.sma, then alpha * src + (1 - alpha) * prev
template <class F>
static double SmoothAt(const std::vector<double>& out, F src, int i, int len, double alpha)
{
	const double prev = i > 0 ? out[i - 1] : NA_D;
	if (naD(prev)) return SmaAt(src, i, len);
	const double v = src(i);
	return naD(v) ? NA_D : alpha * v + (1.0 - alpha) * prev;
}

inline int64_t FloorDiv(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) --q; return q; }

static int64_t PeriodKey(SCStudyInterfaceRef sc, int i, int tfMin)
{
	const SCDateTime dt = sc.BaseDateTimeIn[i];
	if (tfMin >= 1440 && tfMin % 1440 == 0)
	{
		const int day = sc.GetTradingDayDate(dt);
		if (tfMin % 10080 == 0)
		{
			const int dow = SCDateTime((double)day).GetDayOfWeek();
			const int monday = day - ((dow + 6) % 7);
			return FloorDiv(FloorDiv(monday - 2, 7), tfMin / 10080);
		}
		return FloorDiv(day, tfMin / 1440);
	}
	const int64_t secs = (int64_t)dt.GetDate() * 86400 + dt.GetTimeInSeconds() - (sc.UseSecondStartEndTimes ? sc.StartTime2 : sc.StartTime1);
	return FloorDiv(secs, (int64_t)tfMin * 60);
}

// incremental Pine ema on a candle series (closes kept for the SMA seed)
static double EmaNext(double prev, const std::deque<double>& closes, int len)
{
	const int n = (int)closes.size();
	if (naD(prev))
	{
		if (n < len) return NA_D;
		double s = 0;
		for (int k = n - len; k < n; ++k) s += closes[k];
		return s / len;
	}
	const double a = 2.0 / (len + 1);
	return a * closes[n - 1] + (1.0 - a) * prev;
}

static void HtfClose(Htf& t)
{
	t.closes.push_back(t.c);
	if (t.closes.size() > 120) t.closes.pop_front();
	t.e20 = EmaNext(t.e20, t.closes, 20);
	t.e50 = EmaNext(t.e50, t.closes, 50);
	t.e100 = EmaNext(t.e100, t.closes, 100);
	const double tr = naD(t.prevClose) ? t.h - t.l : (std::max)(t.h - t.l, (std::max)(std::fabs(t.h - t.prevClose), std::fabs(t.l - t.prevClose)));
	t.prevClose = t.c;
	if (naD(t.atr)) { t.trSum += tr; t.trN += 1; if (t.trN == 14) t.atr = t.trSum / 14.0; }
	else t.atr = (t.atr * 13.0 + tr) / 14.0;
	t.e100Hist.push_back(t.e100);
	if (t.e100Hist.size() > 6) t.e100Hist.pop_front();
	const double e100_5 = t.e100Hist.size() == 6 ? t.e100Hist.front() : NA_D;
	const double slope = t.atr > 0 ? std::fabs(t.e100 - e100_5) / (5 * t.atr) : NA_D;
	t.dir = t.e20 > t.e50 ? 1 : t.e20 < t.e50 ? -1 : 0;
	t.angle = std::atan(slope) * 180.0 / 3.14159265358979323846;
}

struct TickIn
{
	double center, close, high, low, swingLow, swingHigh, mintick, rr, maxSl;
	bool buyGate, sellGate, slFilter;
};

// Pine f_tick(); returns signal, result through refs
static void Tick(Run& r, double atr, double factor, const TickIn& b, int& signal, int& result)
{
	signal = 0; result = 0;
	if (!naD(atr) && atr > 0)
	{
		if (r.side != 0)
		{
			const bool stopped = r.side == 1 ? b.low <= r.stop : b.high >= r.stop;
			const bool reached = r.side == 1 ? b.high >= r.target : b.low <= r.target;
			if (stopped || reached)
			{
				result = stopped ? -r.side * 2 : r.side;
				r.done += 1;
				r.wins += stopped ? 0 : 1;
				r.side = 0;
			}
		}
		const double u = b.center + atr * factor;
		const double l = b.center - atr * factor;
		const int prev = r.regime;
		if (prev == 0)
			r.regime = b.close >= b.center ? 1 : -1;
		else if (prev == -1 && b.close > r.upper)
			r.regime = 1;
		else if (prev == 1 && b.close < r.lower)
			r.regime = -1;
		r.upper = prev == -1 && r.regime == -1 ? (naD(r.upper) ? NA_D : (std::min)(r.upper, u)) : u;
		r.lower = prev == 1 && r.regime == 1 ? (naD(r.lower) ? NA_D : (std::max)(r.lower, l)) : l;
		if (prev != 0 && prev != r.regime && r.side == 0 && result == 0 && (r.regime == 1 ? b.buyGate : b.sellGate))
		{
			const double stop = r.regime == 1 ? b.swingLow : b.swingHigh;
			const double risk = std::fabs(b.close - stop);
			if (risk >= b.mintick && (!b.slFilter || risk / std::fabs(b.close) * 100 <= b.maxSl))
			{
				signal = r.regime;
				r.side = signal;
				r.entry = b.close;
				r.stop = stop;
				const double raw = b.close + signal * risk * b.rr;
				r.target = b.mintick > 0 ? std::round(raw / b.mintick) * b.mintick : raw;   // math.round_to_mintick
			}
		}
	}
}

static int Utf8Len(const std::string& s)
{
	int n = 0;
	for (unsigned char ch : s) if ((ch & 0xC0) != 0x80) ++n;
	return n;
}
static std::string Pad(const std::string& s, int w)
{
	std::string out = s;
	for (int k = Utf8Len(s); k < w; ++k) out += ' ';
	return out;
}

} // namespace sax_z10

enum InputIndex
{
	IN_SENS = 0, IN_MULT, IN_PERIOD, IN_RR, IN_TREND_LEN, IN_EMA_FILTER, IN_MAX_SL, IN_SL_FILTER,
	IN_TREND_PANEL, IN_OPT_PANEL, IN_TREND_SIZE, IN_OPT_SIZE, IN_BARS, IN_STRUCTURE, IN_VISIBLE,
	IN_SHOW_ZONES, IN_SHOW_LABELS, IN_SHOW_PRICES, IN_SHOW_EMA,
	IN_ALERTS,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

enum { SG_EMA = 0, SG_ENTRY, SG_STOP, SG_TP, SG_COUNT };
static_assert(SG_COUNT <= SC_SUBGRAPHS_AVAILABLE, "subgraphs");

// Pine limits: 300 lines, 200 boxes, 300 labels; 90 trades x (3 lines, 2 boxes, 2 labels)
const int MAX_LINES = 300;
const int MAX_BOXES = 200;
const int MAX_LABELS = 300;
const int SLOT_LINES = 0;
const int SLOT_BOXES = SLOT_LINES + MAX_LINES;
const int SLOT_LABELS = SLOT_BOXES + MAX_BOXES;
const int SLOT_PANELS = SLOT_LABELS + MAX_LABELS;   // 3 panels
const int SLOT_TOTAL = SLOT_PANELS + 3;
static_assert(SLOT_TOTAL < 10000, "slots");

SCSFExport scsf_SwiftAlgoX_z10(SCStudyInterfaceRef sc)
{
	using namespace sax_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedBoxes = sc.GetPersistentInt(3);
	int& r_UsedLabels = sc.GetPersistentInt(4);
	int& r_UsedPanels = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);
	void*& r_Series = sc.GetPersistentPointer(2);

	if (sc.SetDefaults)
	{
		sc.GraphName = "Swift Algo X z1.0";
		sc.StudyDescription = "Port of Swift Algo X (Pine v6) by arleay (@arleaynt). Volume-pressure drift band signals with risk / reward, backtest grid and trend dashboard.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Subgraph[SG_EMA].Name = "Trend EMA";
		sc.Subgraph[SG_EMA].DrawStyle = DRAWSTYLE_LINE;
		sc.Subgraph[SG_EMA].PrimaryColor = RGB(0x00, 0xE6, 0x76);
		sc.Subgraph[SG_EMA].SecondaryColor = BEAR;
		sc.Subgraph[SG_EMA].SecondaryColorUsed = 1;
		sc.Subgraph[SG_EMA].LineWidth = 3;
		sc.Subgraph[SG_EMA].DrawZeros = 0;
		sc.Subgraph[SG_ENTRY].Name = "Entry";
		sc.Subgraph[SG_ENTRY].DrawStyle = DRAWSTYLE_DASH;
		sc.Subgraph[SG_ENTRY].PrimaryColor = ENTRY_COLOR;
		sc.Subgraph[SG_ENTRY].DrawZeros = 0;
		sc.Subgraph[SG_STOP].Name = "Stop Loss";
		sc.Subgraph[SG_STOP].DrawStyle = DRAWSTYLE_DASH;
		sc.Subgraph[SG_STOP].PrimaryColor = BEAR;
		sc.Subgraph[SG_STOP].DrawZeros = 0;
		sc.Subgraph[SG_TP].Name = "Take Profit";
		sc.Subgraph[SG_TP].DrawStyle = DRAWSTYLE_DASH;
		sc.Subgraph[SG_TP].PrimaryColor = BULL;
		sc.Subgraph[SG_TP].DrawZeros = 0;

		sc.Input[IN_SENS].Name = "01 Indicator sensitivity";
		sc.Input[IN_SENS].SetCustomInputStrings("1;5;15;30;60;240;1D");
		sc.Input[IN_SENS].SetCustomInputIndex(5);
		sc.Input[IN_MULT].Name = "01 Algorithm multiplier";
		sc.Input[IN_MULT].SetFloat(2); sc.Input[IN_MULT].SetFloatLimits(0.1, 1000);
		sc.Input[IN_PERIOD].Name = "01 Algorithm period";
		sc.Input[IN_PERIOD].SetInt(14); sc.Input[IN_PERIOD].SetIntLimits(1, 100);
		sc.Input[IN_RR].Name = "01 Risk reward ratio";
		sc.Input[IN_RR].SetFloat(1); sc.Input[IN_RR].SetFloatLimits(0.1, 1000);
		sc.Input[IN_TREND_LEN].Name = "01 Trend EMA period";
		sc.Input[IN_TREND_LEN].SetInt(300); sc.Input[IN_TREND_LEN].SetIntLimits(2, 2000);
		sc.Input[IN_EMA_FILTER].Name = "01 EMA trend filter";
		sc.Input[IN_EMA_FILTER].SetYesNo(1);
		sc.Input[IN_MAX_SL].Name = "01 Max SL size (%)";
		sc.Input[IN_MAX_SL].SetFloat(1); sc.Input[IN_MAX_SL].SetFloatLimits(0.01, 1000);
		sc.Input[IN_SL_FILTER].Name = "01 Enable max SL filter";
		sc.Input[IN_SL_FILTER].SetYesNo(0);
		sc.Input[IN_TREND_PANEL].Name = "01 Show trend dashboard";
		sc.Input[IN_TREND_PANEL].SetYesNo(1);
		sc.Input[IN_OPT_PANEL].Name = "01 Show backtest dashboard";
		sc.Input[IN_OPT_PANEL].SetYesNo(1);
		sc.Input[IN_TREND_SIZE].Name = "01 Trend dashboard size";
		sc.Input[IN_TREND_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_TREND_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_OPT_SIZE].Name = "01 Backtest dashboard size";
		sc.Input[IN_OPT_SIZE].SetCustomInputStrings("Small;Normal;Large");
		sc.Input[IN_OPT_SIZE].SetCustomInputIndex(0);
		sc.Input[IN_BARS].Name = "01 Calculated bars";
		sc.Input[IN_BARS].SetInt(5000); sc.Input[IN_BARS].SetIntLimits(500, 10000);
		sc.Input[IN_STRUCTURE].Name = "01 Stop structure lookback";
		sc.Input[IN_STRUCTURE].SetInt(10); sc.Input[IN_STRUCTURE].SetIntLimits(2, 100);
		sc.Input[IN_VISIBLE].Name = "01 Visible trade history";
		sc.Input[IN_VISIBLE].SetInt(40); sc.Input[IN_VISIBLE].SetIntLimits(1, 90);
		sc.Input[IN_SHOW_ZONES].Name = "01 Show risk and reward zones";
		sc.Input[IN_SHOW_ZONES].SetYesNo(1);
		sc.Input[IN_SHOW_LABELS].Name = "01 Show trade labels";
		sc.Input[IN_SHOW_LABELS].SetYesNo(1);
		sc.Input[IN_SHOW_PRICES].Name = "01 Show active prices on scale";
		sc.Input[IN_SHOW_PRICES].SetYesNo(1);
		sc.Input[IN_SHOW_EMA].Name = "01 Show trend EMA";
		sc.Input[IN_SHOW_EMA].SetYesNo(1);
		sc.Input[IN_ALERTS].Name = "02 Enable alerts (Sierra only)";
		sc.Input[IN_ALERTS].SetYesNo(0);
		return;
	}

	if (sc.LastCallToFunction)
	{
		if (r_State != nullptr) { delete static_cast<State*>(r_State); r_State = nullptr; }
		if (r_Series != nullptr) { delete static_cast<Series*>(r_Series); r_Series = nullptr; }
		return;
	}

	// ---- inputs ----
	static const int SENS_SEC[7] = { 60, 300, 900, 1800, 3600, 14400, 86400 };
	const int sensSeconds = SENS_SEC[(std::min)(6, (std::max)(0, (int)sc.Input[IN_SENS].GetIndex()))];
	const double mult = sc.Input[IN_MULT].GetFloat();
	const int period = sc.Input[IN_PERIOD].GetInt();
	const double rr = sc.Input[IN_RR].GetFloat();
	const int trendLen = sc.Input[IN_TREND_LEN].GetInt();
	const bool emaFilter = sc.Input[IN_EMA_FILTER].GetYesNo() != 0;
	const double maxSl = sc.Input[IN_MAX_SL].GetFloat();
	const bool slFilter = sc.Input[IN_SL_FILTER].GetYesNo() != 0;
	const bool trendPanel = sc.Input[IN_TREND_PANEL].GetYesNo() != 0;
	const bool optPanel = sc.Input[IN_OPT_PANEL].GetYesNo() != 0;
	static const int TREND_FONT[4] = { 7, 9, 11, 14 };
	static const int OPT_FONT[3] = { 9, 11, 14 };
	const int trendFont = TREND_FONT[(std::min)(3, (std::max)(0, (int)sc.Input[IN_TREND_SIZE].GetIndex()))];
	const int optFont = OPT_FONT[(std::min)(2, (std::max)(0, (int)sc.Input[IN_OPT_SIZE].GetIndex()))];
	const int barsLimit = sc.Input[IN_BARS].GetInt();
	const int structure = sc.Input[IN_STRUCTURE].GetInt();
	const int visible = sc.Input[IN_VISIBLE].GetInt();
	const bool showZones = sc.Input[IN_SHOW_ZONES].GetYesNo() != 0;
	const bool showLabels = sc.Input[IN_SHOW_LABELS].GetYesNo() != 0;
	const bool showPrices = sc.Input[IN_SHOW_PRICES].GetYesNo() != 0;
	const bool showEma = sc.Input[IN_SHOW_EMA].GetYesNo() != 0;
	const bool alertsOn = sc.Input[IN_ALERTS].GetYesNo() != 0;

	const bool standard = sc.SecondsPerBar > 0;
	const int chartSeconds = standard ? sc.SecondsPerBar : 0;
	const int refLen = (std::max)(2, (std::min)(3000, (int)std::lround(20.0 * sensSeconds / (std::max)(1, chartSeconds))));
	const bool valid = standard && sensSeconds > chartSeconds;
	const double mintick = sc.TickSize;

	if (r_State == nullptr) r_State = new State();
	if (r_Series == nullptr) r_Series = new Series();
	State& S = *static_cast<State*>(r_State);
	Series& V = *static_cast<Series*>(r_Series);
	if (sc.UpdateStartIndex == 0)
	{
		S.Reset(optPanel);
		V.Reset();
	}

	const int last = sc.ArraySize - 1;
	if (last < 0)
		return;

	// ---- series (Pine ta.*), recomputed from the previous forming bar ----
	V.Resize(sc.ArraySize);
	const int from = (std::max)(0, (std::min)(V.computedTo, last));
	for (int i = from; i <= last; ++i)
	{
		const double H = sc.High[i], L = sc.Low[i];
		const double vol = sc.Volume[i];
		V.vol[i] = naD(vol) ? 0.0 : vol;
		if (i >= 9)
		{
			double s1 = 0, s2 = 0;
			for (int k = i - 9; k <= i; ++k)
			{
				const double ok = sc.Open[k], ck = sc.Close[k];
				const double srk = ck > ok ? sc.High[k] - sc.Low[k] : ck < ok ? sc.Low[k] - sc.High[k] : 0.0;
				s1 += V.vol[k];
				s2 += V.vol[k] * srk;
			}
			V.volSum[i] = s1;
			V.pressure[i] = s1 > 0 ? s2 / s1 : NA_D;
		}
		else
		{
			V.volSum[i] = NA_D;
			V.pressure[i] = NA_D;
		}
		auto pres = [&](int k) { return V.pressure[k]; };
		V.e5[i] = SmoothAt(V.e5, pres, i, 5, 2.0 / 6);
		V.e13[i] = SmoothAt(V.e13, pres, i, 13, 2.0 / 14);
		V.spread[i] = V.e5[i] - V.e13[i];
		{
			double sg = NA_D;
			if (i >= 19)
			{
				double s = 0; bool ok = true;
				for (int k = i - 19; k <= i; ++k) { if (naD(V.spread[k])) { ok = false; break; } s += V.spread[k]; }
				if (ok)
				{
					const double avg = s / 20;
					double ss = 0;
					for (int k = i - 19; k <= i; ++k) ss += (V.spread[k] - avg) * (V.spread[k] - avg);
					sg = std::sqrt(ss / 20);
				}
			}
			V.sigma[i] = sg;
		}
		V.tr[i] = i == 0 ? H - L : (std::max)(H - L, (std::max)(std::fabs(H - sc.Close[i - 1]), std::fabs(L - sc.Close[i - 1])));
		auto trf = [&](int k) { return V.tr[k]; };
		for (int g = 0; g < 12; ++g)
			V.atrG[g][i] = SmoothAt(V.atrG[g], trf, i, GRID_PERIODS[g], 1.0 / GRID_PERIODS[g]);
		V.atrP[i] = SmoothAt(V.atrP, trf, i, period, 1.0 / period);
		const double driftAtr = V.atrG[9][i];   // ta.atr(14)
		V.drift[i] = !naD(V.sigma[i]) && V.sigma[i] > 0 ? V.spread[i] / V.sigma[i] * driftAtr : 0.0;
		V.cin[i] = (V.drift[i] >= 0 ? H : L) + V.drift[i];
		auto cinf = [&](int k) { return V.cin[k]; };
		V.center[i] = SmoothAt(V.center, cinf, i, 5, 2.0 / 6);
		auto cl = [&](int k) { return (double)sc.Close[k]; };
		V.emaT[i] = SmoothAt(V.emaT, cl, i, trendLen, 2.0 / (trendLen + 1));
		V.ref[i] = SmoothAt(V.ref, cl, i, refLen, 2.0 / (refLen + 1));
		V.e20[i] = SmoothAt(V.e20, cl, i, 20, 2.0 / 21);
		V.e50[i] = SmoothAt(V.e50, cl, i, 50, 2.0 / 51);
		V.e100[i] = SmoothAt(V.e100, cl, i, 100, 2.0 / 101);

		// Trend EMA plot
		const double e = V.emaT[i];
		sc.Subgraph[SG_EMA][i] = showEma && !naD(e) ? e : 0;
		sc.Subgraph[SG_EMA].DataColor[i] = (i > 0 && e >= V.emaT[i - 1]) ? sc.Subgraph[SG_EMA].PrimaryColor : sc.Subgraph[SG_EMA].SecondaryColor;
	}
	V.computedTo = last;

	auto setPricePlots = [&](int i) {
		const bool on = showPrices && S.current.side != 0;
		sc.Subgraph[SG_ENTRY][i] = on ? S.current.entry : 0;
		sc.Subgraph[SG_STOP][i] = on ? S.current.stop : 0;
		sc.Subgraph[SG_TP][i] = on ? S.current.target : 0;
	};

	// ---- closed bars (Pine go = ... barstate.isconfirmed ...) ----
	const int lastClosed = sc.ArraySize - 2;
	for (int i = S.lastDone + 1; i <= lastClosed; ++i)
	{
		S.lastDone = i;
		const double H = sc.High[i], L = sc.Low[i], C = sc.Close[i];

		// trend dashboard HTF candles (finalised when the next bar starts a new one)
		if (trendPanel && standard)
		{
			for (Htf& t : S.htf)
			{
				if (t.mins * 60 <= chartSeconds) continue;
				const int64_t key = PeriodKey(sc, i, t.mins);
				if (!t.live || key != t.key) { t.key = key; t.live = true; t.c = C; t.h = H; t.l = L; }
				else { t.c = C; if (H > t.h) t.h = H; if (L < t.l) t.l = L; }
				if (PeriodKey(sc, i + 1, t.mins) != key)
				{
					HtfClose(t);
					t.live = false;
				}
			}
		}

		const bool go = valid && i >= last - barsLimit + 1 && V.volSum[i] > 0 && !naD(V.center[i]) && !naD(V.ref[i]) && !naD(V.sigma[i]);
		int fired = 0, ended = 0;
		if (go)
		{
			TickIn b;
			b.center = V.center[i]; b.close = C; b.high = H; b.low = L;
			double lo = sc.Low[i], hi = sc.High[i];
			for (int k = (std::max)(0, i - structure + 1); k <= i; ++k)
			{
				if (sc.Low[k] < lo) lo = sc.Low[k];
				if (sc.High[k] > hi) hi = sc.High[k];
			}
			b.swingLow = i >= structure - 1 ? lo : NA_D;
			b.swingHigh = i >= structure - 1 ? hi : NA_D;
			b.mintick = mintick; b.rr = rr; b.maxSl = maxSl; b.slFilter = slFilter;
			const double ema = V.emaT[i], ref = V.ref[i];
			b.buyGate = C > ref && (!emaFilter || C > ema);
			b.sellGate = C < ref && (!emaFilter || C < ema);

			int signal = 0, result = 0;
			Tick(S.current, V.atrP[i], mult, b, signal, result);
			fired = signal;
			ended = result;
			if (S.active >= 0)
			{
				// Pine f_finish()
				Art& a = S.trades[S.active];
				a.x2 = i;
				if (result != 0 && showLabels)
				{
					const bool win = std::abs(result) == 1;
					const bool longTrade = win ? result == 1 : result == -2;
					a.hasExit = true;
					a.exitX = i;
					a.exitY = win ? S.current.target : S.current.stop;
					a.exitText = std::string(longTrade ? "Long " : "Short ") + (win ? "TP" : "SL");
					a.exitDown = longTrade == win;
				}
				if (result != 0)
					S.active = -1;
			}
			if (signal != 0)
			{
				// Pine f_new_art()
				Art a;
				a.x1 = i; a.x2 = i + 1;
				a.entry = S.current.entry; a.stop = S.current.stop; a.target = S.current.target;
				a.hasBoxes = showZones;
				a.hasTag = showLabels; a.signal = signal; a.tagY = signal == 1 ? L : H;
				S.trades.push_back(a);
				S.active = (int)S.trades.size() - 1;
				if ((int)S.trades.size() > visible)
				{
					S.trades.pop_front();
					S.active -= 1;   // the shifted trade is never the new active one
				}
			}
			if (optPanel && !S.grid.empty())
			{
				for (int g = 0; g < (int)S.grid.size(); ++g)
				{
					const int p = g % 12;
					const double m = std::floor(g / 12.0) + 1;
					int ss = 0, rs = 0;
					Tick(S.grid[g], V.atrG[p][i], m, b, ss, rs);
				}
			}
		}
		setPricePlots(i);

		if (alertsOn && (fired != 0 || ended != 0) && i == lastClosed && !sc.IsFullRecalculation && i != S.lastAlertBar)
		{
			S.lastAlertBar = i;
			const std::string tail = std::string(" \xC2\xB7 ") + CR;
			if (fired == 1) sc.SetAlert(1, i, ("Momentum Buy" + tail).c_str());
			if (fired == -1) sc.SetAlert(1, i, ("Momentum Sell" + tail).c_str());
			if (std::abs(ended) == 1) sc.SetAlert(1, i, ("Momentum TP" + tail).c_str());
			if (std::abs(ended) == 2) sc.SetAlert(1, i, ("Momentum SL" + tail).c_str());
		}
	}
	setPricePlots(last);

	// ---- HideStudy ----
	const int lineBase = 75000000 + 11 * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedBoxes = r_UsedLabels = r_UsedPanels = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	// bar index to time; bar_index + 1 past the last bar is extrapolated
	auto barDT = [&](int idx) -> SCDateTime {
		if (idx <= last) return sc.BaseDateTimeIn[(std::max)(0, idx)];
		return SCDateTime(sc.BaseDateTimeIn[last].GetAsDouble() + (double)(idx - last) * (chartSeconds > 0 ? chartSeconds : 60) / 86400.0);
	};

	int usedLines = 0, usedBoxes = 0, usedLabels = 0;
	auto line = [&](int x1, int x2, double y, COLORREF col) {
		if (usedLines >= MAX_LINES) return;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_LINE;
		t.LineNumber = lineBase + SLOT_LINES + usedLines;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = barDT(x1);
		t.EndDateTime = barDT(x2);
		t.BeginValue = y;
		t.EndValue = y;
		t.Color = col;
		t.LineWidth = 1;
		t.LineStyle = LINESTYLE_SOLID;
		sc.UseTool(t);
		++usedLines;
	};
	auto box = [&](int x1, int x2, double top, double bot, COLORREF fill) {
		if (usedBoxes >= MAX_BOXES) return;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_BOXES + usedBoxes;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = barDT(x1);
		t.EndDateTime = barDT(x2);
		t.BeginValue = top;
		t.EndValue = bot;
		t.Color = fill;            // Pine border_color = na
		t.SecondaryColor = fill;
		t.TransparencyLevel = 88;  // color.new(c, 88)
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedBoxes;
	};
	auto label = [&](int x, double y, const std::string& s, COLORREF bgc, bool down) {
		if (usedLabels >= MAX_LABELS) return;
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_LABELS + usedLabels;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = barDT(x);
		t.BeginValue = y;
		t.Text = s.c_str();
		t.Color = WHITE;
		t.FontBackColor = bgc;
		t.TransparentLabelBackground = 0;
		t.FontSize = 9;   // size.small
		t.TextAlignment = down ? (DT_CENTER | DT_BOTTOM) : (DT_CENTER | DT_TOP);
		sc.UseTool(t);
		++usedLabels;
	};

	for (const Art& a : S.trades)
	{
		line(a.x1, a.x2, a.entry, ENTRY_COLOR);
		line(a.x1, a.x2, a.stop, BEAR);
		line(a.x1, a.x2, a.target, BULL);
		if (a.hasBoxes)
		{
			box(a.x1, a.x2, (std::max)(a.entry, a.stop), (std::min)(a.entry, a.stop), BEAR);
			box(a.x1, a.x2, (std::max)(a.entry, a.target), (std::min)(a.entry, a.target), BULL);
		}
		if (a.hasTag)
			label(a.x1, a.tagY, a.signal == 1 ? "Buy" : "Sell", a.signal == 1 ? BULL : BEAR, a.signal != 1);
		if (a.hasExit)
			label(a.exitX, a.exitY, a.exitText, RESULT_COLOR, a.exitDown);
	}

	// ---- panels (Pine tables) ----
	int usedPanels = 0;
	auto panel = [&](int slot, const std::string& txt, double hx, double vy, int align, int font) {
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_TEXT;
		t.LineNumber = lineBase + SLOT_PANELS + slot;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.UseRelativeVerticalValues = 1;
		t.BeginDateTime = hx;
		t.BeginValue = vy;
		t.TextAlignment = align;
		t.Text = txt.c_str();
		t.Color = WHITE;
		t.FontBackColor = PANEL_BG;
		t.TransparentLabelBackground = 0;
		t.FontSize = font;
		t.FontFace = "Consolas";
		sc.UseTool(t);
	};
	const std::string DASH = "\xE2\x80\x94";   // —
	const std::string DOT = " \xC2\xB7 ";      // ·
	auto fmt2 = [](double v) {   // str.tostring(v, "#.##")
		char buf[32];
		snprintf(buf, sizeof(buf), "%.2f", v);
		std::string s = buf;
		while (!s.empty() && s.back() == '0') s.pop_back();
		if (!s.empty() && s.back() == '.') s.pop_back();
		return s;
	};
	auto wr = [](const Run& r) { return r.done > 0 ? 100.0 * r.wins / r.done : NA_D; };
	auto pct = [&](double rate, int n) { return naD(rate) ? DASH : fmt2(rate) + "%" + DOT + std::to_string(n); };

	bool optShown = false, trendShown = false, statusShown = false;
	if (optPanel)
	{
		double best = NA_D; int bestIndex = -1; int bestN = 0;
		for (int g = 0; g < (int)S.grid.size(); ++g)
		{
			const double rate = wr(S.grid[g]);
			if (!naD(rate) && (naD(best) || rate > best || (rate == best && S.grid[g].done > bestN)))
			{
				best = rate; bestIndex = g; bestN = S.grid[g].done;
			}
		}
		const int w = 17;
		std::string txt;
		txt += Pad("Backtesting", w) + "Win %" + DOT + "trades\n";
		txt += Pad("Current setting", w) + pct(wr(S.current), S.current.done) + "\n";
		txt += Pad("Best historical", w) + pct(best, bestN) + "\n";
		txt += Pad("Multiplier", w) + (bestIndex < 0 ? DASH : std::to_string(bestIndex / 12 + 1)) + "\n";
		txt += Pad("Period", w) + (bestIndex < 0 ? DASH : std::to_string(GRID_PERIODS[bestIndex % 12])) + "\n";
		txt += Pad("Sample", w) + "In-sample" + DOT + "144\n";
		txt += Pad("Credit", w) + "free" + DOT + kHandle + " on X";
		panel(0, txt, 98.0, 98.0, DT_RIGHT | DT_TOP, optFont);
		optShown = true;
	}
	if (trendPanel)
	{
		static const char* NAMES[8] = { "1m", "5m", "15m", "30m", "1H", "4H", "1D", "1W" };
		int ups = 0, downs = 0, ranges = 0, used = 0;
		double angleSum = 0;
		std::string txt = Pad("Timeframe", 11) + Pad("Trend", 7) + Pad("Strength", 10) + "Ranging\n";
		for (int k = 0; k < 8; ++k)
		{
			int d = 0; double a = NA_D;
			const Htf& t = S.htf[k];
			if (standard)
			{
				const int seconds = t.mins * 60;
				if (seconds > chartSeconds) { d = t.dir; a = t.angle; }
				else if (seconds == chartSeconds && lastClosed >= 0)
				{
					// f_metrics(0) on the last closed bar (barstate.isconfirmed ? d : d[1])
					const int j = lastClosed;
					const double f = V.e20[j], s = V.e50[j], le = V.e100[j], atr = V.atrG[9][j];
					const double le5 = j >= 5 ? V.e100[j - 5] : NA_D;
					const double slope = atr > 0 ? std::fabs(le - le5) / (5 * atr) : NA_D;
					d = f > s ? 1 : f < s ? -1 : 0;
					a = std::atan(slope) * 180.0 / 3.14159265358979323846;
				}
				// lower timeframes: Pine request.security_lower_tf, not available (na)
			}
			const bool known = !naD(a);
			const bool ranging = known && a < 5;
			if (known)
			{
				ups += d == 1 ? 1 : 0;
				downs += d == -1 ? 1 : 0;
				ranges += ranging ? 1 : 0;
				used += 1;
				angleSum += a;
			}
			txt += Pad(NAMES[k], 11)
				+ Pad(!known ? DASH : d == 1 ? "Up" : d == -1 ? "Down" : "Flat", 7)
				+ Pad(!known ? DASH : a >= 8 ? "High" : a >= 3 ? "Medium" : "Low", 10)
				+ (!known ? DASH : ranging ? "\xE2\x97\x8F" : "\xE2\x97\x8B") + "\n";
		}
		const double mean = used > 0 ? angleSum / used : NA_D;
		txt += Pad("Overall", 11)
			+ Pad(std::to_string(ups) + "\xE2\x86\x91 / " + std::to_string(downs) + "\xE2\x86\x93", 7)
			+ Pad(naD(mean) ? DASH : mean >= 8 ? "High" : mean >= 3 ? "Medium" : "Low", 10)
			+ std::to_string(ranges) + "/" + std::to_string(used);
		panel(1, txt, 98.0, 2.0, DT_RIGHT | DT_BOTTOM, trendFont);
		trendShown = true;
	}
	{
		const double vs = V.volSum[last];
		const std::string notice = !standard ? "Use standard candles" : !valid ? "Set sensitivity above chart timeframe" : (naD(vs) || vs <= 0) ? "Waiting for volume data" : "";
		if (!notice.empty())
		{
			panel(2, notice, 50.0, 98.0, DT_CENTER | DT_TOP, 9);
			statusShown = true;
		}
	}
	usedPanels = (optShown ? 1 : 0) | (trendShown ? 2 : 0) | (statusShown ? 4 : 0);

	const bool fullSweep = sc.IsFullRecalculation || sc.UpdateStartIndex == 0 || wasHidden;
	auto sweep = [&](int base, int used, int prevUsed, int maxSlots) {
		const int to = fullSweep ? maxSlots : (std::min)(prevUsed, maxSlots);
		for (int k = used; k < to; ++k)
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + base + k);
	};
	sweep(SLOT_LINES, usedLines, r_UsedLines, MAX_LINES);
	sweep(SLOT_BOXES, usedBoxes, r_UsedBoxes, MAX_BOXES);
	sweep(SLOT_LABELS, usedLabels, r_UsedLabels, MAX_LABELS);
	// panels: bit mask of the three panel slots
	for (int k = 0; k < 3; ++k)
	{
		const bool now = (usedPanels >> k) & 1;
		const bool before = (r_UsedPanels >> k) & 1;
		if (!now && (before || fullSweep))
			sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + SLOT_PANELS + k);
	}
	r_UsedLines = usedLines;
	r_UsedBoxes = usedBoxes;
	r_UsedLabels = usedLabels;
	r_UsedPanels = usedPanels;
}
