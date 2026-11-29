#include "launchelf.h"
#include "main_title.h"
#include "dash.h"

#include <osd_config.h>

#define MENU_TITLE_CLOCK_YEAR_BASE 2000
#define MENU_TITLE_PS2_RTC_BASE_OFFSET_MINUTES 540
#define MENU_TITLE_CLOCK_POLL_MS 1000
#define MENU_TITLE_TEMP_POLL_MS 5000
#define MENU_TITLE_FORMAT "$TIME  $DATE  $TEMP"

typedef struct
{
	int initialized;
	int valid;
	int year;
	int month;
	int day;
	int hour;
	int minute;
	int second;
	int use_12h;
	int date_format;
	int local_offset_minutes;
	u64 last_tick_ms;
	char time_text[16];
	char date_text[16];
} MenuTitleClockState;

typedef struct
{
	int checked;
	int supported;
	u64 last_poll_ms;
	char text[8];
	unsigned short raw; /* temperature in 1/128 degrees Celsius */
} MenuTitleTempState;

static MenuTitleClockState title_clock = {
	0, 0, MENU_TITLE_CLOCK_YEAR_BASE, 1, 1, 0, 0, 0, 0, 0, MENU_TITLE_PS2_RTC_BASE_OFFSET_MINUTES, 0, "", ""};
static MenuTitleTempState title_temp = {0};
static int osd_local_offset_cached = 0;
static int osd_local_offset_minutes = MENU_TITLE_PS2_RTC_BASE_OFFSET_MINUTES;
static int saved_clock_settings_valid;
static int saved_clock_use12, saved_clock_datefmt, saved_clock_offset;
static int saved_clock_timezone, saved_clock_dst;

static int bcdToInt(u8 value)
{
	return ((value >> 4) * 10) + (value & 0x0F);
}

static int hasToken(const char *text, const char *token)
{
	return (text != NULL && strstr(text, token) != NULL);
}

static int menuTitleUsesTime(void)
{
	return hasToken(MENU_TITLE_FORMAT, "$TIME");
}

static int menuTitleUsesDate(void)
{
	return hasToken(MENU_TITLE_FORMAT, "$DATE");
}

static int menuTitleUsesClock(void)
{
	return menuTitleUsesTime() || menuTitleUsesDate();
}

static int menuTitleUsesTemp(void)
{
	return hasToken(MENU_TITLE_FORMAT, "$TEMP");
}

static int menuTitleUsesDynamicTokens(void)
{
	return menuTitleUsesClock() || menuTitleUsesTemp();
}

static int daysInMonth(int year, int month)
{
	static const int month_days[12] = {
	    31, 28, 31, 30, 31, 30,
	    31, 31, 30, 31, 30, 31};

	if (month == 2 && ((year % 400) == 0 || ((year % 4) == 0 && (year % 100) != 0)))
		return 29;
	if (month < 1 || month > 12)
		return 31;
	return month_days[month - 1];
}

static void normalizeClockDate(MenuTitleClockState *clock)
{
	int dim;

	if (clock->month < 1)
		clock->month = 1;
	if (clock->month > 12)
		clock->month = 12;
	if (clock->day < 1)
		clock->day = 1;

	dim = daysInMonth(clock->year, clock->month);
	if (clock->day > dim)
		clock->day = dim;
}

static void advanceClockSeconds(MenuTitleClockState *clock, u64 seconds)
{
	while (seconds > 0) {
		int dim;

		clock->second++;
		if (clock->second < 60) {
			seconds--;
			continue;
		}

		clock->second = 0;
		clock->minute++;
		if (clock->minute < 60) {
			seconds--;
			continue;
		}

		clock->minute = 0;
		clock->hour++;
		if (clock->hour < 24) {
			seconds--;
			continue;
		}

		clock->hour = 0;
		clock->day++;
		dim = daysInMonth(clock->year, clock->month);
		if (clock->day <= dim) {
			seconds--;
			continue;
		}

		clock->day = 1;
		clock->month++;
		if (clock->month <= 12) {
			seconds--;
			continue;
		}

		clock->month = 1;
		clock->year++;
		seconds--;
	}
}

