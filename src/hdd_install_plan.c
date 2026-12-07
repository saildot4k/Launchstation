#include "hdd_install.h"
#include "install_tar.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const paths[HDD_INSTALL_ASSETS] = {
    "scripts/assets/osdmenu/OSDMBR.XLF", "scripts/assets/osdmenu/hosdmenu.elf",
    "games/APPS/APP_WLE-R3Z.psu", "games/APPS/SYS_R3CONFIGURATOR.psu",
    NULL, "scripts/assets/osdmenu/version.txt", NULL, NULL, "icons/art/APP_WLER3Z.png", "icons/art/SYS_R3CONFIG.png",
    NULL, "scripts/assets/kernel/ps2-linux-ntsc", "scripts/assets/kernel/ps2-linux-vga",
    NULL, "scripts/assets/kernel/vmlinux_jpn", NULL
};
static const char *const names[HDD_INSTALL_ASSETS] = {
    "OSDMBR.XLF", "hosdmenu.elf", "APP_WLE-R3Z.psu", "SYS_R3CONFIGURATOR.psu", "extras.zip", "version.txt", "system.tar.gz", "language.tar.gz", "APP_WLER3Z.png", "SYS_R3CONFIG.png",
    "PS2Linux.tar.gz", "ps2-linux-ntsc", "ps2-linux-vga", "channels.tar.gz", "vmlinux_jpn", "dep.zip"
};
const char *const hddInstallOsdFiles[7] = {
    "OSDSYS_A.XLF", "FNTOSD", "ICOIMAGE", "JISUCS", "SKBIMAGE", "SNDIMAGE", "TEXIMAGE"
};
const char *hddInstallAssetPath(unsigned asset) { return asset < HDD_INSTALL_ASSETS ? paths[asset] : NULL; }
const char *hddInstallAssetName(unsigned asset) { return asset < HDD_INSTALL_ASSETS ? names[asset] : NULL; }
int hddInstallNeedsAsset(unsigned flags, unsigned asset)
{
    if (asset >= HDD_INSTALL_ASSETS || asset == HI_HOSD_VERSION) return 0;
    if (asset == HI_CHANNELS || asset == HI_KERNEL_JPN || asset == HI_EMBER_DEPS) return 0;
    if (asset >= HI_PS2LINUX) return !!(flags & HDD_INSTALL_PS2LINUX);
    if (asset == HI_EXTRAS && (flags & HDD_INSTALL_PSBBN)) return 0;
    if (asset == HI_WLE_ART || asset == HI_R3_ART) return (flags & HDD_INSTALL_JAIL_SOFTWARE) && (flags & HDD_INSTALL_APPS);
    if (asset == HI_SYSTEM) return !!(flags & HDD_INSTALL_PAYLOAD);
    if (asset == HI_LANGUAGE) return !!(flags & HDD_INSTALL_PSBBN);
    return (asset == HI_WLE || asset == HI_R3CONFIG) ? !!(flags & HDD_INSTALL_APPS) : !!(flags & HDD_INSTALL_HOSD);
}
int hddInstallSelectedAsset(const HddInstall *in, unsigned asset)
{
    if (asset == HI_HOSD_VERSION) return (in->flags & HDD_INSTALL_HOSD) && in->sizes[asset];
    if (asset == HI_CHANNELS || asset == HI_KERNEL_JPN)
        return (in->flags & HDD_INSTALL_PSBBN) && !strcmp(in->language.code, "jpn");
    if (asset == HI_EXTRAS && (in->flags & HDD_INSTALL_PSBBN) && in->game_launcher >= HDD_GAME_RIPTOPL) return 1;
    if (asset == HI_EMBER_DEPS) return (in->flags & HDD_INSTALL_JAIL_HOSD) && in->game_launcher >= HDD_GAME_RIPTOPL;
    return hddInstallNeedsAsset(in->flags, asset);
}

/* Only the upstream language-selection case is interpreted. Its literal
 * three-letter codes and English UI labels form a bounded, dynamic menu. */
