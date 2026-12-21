//--------------------------------------------------------------
//File name:   dash_ui.c
//Dashboard widgets: input mapping, header/tabs/clock, button hints,
//toasts, modal dialogs and the loading overlay.
//
//Confirm/cancel follow wLaunchELF's existing GUI_Swap_Keys setting
//(swapKeys == 0: Circle confirms, Cross cancels; swapKeys == 1: Cross
//confirms, Circle cancels), exactly like the classic screens.
//--------------------------------------------------------------
#include "dash_internal.h"
#include "dash_sound.h"
#include "init.h"

extern u32 paddata;

static u64 last_input_ms;
static u32 held_prev;
static u32 text_repeat_armed;
static u32 shoulder_repeat_armed, shoulder_repeat;

//--------------------------------------------------------------
// Input
//--------------------------------------------------------------
void dashInputPoll(DashInput *in)
{
	dashInputPollEx(in, 1);
}

/* usb_kb_as_pad = 0 leaves the USB keyboard to the caller (text entry). */
void dashInputPollEx(DashInput *in, int usb_kb_as_pad)
{
	u32 np, repeat;
	int ret;
	u32 ok_btn = swapKeys ? PAD_CROSS : PAD_CIRCLE;
	u32 back_btn = swapKeys ? PAD_CIRCLE : PAD_CROSS;

	memset(in, 0, sizeof(*in));
	shoulder_repeat = 0;
	dashWorkerParkPoint();
	if (dashIopParked())
		return; /* the IOP (and padman with it) is being rebooted */
	/* readpad checks each port's state and skips unsettled ports. Waiting
	 * here stalls every frame while both controllers are negotiating. */
	/* the USB keyboard driver is on the IOP: leave it alone while the
	 * background worker talks to the IOP */
	ret = usb_kb_as_pad && !dashWorkerIoBusy() ? readpad() : readpad_no_KB();
	/* Only navigation repeats. A held action must not reopen/close a menu,
	 * launch again or toggle a setting after its first press. */
	np = ret ? new_pad & ((PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT |
	                      PAD_L3_H0 | PAD_L3_H1 | PAD_L3_V0 | PAD_L3_V1 |
	                      PAD_R3_H0 | PAD_R3_H1 | PAD_R3_V0 | PAD_R3_V1 |
	                      PAD_L2 | PAD_R2) | ~(paddata & held_prev)) : 0;
	/* Text entry consumes the pad's existing scroll repeat cadence separately
	 * from one-press UI actions. A flush requires a fresh press before repeating. */
	text_repeat_armed &= paddata;
	text_repeat_armed |= np & paddata & (ok_btn | back_btn);
	/* Value editors can opt into the same repeat ramp for L1/R1. Global
	 * tab navigation continues to receive only the first shoulder press. */
	shoulder_repeat_armed &= paddata;
	shoulder_repeat_armed |= np & paddata & (PAD_L1 | PAD_R1);
	repeat = ret ? new_pad & (text_repeat_armed | shoulder_repeat_armed | ~paddata) : 0;
	if (repeat & PAD_L1) shoulder_repeat |= DASH_IN_L1;
	if (repeat & PAD_R1) shoulder_repeat |= DASH_IN_R1;
	if (repeat & ok_btn)
		in->text_repeat |= DASH_IN_OK;
	if (repeat & back_btn)
		in->text_repeat |= DASH_IN_BACK;
	if (paddata != held_prev)
		last_input_ms = Timer();
	held_prev = paddata;
	/* Keyboard/autotest events have no paddata held bits and pass through. */
	in->raw_new = np;
	if (np & (PAD_UP | PAD_L3_V0))
		in->pressed |= DASH_IN_UP;
	if (np & (PAD_DOWN | PAD_L3_V1))
		in->pressed |= DASH_IN_DOWN;
	if (np & (PAD_LEFT | PAD_L3_H0))
		in->pressed |= DASH_IN_LEFT;
	if (np & (PAD_RIGHT | PAD_L3_H1))
		in->pressed |= DASH_IN_RIGHT;
	if (np & ok_btn)
		in->pressed |= DASH_IN_OK;
	if (np & back_btn)
		in->pressed |= DASH_IN_BACK;
	if (np & PAD_TRIANGLE)
		in->pressed |= DASH_IN_MENU;
	if (np & PAD_SQUARE)
		in->pressed |= DASH_IN_FAV;
	if (np & PAD_L1)
		in->pressed |= DASH_IN_L1;
	if (np & PAD_R1)
		in->pressed |= DASH_IN_R1;
	if (np & PAD_L2)
		in->pressed |= DASH_IN_L2;
	if (np & PAD_R2)
		in->pressed |= DASH_IN_R2;
	if (np & PAD_START)
		in->pressed |= DASH_IN_START;
	if (np & PAD_SELECT)
		in->pressed |= DASH_IN_SELECT;
	if (np & PAD_L3)
		in->pressed |= DASH_IN_L3;
	if (np & PAD_R3)
		in->pressed |= DASH_IN_R3;
	in->any = (in->pressed != 0);
	/* The editor consumes right-stick directions directly from raw_new. */
	if (in->any || in->text_repeat || shoulder_repeat || (np & (PAD_R3_H0 | PAD_R3_H1 | PAD_R3_V0 | PAD_R3_V1)))
		last_input_ms = Timer();
}

u32 dashInputShoulderRepeat(void)
{
	return shoulder_repeat;
}

void dashInputFlush(void)
{
	int i;

	/* swallow presses that were in flight when a screen changed */
	for (i = 0; i < 2; i++) {
		readpad_noRepeat();
	}
	held_prev = paddata;
	text_repeat_armed = 0;
	shoulder_repeat_armed = shoulder_repeat = 0;
	last_input_ms = Timer();
}

u64 dashInputIdleMs(void)
{
	u64 now = Timer();
	return (now > last_input_ms) ? now - last_input_ms : 0;
}

int dashOkIcon(void)
{
	return swapKeys ? DI_BTN_CROSS : DI_BTN_CIRCLE;
}

int dashBackIcon(void)
{
	return swapKeys ? DI_BTN_CIRCLE : DI_BTN_CROSS;
}

//--------------------------------------------------------------
// Buttons / hints
//--------------------------------------------------------------
static float footerClockWidth(char *t, int tsize, char *d, int dsize);
static void drawFooterClock(float y, const char *t, const char *d);

float dashButtonTextY(float button_y, float text_scale)
{
	/* Every font aligns its x-height center at text_y + 16 * scale. */
	return button_y + 11.0f - 16.0f * text_scale;
}

static DashColor buttonColor(int icon)
{
	switch (icon) {
		case DI_BTN_CROSS:
			return DC(0x86, 0xA8, 0xFF, 255);
		case DI_BTN_CIRCLE:
			return DC(0xFF, 0x6E, 0x7C, 255);
		case DI_BTN_SQUARE:
			return DC(0xF0, 0x8C, 0xD8, 255);
		case DI_BTN_TRIANGLE:
			return DC(0x4E, 0xE0, 0xA8, 255);
		default:
			return DASH_C_TEXT;
	}
}

static int keyIcon(const char *key)
{
	static const struct
	{
		const char *key;
		int icon;
	} map[] = {
	    {"L1", DI_BTN_L1}, {"L2", DI_BTN_L2}, {"L3", DI_BTN_L3},
	    {"R1", DI_BTN_R1}, {"R2", DI_BTN_R2}, {"R3", DI_BTN_R3},
	};
	int i;

	if (key == NULL)
		return -1;
	/* START/SELECT always have vector glyphs. Their tiny text-badge fallback
	 * read as a blank SELECT-like bar on CRTs, so "Menu" looked like SELECT. */
	if (!strcmp(key, "START"))
		return DI_BTN_START;
	if (!strcmp(key, "SELECT"))
		return DI_BTN_SELECT;
	/* All six shoulder/stick buttons are rendered by the vector atlas. */
	for (i = 0; i < (int)(sizeof(map) / sizeof(map[0])); i++)
		if (!strcmp(key, map[i].key))
			return map[i].icon;
	return -1;
}

/* the width drawButton() will use, without drawing */
static float buttonWidth(int icon, const char *key)
{
	float w;

	if (icon < 0 && key != NULL && !strcmp(key, "LEFT/RIGHT"))
		return 48.0f; /* two 22px glyphs with a 4px gap */

	int resolved = icon >= 0 ? icon : keyIcon(key);
	if (resolved >= 0)
		return 22.0f + (resolved == DI_BTN_SELECT ? DASH_SELECT_EXTRA_W : 0.0f);
	w = dashTextWidth(key, DASH_FS_CAPTION) + 14.0f;
	return w < 22.0f ? 22.0f : w;
}