static void shiftClockMinutes(MenuTitleClockState *clock, int delta_minutes)
{
	while (delta_minutes > 0) {
		advanceClockSeconds(clock, 60);
		delta_minutes--;
	}

	while (delta_minutes < 0) {
		clock->minute--;
		if (clock->minute >= 0) {
			delta_minutes++;
			continue;
		}

		clock->minute = 59;
		clock->hour--;
		if (clock->hour >= 0) {
			delta_minutes++;
			continue;
		}

		clock->hour = 23;
		clock->day--;
		if (clock->day >= 1) {
			delta_minutes++;
			continue;
		}

		clock->month--;
		if (clock->month < 1) {
			clock->month = 12;
			clock->year--;
		}
		clock->day = daysInMonth(clock->year, clock->month);
		delta_minutes++;
	}
}

static int decodeTimezoneOffsetMinutes(int raw_offset)
{
	int value = raw_offset & 0x7FF;

	if (value & 0x400)
		value -= 0x800;

	return value;
}

enum { CLOCK_CONFIG_FAILED, CLOCK_CONFIG_OK, CLOCK_CONFIG_OPEN_FAILED, CLOCK_CONFIG_CLOSE_BUSY };

/* Configuration set 1: two 15-byte blocks (PS1, then PS2). Use the
 * MECHACON configuration service so it owns the model-specific NVRAM layout
 * and checksums. Layout: ps2homebrew/OSD-Initialization-Libraries OSDInit.h. */
static int clockConfigAccess(int writing, u8 data[32], const char *operation,
                             char *error, size_t error_size)
{
	u32 status, mask = writing ? 0x89 : 0x81;
	int attempt, result, transferred;
	const int close_attempts = writing ? 100 : 3;
	for (attempt = 0; attempt < 3; attempt++) {
		status = 0xffffffff;
		result = sceCdOpenConfig(1, writing, 2, &status);
		if (result > 0 && !(status & mask)) break;
		DelayThread(1000);
	}
	if (attempt == 3) {
		if (error) snprintf(error, error_size, "NVRAM %s open failed (rc=%d, status=%#x).",
		                    operation, result, (unsigned)status);
		return CLOCK_CONFIG_OPEN_FAILED;
	}

	status = 0xffffffff;
	result = writing ? sceCdWriteConfig(data, &status) : sceCdReadConfig(data, &status);
	/* These calls return the number of blocks transferred. */
	transferred = result == 2 && status == 0;
	if (!transferred && error)
		snprintf(error, error_size, "NVRAM %s transfer failed (blocks=%d/2, status=%#x).",
		         operation, result, (unsigned)status);

	/* MECHACON can keep returning bit 0 while committing a write. Allow
	 * more time to finish without issuing another EEPROM write. */
	for (attempt = 0; attempt < close_attempts; attempt++) {
		status = 0xffffffff;
		result = sceCdCloseConfig(&status);
		if (result > 0 && !(status & mask))
			return transferred ? CLOCK_CONFIG_OK : CLOCK_CONFIG_FAILED;
		if (result > 0 && (status & 0x80)) break;
		if (attempt + 1 < close_attempts) DelayThread(writing ? 10000 : 1000);
	}
	if (transferred && error)
		snprintf(error, error_size, "NVRAM %s close failed (rc=%d, status=%#x).",
		         operation, result, (unsigned)status);
	return writing && transferred && result > 0 && status == 0x01 ?
	       CLOCK_CONFIG_CLOSE_BUSY : CLOCK_CONFIG_FAILED;
}