int hddInstallLanguages(const char *script, const char *english, HddInstallLanguage *out, unsigned capacity)
{
    const char *start = strstr(script, "case \"$LANG_FILE\" in"), *end, *p;
    unsigned count = 0;
    if (!start || !(end = strstr(start, "esac"))) return -EINVAL;
    p = strchr(start, '\n');
    while (p && ++p < end) {
        const char *line = p, *next = strchr(p, '\n'), *stop, *code, *display, *label;
        char key[64]; unsigned n;
        if (!next || next > end) next = end;
        while (line < next && isspace((unsigned char)*line)) line++;
        if (next - line < 4 || line[3] != ')' || line[0] < 'a' || line[0] > 'z' ||
            line[1] < 'a' || line[1] > 'z' || line[2] < 'a' || line[2] > 'z') { p = next; continue; }
        stop = strstr(next, ";;");
        if (!stop || stop > end) return -EINVAL;
        code = strstr(next, "lang=\""); display = strstr(next, "LANG_DISPLAY=\"${UI_TEXT[");
        if (!code || code > stop || strncmp(code + 6, line, 3) || code[9] != '"' || !display || display > stop) return -EINVAL;
        display += strlen("LANG_DISPLAY=\"${UI_TEXT[");
        label = strchr(display, ']');
        if (!label || label > stop || label == display || label - display > 55) return -EINVAL;
        snprintf(key, sizeof(key), "%.*s=", (int)(label - display), display);
        label = english;
        while (*label && strncmp(label, key, strlen(key))) { label = strchr(label, '\n'); if (!label) break; label++; }
        if (!label || !*label || count >= capacity) return -EINVAL;
        label += strlen(key); n = strcspn(label, "\r\n");
        if (!n || n >= sizeof(out[count].name)) return -EINVAL;
        for (unsigned i = 0; i < n; i++) if ((unsigned char)label[i] < 32) return -EINVAL;
        for (unsigned i = 0; i < count; i++) if (!strncmp(out[i].code, line, 3)) return -EINVAL;
        memcpy(out[count].code, line, 3); out[count].code[3] = 0;
        memcpy(out[count].name, label, n); out[count++].name[n] = 0;
        p = stop + 1;
        p = strchr(p, '\n');
    }
    return count ? (int)count : -EINVAL;
}
int hddInstallArchiveItem(const char *script, char item[96])
{
    const char *p = strstr(script, "\nURL=\"https://archive.org/download/"), *end;
    size_t n;
    if (!p) return 0;
    p += strlen("\nURL=\"https://archive.org/download/"); end = strchr(p, '"');
    if (!end || !(n = end - p) || n >= 96) return 0;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)p[i]) && p[i] != '-' && p[i] != '_' && p[i] != '.') return 0;
    memcpy(item, p, n); item[n] = 0; return 1;
}

/* The optional Linux rootfs is named by Extras.sh's download command. */
int hddInstallLinuxArchiveItem(const char *script, char item[96])
{
    static const char function[] = "download_linux() {";
    static const char command[] = "if axel ";
    static const char prefix[] = "https://archive.org/download/";
    static const char asset[] = "/PS2Linux.tar.gz";
    const char *line = script, *end;
    size_t length = 0;
    char found[96];

    if (!line) return 0;
    if (strncmp(line, function, sizeof(function) - 1)) {
        line = strstr(line, "\ndownload_linux() {");
        if (!line) return 0;
        line++;
    }
    line = strchr(line, '\n');
    if (!line || !(end = strstr(line, "\n}"))) return 0;
    while (++line < end) {
        const char *next = strchr(line, '\n');
        while (*line == ' ' || *line == '\t') line++;
        if (!strncmp(line, command, sizeof(command) - 1)) {
            const char *p = strstr(line, prefix), *slash;
            if (!p || p <= line || p >= next || !strchr(" \t\"'", p[-1])) return 0;
            p += sizeof(prefix) - 1;
            slash = strchr(p, '/');
            if (!slash || slash >= next || strncmp(slash, asset, sizeof(asset) - 1) ||
                !strchr(" \t\r\n\"'", slash[sizeof(asset) - 1])) return 0;
            size_t n = slash - p;
            if (!n || n >= sizeof(found) || p[0] == '.') return 0;
            for (size_t i = 0; i < n; i++)
                if (!isalnum((unsigned char)p[i]) && p[i] != '-' && p[i] != '_' && p[i] != '.') return 0;
            if (length && (n != length || memcmp(found, p, n))) return 0;
            memcpy(found, p, n);
            length = n;
        }
        line = next;
    }
    if (!length) return 0;
    memcpy(item, found, length);
    item[length] = 0;
    return 1;
}

unsigned hddInstallPartitionMb(const HddInstall *in, unsigned index)
{
    static const unsigned fixed[] = {512, 128, 512, 512, 128, 256, 2048};
    if (index >= HDD_INSTALL_LINUX_PARTITIONS) return 0;
    if (in->flags & HDD_INSTALL_EXISTING)
        return hddInstallUsesLinuxPartition(in->flags, index) ? in->linux[index].sectors / 2048 : 0;
    if (index < 7) return fixed[index];
    if (index == 7) return in->music_mb ? in->music_mb : 1024;
    if (!(in->flags & HDD_INSTALL_PS2LINUX)) return 0;
    return index == 8 ? 2048 : index == 9 ? (in->linux_home_mb ? in->linux_home_mb : 1024) : 0;
}

