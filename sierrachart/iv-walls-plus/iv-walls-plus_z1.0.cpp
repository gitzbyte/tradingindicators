#include "sierrachart.h"
SCDLLName("IV Walls+ z1.0")

/*
  IV Walls+  -  Sierra Chart ACSIL port, version z1.0

  Original: "IV Walls+" Pine Script v6 indicator by arleay (X: @arleaynt).
  Source:   pinescript/iv-walls-plus/iv-walls-plus.pine in this repository.
  License:  the original is published under the Mozilla Public License 2.0
            (https://mozilla.org/MPL/2.0/), (c) arleay. This port is a derived
            work and is distributed under the same license.

  Changelog
    z1.0 (2026-11-28)  First port.

  How the port maps the Pine script
    - The session roll (timeframe.change("D") or first bar) is detected with
      Sierra's trading-day date. Each new session builds one Day (anchor, IV,
      expected move) exactly like Pine makeDay(); the newest N days are kept.
    - The first bar of a session only needs that bar's open, the previous
      bar's close and the IV value, which do not change while the bar forms,
      so every bar (the forming one included) is processed once.
    - Lines, labels and shades are rebuilt on every update from the stored
      days, with the Pine stretch / endDay x positions (barstate.islast pass).

  Differences from the Pine version (Sierra has no direct equivalent)
    - The IV index (Pine request.security("CBOE:VIX", "D", close[1])) cannot be
      requested from a study. Open the index (VIX, VXN, GVZ or OVX) in another
      chart of the same chartbook, preferably a daily chart, and enter its
      chart number in "IV index chart number". The value used for a session is
      the close of the last bar of that chart dated before the session's
      trading day. "Auto" still picks the index name from the symbol root
      (NQ/MNQ/QQQ -> VXN, ES/MES/SPY/SPX -> VIX, GC/MGC/GLD -> GVZ,
      CL/MCL/USO -> OVX); the root is read from the leading letters of the
      Sierra symbol (with or without a futures month letter), so feed-specific
      symbol names that do not start with the root are not recognised.
    - Session open and prior close (Pine daily open / close[1]) come from the
      chart's own bars: the open of the first bar of the trading day and the
      close of the bar before it. The first day loaded has no prior close, and
      its open is the first loaded bar's open if the chart starts mid-session.
      Session boundaries follow the chart's session times.
    - Pine linefill shades -> transparent rectangles between the two lines.
    - The invisible anchor line (anchor line off) is not drawn; Sierra lines
      have no alpha. Shading still starts from the anchor, as in Pine.
    - Panel (Pine table) -> one fixed-position monospace text drawing. Its text
      colour is an input (Pine used the chart foreground colour with faded
      keys and grey cell backgrounds). Tooltips are dropped. The zero-width
      watermark characters are omitted; the credit row is kept.
    - math.round_to_mintick uses std::round (half away from zero).
    - "Intraday charts only" is tested with sc.ChartDataType (INTRADAY_DATA)
      and a bar period below one day (intraday-data charts set to 1 day or
      longer bars count as non-intraday, like Pine's D/W/M timeframes).
    - Bars drawn past the last bar use the chart bar period (time-based charts).
*/

#include <deque>
#include <vector>
#include <string>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cctype>
#include <algorithm>
#include <limits>
#include <climits>