static float drawButton(float x, float y, int icon, const char *key)
{
	const float d = 22.0f;

	if (icon < 0 && key != NULL && !strcmp(key, "LEFT/RIGHT")) {
		dashIcon(DI_BTN_LEFT, x, y, d, DASH_C_TEXT);
		dashIcon(DI_BTN_RIGHT, x + d + 4.0f, y, d, DASH_C_TEXT);
		return buttonWidth(icon, key);
	}
	if (icon >= 0) {
		dashIcon(icon, x, y, d, buttonColor(icon));
		return buttonWidth(icon, key);
	}
	{
		int ki = keyIcon(key);
		float tw;
		int keep;
		float w;
		if (ki >= 0) {
			dashIcon(ki, x, y, d, DASH_C_TEXT);
			return buttonWidth(icon, key);
		}
		tw = dashTextWidth(key, DASH_FS_CAPTION);
		w = buttonWidth(icon, key); /* one sizing rule for layout and drawing */
		/* OSDSYS squircle badge for L1/R1/START/SELECT-style labels */
		keep = dashTheme.corner;
		if (dashCfg.icon_backing) {
			dashTheme.corner = DASH_CORNER_SOFT;
			/* Theme-derived badges instead of hard-coded navy/white tiles. */
			dashPanelGradV(x, y, w, d, 6.0f,
			               DC(30, 35, 46, 230),
			               DC(18, 22, 30, 230));
			dashPanelBorder(x, y, w, d, 6.0f, DC(210, 220, 240, 120));
		}
		dashTheme.corner = keep;
		dashTextS(x + (w - tw) * 0.5f, dashButtonTextY(y, DASH_FS_CAPTION), key, DASH_FS_CAPTION, DASH_C_TEXT); /* same centerline as the badge */
		return w;
	}
}

void dashDrawHints(const DashHint *hints, int n)
{
	float total = 0.0f, x;
	float y = DASH_FOOTER_Y;
	int i;

	/* Measure exactly what the drawing loop below advances by, so every
	 * screen's hint bar ends at the same right edge whatever its keys are
	 * (START/SELECT may be pad icons or text badges). */
	for (i = 0; i < n; i++)
		total += buttonWidth(hints[i].button, hints[i].key) + 8.0f + dashTextWidth(hints[i].label, DASH_FS_SMALL) + 24.0f;
	x = DASH_SAFE_R - total + 12.0f;
	if (x < DASH_SAFE_L)
		x = DASH_SAFE_L;
	x += 14.0f * (1.0f - dashEaseOutCubic(dashSectionAnim()));
	{
		char ct[48], cd[24];
		float cw = footerClockWidth(ct, sizeof(ct), cd, sizeof(cd));
		/* only when it does not collide with the hints */
		if (cw > 0.0f && DASH_SAFE_L + cw + 24.0f < x)
			drawFooterClock(y, ct, cd);
	}
	{
		DashColor sh = dashColorScale(dashTheme.bg2, 0.6f);
		sh.a = 0;
		dashRectGradH(x - 40, y - 6, DASH_PANE_R - (x - 40), 34, sh, DC(sh.r, sh.g, sh.b, 150));
	}
	for (i = 0; i < n; i++) {
		x += drawButton(x, y, hints[i].button, hints[i].key) + 8.0f;
		x = dashTextS(x, dashButtonTextY(y, DASH_FS_SMALL), hints[i].label, DASH_FS_SMALL, DASH_C_TEXT) + 24.0f;
	}
}

//--------------------------------------------------------------
// Header
//--------------------------------------------------------------
#define HEADER_TAB_X (DASH_PANE_L + HEADER_TAB_PAD)
#define HEADER_TAB_W 66.0f
#define HEADER_TAB_PAD 40.0f
#define HEADER_ICON_SIZE 26.0f
#define HEADER_ICON_GAP 12.0f
/* Gap from a stacked icon or bar's lower edge to its text origin. */
#define STACKED_LABEL_GAP 1.0f

static float tab_anim_x = -1.0f;

/* The text renderer uses literal Latin-1 bytes, including degree (0xB0). */
static void appendClockTemperature(char *time, int size)
{
	int raw, tenths;
	size_t len;
	if (!menuTitleGetTemperatureRaw(&raw))
		return;
	if (dashCfg.temp_fahrenheit)
		tenths = (raw * 18 + 64) / 128 + 320;
	else
		tenths = (raw * 10 + 64) / 128;
	len = strlen(time);
	if (len < (size_t)size)
		snprintf(time + len, size - len, "  %d.%d\260%c", tenths / 10,
		         tenths % 10, dashCfg.temp_fahrenheit ? 'F' : 'C');
}

/* Clock text per the theme: 12/24 h and date order follow the console's
 * own settings unless the theme overrides them. */
static int clockText(char *t, int tsize, char *d, int dsize)
{
	int y, mo, dd, h, mi, s, use12, dfmt;
	int valid = menuTitleGetClockFields(&y, &mo, &dd, &h, &mi, &s, &use12, &dfmt);

	if (dashTheme.clock_hours == DASH_HOURS_24)
		use12 = 0;
	else if (dashTheme.clock_hours == DASH_HOURS_12)
		use12 = 1;
	switch (dashTheme.clock_date) {
		case DASH_DATE_YMD:
			dfmt = 0;
			break;
		case DASH_DATE_MDY:
			dfmt = 1;
			break;
		case DASH_DATE_DMY:
			dfmt = 2;
			break;
	}
	if (!valid) {
		dashStrCopy(t, dashTheme.clock_seconds ? "--:--:--" : "--:--", tsize);
		dashStrCopy(d, "", dsize);
		appendClockTemperature(t, tsize);
		return 0;
	}
	menuTitleFormatClockTime(t, tsize, h, mi, s, use12);
	/* "HH:MM:SS[ PM]" -> "HH:MM[ PM]" */
	if (!dashTheme.clock_seconds && strlen(t) >= 8 && t[2] == ':' && t[5] == ':')
		memmove(t + 5, t + 8, strlen(t + 8) + 1);
	if (dashTheme.clock_date == DASH_DATE_OFF)
		d[0] = '\0';
	else
		menuTitleFormatClockDate(d, dsize, y, mo, dd, dfmt);
	appendClockTemperature(t, tsize);
	return 1;
}

void dashDrawClock(void)
{
	char t[48], d[24];
	float scale, width, available, date_x;
	int temp_raw;

	if (dashTheme.clock == DASH_CLOCK_OFF || dashTheme.clock_pos != DASH_CLOCKPOS_HEADER)
		return;
	clockText(t, sizeof(t), d, sizeof(d));
	scale = dashTheme.clock == DASH_CLOCK_SYSTEM ? DASH_FS_BODY : DASH_FS_LABEL;
	available = DASH_SAFE_R - (HEADER_TAB_X + HEADER_TAB_W * dashVisibleSectionCount() + HEADER_TAB_PAD +
	                           HEADER_ICON_GAP + HEADER_ICON_SIZE + 8.0f);
	width = dashTextWidth(t, scale);
	if (width > available && available > 0.0f)
		scale *= available / width;
	date_x = DASH_SAFE_R - dashTextWidth(d, DASH_FS_CAPTION);
	if (d[0] && menuTitleGetTemperatureRaw(&temp_raw))
		date_x = DASH_SAFE_R - dashTextWidth(t, scale);
	if (dashTheme.clock == DASH_CLOCK_SYSTEM) {
		/* OSDSYS: light grey, even weight, no emphasis */
		dashTextRight(DASH_SAFE_R, 24, t, scale, DASH_C_TEXT);
		if (d[0])
			dashTextS(date_x, 45, d, DASH_FS_CAPTION, DASH_C_TEXT2);
	} else {
		dashTextRight(DASH_SAFE_R, 22, t, scale, DASH_C_TEXT);
		if (d[0])
			dashTextS(date_x, 46, d, DASH_FS_CAPTION, DASH_C_TEXT3);
	}
}

/* Footer clock: left end of the hint row. Returns the width used (0 when
 * the clock is not in the footer). */
static float footerClockWidth(char *t, int tsize, char *d, int dsize)
{
	if (dashTheme.clock == DASH_CLOCK_OFF || dashTheme.clock_pos != DASH_CLOCKPOS_FOOTER)
		return 0.0f;
	clockText(t, tsize, d, dsize);
	return dashTextWidth(t, DASH_FS_BODY) + (d[0] ? 14.0f + dashTextWidth(d, DASH_FS_SMALL) : 0.0f);
}

static void drawFooterClock(float y, const char *t, const char *d)
{
	float x = DASH_SAFE_L;

	if (dashTheme.clock == DASH_CLOCK_SYSTEM && d[0]) {
		/* OSDSYS order: date, then time */
		x = dashTextS(x, y + 4.5f, d, DASH_FS_SMALL, DASH_C_TEXT2) + 14.0f;
		dashTextS(x, y + 3.5f, t, DASH_FS_BODY, DASH_C_TEXT);
	} else {
		x = dashTextS(x, y + 3.5f, t, DASH_FS_BODY, DASH_C_TEXT) + 14.0f;
		if (d[0])
			dashTextS(x, y + 4.5f, d, DASH_FS_SMALL, DASH_C_TEXT3);
	}
}