int hddInstallRequiredMb(const HddInstall *in, unsigned base)
{
    struct { unsigned start, size; } free_blocks[128];
    unsigned sizes[15], count = 0, free_count = 0, end = base;
    if (!in || !base || base > 131072 || base % 128 || in->reserved_mb % 128) return -EINVAL;
    if ((in->flags & HDD_INSTALL_PS2LINUX) && (!in->jail || !(in->flags & HDD_INSTALL_JAIL_SOFTWARE))) return -EINVAL;
    if (in->flags & HDD_INSTALL_JAIL_SOFTWARE) {
        if (!in->jail || ((in->flags & HDD_INSTALL_PS2LINUX) && in->linux_home_mb > HDD_INSTALL_HOME_MAX_MB)) return -EINVAL;
        for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
            unsigned size = hddInstallPartitionMb(in, i);
            if (size) sizes[count++] = size;
        }
        sizes[count++] = in->contents_mb ? in->contents_mb : 1024;
    }
    unsigned standard_count = count;
    if (in->flags & HDD_INSTALL_APPS) { sizes[count++] = HDD_INSTALL_APP_MB; sizes[count++] = HDD_INSTALL_APP_MB; }
    if (in->flags & HDD_INSTALL_JAIL_SOFTWARE) {
        sizes[count++] = HDD_INSTALL_APP_MB; /* Game frontend. */
        if (in->game_launcher >= HDD_GAME_RIPTOPL)
            sizes[count++] = HDD_INSTALL_APP_MB; /* Allow for the Navigator's HOSDMenu shortcut. */
    }
    for (unsigned i = 0; i < count; i++) {
        unsigned size = sizes[i], best = free_count, start;
        if (size < (i < standard_count ? 128u : HDD_INSTALL_APP_MB) || size > 32768 || (size & (size - 1))) return -EINVAL;
        for (unsigned j = 0; j < free_count; j++)
            if (free_blocks[j].size >= size && (best == free_count || free_blocks[j].size < free_blocks[best].size ||
                (free_blocks[j].size == free_blocks[best].size && free_blocks[j].start < free_blocks[best].start))) best = j;
        if (best < free_count) {
            unsigned available = free_blocks[best].size;
            start = free_blocks[best].start;
            free_blocks[best] = free_blocks[--free_count];
            while (available > size) {
                available /= 2;
                free_blocks[free_count].start = start + available;
                free_blocks[free_count++].size = available;
            }
        } else {
            start = (end + size - 1) & ~(size - 1);
            while (end < start) {
                unsigned gap = HDD_INSTALL_APP_MB;
                while (!(end % (gap * 2)) && gap * 2 <= start - end) gap *= 2;
                free_blocks[free_count].start = end;
                free_blocks[free_count++].size = gap;
                end += gap;
            }
            end = start + size;
        }
    }
    /* The outer APA-Jail reservation remains aligned to 128 MiB. */
    if (in->jail) end = (end + 127u) & ~127u;
    if (end > 131072 || in->reserved_mb > 131072 - end) return -ENOSPC;
    return end - base + in->reserved_mb;
}
int hddInstallHex(const char *text, unsigned length)
{
    unsigned i;
    if (!text || strlen(text) != length) return 0;
    for (i = 0; i < length; i++) if (!isxdigit((unsigned char)text[i])) return 0;
    return 1;
}

/* These parsers accept complete JSON values only. In particular, an asset's
 * hash/size cannot be taken from an adjacent object or from a nested field. */