static int decodeClockSettings(const u8 data[32], MenuClockSettings *settings)
{
	int offset = decodeTimezoneOffsetMinutes(data[18] | ((data[17] & 7) << 8));
	int format = (data[17] >> 5) & 3;
	if (!(data[17] & 0x80) || offset < -720 || offset > 840 || format > 2) return 0;
	settings->timezone_minutes = offset;
	settings->daylight_saving = !!(data[17] & 8);
	settings->use_12h = !!(data[17] & 0x10);
	settings->date_format = format;
	return 1;
}

static void rememberClockSettings(const MenuClockSettings *settings)
{
	saved_clock_timezone = settings->timezone_minutes;
	saved_clock_dst = settings->daylight_saving;
	saved_clock_use12 = settings->use_12h;
	saved_clock_datefmt = settings->date_format;
	saved_clock_offset = settings->timezone_minutes + settings->daylight_saving * 60;
	saved_clock_settings_valid = 1;
	osd_local_offset_cached = 0;
	title_clock.initialized = title_clock.valid = 0;
}

int menuTitleLoadSavedClockSettings(void)
{
	u8 data[32] __attribute__((aligned(64))) = {0};
	MenuClockSettings settings;
	int loaded = clockConfigAccess(0, data, "read", NULL, 0) == CLOCK_CONFIG_OK &&
	             decodeClockSettings(data, &settings);
	if (loaded) rememberClockSettings(&settings);
	/* Retain a previously read saved value across a transient NVRAM error. */
	osd_local_offset_cached = 0;
	title_clock.initialized = title_clock.valid = 0;
	return loaded;
}

void menuTitleGetClockSettings(MenuClockSettings *settings)
{
	ConfigParam config;
	Config2Param config2;
	if (saved_clock_settings_valid) {
		settings->timezone_minutes = saved_clock_timezone;
		settings->daylight_saving = saved_clock_dst;
		settings->use_12h = saved_clock_use12;
		settings->date_format = saved_clock_datefmt;
		return;
	}
	memset(settings, 0, sizeof(*settings));
	settings->timezone_minutes = MENU_TITLE_PS2_RTC_BASE_OFFSET_MINUTES;
	memset(&config, 0, sizeof(config));
	GetOsdConfigParam(&config);
	if (config.version == 0) return; /* Unpatched early Japanese kernel. */
	settings->timezone_minutes = decodeTimezoneOffsetMinutes(config.timezoneOffset);
	if (settings->timezone_minutes < -720 || settings->timezone_minutes > 840)
		settings->timezone_minutes = MENU_TITLE_PS2_RTC_BASE_OFFSET_MINUTES;
	memset(&config2, 0, sizeof(config2));
	GetOsdConfigParam2(&config2, sizeof(config2), 0);
	settings->use_12h = !!config2.timeFormat;
	settings->daylight_saving = !!config2.daylightSaving;
	settings->date_format = config2.dateFormat <= 2 ? config2.dateFormat : 0;
}