void dashDrawHeader(int section, float section_anim)
{
	const float tab_w = HEADER_TAB_W, tab_x0 = HEADER_TAB_X, tab_y = 20.0f;
	int vcount = dashVisibleSectionCount();
	int vindex = dashVisibleSectionIndex(section);
	float target_x = tab_x0 + vindex * tab_w;
	float strip_l = DASH_PANE_L, strip_r = tab_x0 + tab_w * vcount + HEADER_TAB_PAD;
	float icon_x = strip_r + HEADER_ICON_GAP, row_cy = tab_y + 20;
	int i;

	(void)section_anim;
	if (tab_anim_x < 0.0f)
		tab_anim_x = target_x;
	/* Keep the header selector on one monotonic path. The previous 16 Hz
	 * sinusoidal overshoot moved a thin highlight by sub-pixels every frame,
	 * which reads as top-edge/video flicker on interlaced CRT output. */
	tab_anim_x = dashApproach(tab_anim_x, target_x, 14.0f * dashAnimSpeed(), dashFrameDelta());
	if (fabsf(target_x - tab_anim_x) < 0.25f)
		tab_anim_x = target_x;

	dashDrawPanelBox(strip_l, tab_y - 2, strip_r - strip_l, 44, 14);
	if (DASH_C_PANEL.a && !DASH_C_BORDER.a && dashTheme.glow)
		dashPanelBorder(strip_l, tab_y - 2, strip_r - strip_l, 44, 14, DC(255, 255, 255, 18));
	dashAccentGlow(tab_anim_x + tab_w * 0.5f, tab_y + 20, tab_w * 0.75f, 26, 1.2f);
	if (dashTheme.highlight != DASH_HL_TEXT)
		dashPanel(tab_anim_x + 3, tab_y + 1, tab_w - 6, 38, 11, dashColorA(DASH_C_SELECT, 0.65f));
	dashRect(tab_anim_x + 17, tab_y + 38, tab_w - 34, dashTheme.highlight == DASH_HL_TEXT ? 2 : 3, DASH_C_ACCENT);

	for (i = 0; i < vcount; i++) {
		int actual = dashVisibleSectionAt(i);
		float cx = tab_x0 + i * tab_w + tab_w * 0.5f;
		float dist = fabsf((tab_anim_x - (tab_x0 + i * tab_w)) / tab_w);
		float k = dashClampf(1.0f - dist, 0.0f, 1.0f);
		DashColor c = dashColorLerp(DASH_C_TEXT3, DASH_C_SELTEXT, k);
		dashIcon(dashSectionIcon(actual), cx - 8, tab_y + 3, 16, c);
		dashTextCenter(cx, tab_y + 3 + 16 + STACKED_LABEL_GAP, dashSectionName(actual), DASH_FS_CAPTION * 0.92f, c);
	}
	{
		float lw = buttonWidth(-1, "L1"), rw = buttonWidth(-1, "R1");
		drawButton(strip_l + (HEADER_TAB_PAD - lw) * 0.5f, tab_y + 9, -1, "L1");
		drawButton(strip_r - HEADER_TAB_PAD + (HEADER_TAB_PAD - rw) * 0.5f, tab_y + 9, -1, "R1");
	}

	dashAccentGlow(icon_x + HEADER_ICON_SIZE * 0.5f, row_cy, 22, 18, 1.2f);
	dashHeaderIcon(icon_x + HEADER_ICON_SIZE * 0.5f, row_cy, HEADER_ICON_SIZE, DASH_C_ACCENT);
	dashDrawClock();
}

void dashDrawSectionTitle(float x, float y, const char *title, const char *subtitle)
{
	dashTextS(x, y, title, DASH_FS_TITLE, DASH_C_TEXT);
	if (subtitle != NULL && subtitle[0])
		dashTextS(x + dashTextWidth(title, DASH_FS_TITLE) + 12, y + 9, subtitle, DASH_FS_SMALL, DASH_C_TEXT3);
}

void dashDrawEmptyState(float cx, float cy, int icon, const char *title, const char *body)
{
	dashAccentGlow(cx, cy - 34, 70, 60, 0.85f);
	dashIcon(icon, cx - 26, cy - 60, 52, dashColorA(DASH_C_TEXT2, 0.8f));
	dashTextCenter(cx, cy + 4, title, DASH_FS_LABEL, DASH_C_TEXT);
	if (body != NULL) {
		float w = 400.0f;
		dashTextWrap(cx - w * 0.5f + (w - (dashTextWidth(body, DASH_FS_SMALL) < w ? dashTextWidth(body, DASH_FS_SMALL) : w)) * 0.5f,
		             cy + 34, w, 3, body, DASH_FS_SMALL, DASH_C_TEXT2, 22);
	}
}

/* Five-pixel bars need matching pixel columns at both edges. Mirroring the
 * panel's 2.5-pixel texture corners samples differently on the GS pixel grid.
 * The three disjoint strips keep translucent track/thumb fills uniform. */
static void scrollbarShape(float x, float y, float h, DashColor color)
{
	if (h <= 2.0f || dashThemeRadius(2.5f) < 1.0f) {
		dashRect(x, y, 5, h, color);
		return;
	}
	dashRect(x + 1, y, 3, h, color);
	dashRect(x, y + 1, 1, h - 2, color);
	dashRect(x + 4, y + 1, 1, h - 2, color);
}

void dashDrawScrollbar(float x, float y, float h, float first, int visible, int total)
{
	float th, ty;

	if (total <= visible || visible <= 0 || h <= 0.0f)
		return;
	first = dashClampf(first, 0.0f, (float)(total - visible));
	scrollbarShape(x, y, h, dashColorA(DASH_C_TEXT3, 0.22f));
	th = h * visible / (float)total;
	if (th < 18)
		th = 18;
	if (th > h)
		th = h;
	ty = y + (h - th) * first / (float)(total - visible);
	scrollbarShape(x, ty, th, dashColorA(DASH_C_ACCENT, 0.75f));
}

/* A panel's outline belongs to the panel: with Panels opacity 0 (transparent)
 * there is no box left to outline, so no stray borders float on the scene. */
static int panelBorderVisible(void)
{
	return DASH_C_PANEL.a && DASH_C_BORDER.a;
}

void dashDrawPanelBox(float x, float y, float w, float h, float r)
{
	if (DASH_C_PANEL.a)
		dashPanel(x, y, w, h, r, DASH_C_PANEL);
	if (panelBorderVisible())
		dashPanelBorder(x, y, w, h, r, DASH_C_BORDER);
}

void dashDrawCard(float x, float y, float w, float h, float r)
{
	DashColor c = DASH_C_PANEL;

	/* cards sit on top of the background without a list panel, so they
	 * get a little more body than list panels */
	if (c.a) {
		c.a = (u8)((c.a + 30 > 230) ? 230 : c.a + 30);
		dashPanel(x, y, w, h, r, c);
	}
	if (panelBorderVisible())
		dashPanelBorder(x, y, w, h, r, DASH_C_BORDER);
}

void dashDrawSelection(float x, float y, float w, float h, float r, float strength)
{
	DashColor fill = dashColorA(DASH_C_SELECT, strength);
	DashColor edge = dashColorA(DASH_C_SELEDGE, strength);

	switch (dashTheme.highlight) {
		case DASH_HL_BAR:
			fill.a = (u8)(fill.a * 0.55f);
			dashPanel(x, y, w, h, r, fill);
			dashRect(x, y + 3, 3, h - 6, dashColorA(DASH_C_ACCENT, strength));
			break;
		case DASH_HL_OUTLINE:
			dashPanelBorder(x, y, w, h, r, dashColorA(DASH_C_ACCENT, strength * 0.9f));
			break;
		case DASH_HL_TEXT:
			/* OSDSYS: the selection is only a color swap of the text */
			break;
		default:
			dashPanel(x, y, w, h, r, fill);
			dashPanelBorder(x, y, w, h, r, edge);
			break;
	}
}

void dashAccentGlow(float cx, float cy, float rx, float ry, float strength)
{
	DashColor c = DASH_C_ACCENT;

	if (!dashTheme.glow)
		return;
	c.a = (u8)dashClampf(60.0f * strength, 0.0f, 255.0f);
	dashGfxBlend(DASH_BLEND_ADD);
	dashGlow(cx, cy, rx, ry, c);
	dashGfxBlend(DASH_BLEND_NORMAL);
}

DashColor dashItemColor(int selected)
{
	return selected ? DASH_C_SELTEXT : DASH_C_TEXT2;
}