static const char *space(const char *p) { while (*p && isspace((unsigned char)*p)) p++; return p; }
static const char *string(const char *p, char *out, size_t capacity)
{
    size_t n = 0;
    if (*p++ != '"') return NULL;
    while (*p && *p != '"') {
        unsigned char ch = (unsigned char)*p++;
        if (ch < 32) return NULL;
        if (ch == '\\') {
            ch = (unsigned char)*p++;
            if (!ch) return NULL;
            if (ch == 'u') {
                unsigned i;
                for (i = 0; i < 4; i++) if (!*p || !isxdigit((unsigned char)*p++)) return NULL;
                ch = '?';
            } else if (ch != '"' && ch != '\\' && ch != '/' && !strchr("bfnrt", ch)) return NULL;
        }
        if (out) {
            if (n + 1 >= capacity) return NULL;
            out[n] = (char)ch;
        }
        n++;
    }
    if (*p != '"') return NULL;
    if (out) out[n] = 0;
    return p + 1;
}
static const char *skip(const char *p, unsigned depth)
{
    const char *q;
    char close;
    if (depth > 16) return NULL;
    p = space(p);
    if (*p == '"') return string(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        int object = *p == '{';
        close = object ? '}' : ']'; p = space(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (object) {
                p = string(p, NULL, 0);
                if (!p || *(p = space(p)) != ':') return NULL;
                p++;
            }
            p = skip(p, depth + 1);
            if (!p) return NULL;
            p = space(p);
            if (*p == close) return p + 1;
            if (*p != ',') return NULL;
            p = space(p + 1);
        }
    }
    for (q = p; *q && !strchr(",}] \t\r\n", *q); q++);
    if (q == p) return NULL;
    if ((q - p == 4 && (!memcmp(p, "null", 4) || !memcmp(p, "true", 4))) ||
        (q - p == 5 && !memcmp(p, "false", 5))) return q;
    /* Only JSON's number grammar may appear as an unquoted value. */
    if (*p == '-') p++;
    if (*p == '0') p++;
    else {
        if (*p < '1' || *p > '9') return NULL;
        while (isdigit((unsigned char)*p)) p++;
    }
    if (*p == '.') { p++; if (!isdigit((unsigned char)*p)) return NULL; while (isdigit((unsigned char)*p)) p++; }
    if (*p == 'e' || *p == 'E') {
        p++; if (*p == '+' || *p == '-') p++;
        if (!isdigit((unsigned char)*p)) return NULL;
        while (isdigit((unsigned char)*p)) p++;
    }
    return p == q ? q : NULL;
}

static const char *field(const char *p, const char *wanted)
{
    char key[128];
    const char *value = NULL;
    if (!p || *(p = space(p)) != '{') return NULL;
    p = space(p + 1);
    if (*p == '}') return NULL;
    for (;;) {
        p = string(p, key, sizeof(key));
        if (!p || *(p = space(p)) != ':') return NULL;
        p = space(p + 1);
        if (!strcmp(key, wanted)) { if (value) return NULL; value = p; }
        p = skip(p, 0);
        if (!p) return NULL;
        p = space(p);
        if (*p == '}') return value;
        if (*p != ',') return NULL;
        p = space(p + 1);
    }
}
int hddInstallCommit(const char *json, char commit[41])
{
    const char *end, *object, *hash;
    char type[16];
    if (!json || !(end = skip(json, 0)) || *space(end)) return 0;
    object = field(json, "object");
    hash = field(object, "sha");
    end = field(object, "type");
    return hash && end && string(end, type, sizeof(type)) && !strcmp(type, "commit") &&
        string(hash, commit, 41) && hddInstallHex(commit, 40);
}
int hddInstallAssetMetadata(const char *json, const char *name, uint32_t *size)
{
    const char *p, *end;
    char found[128], type[16];
    int matches = 0;
    if (!json || !name || !size || !(end = skip(json, 0)) || *space(end)) return 0;
    p = space(json);
    if (*p++ != '[') return 0;
    p = space(p);
    while (*p != ']') {
        const char *n = field(p, "name"), *v, *t;
        if (!n || !string(n, found, sizeof(found))) return 0;
        if (!strcmp(found, name)) {
            unsigned long count;
            char *stop;
            v = field(p, "size"); t = field(p, "type");
            if (++matches > 1 || !v || !t || !string(t, type, sizeof(type)) || strcmp(type, "file") ||
                !isdigit((unsigned char)*v)) return 0;
            count = strtoul(v, &stop, 10);
            if (!count || count > 16u * 1024 * 1024 || (*stop != ',' && *stop != '}' && !isspace((unsigned char)*stop))) return 0;
            *size = (uint32_t)count;
        }
        p = skip(p, 0);
        if (!p) return 0;
        p = space(p);
        if (*p == ']') break;
        if (*p != ',') return 0;
        p = space(p + 1);
    }
    return matches == 1;
}