int menuTitleSaveClockSettings(const MenuClockSettings *settings, char *error, size_t error_size)
{
	u8 original[32] __attribute__((aligned(64))) = {0};
	u8 changed[32] __attribute__((aligned(64)));
	u8 check[32] __attribute__((aligned(64))) = {0};
	char failure[96];
	const char *reason = NULL;
	MenuClockSettings decoded;
	ConfigParam config;
	Config2Param config2;
	int offset, write_result, read_result, restored;

	if (settings == NULL || settings->timezone_minutes < -720 || settings->timezone_minutes > 840 ||
	    (settings->daylight_saving != 0 && settings->daylight_saving != 1) ||
	    (settings->use_12h != 0 && settings->use_12h != 1))
		reason = "Invalid clock preferences.";
	else if (clockConfigAccess(0, original, "read", failure, sizeof(failure)) != CLOCK_CONFIG_OK)
		reason = failure;
	else if (!(original[17] & 0x80))
		reason = "NVRAM preferences are uninitialized. Set them in PS2 System Configuration first.";
	else if (!decodeClockSettings(original, &decoded))
		reason = "Saved NVRAM clock preferences are invalid.";
	if (reason) {
		if (error) snprintf(error, error_size, "%s Preferences unchanged.", reason);
		return 0;
	}

	memcpy(changed, original, sizeof(changed));
	offset = settings->timezone_minutes & 0x7ff;
	/* Preserve date format, initialization, location ID, and every other OSD/PS1
	 * preference. Numeric offsets work independently of BIOS city-name lists. */
	changed[17] = (original[17] & 0xe0) | (offset >> 8) |
	              (settings->daylight_saving << 3) | (settings->use_12h << 4);
	changed[18] = offset & 0xff;
	if (memcmp(original, changed, 30)) {
		write_result = clockConfigAccess(1, changed, "write", failure, sizeof(failure));
		if (write_result == CLOCK_CONFIG_OPEN_FAILED) {
			if (error) snprintf(error, error_size, "%s Preferences unchanged.", failure);
			return 0;
		}
		/* A fully transferred write may already be visible after a busy close.
		 * Use a fresh read session to check all bytes before trying a rollback. */
		read_result = clockConfigAccess(0, check, "verification",
		                               write_result == CLOCK_CONFIG_OK ? failure : NULL, sizeof(failure));
		if (read_result != CLOCK_CONFIG_OK || memcmp(changed, check, 30) ||
		    (write_result != CLOCK_CONFIG_OK && write_result != CLOCK_CONFIG_CLOSE_BUSY)) {
			if (write_result == CLOCK_CONFIG_OK && read_result == CLOCK_CONFIG_OK)
				snprintf(failure, sizeof(failure), "NVRAM verification found different data.");
			if (read_result == CLOCK_CONFIG_OK && memcmp(original, check, 30) == 0) {
				if (error) snprintf(error, error_size, "%s Preferences unchanged.", failure);
				return 0;
			}
			/* Check the original bytes even if the restore reports a close error. */
			clockConfigAccess(1, original, "restore", NULL, 0);
			restored = clockConfigAccess(0, check, "restore verification", NULL, 0) == CLOCK_CONFIG_OK &&
			           memcmp(original, check, 30) == 0;
			if (error) snprintf(error, error_size, "%s %s", failure,
			                    restored ? "Original preferences restored." : "Preference restore could not verify.");
			return restored ? 0 : -1;
		}
	}
	decodeClockSettings(changed, &decoded);
	rememberClockSettings(&decoded);
	/* Keep the live kernel in agreement, guarding unsupported early syscalls. */
	memset(&config, 0, sizeof(config));
	GetOsdConfigParam(&config);
	if (config.version != 0) {
		memset(&config2, 0, sizeof(config2));
		GetOsdConfigParam2(&config2, sizeof(config2), 0);
		config.timezoneOffset = offset;
		config2.daylightSaving = decoded.daylight_saving;
		config2.timeFormat = decoded.use_12h;
		SetOsdConfigParam(&config);
		SetOsdConfigParam2(&config2, sizeof(config2), 0);
	}
	return 1;
}

static void readOsdClockFormats(int *use_12h, int *date_format, int *local_offset_minutes)
{
	MenuClockSettings settings;
	menuTitleGetClockSettings(&settings);
	*use_12h = settings.use_12h;
	*date_format = settings.date_format;
	*local_offset_minutes = saved_clock_settings_valid ? saved_clock_offset :
	                        settings.timezone_minutes + settings.daylight_saving * 60;
}

static int isValidTimestamp(int year, int month, int day, int hour, int minute, int second)
{
	if (year < 0 || month < 1 || month > 12 || day < 1 || day > daysInMonth(year, month))
		return 0;
	if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
		return 0;

	return 1;
}