void dashDrawSpinner(float cx, float cy, float r, DashColor c)
{
	int i;
	/* wall clock, so it keeps turning in blocking waits and modal loops */
	float t = (float)(Timer() % 100000u) / 1000.0f * 7.0f;

	for (i = 0; i < 10; i++) {
		float a = i * 0.6283f;
		float k = fmodf(t - i + 100.0f, 10.0f) / 10.0f;
		dashGlow(cx + dashCosf(a) * r, cy + dashSinf(a) * r, 5.0f, 5.0f, dashColorA(c, 1.0f - k));
	}
}

//--------------------------------------------------------------
// Notifications: transient toasts and worker activity share one stack.
//--------------------------------------------------------------
#define TOAST_MAX 3
typedef struct
{
	int kind;
	char msg[160];
	float t;
} Toast;

static Toast toasts[TOAST_MAX];
static int ntoasts;
static float focus_pop = 1.0f;
static float focus_since;

void dashUiFocusPoke(void)
{
	focus_since = dashTime();
	if (dashCfg.anim > 0)
		focus_pop = 0.0f;
}

float dashUiFocusAge(void)
{
	return dashTime() - focus_since;
}

float dashUiFocusPop(void)
{
	float k = dashEaseOutCubic(dashClampf(focus_pop, 0.0f, 1.0f));
	return 0.9f + 0.1f * k;
}

void dashUiInit(void)
{
	ntoasts = 0;
	focus_since = dashTime();
	last_input_ms = Timer();
}

void dashToast(int kind, const char *msg)
{
	if (ntoasts == TOAST_MAX) {
		memmove(&toasts[0], &toasts[1], sizeof(Toast) * (TOAST_MAX - 1));
		ntoasts--;
	}
	toasts[ntoasts].kind = kind;
	toasts[ntoasts].t = 0.0f;
	dashStrCopy(toasts[ntoasts].msg, msg, sizeof(toasts[ntoasts].msg));
	ntoasts++;
	dashSoundPlay(DASH_SND_MESSAGE);
}

void dashUiUpdate(float dt)
{
	int i;

	focus_pop += dt * 6.0f;
	if (focus_pop > 1.0f)
		focus_pop = 1.0f;
	for (i = 0; i < ntoasts; i++)
		toasts[i].t += dt;
	while (ntoasts > 0 && toasts[0].t > 3.6f) {
		memmove(&toasts[0], &toasts[1], sizeof(Toast) * (TOAST_MAX - 1));
		ntoasts--;
	}
}

void dashDrawNotifications(void)
{
	int i;
	float y = 354.0f;

	for (i = ntoasts - 1; i >= 0; i--) {
		Toast *t = &toasts[i];
		float in = dashClampf(t->t / 0.25f, 0.0f, 1.0f);
		float out = dashClampf((3.6f - t->t) / 0.4f, 0.0f, 1.0f);
		float a = dashEaseOutCubic(in) * out;
		float natural = dashTextWidth(t->msg, DASH_FS_SMALL) + 58.0f;
		float w = dashClampf(natural, 190.0f, 318.0f);
		float x = DASH_SAFE_R - w + 20.0f * (1.0f - dashEaseOutCubic(in));
		int icon = DI_INFO;
		DashColor ic = DASH_C_ACCENT;

		if (t->kind == DASH_TOAST_OK)
			icon = DI_CHECK, ic = DASH_C_OK;
		else if (t->kind == DASH_TOAST_WARN)
			icon = DI_WARNING, ic = DASH_C_WARM;
		else if (t->kind == DASH_TOAST_ERROR)
			icon = DI_WARNING, ic = DASH_C_DANGER;
		dashGfxPushAlpha(a);
		dashShadow(x, y, w, 32, 10, 0.6f);
		dashPanel(x, y, w, 32, 12, DC(DASH_C_PANEL_HI.r, DASH_C_PANEL_HI.g, DASH_C_PANEL_HI.b, 235));
		if (DASH_C_BORDER.a)
			dashPanelBorder(x, y, w, 32, 12, DASH_C_BORDER);
		dashRect(x + 3, y + 7, 3, 18, ic);
		dashIcon(icon, x + 14, y + 7, 18, ic);
		dashTextScrollTimed(x + 40, y + 9.5f, w - 52, t->msg, DASH_FS_SMALL, DASH_C_TEXT, t->t);
		dashGfxPopAlpha();
		y -= 40.0f;
	}
	/* Reserve a separate row for background work, including its fade-out. */
	dashDrawActivity(y);
}

//--------------------------------------------------------------
// Modal helpers
//--------------------------------------------------------------
static void modalBackdrop(float k)
{
	DashColor c = dashColorScale(dashTheme.bg2, 0.4f);
	dashGfxSetPopup(1); /* Input/audio RPC waits must retain the complete dialog. */
	c.a = (u8)(150 * k);
	dashRect(0, 0, DASH_VW, DASH_VH, c);
}

static void modalPanel(float x, float y, float w, float h, float k)
{
	/* modal surface: the panel color lifted and made nearly opaque, so
	 * dialogs stay readable over any background */
	DashColor top = dashColorLighten(DASH_C_PANEL, 0.14f), bot = dashColorLighten(DASH_C_PANEL, 0.06f);
	DashColor edge = dashColorA(DASH_C_ACCENT, 0.24f);

	top.a = bot.a = 245;
	dashShadow(x, y, w, h, 26, 0.9f * k);
	dashPanelGradV(x, y, w, h, 18, top, bot);
	dashPanelBorder(x, y, w, h, 18, edge);
}

static void modalHintRow(float x, float y, int ok_icon, const char *ok, int back_icon, const char *back)
{
	if (ok != NULL) {
		x += drawButton(x, y, ok_icon, NULL) + 8.0f;
		x = dashTextS(x, dashButtonTextY(y, DASH_FS_SMALL), ok, DASH_FS_SMALL, DASH_C_TEXT2) + 24.0f;
	}
	if (back != NULL) {
		x += drawButton(x, y, back_icon, NULL) + 8.0f;
		dashTextS(x, dashButtonTextY(y, DASH_FS_SMALL), back, DASH_FS_SMALL, DASH_C_TEXT2);
	}
}

/* Shared with the other dashboard dialogs (dash_widgets.c). */
void dashModalBackdrop(float k)
{
	modalBackdrop(k);
}

void dashModalPanel(float x, float y, float w, float h, float k)
{
	modalPanel(x, y, w, h, k);
}

void dashModalHintRow(float x, float y, int ok_icon, const char *ok, int back_icon, const char *back)
{
	modalHintRow(x, y, ok_icon, ok, back_icon, back);
}

float dashDrawButton(float x, float y, int icon, const char *key)
{
	return drawButton(x, y, icon, key);
}

float dashButtonWidth(int icon, const char *key)
{
	return buttonWidth(icon, key);
}

/* Optional live preview for the next dashModalMenu(): called whenever the
 * highlighted row changes, with a light backdrop so the effect is visible. */
static void (*modal_preview)(int index);

void dashModalSetPreview(void (*fn)(int index))
{
	modal_preview = fn;
}

/* L2/R2 jump only to actionable rows. Never focus disabled actions,
 * including a disabled initial selection or a menu without usable entries. */
static int modalEnabledEdge(const DashMenuItem *items, int n, int from_end)
{
	int i;
	if (items == NULL || n <= 0)
		return -1;
	for (i = 0; i < n; i++) {
		int index = from_end ? n - 1 - i : i;
		if (!items[index].disabled)
			return index;
	}
	return -1;
}