int hddInstallDirectory(const char *json, int (*entry)(void *, const char *, uint32_t, int), void *context)
{
    const char *p, *end;
    unsigned count = 0;
    if (!json || !entry || !(end = skip(json, 0)) || *space(end)) return -EINVAL;
    p = space(json);
    if (*p++ != '[') return -EINVAL;
    p = space(p);
    while (*p != ']') {
        char name[128], type[16];
        const char *n = field(p, "name"), *t = field(p, "type"), *v = field(p, "size");
        char *stop;
        unsigned long bytes;
        int directory, ret;
        if (++count > 1000 || !n || !t || !v || !string(n, name, sizeof(name)) ||
            !string(t, type, sizeof(type)) ||
            !*name || !strcmp(name, ".") || !strcmp(name, "..") || !isdigit((unsigned char)*v)) return -EINVAL;
        for (const char *c = name; *c; c++) if ((unsigned char)*c < 32 || strchr("/\\:", *c)) return -EINVAL;
        directory = !strcmp(type, "dir");
        if (!directory && strcmp(type, "file")) return -EINVAL;
        bytes = strtoul(v, &stop, 10);
        if (bytes > 16u * 1024 * 1024 || (*stop != ',' && *stop != '}' && !isspace((unsigned char)*stop))) return -EINVAL;
        ret = entry(context, name, (uint32_t)bytes, directory);
        if (ret < 0) return ret;
        p = skip(p, 0);
        if (!p) return -EINVAL;
        p = space(p);
        if (*p == ']') break;
        if (*p != ',') return -EINVAL;
        p = space(p + 1);
    }
    return 0;
}

const char *hddInstallGameName(unsigned launcher)
{ return launcher == HDD_GAME_RIPTOPL_NEUTRINO ? "RiptOPL (Neutrino)" : launcher >= HDD_GAME_RIPTOPL ? HDD_INSTALL_RIPTOPL_TITLE : launcher == HDD_GAME_NEUTRINO ? "Neutrino (NHDDL)" : "Open PS2 Loader"; }
const char *hddInstallGameElf(unsigned launcher)
{ return launcher >= HDD_GAME_RIPTOPL ? "RIPTOPL-RA-UNPAKT.ELF" : launcher == HDD_GAME_NEUTRINO ? "nhddl.elf" : "OPNPS2LD.ELF"; }

int hddInstallHosdShortcut(const HddInstall *in)
{
    unsigned assets = 0;
    if (!(in->flags & HDD_INSTALL_JAIL_SOFTWARE) || in->game_launcher < HDD_GAME_RIPTOPL || !in->launcher_files) return 0;
    for (unsigned i = 0; i < in->launcher_count; i++) {
        const HddInstallFile *file = &in->launcher_files[i];
        if (!file->size) continue;
        if (!strcmp(file->path, HDD_INSTALL_HOSD_ICON)) assets |= 1;
        if (!strcmp(file->path, HDD_INSTALL_HOSD_ART)) assets |= 2;
    }
    return assets == 3;
}

int hddInstallCircleConfirms(const HddInstall *in)
{ return !strcmp(in->language.code, "jpn"); }

int hddInstallAppConfig(const HddInstall *in, unsigned app, char *out, size_t capacity)
{
    /* Defaults used by PSBBN DP's Game-Installer.sh for the included apps. */
    static const struct {
        const char *code, *opl, *r3config, *wle;
    } languages[] = {
        {"eng", "English (internal)", "en", "english"},
        {"jpn", "japanese", "en", "english"},
        {"fre", "French", "fr", "french"},
        {"spa", "Spanish", "es", "spanish"},
        {"ger", "German", "de", "german"},
        {"ita", "Italian", "en", "italian"},
        {"por", "Portuguese_BR", "pt", "brazilian"},
        {"hun", "Hungarian", "en", "hungarian"},
        {"rus", "Russian", "en", "english"}
    };
    if (!in || !out || !capacity || app > HDD_CONFIG_GAME_LAUNCHER) return -EINVAL;
    unsigned language = 0;
    for (unsigned i = 1; i < sizeof(languages) / sizeof(languages[0]); i++)
        if (!strcmp(in->language.code, languages[i].code)) { language = i; break; }
    int circle = hddInstallCircleConfirms(in), size;
    if (app == HDD_CONFIG_WLE) {
        size = snprintf(out, capacity, "language = %s\nGUI_Swap_Keys = %d\n", languages[language].wle, !circle);
    } else if (app == HDD_CONFIG_R3CONFIG) {
        size = snprintf(out, capacity,
            "default_language = %s\nshow_freemcboot = 0\nshow_freehddboot = 0\nshow_osdmenu = 0\n"
            "show_osdmenu_mbr = 1\nshow_hosdmenu = 1\nshow_ps2bbl = 0\nshow_psxbbl = 0\nswap_buttons = %d\n",
            languages[language].r3config, circle);
    } else if (in->game_launcher >= HDD_GAME_RIPTOPL) {
        size = snprintf(out, capacity,
            "enable_notifications=1\nenable_coverart=1\nenable_discart=0\nenable_logoart=1\nenable_bgart=1\n"
            "ps2logo=0\napply_gameid=1\nenable_rumble=0\ncfg_titles_in_lists=1\nigr_menu=1\nigr_alt_combo=0\n"
            "language_text=%s\nswap_select_btn=%d\ndefault_device=0\nusb_mode=2\napp_mode=2\nenable_bdm_hdd=1\ndefault_core=%u\n",
            languages[language].opl, !circle, in->game_launcher == HDD_GAME_RIPTOPL_NEUTRINO);
    } else {
        size = snprintf(out, capacity,
            "enable_coverart=1\ndefault_device=0\nusb_mode=2\napp_mode=2\nenable_bdm_hdd=1\nlanguage_text=%s\nswap_select_btn=%d\n",
            languages[language].opl, !circle);
    }
    return size < 0 || (size_t)size >= capacity ? -ENOSPC : size;
}