static int getOsdLocalOffsetMinutes(void)
{
	int use_12h;
	int date_format;
	int local_offset_minutes;

	if (title_clock.initialized && title_clock.valid)
		return title_clock.local_offset_minutes;
	if (osd_local_offset_cached)
		return osd_local_offset_minutes;

	readOsdClockFormats(&use_12h, &date_format, &local_offset_minutes);
	osd_local_offset_minutes = local_offset_minutes;
	osd_local_offset_cached = 1;
	return osd_local_offset_minutes;
}

static int convertTimestampMinutes(int *year, int *month, int *day, int *hour, int *minute, int *second, int delta_minutes)
{
	MenuTitleClockState timestamp;

	if (year == NULL || month == NULL || day == NULL || hour == NULL || minute == NULL || second == NULL)
		return 0;
	if (!isValidTimestamp(*year, *month, *day, *hour, *minute, *second))
		return 0;

	memset(&timestamp, 0, sizeof(timestamp));
	timestamp.year = *year;
	timestamp.month = *month;
	timestamp.day = *day;
	timestamp.hour = *hour;
	timestamp.minute = *minute;
	timestamp.second = *second;
	shiftClockMinutes(&timestamp, delta_minutes);

	*year = timestamp.year;
	*month = timestamp.month;
	*day = timestamp.day;
	*hour = timestamp.hour;
	*minute = timestamp.minute;
	*second = timestamp.second;
	return 1;
}

int menuTitleConvertTimestampForSettings(int fields[6], const MenuClockSettings *settings, int to_local)
{
	int delta;
	if (fields == NULL || settings == NULL || settings->timezone_minutes < -720 || settings->timezone_minutes > 840 ||
	    (settings->daylight_saving != 0 && settings->daylight_saving != 1)) return 0;
	delta = settings->timezone_minutes + settings->daylight_saving * 60 - MENU_TITLE_PS2_RTC_BASE_OFFSET_MINUTES;
	return convertTimestampMinutes(&fields[0], &fields[1], &fields[2], &fields[3], &fields[4], &fields[5],
	                               to_local ? delta : -delta);
}

int menuTitleConvertTimestampToLocalTime(int *year, int *month, int *day, int *hour, int *minute, int *second)
{
	return convertTimestampMinutes(year, month, day, hour, minute, second,
	                               getOsdLocalOffsetMinutes() - MENU_TITLE_PS2_RTC_BASE_OFFSET_MINUTES);
}

int menuTitleConvertTimestampFromLocalTime(int *year, int *month, int *day, int *hour, int *minute, int *second)
{
	return convertTimestampMinutes(year, month, day, hour, minute, second,
	                               MENU_TITLE_PS2_RTC_BASE_OFFSET_MINUTES - getOsdLocalOffsetMinutes());
}

void menuTitleGetClockFormat(int *use_12h, int *date_format)
{
	int read_use_12h;
	int read_date_format;
	int local_offset_minutes;

	if (title_clock.initialized) {
		if (use_12h != NULL)
			*use_12h = title_clock.use_12h;
		if (date_format != NULL)
			*date_format = title_clock.date_format;
		return;
	}

	readOsdClockFormats(&read_use_12h, &read_date_format, &local_offset_minutes);
	if (use_12h != NULL)
		*use_12h = read_use_12h;
	if (date_format != NULL)
		*date_format = read_date_format;
}

void menuTitleFormatClockTime(char *dst, size_t dst_size, int hour, int minute, int second, int use_12h)
{
	if (use_12h) {
		const char *suffix = (hour >= 12) ? "PM" : "AM";
		int hour12 = hour % 12;

		if (hour12 == 0)
			hour12 = 12;
		snprintf(dst, dst_size, "%02d:%02d:%02d %s", hour12, minute, second, suffix);
	} else {
		snprintf(dst, dst_size, "%02d:%02d:%02d", hour, minute, second);
	}
}