static int modalMenu(const char *title, const char *subtitle, const DashMenuItem *items, int n, int initial,
                     const unsigned char *popup_rows, DashMenuEdit edit, void *arg)
{
	int sel = initial, top = 0, i, previewed = -1;
	void (*preview)(int) = modal_preview;
	/* Match File Browser row spacing. Nine rows leave safe margins for a
	 * subtitle and footer on 4:3/interlaced TVs. */
	const int max_rows = 9;
	float sel_anim, open = 0.0f, top_anim = -1.0f;
	float w = 400.0f, row_h = DASH_LIST_ROW_H;
	int rows = (n < max_rows) ? n : max_rows;
	float list_y = subtitle ? 74.0f : 54.0f;
	float h = list_y + rows * row_h + 48.0f;
	float x = (DASH_VW - w) * 0.5f, y;
	DashInput in;

	if (items == NULL || n <= 0) {
		modal_preview = NULL;
		return -1;
	}
	if (sel < 0 || sel >= n || items[sel].disabled)
		sel = modalEnabledEdge(items, n, 0);
	if (sel < 0) {
		modal_preview = NULL;
		return -1;
	}
	sel_anim = (float)sel;
	top_anim = (float)listCenteredTop(sel, n, rows);
	y = (DASH_VH - h) * 0.5f;
	modal_preview = NULL;
	if (preview != NULL)
		x = DASH_SAFE_R - w; /* keep the left half of the screen visible */
	dashInputFlush();

	while (1) {
		dashInputPoll(&in);
		if (in.pressed & DASH_IN_UP) {
			int s = sel;
			do
				s = (s > 0) ? s - 1 : n - 1;
			while (items[s].disabled && s != sel);
			if (s != sel)
				dashSoundPlay(DASH_SND_CURSOR);
			if (s > sel) {
				sel_anim = (float)s;
				top_anim = -1.0f;
			}
			sel = s;
		}
		if (in.pressed & DASH_IN_DOWN) {
			int s = sel;
			do
				s = (s < n - 1) ? s + 1 : 0;
			while (items[s].disabled && s != sel);
			if (s != sel)
				dashSoundPlay(DASH_SND_CURSOR);
			if (s < sel) {
				sel_anim = (float)s;
				top_anim = -1.0f;
			}
			sel = s;
		}
		if (edit == NULL && (in.pressed & (DASH_IN_LEFT | DASH_IN_RIGHT))) {
			int direction = (in.pressed & DASH_IN_LEFT) ? -1 : 1;
			int first = modalEnabledEdge(items, n, 0), last = modalEnabledEdge(items, n, 1), next;
			if (direction < 0 && sel == first) next = last;
			else if (direction > 0 && sel == last) next = first;
			else {
				next = listPageIndex(sel, n, rows, direction);
				if (next < first) next = first;
				if (next > last) next = last;
				while (items[next].disabled) next += direction;
			}
			if (next != sel) dashSoundPlay(DASH_SND_CURSOR);
			if ((direction < 0 && next > sel) || (direction > 0 && next < sel)) {
				sel_anim = (float)next;
				top_anim = -1.0f;
			}
			sel = next;
		}
		if (in.pressed & DASH_IN_L2) {
			int first = modalEnabledEdge(items, n, 0);
			if (first >= 0 && sel != first) {
				dashSoundPlay(DASH_SND_CURSOR);
				sel = first;
			}
		}
		if (in.pressed & DASH_IN_R2) {
			int last = modalEnabledEdge(items, n, 1);
			if (last >= 0 && sel != last) {
				dashSoundPlay(DASH_SND_CURSOR);
				sel = last;
			}
		}
		if (edit != NULL && !items[sel].disabled &&
		    (in.pressed & (DASH_IN_LEFT | DASH_IN_RIGHT)) &&
		    !(in.pressed & (DASH_IN_OK | DASH_IN_BACK | DASH_IN_MENU))) {
			int direction = (in.pressed & DASH_IN_LEFT) ? -1 : 1;
			if (edit(sel, direction, arg))
				dashSoundPlay(DASH_SND_CURSOR);
		}
		if ((in.pressed & DASH_IN_OK) && !items[sel].disabled) {
			dashSoundPlay(DASH_SND_CONFIRM);
			if (edit == NULL || !edit(sel, 0, arg)) {
				dashInputFlush();
				return sel;
			}
		}
		if (in.pressed & (DASH_IN_BACK | DASH_IN_MENU)) {
			dashSoundPlay(DASH_SND_CANCEL);
			dashInputFlush();
			return -1;
		}
		top = listCenteredTop(sel, n, rows);
		if (top_anim < 0 || sel_anim < 0 || sel_anim >= n)
			sel_anim = (float)sel;
		if (preview != NULL) {
			if (sel != previewed) {
				preview(sel);
				previewed = sel;
			}
		}

		float dt = dashVisualUpdate();
		sel_anim = dashApproach(sel_anim, (float)sel, 14.0f * dashAnimSpeed(), dt);
		top_anim = listSlideTop(top_anim, top, sel, n, rows,
		                        dashApproach(0.0f, 1.0f, 14.0f * dashAnimSpeed(), dt));
		open = dashApproach(open, 1.0f, 16.0f * dashAnimSpeed(), dt);
		{
			float oe = dashEaseOutCubic(open);

			dashRenderScene();
			modalBackdrop(oe * (preview != NULL ? 0.25f : 1.0f));
			dashGfxPushAlpha(oe);
			dashGfxPushOffset(0, 18.0f * (1.0f - oe));
			modalPanel(x, y, w, h, oe);
		}
		dashTextFit(x + 24, y + 18, w - 48, title, DASH_FS_LABEL, DASH_C_TEXT);
		{
			float ly = y + list_y;
			if (subtitle)
				dashTextFit(x + 24, y + 44, w - 48, subtitle, DASH_FS_CAPTION, DASH_C_TEXT3);
			dashGfxScissor(x + 8, ly - 2, w - 16, rows * row_h + 4);
			{
				float fy = ly + (sel_anim - top_anim) * row_h;
				dashDrawSelection(x + 14, fy, w - 28, row_h - 3, 9, 1.0f);
			}
			for (i = (int)top_anim; i < n && i < top_anim + rows; i++) {
				float ry = ly + (i - top_anim) * row_h;
				DashColor c = items[i].disabled ? DASH_C_TEXT3 : dashItemColor(i == sel);
				float tx = x + 28;
				dashGfxPushAlpha(items[i].disabled ? DASH_DISABLED_ALPHA : 1.0f);
				if (items[i].icon >= 0) {
					dashIcon(items[i].icon, x + 26, ry + 2, 16, c);
					tx = x + 54;
				}
				{
					/* Label first (natural width, at most 60% of the row);
					 * the detail gets only the space that is left, so the
					 * two can never overlap. */
					float avail = w - (tx - x) - 30.0f, label_w = avail;
					if (items[i].detail) {
						DashColor detail_color = DASH_C_TEXT3;
						if (edit != NULL && i == sel && !items[i].disabled)
							detail_color = !strcmp(items[i].detail, "On") ? DASH_C_OK : DASH_C_ACCENT;
						float dw = dashTextWidth(items[i].detail, DASH_FS_CAPTION), detail_w;
						float right = x + w - 28;
						label_w = dashTextWidth(items[i].label, DASH_FS_SMALL);
						if (label_w > avail * 0.6f)
							label_w = avail * 0.6f;
						detail_w = avail - label_w - 14.0f;
						if (edit != NULL && i == sel && !items[i].disabled) {
							float vw;
							/* Match Settings arrows and leave room for both
							 * glyphs even when a long value scrolls. */
							detail_w -= 38.0f;
							right -= 16.0f;
							vw = dw < detail_w ? dw : detail_w;
							dashIcon(DI_BACK, right - vw - 22, ry + 4.5f, 12, DASH_C_ACCENT);
							if (popup_rows != NULL && popup_rows[i])
								dashIcon(DI_PLAY, x + w - 28, ry + 5.5f, 10, DASH_C_ACCENT);
							else
								dashIconForward(x + w - 28, ry + 4.5f, 12, DASH_C_ACCENT);
						}
						if (dw <= detail_w)
							dashTextRight(right, ry + 1.0f, items[i].detail, DASH_FS_CAPTION, detail_color);
						else if (i == sel)
							dashTextScroll(right - detail_w, ry + 1.0f, detail_w, items[i].detail, DASH_FS_CAPTION, detail_color);
						else
							dashTextFit(right - detail_w, ry + 1.0f, detail_w, items[i].detail, DASH_FS_CAPTION, detail_color);
					}
					dashTextFit(tx, ry + 0.0f, label_w, items[i].label, DASH_FS_SMALL, c);
				}
				dashGfxPopAlpha();
			}
			dashGfxScissorReset();
			dashDrawScrollbar(x + w - 12, ly, rows * row_h - 4, top_anim, rows, n);
			{
				float hx = x + 24, hy = y + h - 36;
				modalHintRow(hx, hy, dashOkIcon(), "Select", dashBackIcon(), "Back");
			}
		}
		dashGfxPopOffset();
		dashGfxPopAlpha();
		dashGfxPresent();
	}
}

int dashModalMenu(const char *title, const char *subtitle, const DashMenuItem *items, int n, int initial)
{
	return modalMenu(title, subtitle, items, n, initial, NULL, NULL, NULL);
}

int dashModalMenuEdit(const char *title, const char *subtitle, DashMenuItem *items, int n, int initial,
                     const unsigned char *popup_rows, DashMenuEdit edit, void *arg)
{
	return modalMenu(title, subtitle, items, n, initial, popup_rows, edit, arg);
}

int DashSaveConflictChoice(const char *name)
{
	const DashMenuItem items[] = {
		{-1, "Continue", "Replace the existing save", 0},
		{-1, "Skip", "Keep it and extract the next archive", 0},
		{-1, "Cancel", "Stop extracting", 0}
	};
	int choice = dashModalMenu("Save already exists", name, items, 3, 0);
	return choice == 0 ? 1 : choice == 1 ? 0 : -1;
}