int hddInstallGameShortcut(const HddInstall *in, char *text, size_t capacity)
{
    if (!in || !(in->flags & HDD_INSTALL_PSBBN) || in->game_launcher > HDD_GAME_RIPTOPL_NEUTRINO || !text || !capacity) return -EINVAL;
    int n = snprintf(text, capacity,
        "%s file%%3A%%2Fopt0%%2Fbn%%2Fscript%%2Fgame%%2Fboot_game3.xml uri%%3Dpfs%%3A%%2FPP.LAUNCHER\n"
        "wLaunchELF-R3Z file%%3A%%2Fopt0%%2Fbn%%2Fscript%%2Fgame%%2Fboot_game3.xml uri%%3Dpfs%%3A%%2FPP.APP_WLE-R3Z\n"
        "R3CONFIGURATOR file%%3A%%2Fopt0%%2Fbn%%2Fscript%%2Fgame%%2Fboot_game3.xml uri%%3Dpfs%%3A%%2FPP.SYS_R3CONFIGURATOR\n%s",
        in->game_launcher >= HDD_GAME_RIPTOPL ? "Open%20PS2%20Loader%3A%20RiptOPL" :
        in->game_launcher == HDD_GAME_NEUTRINO ? "NHDDL" : "Open%20PS2%20Loader",
        hddInstallHosdShortcut(in) ?
        "HOSDMenu file%3A%2Fopt0%2Fbn%2Fscript%2Fgame%2Fboot_game3.xml uri%3Dpfs%3A%2F" HDD_INSTALL_HOSD_PARTITION "\n" : "");
    return n < 0 || (size_t)n >= capacity ? -ENOSPC : n;
}

static int osdMenuItem(char *out, size_t capacity, unsigned number, const char *name,
                       const char *directory, const char *elf, const char *args)
{
    int size = snprintf(out, capacity,
                        "name_OSDSYS_ITEM_%u = %s\npath1_OSDSYS_ITEM_%u = %s%s\narg_OSDSYS_ITEM_%u = %s\n",
                        number, name, number, directory, elf, number, args);
    return size < 0 || (size_t)size >= capacity ? -ENOSPC : size;
}