void menuTitleFormatClockDate(char *dst, size_t dst_size, int year, int month, int day, int date_format)
{
	switch (date_format) {
		case 1:
			snprintf(dst, dst_size, "%02d/%02d/%04d", month, day, year);
			break;
		case 2:
			snprintf(dst, dst_size, "%02d/%02d/%04d", day, month, year);
			break;
		default:
			snprintf(dst, dst_size, "%04d/%02d/%02d", year, month, day);
			break;
	}
}

static int refreshClockText(int care_time, int care_date)
{
	char old_time[sizeof(title_clock.time_text)];
	char old_date[sizeof(title_clock.date_text)];
	int time_changed;
	int date_changed;

	strncpy(old_time, title_clock.time_text, sizeof(old_time));
	old_time[sizeof(old_time) - 1] = '\0';
	strncpy(old_date, title_clock.date_text, sizeof(old_date));
	old_date[sizeof(old_date) - 1] = '\0';

	if (title_clock.valid) {
		menuTitleFormatClockTime(title_clock.time_text,
		                         sizeof(title_clock.time_text),
		                         title_clock.hour,
		                         title_clock.minute,
		                         title_clock.second,
		                         title_clock.use_12h);
		menuTitleFormatClockDate(title_clock.date_text,
		                         sizeof(title_clock.date_text),
		                         title_clock.year,
		                         title_clock.month,
		                         title_clock.day,
		                         title_clock.date_format);
	} else {
		snprintf(title_clock.time_text, sizeof(title_clock.time_text), "--:--:--");
		snprintf(title_clock.date_text, sizeof(title_clock.date_text), "----/--/--");
	}

	time_changed = strcmp(old_time, title_clock.time_text) != 0;
	date_changed = strcmp(old_date, title_clock.date_text) != 0;

	return (care_time && time_changed) || (care_date && date_changed);
}

static int seedClockFromPs2(u64 tick_ms, int care_time, int care_date)
{
	sceCdCLOCK clock_data;
	int local_offset_minutes;

	if (DashIoBusy()) return 0; /* Defer RTC/config RPC; cached time still ticks on EE. */
	memset(&clock_data, 0, sizeof(clock_data));
	if (sceCdReadClock(&clock_data) == 0 || clock_data.stat != 0) {
		title_clock.initialized = 1;
		title_clock.valid = 0;
		title_clock.last_tick_ms = tick_ms;
		return refreshClockText(care_time, care_date);
	}

	title_clock.year = MENU_TITLE_CLOCK_YEAR_BASE + bcdToInt(clock_data.year);
	title_clock.month = bcdToInt(clock_data.month & 0x7F);
	title_clock.day = bcdToInt(clock_data.day);
	title_clock.hour = bcdToInt(clock_data.hour);
	title_clock.minute = bcdToInt(clock_data.minute);
	title_clock.second = bcdToInt(clock_data.second);
	readOsdClockFormats(&title_clock.use_12h, &title_clock.date_format, &local_offset_minutes);
	normalizeClockDate(&title_clock);
	title_clock.local_offset_minutes = local_offset_minutes;
	osd_local_offset_minutes = local_offset_minutes;
	osd_local_offset_cached = 1;
	shiftClockMinutes(&title_clock, local_offset_minutes - MENU_TITLE_PS2_RTC_BASE_OFFSET_MINUTES);

	title_clock.initialized = 1;
	title_clock.valid = 1;
	title_clock.last_tick_ms = tick_ms;

	return refreshClockText(care_time, care_date);
}

static int updateClock(u64 tick_ms, int force, int care_time, int care_date)
{
	u64 elapsed_ms;
	u64 elapsed_seconds;

	if (force || !title_clock.initialized || tick_ms < title_clock.last_tick_ms)
		return seedClockFromPs2(tick_ms, care_time, care_date);

	elapsed_ms = tick_ms - title_clock.last_tick_ms;
	if (elapsed_ms < MENU_TITLE_CLOCK_POLL_MS)
		return 0;

	elapsed_seconds = elapsed_ms / 1000u;
	if (elapsed_seconds > 0) {
		if (!title_clock.valid)
			return seedClockFromPs2(tick_ms, care_time, care_date);
		advanceClockSeconds(&title_clock, elapsed_seconds);
		title_clock.last_tick_ms += elapsed_seconds * 1000u;
		return refreshClockText(care_time, care_date);
	}

	return 0;
}