static int modalChoice(const char *title, const char *const *options, int n, int current, int initial)
{
	DashMenuItem items[24];
	int i;

	if (options == NULL || n <= 0)
		return -1;
	if (n > 24)
		n = 24;
	for (i = 0; i < n; i++) {
		items[i].icon = (i == current) ? DI_CHECK : -1;
		items[i].label = options[i];
		items[i].detail = NULL;
		items[i].disabled = 0;
	}
	return dashModalMenu(title, NULL, items, n, initial);
}

int dashModalChoice(const char *title, const char *const *options, int n, int current)
{
	return modalChoice(title, options, n, current, current);
}

/* One-time choices have a starting cursor, but no previously applied value. */
int dashModalSelect(const char *title, const char *const *options, int n, int initial)
{
	return modalChoice(title, options, n, -1, initial);
}

static int modalButtons(const char *title, const char *body, const char *detail, int icon, DashColor icon_col,
                        const char *ok_label, const char *cancel_label, u64 deadline,
                        const DashTableRow *table, int table_count)
{
	float open = 0.0f, title_age = 0.0f;
	float w = table ? 520.0f : 440.0f, h;
	float scroll = 0, target = 0, table_h = 0;
	const float button_h = 28.0f;
	float x = (DASH_VW - w) * 0.5f, y;
	int body_lines, body_limit;
	char countdown[64];
	DashInput in;

	/* Word boundaries can require more rows than total text width predicts.
	 * Measure the actual wrapper and reserve a clear gap before the footer. */
	body_limit = (int)((DASH_VH - 40.0f - 160.0f - (detail ? 30.0f : 0.0f)) / DASH_LIST_ROW_H);
	if (body_limit < 1) body_limit = 1;
	if (body_limit > 6) body_limit = 6;
	body_lines = body ? dashTextWrapLines(w - 60, body_limit, body, DASH_FS_SMALL) : 1;
	if (body_lines < 1) body_lines = 1;
	h = 160.0f + body_lines * DASH_LIST_ROW_H + (detail ? 30.0f : 0.0f);
	if (table) {
		int visible = (int)((DASH_VH - 40.0f - 150.0f) / DASH_LIST_ROW_H);
		if (visible < 1) visible = 1;
		if (visible > table_count) visible = table_count;
		table_h = visible * DASH_LIST_ROW_H;
		h = 150.0f + table_h;
	}
	y = (DASH_VH - h) * 0.5f;
	dashInputFlush();

	while (1) {
		if (deadline) {
			u64 now = Timer();
			if (now >= deadline) {
				dashInputFlush();
				return 0;
			}
			snprintf(countdown, sizeof(countdown), "Reverting in %u seconds", (unsigned)((deadline - now + 999) / 1000));
			detail = countdown;
		}
		dashInputPoll(&in);
		if (deadline && Timer() >= deadline) {
			dashInputFlush();
			return 0;
		}
		if (in.pressed & DASH_IN_OK) {
			dashSoundPlay(DASH_SND_CONFIRM);
			dashInputFlush();
			return 1;
		}
		if (in.pressed & DASH_IN_BACK) {
			dashSoundPlay(DASH_SND_CANCEL);
			dashInputFlush();
			return (cancel_label == NULL) ? 1 : 0;
		}
		if (table) {
			if (in.pressed & DASH_IN_DOWN) target += DASH_LIST_ROW_H;
			if (in.pressed & DASH_IN_UP) target -= DASH_LIST_ROW_H;
			if (in.pressed & DASH_IN_RIGHT) target += table_h;
			if (in.pressed & DASH_IN_LEFT) target -= table_h;
			target = dashClampf(target, 0, table_count * DASH_LIST_ROW_H - table_h);
		}
		float dt = dashVisualUpdate();
		scroll = dashApproach(scroll, target, 18.0f * dashAnimSpeed(), dt);
		title_age += dt;
		open = dashApproach(open, 1.0f, 16.0f * dashAnimSpeed(), dt);
		{
			float oe = dashEaseOutCubic(open);

			dashRenderScene();
			modalBackdrop(oe);
			dashGfxPushAlpha(oe);
			dashGfxPushOffset(0, 18.0f * (1.0f - oe));
			modalPanel(x, y, w, h, oe);
		}
		if (dashTheme.glow) {
			dashGfxBlend(DASH_BLEND_ADD);
			dashGlow(x + 44, y + 42, 34, 34, dashColorA(icon_col, 0.35f));
			dashGfxBlend(DASH_BLEND_NORMAL);
		}
		dashIcon(icon, x + 26, y + 24, 36, icon_col);
		dashTextScrollTimed(x + 76, y + 28, w - 106, title, DASH_FS_LABEL, DASH_C_TEXT, title_age);
		if (table) {
			const float column = x + 204, row_y = y + 100;
			float shift = 2.0f * floorf(scroll * 0.5f + 0.5f);
			dashText(x + 30, y + 76, "Setting", DASH_FS_SMALL, DASH_C_ACCENT);
			dashText(column, y + 76, "Selection", DASH_FS_SMALL, DASH_C_ACCENT);
			dashGfxScissor(x + 24, row_y, w - 48, table_h);
			for (int i = 0; i < table_count; i++) {
				float ry = row_y + i * DASH_LIST_ROW_H - shift;
				if (ry + DASH_LIST_ROW_H <= row_y || ry >= row_y + table_h) continue;
				dashTextFit(x + 30, ry, column - x - 46, table[i].label, DASH_FS_SMALL, DASH_C_TEXT2);
				dashTextFit(column, ry, x + w - 42 - column, table[i].value, DASH_FS_SMALL, DASH_C_TEXT);
			}
			dashGfxScissorReset();
			if (table_count * DASH_LIST_ROW_H > table_h) {
				dashDrawScrollbar(x + w - 20, row_y, table_h, scroll, (int)table_h, (int)(table_count * DASH_LIST_ROW_H));
				drawButton(x + w - 34, y + 24, DI_DPAD_UD, NULL);
			}
		}
		if (body)
			dashTextWrap(x + 30, y + 78, w - 60, body_limit, body, DASH_FS_SMALL, DASH_C_TEXT2, DASH_LIST_ROW_H);
		if (detail) {
			float dy = y + 84 + body_lines * DASH_LIST_ROW_H;
			dashTextScrollTimed(x + 30, dy, w - 60, detail, DASH_FS_CAPTION, DASH_C_TEXT3, title_age);
		}
		{
			float by = y + h - 44;
			float bw = (cancel_label != NULL) ? 150.0f : 180.0f;
			float bx0 = (cancel_label != NULL) ? x + w * 0.5f - bw - 10 : x + (w - bw) * 0.5f;
			float bx1 = x + w * 0.5f + 10;

			dashPanel(bx0, by, bw, button_h, 9, DC(255, 255, 255, 18));
			if (cancel_label != NULL)
				dashPanel(bx1, by, bw, button_h, 9, DC(255, 255, 255, 18));
			/* Both actions are direct button shortcuts, without selection.
			 * Confirmation actions use exactly the same sized glyph/badge
			 * renderer as the dashboard footer and modal hints (#158). */
			drawButton(bx0 + 12, by + 3, dashOkIcon(), NULL);
			dashTextCenter(bx0 + bw * 0.5f + 10, dashButtonTextY(by + 3.0f, DASH_FS_SMALL), ok_label, DASH_FS_SMALL, DASH_C_TEXT);
			if (cancel_label != NULL) {
				drawButton(bx1 + 12, by + 3, dashBackIcon(), NULL);
				dashTextCenter(bx1 + bw * 0.5f + 10, dashButtonTextY(by + 3.0f, DASH_FS_SMALL), cancel_label, DASH_FS_SMALL, DASH_C_TEXT);
			}
		}
		dashGfxPopOffset();
		dashGfxPopAlpha();
		dashGfxPresent();
	}
}

int dashModalConfirm(const char *title, const char *body, const char *ok_label, int danger)
{
	return modalButtons(title, body, NULL, danger ? DI_WARNING : DI_INFO,
	                    danger ? DASH_C_WARM : DASH_C_ACCENT, ok_label ? ok_label : "OK", "Cancel", 0, NULL, 0);
}

int dashModalConfirmTable(const char *title, const DashTableRow *rows, int count, const char *ok_label, int danger)
{
	if (!rows || count < 1) return 0;
	return modalButtons(title, NULL, NULL, danger ? DI_WARNING : DI_INFO,
	                    danger ? DASH_C_WARM : DASH_C_ACCENT, ok_label ? ok_label : "OK", "Cancel", 0, rows, count);
}

int dashModalKeepVideo(void)
{
	/* Confirm keeps and Back reverts, without selecting an action first. */
	return modalButtons("Keep this video mode?", "Confirm only if the picture is visible and stable.",
	                    "", DI_INFO, DASH_C_ACCENT, "Keep", "Revert", Timer() + 10000, NULL, 0);
}