int hddInstallConfig(const HddInstall *in, int mbr, char *out, size_t capacity)
{
    if (!in || !out || !capacity || !(in->flags & HDD_INSTALL_HOSD) ||
        !hddInstallSoftwareValid(in) ||
        in->game_launcher > HDD_GAME_RIPTOPL_NEUTRINO) return -EINVAL;
    const char *apps = in->jail ? "ata:/APPS/" : "hdd0:__common:pfs:/APPS/";
    const int psbbn = !!(in->flags & HDD_INSTALL_PSBBN), riptopl = in->game_launcher >= HDD_GAME_RIPTOPL;
    const int game_apps = !!(in->flags & HDD_INSTALL_JAIL_SOFTWARE);
    int used, n;
    if (mbr) {
        used = snprintf(out, capacity,
            "# Installed by Launchstation from PSBBN DP %.7s\n"
            "boot_auto = %s\n%sboot_cross = %s\n"
            "cdrom_skip_ps2logo = 0\ncdrom_disable_gameid = 0\ncdrom_use_dkwdrv = 0\n"
            "ps1drv_enable_fast = 0\nps1drv_enable_smooth = 0\nps1drv_use_ps1vn = 1\n"
            "app_gameid = 1\nprefer_bbn = %u\nboot_triangle = \n", in->commit,
            psbbn ? "$PSBBN" : "$HOSDSYS", psbbn ? "boot_auto_arg1 = -dev9=NICHDD\n" : "",
            psbbn ? "$HOSDSYS" : "", (unsigned)psbbn);
        if (used < 0 || (size_t)used >= capacity) return -ENOSPC;
        if (game_apps) {
            const char *osd = "eng";
            if (!strcmp(in->language.code, "jpn")) osd = "jap";
            else if (strlen(in->language.code) == 3 && strstr(" ger ita por spa fre dut rus kor tch sch", in->language.code))
                osd = in->language.code;
            n = snprintf(out + used, capacity - used, "osd_language = %s\nboot_square = %s%s\n%s",
                osd, riptopl ? "hdd0:__system:pfs:launcher/" : "hdd0:__system:pfs:/launcher/",
                hddInstallGameElf(in->game_launcher), in->game_launcher == HDD_GAME_NEUTRINO ? "boot_square_arg1 = -mode=ata\n" : "");
        } else n = snprintf(out + used, capacity - used, "boot_square = \n");
        if (n < 0 || (size_t)n >= capacity - used) return -ENOSPC;
        used += n;
        if (in->flags & HDD_INSTALL_PS2LINUX)
            n = snprintf(out + used, capacity - used,
                         "boot_circle = %s\nboot_circle_arg1 = --kernel\nboot_circle_arg2 = pfs0:/p2lboot/ps2-linux-ntsc\nboot_circle_arg3 = -noflags\n",
                         psbbn ? "$PSBBN" : "hdd0:__system:pfs:" HDD_INSTALL_LINUX_LOADER);
        else n = snprintf(out + used, capacity - used, "boot_circle = \n");
        if (n < 0 || (size_t)n >= capacity - used) return -ENOSPC;
        used += n;
        if (in->flags & HDD_INSTALL_APPS) {
            n = snprintf(out + used, capacity - used,
                         "boot_start = %sAPP_WLE-R3Z/WLE-R3Z.ELF\nboot_select = %sSYS_R3CONFIGURATOR/r3configurator.elf\n", apps, apps);
            if (n < 0 || (size_t)n >= capacity - used) return -ENOSPC;
            used += n;
        }
        return used;
    }

    used = snprintf(out, capacity,
        "# Installed by Launchstation from PSBBN DP %.7s\n"
        "boot_auto = $HOSDSYS\nOSDSYS_video_mode = AUTO\n"
        "OSDSYS_selected_color = 0x10,0x80,0xE0,0x80\nOSDSYS_unselected_color = 0x33,0x33,0x33,0x80\n"
        "OSDSYS_scroll_menu = 1\nOSDSYS_menu_x = 320\nOSDSYS_menu_y = 110\n"
        "OSDSYS_enter_x = 30\nOSDSYS_enter_y = -1\nOSDSYS_version_x = -1\nOSDSYS_version_y = -1\n"
        "OSDSYS_cursor_max_velocity = 1500\nOSDSYS_cursor_acceleration = 150\n"
        "OSDSYS_left_cursor =\nOSDSYS_right_cursor =\nOSDSYS_menu_top_delimiter =\n"
        "OSDSYS_menu_bottom_delimiter =\nOSDSYS_num_displayed_items = 5\nOSDSYS_Skip_Disc = 0\n"
        "cdrom_skip_ps2logo = 0\ncdrom_disable_gameid = 0\ncdrom_use_dkwdrv = 0\n"
        "ps1drv_enable_fast = 0\nps1drv_enable_smooth = 0\nps1drv_use_ps1vn = 1\napp_gameid = 1\n", in->commit);
    if (used < 0 || (size_t)used >= capacity) return -ENOSPC;
    unsigned item = 1;
    if (game_apps) {
        for (unsigned i = 0; i < (riptopl ? 1u : 2u); i++) {
            unsigned launcher = i ? !in->game_launcher : in->game_launcher;
            n = osdMenuItem(out + used, capacity - used, item++, riptopl ? HDD_INSTALL_RIPTOPL_TITLE : hddInstallGameName(launcher),
                            riptopl ? "hdd0:__system/launcher/" : "hdd0:__system:pfs:/launcher/", hddInstallGameElf(launcher),
                            riptopl ? "-titleid=APP_RIPTOPL" : launcher == HDD_GAME_NEUTRINO ? "-mode=ata" : "-titleid=OPNPS2LD");
            if (n < 0) return n;
            used += n;
        }
    }
    if (psbbn) {
        n = osdMenuItem(out + used, capacity - used, item++, "BB Navigator", "hdd0:__system/p2lboot/", "osdboot.elf", "-titleid=SCPN-601.60");
        if (n < 0) return n;
        used += n;
    }
    if (in->flags & HDD_INSTALL_APPS) {
        n = osdMenuItem(out + used, capacity - used, item++, "R3CONFIGURATOR", apps, "SYS_R3CONFIGURATOR/r3configurator.elf", "-titleid=SYS_R3CONFIG");
        if (n < 0) return n;
        used += n;
        n = osdMenuItem(out + used, capacity - used, item, "wLaunchELF_R3Z", apps, "APP_WLE-R3Z/WLE-R3Z.ELF", "-titleid=APP_WLER3Z");
        if (n < 0) return n;
        used += n;
    }
    return used;
}