static int queryTemperatureCelsius(char *temp_buf, size_t temp_buf_size)
{
	unsigned char in_buffer[1];
	unsigned char out_buffer[16];
	unsigned short temp;
	int whole;
	int tenths;
	int stat = 0;

	if (temp_buf == NULL || temp_buf_size == 0)
		return 0;

	temp_buf[0] = '\0';
	memset(out_buffer, 0, sizeof(out_buffer));

	in_buffer[0] = 0xEF;
	if (sceCdApplySCmd(0x03, in_buffer, sizeof(in_buffer), out_buffer) == 0)
		return 0;
	stat = out_buffer[0];

	if (stat != 0)
		return 0;

	temp = (unsigned short)(out_buffer[1] * 256 + out_buffer[2]);
	title_temp.raw = temp;
	whole = (temp - (temp % 128)) / 128;
	tenths = (int)(((temp % 128) * 10 + 64) / 128);
	if (tenths >= 10) {
		whole++;
		tenths -= 10;
	}

	snprintf(temp_buf, temp_buf_size, "%02d.%dC", whole, tenths);
	return 1;
}

static int updateTemp(u64 tick_ms, int force)
{
	char old_temp[sizeof(title_temp.text)];
	char new_temp[sizeof(title_temp.text)] = {0};

	if (DashIoBusy()) return 0; /* Never probe a client during a wait/reset frame. */

	if (!force && title_temp.checked && !title_temp.supported)
		return 0;
	if (!force && title_temp.checked && tick_ms >= title_temp.last_poll_ms &&
	    tick_ms - title_temp.last_poll_ms < MENU_TITLE_TEMP_POLL_MS)
		return 0;

	strncpy(old_temp, title_temp.text, sizeof(old_temp));
	old_temp[sizeof(old_temp) - 1] = '\0';

	title_temp.checked = 1;
	title_temp.last_poll_ms = tick_ms;
	/* RPC waits may redraw the dashboard. Keep the published sample intact
	 * until a successful read, including across transient sensor failures. */
	if (queryTemperatureCelsius(new_temp, sizeof(new_temp))) {
		memcpy(title_temp.text, new_temp, sizeof(title_temp.text));
		title_temp.supported = 1;
	}

	return strcmp(old_temp, title_temp.text) != 0;
}

int menuTitleUpdateAsync(int force)
{
	u64 tick_ms;
	int changed = 0;
	int uses_time;
	int uses_date;

	if (!menuTitleUsesDynamicTokens())
		return 0;

	tick_ms = Timer();
	uses_time = menuTitleUsesTime();
	uses_date = menuTitleUsesDate();
	if (uses_time || uses_date)
		changed |= updateClock(tick_ms, force, uses_time, uses_date);
	if (menuTitleUsesTemp())
		changed |= updateTemp(tick_ms, force);

	return changed;
}

static void appendChar(char *out, size_t out_size, size_t *out_pos, char value)
{
	if (*out_pos + 1 >= out_size)
		return;

	out[*out_pos] = value;
	(*out_pos)++;
	out[*out_pos] = '\0';
}

static void appendText(char *out, size_t out_size, size_t *out_pos, const char *text)
{
	if (text == NULL)
		return;

	while (*text != '\0') {
		appendChar(out, out_size, out_pos, *text);
		text++;
	}
}