void dashModalMessage(int icon, const char *title, const char *body, const char *detail)
{
	DashColor c = (icon == DI_WARNING) ? DASH_C_WARM : DASH_C_ACCENT;
	modalButtons(title, body, detail, icon, c, "OK", NULL, 0, NULL, 0);
}

//--------------------------------------------------------------
// Loading overlay
//--------------------------------------------------------------
static int loading_active;
static char loading_title[64];
static char loading_status[MAX_PATH + 16];
static char loading_partition_path[MAX_PATH + 16];
static int loading_partition_save;
static char loading_copied[64];
static char loading_transfer[3][96]; /* Average speed, ETA, total bytes. */
static float loading_fraction;
static int loading_done, loading_total;
static u64 loading_last_draw, loading_started;
static float loading_open;
static enum {
	LOADING_NO_ACTION,
	LOADING_BACKGROUND,
	LOADING_CANCEL,
	LOADING_CANCELLING
} loading_cancel;
static DashLoadingView loading_view;

DashLoadingView dashLoadingSetView(DashLoadingView view)
{
	DashLoadingView previous = loading_view;
	loading_view = view;
	return previous;
}

int dashLoadingActive(void)
{
	return loading_active;
}

/* Eight-pixel progress bars use disjoint strips, like the scrollbar, so
 * their mirrored caps stay even on the GS pixel grid without texture seams. */
static void loadingBarShape(float x, float y, float w, DashColor color)
{
	float h;

	w = floorf(w);
	if (w <= 0.0f)
		return;
	if (dashThemeRadius(4.0f) < 1.0f) {
		dashRect(x, y, w, 8, color);
		return;
	}
	/* A fill shorter than one cap grows from a centred dot. Keeping its
	 * height within its width prevents it spilling outside the track's cap. */
	h = w < 8.0f ? w : 8.0f;
	y += (8.0f - h) * 0.5f;
	if (h < 3.0f) {
		dashRect(x, y, w, h, color);
	} else if (h < 7.0f) {
		dashRect(x + 1, y, w - 2, 1, color);
		dashRect(x, y + 1, w, h - 2, color);
		dashRect(x + 1, y + h - 1, w - 2, 1, color);
	} else {
		dashRect(x + 2, y, w - 4, 1, color);
		dashRect(x + 1, y + 1, w - 2, 1, color);
		dashRect(x, y + 2, w, h - 4, color);
		dashRect(x + 1, y + h - 2, w - 2, 1, color);
		dashRect(x + 2, y + h - 1, w - 4, 1, color);
	}
}

static void loadingBegin(const char *title)
{
	loading_active = 1;
	loading_open = 0.3f;
	loading_started = Timer();
	loading_cancel = LOADING_NO_ACTION;
	dashStrCopy(loading_title, title, sizeof(loading_title));
	loading_status[0] = '\0';
	loading_partition_path[0] = '\0';
	loading_copied[0] = '\0';
	loading_transfer[0][0] = '\0';
	loading_fraction = 0.0f;
	loading_done = loading_total = 0;
}

static void loadingDraw(void)
{
	int file_progress = loading_copied[0] != '\0';
	int transfer = loading_transfer[0][0] != '\0';
	int partition = loading_partition_path[0] != '\0';
	int backup = partition && loading_partition_save;
	int show_destination = partition || (transfer && !file_progress);
	float w = show_destination ? 500.0f : 420.0f;
	float h = 128.0f + (file_progress || partition ? 26.0f : 0.0f) + (transfer ? 56.0f : 0.0f);
	if (backup) h += 26.0f;
	if (loading_cancel)
		h += file_progress || transfer ? 28.0f : 22.0f;
	float x = (DASH_VW - w) * 0.5f, y = (DASH_VH - h) * 0.5f;
	float bar_y = y + 102.0f;
	float bytes_y = bar_y + 8.0f + STACKED_LABEL_GAP;
	float stats_y = bytes_y + (file_progress ? 30.0f : 0.0f);
	float dt = dashVisualUpdate();

	if (loading_view != NULL) {
		loading_view(loading_title);
		dashGfxSetPopup(0); /* This view has its own safe wait-frame renderer. */
		loading_last_draw = Timer();
		return;
	}
	loading_open = dashApproach(loading_open, 1.0f, 12.0f, dt);
	dashRenderScene();
	modalBackdrop(loading_open);
	dashGfxPushAlpha(loading_open);
	modalPanel(x, y, w, h, loading_open);
	dashGfxBlend(DASH_BLEND_ADD);
	dashDrawSpinner(x + 46, y + 50, 16, DASH_C_ACCENT);
	dashGfxBlend(DASH_BLEND_NORMAL);
	if (partition)
		dashTextScrollTimed(x + 84, y + 26, w - 110, loading_title, DASH_FS_LABEL, DASH_C_TEXT,
		                   (Timer() - loading_started) / 1000.0f);
	else
		dashTextFit(x + 84, y + 26, w - 110, loading_title, DASH_FS_LABEL, DASH_C_TEXT);
	if (show_destination)
		dashTextScrollTimed(x + 84, y + 58, w - 110, partition ? loading_partition_path : loading_status,
		                   DASH_FS_SMALL, DASH_C_TEXT2,
		                   (Timer() - loading_started) / 1000.0f);
	else
		dashTextFit(x + 84, y + 58, w - 110, loading_status, DASH_FS_SMALL, DASH_C_TEXT2);
	if (partition) {
		dashTextFit(x + 30, bytes_y, (w - 76) * 0.5f, backup ? "Processed" : loading_status,
		            DASH_FS_SMALL, DASH_C_TEXT2);
		if (loading_total > 0) {
			char progress[48];
			snprintf(progress, sizeof(progress), "%d / %d MiB", loading_done, loading_total);
			dashTextRight(x + w - 30, bytes_y, progress, DASH_FS_SMALL, DASH_C_TEXT2);
		}
		if (backup)
			dashTextFit(x + 30, bytes_y + 26, w - 60, loading_status, DASH_FS_SMALL, DASH_C_TEXT2);
	} else if (file_progress) {
		dashTextFit(x + 30, bytes_y, (w - 76) * 0.5f,
		            loading_copied, DASH_FS_SMALL, DASH_C_TEXT2);
		dashTextRight(x + w - 30, bytes_y, loading_transfer[2], DASH_FS_SMALL, DASH_C_TEXT2);
	}
	if (transfer) {
		dashTextFit(x + 30, stats_y, w - 60, loading_transfer[0], DASH_FS_SMALL, DASH_C_TEXT2);
		dashTextFit(x + 30, stats_y + 26, w - 60, loading_transfer[1], DASH_FS_SMALL, DASH_C_TEXT2);
	}
	if (loading_total > 0) {
		float p = dashClampf(loading_done / (float)loading_total, 0.0f, 1.0f);
		loading_fraction = dashApproach(loading_fraction, p, 14.0f, dt);
		loadingBarShape(x + 30, bar_y, w - 60, dashColorA(DASH_C_TEXT3, 0.3f));
		if (loading_fraction > 0.0f)
			loadingBarShape(x + 30, bar_y, (w - 60) * loading_fraction, DASH_C_ACCENT);
	}
	if (loading_cancel == LOADING_CANCELLING)
		dashTextFit(x + 30, y + h - 34, w - 60, "Cancelling...", DASH_FS_SMALL, DASH_C_TEXT2);
	else if (loading_cancel)
		modalHintRow(x + 24, y + h - 34, -1, NULL, dashBackIcon(),
		             loading_cancel == LOADING_CANCEL ? "Cancel" : "Continue in background");
	dashGfxPopAlpha();
	dashGfxSetPopup(0); /* Loading/progress can redraw itself during an RPC wait. */
	dashGfxPresent();
	loading_last_draw = Timer();
}

void dashLoadingPartitionBegin(const char *title, const char *path, int saving)
{
	loadingBegin(title);
	loading_partition_save = saving;
	snprintf(loading_partition_path, sizeof(loading_partition_path), "%s: %s",
	         saving ? "Destination" : "Source", path);
	loadingDraw();
}

void dashLoadingBegin(const char *title)
{
	loadingBegin(title);
	loadingDraw();
}

/* Called only at a cooperative wait point on the GS owner thread. No
 * input, audio, job completion or device polling belongs in this frame. */
void dashLoadingRedraw(void)
{
	/* Menus/keyboards/confirmations are drawn by their own modal loop. A
	 * bare scene (or the loading view below a confirmation) would erase
	 * them for one frame. Keep the last full popup until its next draw. */
	if (dashGfxPopupActive()) return;
	if (loading_active)
		loadingDraw();
	else {
		dashVisualUpdate();
		dashRenderScene();
		dashGfxPresent();
	}
}