/* Archive.org metadata has a files array; choose the newest complete semantic
 * version, ignoring torrents/metadata and rejecting ambiguous duplicate names. */
int hddInstallArchiveMetadata(const char *json, const char *prefix,
                              char name[128], uint32_t *size)
{
    const char *p, *end;
    unsigned best[3] = {0}, matches = 0;
    if (!json || !prefix || !name || !size || !(end = skip(json, 0)) || *space(end)) return 0;
    p = field(json, "files");
    if (!p || *p++ != '[') return 0;
    p = space(p);
    while (*p != ']') {
        char candidate[256];
        const char *n = field(p, "name");
        if (!n || !string(n, candidate, sizeof(candidate))) return 0;
        if (!strncmp(candidate, prefix, strlen(prefix))) {
            unsigned ver[3], k;
            const char *q = candidate + strlen(prefix);
            for (k = 0; k < 3; k++) {
                char *stop; unsigned long v;
                if (!isdigit((unsigned char)*q)) break;
                v = strtoul(q, &stop, 10); if (v > 65535) break;
                ver[k] = v; q = stop;
                if (k < 2 && *q++ != '.') break;
            }
            if (k == 3 && !strcmp(q, ".tar.gz")) {
                int newer = !matches, equal = 1;
                for (k = 0; k < 3; k++) if (ver[k] != best[k]) { newer = ver[k] > best[k]; equal = 0; break; }
                if (matches && equal) return 0;
                if (newer) {
                    const char *v = field(p, "size");
                    char count[24], *stop; unsigned long bytes;
                    if (!v || !string(v, count, sizeof(count)) || !isdigit((unsigned char)count[0])) return 0;
                    bytes = strtoul(count, &stop, 10);
                    unsigned maximum = !strcmp(prefix, "channels-jpn-v") ? INSTALL_TAR_MAX_COMPRESSED : 256u * 1024 * 1024;
                    if (*stop || !bytes || bytes > maximum || strlen(candidate) >= 128) return 0;
                    memcpy(best, ver, sizeof(best)); strcpy(name, candidate); *size = bytes; matches++;
                }
            }
        }
        p = skip(p, 0); if (!p) return 0;
        p = space(p); if (*p == ']') break;
        if (*p != ',') return 0;
        p = space(p + 1);
    }
    return matches != 0;
}

/* Named dependencies use the same bounded Archive.org file metadata reader. */
static int namedArchiveMetadata(const char *json, const char *wanted, uint32_t maximum, uint32_t *size)
{
    const char *p, *end;
    unsigned matches = 0;
    if (!json || !size || !(end = skip(json, 0)) || *space(end)) return 0;
    p = field(json, "files");
    if (!p || *p++ != '[') return 0;
    p = space(p);
    while (*p != ']') {
        char name[256];
        const char *n = field(p, "name");
        if (!n || !string(n, name, sizeof(name))) return 0;
        if (!strcmp(name, wanted)) {
            char count[24], *stop;
            const char *v = field(p, "size");
            unsigned long bytes;
            if (++matches != 1 || !v || !string(v, count, sizeof(count)) || !isdigit((unsigned char)count[0])) return 0;
            bytes = strtoul(count, &stop, 10);
            if (*stop || !bytes || bytes > maximum) return 0;
            *size = bytes;
        }
        p = skip(p, 0); if (!p) return 0;
        p = space(p); if (*p == ']') break;
        if (*p++ != ',') return 0;
        p = space(p);
    }
    return matches == 1;
}

int hddInstallLinuxMetadata(const char *json, uint32_t *size)
{ return namedArchiveMetadata(json, "PS2Linux.tar.gz", 512u * 1024 * 1024 - 1, size); }

int hddInstallDependencyMetadata(const char *json, uint32_t *size)
{ return namedArchiveMetadata(json, "dep.zip", 16u * 1024 * 1024, size); }