void menuTitleFormatClock(char *out, size_t out_size)
{
	size_t out_pos = 0;

	if (out == NULL || out_size == 0)
		return;

	out[0] = '\0';
	if (!menuTitleUsesClock())
		return;

	menuTitleUpdateAsync(!title_clock.initialized);
	if (menuTitleUsesTime())
		appendText(out, out_size, &out_pos,
		           title_clock.time_text[0] != '\0' ? title_clock.time_text : "--:--:--");
	if (menuTitleUsesDate()) {
		if (out_pos > 0)
			appendChar(out, out_size, &out_pos, ' ');
		appendText(out, out_size, &out_pos,
		           title_clock.date_text[0] != '\0' ? title_clock.date_text : "----/--/--");
	}
}

/* Cached sensor sample only: dashboard rendering never initiates a probe. */
int menuTitleGetTemperatureRaw(int *raw)
{
	if (raw == NULL || !title_temp.checked || title_temp.text[0] == '\0')
		return 0;
	*raw = title_temp.raw;
	return 1;
}

void menuTitleFormatTemperature(char *out, size_t out_size)
{
	size_t out_pos = 0;

	if (out == NULL || out_size == 0)
		return;

	out[0] = '\0';
	if (!menuTitleUsesTemp())
		return;

	menuTitleUpdateAsync(!title_temp.checked);
	appendText(out, out_size, &out_pos, title_temp.text);
}

void menuTitleFormat(char *out, size_t out_size)
{
	const char *src;
	size_t out_pos = 0;

	if (out == NULL || out_size == 0)
		return;

	out[0] = '\0';

	if (menuTitleUsesDynamicTokens())
		menuTitleUpdateAsync(menuTitleUsesClock() && !title_clock.initialized);

	src = MENU_TITLE_FORMAT;
	while (*src != '\0') {
		if (!strncmp(src, "$TIME", 5)) {
			appendText(out, out_size, &out_pos,
			           title_clock.time_text[0] != '\0' ? title_clock.time_text : "--:--:--");
			src += 5;
		} else if (!strncmp(src, "$DATE", 5)) {
			appendText(out, out_size, &out_pos,
			           title_clock.date_text[0] != '\0' ? title_clock.date_text : "----/--/--");
			src += 5;
		} else if (!strncmp(src, "$TEMP", 5)) {
			appendText(out, out_size, &out_pos, title_temp.text);
			src += 5;
		} else {
			appendChar(out, out_size, &out_pos, *src);
			src++;
		}
	}

	while (out_pos > 0 && out[out_pos - 1] == ' ') {
		out_pos--;
		out[out_pos] = '\0';
	}
}
//---------------------------------------------------------------------------
// menuTitleGetClockText gives the dashboard the current time and date
// strings separately (same formatting rules as the classic title bar).
//---------------------------------------------------------------------------
/* Raw local date/time fields for the dashboard clock and the clock-ring
 * background. Returns 0 when the RTC has not produced a valid time. */
int menuTitleGetClockFields(int *year, int *month, int *day, int *hour, int *minute, int *second,
                            int *use_12h, int *date_format)
{
	menuTitleUpdateAsync(!title_clock.initialized);
	if (year)
		*year = title_clock.year;
	if (month)
		*month = title_clock.month;
	if (day)
		*day = title_clock.day;
	if (hour)
		*hour = title_clock.hour;
	if (minute)
		*minute = title_clock.minute;
	if (second)
		*second = title_clock.second;
	if (use_12h)
		*use_12h = title_clock.use_12h;
	if (date_format)
		*date_format = title_clock.date_format;
	return title_clock.valid;
}

void menuTitleGetClockText(char *time_out, int time_size, char *date_out, int date_size)
{
	menuTitleUpdateAsync(!title_clock.initialized);
	if (time_out != NULL && time_size > 0)
		snprintf(time_out, time_size, "%s", title_clock.time_text[0] ? title_clock.time_text : "--:--");
	if (date_out != NULL && date_size > 0)
		snprintf(date_out, date_size, "%s", title_clock.date_text[0] ? title_clock.date_text : "");
}