void dashLoadingSetCancel(int cancelable)
{
	loading_cancel = cancelable ? LOADING_BACKGROUND : LOADING_NO_ACTION;
}

static void loadingProgress(const char *status, int done, int total)
{
	int quiet = isStartupDriverStatusQuiet();
	loading_copied[0] = '\0';
	loading_transfer[0][0] = '\0';

	/* Device retry loops can update the overlay directly, bypassing drawMsg.
	 * Keep branded startup progress, but hide its driver stages and counts. */
	if (status != NULL || quiet)
		dashStrCopy(loading_status, quiet ? "" : status, sizeof(loading_status));
	/* The FAT32 size check and the write pass each start at zero. */
	if (loading_partition_path[0] && done < loading_done) loading_fraction = 0.0f;
	loading_done = quiet ? 0 : done;
	loading_total = quiet ? 0 : total;
}

void dashLoadingStatus(const char *status, int done, int total)
{
	if (dashWorkerOnThread()) {
		/* driver loads started by a background job report here */
		dashWorkerStatus(status, done, total);
		return;
	}
	loadingProgress(status, done, total);
	if (!loading_active) {
		/* one-shot status (e.g. a driver load started by a legacy path) */
		loading_active = 1;
		loading_open = 0.6f;
		dashStrCopy(loading_title, "Please wait", sizeof(loading_title));
		loadingDraw();
		loading_active = 0;
		return;
	}
	if (Timer() - loading_last_draw >= 30)
		loadingDraw();
}

static void loadingTransferBytes(char *out, int size, u64 bytes, u64 total)
{
	/* Both endpoints keep the same unit, chosen once from this file's size.
	 * KB is the smallest unit; discard sub-KB precision once it reaches 1. */
	if (total < 1024ULL * 1024 * 1024) {
		if (bytes > 0 && bytes < 1024)
			snprintf(out, size, "%.2f KB", (double)bytes / 1024.0);
		else
			snprintf(out, size, "%llu KB", (unsigned long long)(bytes / 1024));
	} else if (total < 1024ULL * 1024 * 1024 * 1024)
		snprintf(out, size, "%.2f MB", (double)bytes / (1024.0 * 1024.0));
	else
		snprintf(out, size, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
}

static void loadingTransferSpeed(char *out, int size, const char *label, int speed)
{
	if (speed < 0)
		snprintf(out, size, "%s: Unknown", label);
	else if (speed <= 1024)
		snprintf(out, size, "%s: %d B/s", label, speed);
	else
		snprintf(out, size, "%s: %d KB/s", label, speed / 1024);
}

static void loadingTransferDetails(const DashTransferStats *stats)
{
	int seconds;
	if (stats == NULL) {
		loading_transfer[0][0] = '\0';
		return;
	}
	loadingTransferSpeed(loading_transfer[0], sizeof(loading_transfer[0]),
	                     "Average speed", stats->average_speed);
	seconds = stats->remaining_seconds;
	if (seconds < 0)
		snprintf(loading_transfer[1], sizeof(loading_transfer[1]), "Remaining time: Unknown");
	else if (seconds < 60)
		snprintf(loading_transfer[1], sizeof(loading_transfer[1]), "Remaining time: %d sec", seconds);
	else if (seconds < 3600)
		snprintf(loading_transfer[1], sizeof(loading_transfer[1]),
		         "Remaining time: %d m %d sec", seconds / 60, seconds % 60);
	else
		snprintf(loading_transfer[1], sizeof(loading_transfer[1]),
		         "Remaining time: %d h %d m %d sec", seconds / 3600, (seconds % 3600) / 60, seconds % 60);
}

void dashLoadingTransferFrame(const char *title, const char *path, int done, int total,
                              const DashTransferStats *stats, int cancelling)
{
	if (!loading_active)
		loadingBegin(title);
	loading_copied[0] = '\0';
	dashStrCopy(loading_status, path, sizeof(loading_status));
	loading_done = done;
	loading_total = total;
	loadingTransferDetails(stats);
	loading_cancel = cancelling ? LOADING_CANCELLING : LOADING_CANCEL;
	loadingDraw();
}

int DashFileTransferProgress(const char *action, const char *name, u64 remaining, u64 total,
                             const DashTransferStats *stats)
{
	char title[sizeof(loading_title)];
	int done, begin = !loading_active;
	if (!DashIsActive() || dashWorkerOnThread()) return 0;
	if (stats != NULL && stats->file_index && stats->file_count)
		snprintf(title, sizeof(title), "%s %llu of %llu", action,
		         (unsigned long long)stats->file_index, (unsigned long long)stats->file_count);
	else
		dashStrCopy(title, action, sizeof(title));
	if (begin) dashLoadingBegin(title);
	loadingTransferDetails(stats);
	if (!loading_copied[0] || strncmp(loading_status, name ? name : "", sizeof(loading_status) - 1) ||
	    strncmp(loading_title, title, sizeof(loading_title) - 1))
		loading_fraction = 0.0f;
	dashStrCopy(loading_title, title, sizeof(loading_title));
	dashStrCopy(loading_status, name ? name : "", sizeof(loading_status));
	if (remaining > total) remaining = total;
	loadingTransferBytes(loading_copied, sizeof(loading_copied), total - remaining, total);
	loadingTransferBytes(loading_transfer[2], sizeof(loading_transfer[2]), total, total);
	done = total ? (int)((1.0 - (double)remaining / (double)total) * 10000.0) : 10000;
	loading_done = done;
	loading_total = 10000;
	if (begin || Timer() - loading_last_draw >= 16 || remaining == 0) loadingDraw();
	return 1;
}

/* Verification and other byte-counted operations have no copy-rate samples. */
int DashFileProgress(const char *action, const char *name, u64 remaining, u64 total)
{
	return DashFileTransferProgress(action, name, remaining, total, NULL);
}

int DashFileOperationStatus(const char *action, const char *name, u64 index, u64 count)
{
	char title[sizeof(loading_title)];
	if (!DashIsActive() || dashWorkerOnThread()) return 0;
	if (index && count)
		snprintf(title, sizeof(title), "%s %llu of %llu", action,
		         (unsigned long long)index, (unsigned long long)count);
	else
		dashStrCopy(title, action, sizeof(title));
	if (!loading_active) dashLoadingBegin(title);
	dashStrCopy(loading_title, title, sizeof(loading_title));
	loading_copied[0] = loading_transfer[0][0] = '\0';
	dashStrCopy(loading_status, name ? name : "", sizeof(loading_status));
	/* The stage bar counts completed saves, not an unknown byte length. */
	loading_total = count <= 0x7fffffffULL ? (int)count : 0;
	loading_done = loading_total && index && index <= count ? (int)index - 1 : 0;
	loading_fraction = loading_total ? loading_done / (float)loading_total : 0.0f;
	loadingDraw(); /* Present the stage before its blocking device/codec work. */
	return 1;
}

void DashFileOperationEnd(void)
{
	if (DashIsActive() && !dashWorkerOnThread()) dashLoadingEnd();
}

void DashFileDeleteProgress(const char *name)
{
	if (!DashIsActive() || dashWorkerOnThread() || !loading_active) return;
	if (loading_copied[0]) {
		loading_done = loading_total = 0;
		loading_fraction = 0.0f;
	}
	loading_copied[0] = '\0';
	loading_transfer[0][0] = '\0';
	dashStrCopy(loading_title, "Deleting file", sizeof(loading_title));
	dashStrCopy(loading_status, name, sizeof(loading_status));
	if (Timer() - loading_last_draw >= 16) loadingDraw();
}

void dashLoadingFrame(const char *status, int done, int total)
{
	loadingProgress(status, done, total);
	loadingDraw();
}

void DashStorageProbeStatus(const char *status)
{
	if (!DashIsActive() || isStartupDriverStatusQuiet())
		return;
	if (dashWorkerOnThread()) {
		dashWorkerStatus(status, 0, 0);
		return;
	}
	/* Unlike the throttled status setter, present this before the RPC.
	 * Never create an overlay in classic code or from a background job. */
	if (loading_active)
		dashLoadingFrame(status, 0, 0);
}

void DashStorageProgress(const char *status, int done, int total)
{
	if (!DashIsActive() || isStartupDriverStatusQuiet())
		return;
	if (dashWorkerOnThread()) {
		dashWorkerStatus(status, done, total);
		return;
	}
	/* Unlike the throttled status setter, present this before the RPC.
	 * Never create an overlay in classic code or from a background job. */
	if (loading_active)
		dashLoadingFrame(status, done, total);
}

void dashLoadingEnd(void)
{
	loading_active = 0;
	loading_partition_path[0] = '\0';
	loading_cancel = LOADING_NO_ACTION;
	dashInputFlush();
}
//--------------------------------------------------------------
//End of file: dash_ui.c
//--------------------------------------------------------------