namespace ivw_z10 {

const double NA_D = std::numeric_limits<double>::quiet_NaN();
inline bool naD(double v) { return std::isnan(v); }

struct Day
{
	int b0 = 0;
	double anchor = NA_D;
	double iv = NA_D;
	double em = NA_D;
	bool ok = false;        // Pine: not na(d.al)
	bool ended = false;     // endDay() was called
	int endX = 0;           // x2 given by endDay()
	bool labelsKept = true; // endDay() deletes labels when "Labels on past days" is off
};

struct State
{
	std::deque<Day> days;
	int lastDone = -1;
	int ivPtr = 0;      // moving search pointer into the IV chart
	void Reset()
	{
		days.clear();
		lastDone = -1;
		ivPtr = 0;
	}
};

// leading letters of the symbol, matched against a root with an optional month letter
static std::string RootOf(const char* sym)
{
	static const char* ROOTS[] = { "MNQ", "MES", "MGC", "MCL", "QQQ", "SPY", "SPX", "GLD", "USO", "NQ", "ES", "GC", "CL" };
	std::string s = sym != nullptr ? sym : "";
	size_t p = 0;
	if (!s.empty() && s[0] == '[')
	{
		size_t q = s.find(']');
		if (q != std::string::npos) p = q + 1;
	}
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

static double RoundToTick(double v, double tick)
{
	if (tick <= 0) return v;
	return std::round(v / tick) * tick;
}

struct DLine { int x1, x2; double y; COLORREF c; int st; int w; };
struct DLabel { int x; double y; std::string txt; COLORREF c; };
struct DFill { int x1, x2; double a, b; COLORREF c; };

} // namespace ivw_z10

enum InputIndex
{
	IN_IV_MODE = 0, IN_IV_CHART, IN_IV_MANUAL, IN_HORIZON, IN_ANCHOR, IN_VRP, IN_USE05, IN_USE10, IN_USE15, IN_USE20,
	IN_DAYS, IN_SHOW_ANCHOR, IN_SHADE, IN_LABELS, IN_PRICES, IN_PAST, IN_EXTEND, IN_TEXT_SIZE,
	IN_WALL_STYLE, IN_WALL_W, IN_UP_COL, IN_DN_COL, IN_ANCHOR_COL, IN_ANCHOR_STYLE, IN_SHADE_T,
	IN_PANEL, IN_PANEL_POS, IN_PANEL_SIZE, IN_PANEL_COLOR,
	IN_LAST
};
static_assert(IN_LAST < SC_INPUTS_AVAILABLE, "too many inputs");

// Pine limits are 500 lines / 500 labels; 10 days use at most 90 lines, 90 labels, 80 fills,
// so the limits are never reached and smaller slot ranges are used.
const int MAX_LINES = 100;
const int MAX_LABELS = 100;
const int MAX_FILLS = 100;
const int SLOT_LINES = 0;
const int SLOT_LABELS = SLOT_LINES + MAX_LINES;
const int SLOT_FILLS = SLOT_LABELS + MAX_LABELS;
const int SLOT_PANEL = SLOT_FILLS + MAX_FILLS;
const int SLOT_TOTAL = SLOT_PANEL + 1;
static_assert(SLOT_TOTAL < 10000, "slot range");

SCSFExport scsf_IVWallsPlus_z10(SCStudyInterfaceRef sc)
{
	using namespace ivw_z10;

	int& r_PreviousHideState = sc.GetPersistentInt(1);
	int& r_UsedLines = sc.GetPersistentInt(2);
	int& r_UsedLabels = sc.GetPersistentInt(3);
	int& r_UsedFills = sc.GetPersistentInt(4);
	int& r_UsedPanel = sc.GetPersistentInt(5);
	void*& r_State = sc.GetPersistentPointer(1);

	if (sc.SetDefaults)
	{
		sc.GraphName = "IV Walls+ z1.0";
		sc.StudyDescription = "Port of IV Walls+ (Pine v6) by arleay (@arleaynt). Expected-move walls for the session from an implied volatility index.";
		sc.GraphRegion = 0;
		sc.AutoLoop = 0;
		sc.ValueFormat = VALUEFORMAT_INHERITED;

		sc.Input[IN_IV_MODE].Name = "01 IV index";
		sc.Input[IN_IV_MODE].SetCustomInputStrings("Auto;VIX;VXN;GVZ;OVX;Manual");
		sc.Input[IN_IV_MODE].SetCustomInputIndex(0);
		sc.Input[IN_IV_CHART].Name = "01 IV index chart number (0 = none, Sierra only)";
		sc.Input[IN_IV_CHART].SetInt(0); sc.Input[IN_IV_CHART].SetIntLimits(0, 10000);
		sc.Input[IN_IV_MANUAL].Name = "01 Manual IV (%)";
		sc.Input[IN_IV_MANUAL].SetFloat(18.0); sc.Input[IN_IV_MANUAL].SetFloatLimits(1.0, 200.0);
		sc.Input[IN_HORIZON].Name = "01 Horizon (days)";
		sc.Input[IN_HORIZON].SetFloat(1.0); sc.Input[IN_HORIZON].SetFloatLimits(0.25, 30.0);
		sc.Input[IN_ANCHOR].Name = "01 Anchor";
		sc.Input[IN_ANCHOR].SetCustomInputStrings("Session open;Prior close");
		sc.Input[IN_ANCHOR].SetCustomInputIndex(0);
		sc.Input[IN_VRP].Name = "01 Realised move scalar";
		sc.Input[IN_VRP].SetFloat(0.70); sc.Input[IN_VRP].SetFloatLimits(0.40, 1.00);
		sc.Input[IN_USE05].Name = "01 Wall 0.5";
		sc.Input[IN_USE05].SetYesNo(1);
		sc.Input[IN_USE10].Name = "01 Wall 1.0";
		sc.Input[IN_USE10].SetYesNo(1);
		sc.Input[IN_USE15].Name = "01 Wall 1.5";
		sc.Input[IN_USE15].SetYesNo(0);
		sc.Input[IN_USE20].Name = "01 Wall 2.0";
		sc.Input[IN_USE20].SetYesNo(0);

		sc.Input[IN_DAYS].Name = "02 Days shown";
		sc.Input[IN_DAYS].SetInt(3); sc.Input[IN_DAYS].SetIntLimits(1, 10);
		sc.Input[IN_SHOW_ANCHOR].Name = "02 Anchor line";
		sc.Input[IN_SHOW_ANCHOR].SetYesNo(1);
		sc.Input[IN_SHADE].Name = "02 Shade";
		sc.Input[IN_SHADE].SetYesNo(0);
		sc.Input[IN_LABELS].Name = "02 Labels";
		sc.Input[IN_LABELS].SetYesNo(1);
		sc.Input[IN_PRICES].Name = "02 Prices";
		sc.Input[IN_PRICES].SetYesNo(1);
		sc.Input[IN_PAST].Name = "02 Labels on past days";
		sc.Input[IN_PAST].SetYesNo(0);
		sc.Input[IN_EXTEND].Name = "02 Extend right (bars)";
		sc.Input[IN_EXTEND].SetInt(15); sc.Input[IN_EXTEND].SetIntLimits(2, 200);
		sc.Input[IN_TEXT_SIZE].Name = "02 Text";
		sc.Input[IN_TEXT_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_TEXT_SIZE].SetCustomInputIndex(1);

		sc.Input[IN_WALL_STYLE].Name = "03 Walls style";
		sc.Input[IN_WALL_STYLE].SetCustomInputStrings("Solid;Dashed;Dotted");
		sc.Input[IN_WALL_STYLE].SetCustomInputIndex(1);
		sc.Input[IN_WALL_W].Name = "03 Walls width";
		sc.Input[IN_WALL_W].SetInt(1); sc.Input[IN_WALL_W].SetIntLimits(1, 4);
		sc.Input[IN_UP_COL].Name = "03 Upper";
		sc.Input[IN_UP_COL].SetColor(RGB(0xF2, 0x36, 0x45));
		sc.Input[IN_DN_COL].Name = "03 Lower";
		sc.Input[IN_DN_COL].SetColor(RGB(0x29, 0x62, 0xFF));
		sc.Input[IN_ANCHOR_COL].Name = "03 Anchor";
		sc.Input[IN_ANCHOR_COL].SetColor(RGB(0x78, 0x7B, 0x86));
		sc.Input[IN_ANCHOR_STYLE].Name = "03 Anchor style";
		sc.Input[IN_ANCHOR_STYLE].SetCustomInputStrings("Solid;Dashed;Dotted");
		sc.Input[IN_ANCHOR_STYLE].SetCustomInputIndex(2);
		sc.Input[IN_SHADE_T].Name = "03 Shade transparency";
		sc.Input[IN_SHADE_T].SetInt(92); sc.Input[IN_SHADE_T].SetIntLimits(0, 100);

		sc.Input[IN_PANEL].Name = "04 Panel";
		sc.Input[IN_PANEL].SetYesNo(1);
		sc.Input[IN_PANEL_POS].Name = "04 Panel position";
		sc.Input[IN_PANEL_POS].SetCustomInputStrings("Top Right;Bottom Right;Top Left;Bottom Left");
		sc.Input[IN_PANEL_POS].SetCustomInputIndex(0);
		sc.Input[IN_PANEL_SIZE].Name = "04 Panel text";
		sc.Input[IN_PANEL_SIZE].SetCustomInputStrings("Tiny;Small;Normal;Large");
		sc.Input[IN_PANEL_SIZE].SetCustomInputIndex(1);
		sc.Input[IN_PANEL_COLOR].Name = "04 Panel text color (Sierra only)";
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
	static const char* MODE_NAME[] = { "Auto", "VIX", "VXN", "GVZ", "OVX", "Manual" };
	const int ivMode = (std::min)(5, (std::max)(0, (int)sc.Input[IN_IV_MODE].GetIndex()));
	const int ivChart = sc.Input[IN_IV_CHART].GetInt();
	const double ivManual = sc.Input[IN_IV_MANUAL].GetFloat();
	const double horizonD = sc.Input[IN_HORIZON].GetFloat();
	const bool anchorOpen = (int)sc.Input[IN_ANCHOR].GetIndex() == 0;
	const double vrp = sc.Input[IN_VRP].GetFloat();
	const bool onK[4] = { sc.Input[IN_USE05].GetYesNo() != 0, sc.Input[IN_USE10].GetYesNo() != 0, sc.Input[IN_USE15].GetYesNo() != 0, sc.Input[IN_USE20].GetYesNo() != 0 };
	const int daysShown = sc.Input[IN_DAYS].GetInt();
	const bool showAnchor = sc.Input[IN_SHOW_ANCHOR].GetYesNo() != 0;
	const bool showShade = sc.Input[IN_SHADE].GetYesNo() != 0;
	const bool showLabels = sc.Input[IN_LABELS].GetYesNo() != 0;
	const bool showPrices = sc.Input[IN_PRICES].GetYesNo() != 0;
	const bool showPast = sc.Input[IN_PAST].GetYesNo() != 0;
	const int extendBars = sc.Input[IN_EXTEND].GetInt();
	static const int FONT_SIZES[] = { 7, 9, 11, 14 };
	const int txtSize = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_TEXT_SIZE].GetIndex()))];
	const int wallStyle = (int)sc.Input[IN_WALL_STYLE].GetIndex();
	const int wallW = sc.Input[IN_WALL_W].GetInt();
	const COLORREF upCol = sc.Input[IN_UP_COL].GetColor();
	const COLORREF dnCol = sc.Input[IN_DN_COL].GetColor();
	const COLORREF anchorCol = sc.Input[IN_ANCHOR_COL].GetColor();
	const int anchorStyle = (int)sc.Input[IN_ANCHOR_STYLE].GetIndex();
	const int shadeT = sc.Input[IN_SHADE_T].GetInt();
	const bool showPanel = sc.Input[IN_PANEL].GetYesNo() != 0;
	const int panelSpot = (int)sc.Input[IN_PANEL_POS].GetIndex();
	const int panelSize = FONT_SIZES[(std::min)(3, (std::max)(0, (int)sc.Input[IN_PANEL_SIZE].GetIndex()))];
	const COLORREF panelColor = sc.Input[IN_PANEL_COLOR].GetColor();

	// Pine timeframe.isintraday: intraday data with a bar period below one day
	// (SecondsPerBar is 0 for non-time-based bars such as tick, volume or range bars)
	const bool intraday = sc.ChartDataType == INTRADAY_DATA && sc.SecondsPerBar < 86400;

	// ---- iv index: Pine autoSym / ivSym / ivWanted ----
	const std::string root = RootOf(sc.Symbol.GetChars());
	std::string autoTag = (root == "NQ" || root == "MNQ" || root == "QQQ") ? "VXN"
		: (root == "ES" || root == "MES" || root == "SPY" || root == "SPX") ? "VIX"
		: (root == "GC" || root == "MGC" || root == "GLD") ? "GVZ"
		: (root == "CL" || root == "MCL" || root == "USO") ? "OVX" : "";
	const std::string ivSym = ivMode == 0 ? autoTag : ivMode == 5 ? std::string("") : std::string(MODE_NAME[ivMode]);
	const bool ivWanted = !ivSym.empty();
	const std::string ivTag = ivMode == 5 ? std::string("manual") : ivWanted ? ivSym : std::string("none");

	SCGraphData ivData;
	SCDateTimeArray ivDT;
	bool ivHave = false;
	if (ivWanted && ivMode != 5 && ivChart > 0 && ivChart != sc.ChartNumber)
	{
		sc.GetChartBaseData(ivChart, ivData);
		sc.GetChartDateTimeArray(ivChart, ivDT);
		ivHave = ivDT.GetArraySize() > 0 && ivData[SC_LAST].GetArraySize() >= ivDT.GetArraySize();
	}

	if (r_State == nullptr)
		r_State = new State();
	State& S = *static_cast<State*>(r_State);

	if (sc.UpdateStartIndex == 0)
		S.Reset();

	// ---- session roll (Pine: if newSess ...) ----
	const int lastIdx = sc.ArraySize - 1;
	for (int i = S.lastDone + 1; i <= lastIdx; ++i)
	{
		S.lastDone = i;
		if (!intraday)
			continue;
		const int day = sc.GetTradingDayDate(sc.BaseDateTimeIn[i]);
		const bool newSess = i == 0 || day != sc.GetTradingDayDate(sc.BaseDateTimeIn[i - 1]);
		if (!newSess)
			continue;

		// Pine ivRaw: index close of the previous day (close[1] of the daily series)
		double ivRaw = NA_D;
		if (ivHave)
		{
			const int n = ivDT.GetArraySize();
			if (S.ivPtr >= n) S.ivPtr = n - 1;
			if (S.ivPtr < 0) S.ivPtr = 0;
			while (S.ivPtr + 1 < n && ivDT[S.ivPtr + 1].GetDate() < day) ++S.ivPtr;
			while (S.ivPtr > 0 && ivDT[S.ivPtr].GetDate() >= day) --S.ivPtr;
			if (ivDT[S.ivPtr].GetDate() < day)
			{
				const double v = ivData[SC_LAST][S.ivPtr];
				if (v > 0) ivRaw = v;
			}
		}
		const double ivUse = ivMode == 5 ? ivManual : ivWanted ? ivRaw : NA_D;
		const double dOpen = sc.Open[i];
		const double pdc = i > 0 ? sc.Close[i - 1] : NA_D;

		// Pine: endDay(days.last(), bar_index - 1)
		if (!S.days.empty())
		{
			Day& prev = S.days.back();
			prev.ended = true;
			prev.endX = i - 1;
			if (!showPast) prev.labelsKept = false;
		}

		// Pine makeDay()
		Day d;
		const double a = anchorOpen ? dOpen : pdc;
		d.ok = !naD(a) && !naD(ivUse) && ivUse > 0;
		d.b0 = i;
		d.anchor = a;
		d.iv = ivUse;
		d.em = d.ok ? a * (ivUse / 100.0) * std::sqrt(horizonD / 365.0) * vrp : NA_D;
		S.days.push_back(d);
		while ((int)S.days.size() > daysShown)
			S.days.pop_front();
	}

	// ---- HideStudy: calculation above keeps running, drawings removed once ----
	const int lineBase = 75000000 + 4 * 1000000 + sc.StudyGraphInstanceID * 10000;
	if (sc.HideStudy)
	{
		if (!r_PreviousHideState)
		{
			for (int k = 0; k < SLOT_TOTAL; ++k)
				sc.DeleteACSChartDrawing(sc.ChartNumber, TOOL_DELETE_CHARTDRAWING, lineBase + k);
		}
		r_PreviousHideState = 1;
		r_UsedLines = r_UsedLabels = r_UsedFills = r_UsedPanel = 0;
		return;
	}
	const bool wasHidden = r_PreviousHideState != 0;
	r_PreviousHideState = 0;

	if (lastIdx < 0)
		return;

	auto price = [&](double p) -> std::string { return std::string(sc.FormatGraphValue(p, sc.BaseGraphValueFormat).GetChars()); };
	auto styleOf = [](int idx) -> int { return idx == 0 ? LINESTYLE_SOLID : idx == 1 ? LINESTYLE_DASH : LINESTYLE_DOT; };
	// bar index -> chart date-time; indexes past the last bar are projected with the bar period
	auto xTime = [&](int idx) -> SCDateTime {
		if (idx <= lastIdx)
			return sc.BaseDateTimeIn[(std::max)(0, idx)];
		return SCDateTime(sc.BaseDateTimeIn[lastIdx].GetAsDouble() + (double)(idx - lastIdx) * sc.SecondsPerBar / 86400.0);
	};

	std::vector<DLine> lines;
	std::vector<DLabel> labels;
	std::vector<DFill> fills;
	static const double KS[4] = { 0.5, 1.0, 1.5, 2.0 };

	for (size_t di = 0; di < S.days.size(); ++di)
	{
		const Day& d = S.days[di];
		if (!d.ok)
			continue;
		const bool isLast = di + 1 == S.days.size();
		// Pine stretch(): ended days end at endDay's x, the live day at bar_index + extendBars
		const int x2 = isLast ? lastIdx + extendBars : d.ended ? d.endX : d.b0 + 1;
		const bool lbl = d.labelsKept;
		if (showAnchor)
			lines.push_back(DLine{ d.b0, x2, d.anchor, anchorCol, styleOf(anchorStyle), 1 });
		if (showAnchor && showLabels && lbl)
			labels.push_back(DLabel{ x2, d.anchor, std::string(anchorOpen ? "open" : "close") + (showPrices ? " " + price(d.anchor) : ""), anchorCol });
		for (int sd = 1; sd >= -1; sd -= 2)
		{
			// Pine addSide(): each wall is shaded against the previous line (anchor first)
			double prevY = d.anchor;
			const COLORREF c = sd == 1 ? upCol : dnCol;
			for (int k = 0; k < 4; ++k)
			{
				if (!onK[k])
					continue;
				const double px = RoundToTick(d.anchor + sd * KS[k] * d.em, sc.TickSize);
				lines.push_back(DLine{ d.b0, x2, px, c, styleOf(wallStyle), wallW });
				if (showLabels && lbl)
				{
					char kb[16];
					snprintf(kb, sizeof(kb), "%s%.1f", sd == 1 ? "+" : "-", KS[k]);
					labels.push_back(DLabel{ x2, px, std::string(kb) + (showPrices ? " " + price(px) : ""), c });
				}
				if (showShade)
					fills.push_back(DFill{ d.b0, x2, prevY, px, c });
				prevY = px;
			}
		}
	}

	// ---- emit drawings ----
	int usedLines = 0;
	for (size_t k = 0; k < lines.size() && usedLines < MAX_LINES; ++k)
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
		t.BeginDateTime = xTime(l.x1);
		t.EndDateTime = xTime(l.x2);
		t.BeginValue = l.y;
		t.EndValue = l.y;
		t.Color = l.c;
		t.LineWidth = l.w;
		t.LineStyle = (SubgraphLineStyles)(l.st);
		sc.UseTool(t);
		++usedLines;
	}

	int usedFills = 0;
	for (size_t k = 0; k < fills.size() && usedFills < MAX_FILLS; ++k)
	{
		const DFill& f = fills[k];
		s_UseTool t;
		t.Clear();
		t.ChartNumber = sc.ChartNumber;
		t.DrawingType = DRAWING_RECTANGLEHIGHLIGHT;
		t.LineNumber = lineBase + SLOT_FILLS + usedFills;
		t.AddMethod = UTAM_ADD_OR_ADJUST;
		t.AddAsUserDrawnDrawing = 0;
		t.Region = sc.GraphRegion;
		t.BeginDateTime = xTime(f.x1);
		t.EndDateTime = xTime(f.x2);
		t.BeginValue = f.a;
		t.EndValue = f.b;
		t.Color = f.c;
		t.SecondaryColor = f.c;
		t.TransparencyLevel = shadeT;
		t.LineWidth = 0;
		t.DrawUnderneathMainGraph = 1;
		sc.UseTool(t);
		++usedFills;
	}

	int usedLabels = 0;
	for (size_t k = 0; k < labels.size() && usedLabels < MAX_LABELS; ++k)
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
		t.BeginDateTime = xTime(g.x);
		t.BeginValue = g.y;
		t.Text = g.txt.c_str();
		t.Color = g.c;
		t.FontSize = txtSize;
		t.TransparentLabelBackground = 1;
		t.TextAlignment = DT_LEFT | DT_VCENTER;   // Pine label.style_label_left
		sc.UseTool(t);
		++usedLabels;
	}

	// ---- panel (Pine table) ----
	int usedPanel = 0;
	if (showPanel)
	{
		const std::string DOT = " \xC2\xB7 ";   // " · "
		auto row = [](const std::string& k, const std::string& v) -> std::string {
			std::string key = k;
			while (key.size() < 10) key += ' ';
			return key + v + "\n";
		};
		std::string ivTxt = "-", emTxt = "-", ancTxt = "-";
		if (!intraday)
			ivTxt = "intraday charts only";
		else if (!S.days.empty())
		{
			const Day& d = S.days.back();
			if (naD(d.em))
				ivTxt = "unavailable" + DOT + "pick an index or manual";
			else
			{
				char b1[64], b2[64], b3[64];
				snprintf(b1, sizeof(b1), "%.1f", d.iv);
				snprintf(b2, sizeof(b2), "%.1f", d.em);
				snprintf(b3, sizeof(b3), "%.2f", d.em / d.anchor * 100.0);
				ivTxt = ivTag + " " + b1 + "%";
				emTxt = "\xC2\xB1" + std::string(b2) + " pts" + DOT + b3 + "%";
			}
			ancTxt = naD(d.anchor) ? std::string("-") : price(d.anchor) + DOT + (anchorOpen ? "Session open" : "Prior close");
		}
		std::string txt = row("IV Walls+", "range, not direction");
		txt += row("IV", ivTxt);
		txt += row("Move", emTxt);
		txt += row("Anchor", ancTxt);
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
		const bool right = panelSpot == 0 || panelSpot == 1;
		const bool top = panelSpot == 0 || panelSpot == 2;
		t.BeginDateTime = right ? 98.0 : 2.0;     // horizontal position in % of the chart width
		t.BeginValue = top ? 98.0 : 2.0;          // vertical position in % of the region height
		t.TextAlignment = (right ? DT_RIGHT : DT_LEFT) | (top ? DT_TOP : DT_BOTTOM);
		t.Text = txt.c_str();
		t.Color = panelColor;
		t.FontSize = panelSize;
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
	sweep(SLOT_FILLS, usedFills, r_UsedFills, MAX_FILLS);
	sweep(SLOT_PANEL, usedPanel, r_UsedPanel, 1);
	r_UsedLines = usedLines;
	r_UsedLabels = usedLabels;
	r_UsedFills = usedFills;
	r_UsedPanel = usedPanel;
}
