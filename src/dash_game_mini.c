#include "dash_internal.h"
#include "cdvd_rip.h"
#include "filer_shared.h"
#include "hdd_format.h"
#include "hdd_header_injector.h"
#include "neutrino_gameid.h"
#include "popstarter_internal.h"
#include "dash_game_metadata.h"

#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
#include "https_client.h"
#endif

#include <ctype.h>
#include <stdlib.h>

#define MINI_PENDING "hdd0:LS.GameMini"
#define SYSTEM_PATH "hdd0:/__system/"
#define BOOT_SYSTEM "hdd0:__system:pfs:/"

extern unsigned char game_mini_icon[];
extern unsigned int size_game_mini_icon;
extern unsigned char game_mini_ps1[], game_mini_ps2[];
extern unsigned int size_game_mini_ps1, size_game_mini_ps2;

typedef struct {
    unsigned char *icon, *cover;
    int icon_size, cover_size;
} MiniAssets;

typedef struct {
    const char *path, *problem;
    char title[65], id[16], serial[16], partition[33], cnf[512];
    DashGameMetadata *downloads;
    int ps2, id_from_disc;
    int result, cleanup;
} GameMini;

static int readableElf(const char *path)
{
    unsigned char ident[4];
    int fd = openPathForRead(path, NULL, 0);
    if (fd < 0) return 0;
    int bytes = genRead(fd, ident, sizeof(ident));
    genClose(fd);
    return bytes == sizeof(ident) && !memcmp(ident, "\177ELF", sizeof(ident));
}

static int gameMenuInstalled(void)
{
    return fileXioDevctl("hdd0:", HDIOC_STATUS, NULL, 0, NULL, 0) == 0 &&
           (readableElf(SYSTEM_PATH "osdmenu/hosdmenu.elf") ||
            readableElf(SYSTEM_PATH "p2lboot/osdboot.elf"));
}

static int runMiniJob(const char *title, void (*work)(void *), void *context)
{
    int id = dashWorkerSubmit(title, 0, work, NULL, context);
    if (id <= 0) return 0;
    return dashWorkerAwait(id, title, 0);
}

static int safeConfigValue(const char *value)
{
    size_t len = strlen(value);
    if (!len || value[0] == ' ' || value[len - 1] == ' ') return 0;
    for (; *value; value++)
        if ((unsigned char)*value < 32 || (unsigned char)*value == 127) return 0;
    return 1;
}

static const char *ataRelativePath(const char *path)
{
    if (!strncasecmp(path, "ata0:", 5)) path += 5;
    else if (!strncasecmp(path, "ata:", 4)) path += 4;
    else return NULL;
    return *path == '/' ? path + 1 : path;
}

static int miniIso(GameMini *game, const char **tag, const char **title)
{
    const char *relative = ataRelativePath(game->path);
    const char *media, *leaf;
    int n;
    game->problem = "Put PS2 ISOs directly in ata0:/CD or ata0:/DVD.";
    if (!relative) return -EINVAL;
    if (!strncasecmp(relative, "CD/", 3)) { media = "CD"; leaf = relative + 3; }
    else if (!strncasecmp(relative, "DVD/", 4)) { media = "DVD"; leaf = relative + 4; }
    else return -EINVAL;
    if (strchr(leaf, '/') || !safeConfigValue(leaf)) return -EINVAL;
    game->problem = "The PS2 startup ID could not be read from the ISO.";
    if (!prepareNeutrinoGameID(game->path, game->id, sizeof(game->id))) return -EINVAL;
    game->id_from_disc = game->ps2 = 1;

    game->problem = "Install RiptOPL or Neutrino on the internal HDD.";
    if (readableElf(SYSTEM_PATH "launcher/RIPTOPL-RA-UNPAKT.ELF"))
        n = snprintf(game->cnf, sizeof(game->cnf),
                     "BOOT2 = PATINFO\nHDDUNITPOWER = NICHDD\npath = " BOOT_SYSTEM "launcher/RIPTOPL-RA-UNPAKT.ELF\n"
                     "titleid = %s\nnohistory = 1\narg = %s\narg = %s\narg = %s\narg = ata\nskip_argv0 = 0\n",
                     game->id, leaf, game->id, media);
    else if (readableElf("ata0:/neutrino/neutrino.elf"))
        n = snprintf(game->cnf, sizeof(game->cnf),
                     "BOOT2 = PATINFO\nHDDUNITPOWER = NICHDD\npath = ata:/neutrino/neutrino.elf\n"
                     "titleid = %s\nnohistory = 1\narg = -bsd=ata\narg = -dvd=mass0:/%s\n"
                     "arg = -qb\narg = -cwd=mass0:/neutrino/\n", game->id, relative);
    else return -ENOENT;
    if (n >= (int)sizeof(game->cnf)) return -ENAMETOOLONG;
    *tag = "PS2";
    *title = leaf;
    return 0;
}

static int miniVcd(GameMini *game, const char **tag, const char **title)
{
    static const char pops_dir[] = "hdd0:/__.POPS/";
    const char *elf, *leaf;
    game->problem = "Put POPStarter VCDs directly in hdd0:/__.POPS/.";
    if (strncmp(game->path, pops_dir, sizeof(pops_dir) - 1)) return -EINVAL;
    leaf = game->path + sizeof(pops_dir) - 1;
    if (strchr(leaf, '/') || !safeConfigValue(leaf)) return -EINVAL;
    game->problem = "This VCD or its PS1 game ID could not be read.";
    if (validateVcd(game->path) ||
        !buildPopstarterVcdGameIDWithSource(game->path, game->id, sizeof(game->id), &game->id_from_disc))
        return -EINVAL;

    game->problem = "Install POPSTARTER.ELF in __system/launcher or __common/POPS.";
    if (readableElf(SYSTEM_PATH "launcher/POPSTARTER.ELF"))
        elf = BOOT_SYSTEM "launcher/POPSTARTER.ELF";
    else if (readableElf("hdd0:/__common/POPS/POPSTARTER.ELF"))
        elf = "hdd0:__common:pfs:/POPS/POPSTARTER.ELF";
    else return -ENOENT;

    int n = snprintf(game->cnf, sizeof(game->cnf),
                     "BOOT2 = PATINFO\nHDDUNITPOWER = NICHDD\npath = %s\n"
                     "titleid = %s\nnohistory = 1\narg = bbnl:%.*s.ELF\nskip_argv0 = 1\n",
                     elf, game->id, (int)strlen(leaf) - 4, leaf);
    if (n >= (int)sizeof(game->cnf)) return -ENAMETOOLONG;
    *tag = "POPS";
    *title = leaf;
    return 0;
}

static int miniEmber(GameMini *game, const char **tag, char *name, size_t name_size)
{
    char umbrella[MAX_PATH], path[MAX_PATH], cue[MAX_PATH];
    const char *relative, *selected_bin = NULL;
    game->problem = "Put Ember BIN/CUE pairs in ata0:/Ember/games/<Game>/.";
    if (!resolveEmberGameLayout(game->path, umbrella, sizeof(umbrella), name, name_size) ||
        !(relative = ataRelativePath(umbrella)) || !safeConfigValue(relative) || !safeConfigValue(name))
        return -EINVAL;
    game->problem = "The Ember ELF is missing from the game's Ember folder.";
    if (snprintf(path, sizeof(path), "%s/ember.elf", umbrella) >= (int)sizeof(path)) return -ENAMETOOLONG;
    if (!readableElf(path)) return -ENOENT;

    game->problem = "Select the CUE sheet for this game. Check that its BIN files are present.";
    if (genCmpFileExt(game->path, "BIN")) {
        selected_bin = game->path;
        snprintf(cue, sizeof(cue), "%s", game->path);
        strcpy(cue + strlen(cue) - 4, ".cue");
    } else snprintf(cue, sizeof(cue), "%s", game->path);
    if (!buildEmberLauncherGameID(cue, selected_bin, game->id, sizeof(game->id), &game->id_from_disc))
        return -EINVAL;

    int n = snprintf(game->cnf, sizeof(game->cnf),
                     "BOOT2 = PATINFO\nHDDUNITPOWER = NICHDD\npath = ata:/%s/ember.elf\n"
                     "titleid = %s\nnohistory = 1\narg = %s\n", relative, game->id, name);
    if (n >= (int)sizeof(game->cnf)) return -ENAMETOOLONG;
    *tag = "PS1";
    return 0;
}

static int prepareMini(GameMini *game)
{
    char ember_title[MAX_NAME];
    const char *title = NULL, *tag = NULL;
    int iso = genCmpFileExt(game->path, "ISO"), vcd = genCmpFileExt(game->path, "VCD");
    int ret = iso ? miniIso(game, &tag, &title) : vcd ? miniVcd(game, &tag, &title) :
              miniEmber(game, &tag, ember_title, sizeof(ember_title));
    if (ret < 0) return ret;

    game->problem = "This game has an invalid title ID.";
    unsigned len = 0;
    for (const unsigned char *c = (const unsigned char *)game->id; *c; c++) {
        if (*c == '.') continue;
        if (len + 1 >= sizeof(game->serial) || (!isalnum(*c) && *c != '_' && *c != '-')) return -EINVAL;
        game->serial[len++] = *c == '_' ? '-' : toupper(*c);
    }
    if (!len) return -EINVAL;
    game->serial[len] = '\0';

    unsigned title_len = iso || vcd ? strlen(title) - 4 : strlen(ember_title);
    if (!title) title = ember_title;
    size_t id_len = strlen(game->id);
    if (title_len > id_len + 1 && !strncasecmp(title, game->id, id_len) && strchr(". _-", title[id_len])) {
        size_t offset = id_len + strspn(title + id_len, ". _-");
        if (offset < title_len) { title += offset; title_len -= offset; }
    }
    snprintf(game->title, sizeof(game->title), "%.*s", (int)title_len, title);
    for (char *c = game->title; *c; c++) if ((unsigned char)*c < 32) *c = ' ';

    len = snprintf(game->partition, sizeof(game->partition), "PP.%s.%s.", game->serial, tag);
    for (const unsigned char *c = (const unsigned char *)game->title; *c && len < sizeof(game->partition) - 1; c++) {
        if (isalnum(*c)) game->partition[len++] = toupper(*c);
        else if (game->partition[len - 1] != '.' && game->partition[len - 1] != '_') game->partition[len++] = '_';
    }
    if (game->partition[len - 1] == '_' || game->partition[len - 1] == '.') len--;
    game->partition[len] = '\0';
    game->problem = NULL;
    return 0;
}

#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
#define MINI_ASSET_MAX (512 * 1024)
#define MINI_GITHUB "https://raw.githubusercontent.com/CosmicScale/"

static int miniValidCover(const unsigned char *cover, int size)
{
    static const unsigned char header[] = "\211PNG\r\n\032\n\0\0\0\rIHDR\0\0\1\0\0\0\1\0";
    u32 *pixels;
    int w, h;
    if (size < (int)sizeof(header) || memcmp(cover, header, sizeof(header) - 1)) return 0;
    if (dashPngDecode(cover, size, 256, 256, &pixels, &w, &h) < 0) return 0;
    free(pixels);
    return 1;
}

static int miniValidIcon(const unsigned char *icon, int size)
{
    u32 shapes, vertices;
    if (size < 40 || memcmp(icon, "\0\0\1\0", 4)) return 0;
    memcpy(&shapes, icon + 4, sizeof(shapes));
    memcpy(&vertices, icon + 16, sizeof(vertices));
    if (!shapes || shapes > (unsigned)size / 8 || !vertices || vertices % 3) return 0;
    /* The model has at least one position per shape, plus normal, UV and color. */
    return vertices <= (unsigned)(size - 40) / (8 * shapes + 16);
}

static void downloadMiniAssets(GameMini *game, MiniAssets *assets)
{
    DashGameMetadata *downloads = game->downloads;
    char url[192];
    if (!game->id_from_disc || !dashGameMetadataIdValid(game->id)) return;
    int online = downloads->online;
    if (online) httpsDownloadBatchBegin();
    dashGameMetadataTitle(downloads, game->ps2, game->id, game->title, sizeof(game->title));
    if (online) {
        snprintf(url, sizeof(url), MINI_GITHUB "HDD-OSD-Icon-Database/main/ico/%s.ico", game->id);
        dashWorkerStatus("Downloading HDD Browser icon", 0, 0);
        assets->icon = dashGameMetadataDownload(downloads, url, MINI_ASSET_MAX, &assets->icon_size);
        if (assets->icon && !miniValidIcon(assets->icon, assets->icon_size)) {
            free(assets->icon);
            assets->icon = NULL;
        }
        snprintf(url, sizeof(url), MINI_GITHUB "psbbn-art-database/main/art/%s.png", game->id);
        dashWorkerStatus("Downloading PSBBN cover artwork", 0, 0);
        assets->cover = dashGameMetadataDownload(downloads, url, MINI_ASSET_MAX, &assets->cover_size);
        if (assets->cover && !miniValidCover(assets->cover, assets->cover_size)) {
            free(assets->cover);
            assets->cover = NULL;
        }
        httpsDownloadBatchEnd();
    }
}
#endif

static int writeMiniResource(const char *path, const void *data, unsigned size)
{
    int fd = fileXioOpen(path, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL, 0666);
    if (fd < 0) return fd;
    int ret = 0;
    for (unsigned done = 0; done < size;) {
        int written = fileXioWrite(fd, (const unsigned char *)data + done, size - done);
        if (written <= 0 || (unsigned)written > size - done) {
            ret = written < 0 ? written : -EIO;
            break;
        }
        done += written;
    }
    int closed = fileXioClose(fd);
    return ret < 0 ? ret : closed;
}

static int writeInfo(GameMini *game, const MiniAssets *assets)
{
    char info[768], path[64];
    int slot = mountParty(MINI_PENDING);
    if (slot < 0) return -EBUSY;
    snprintf(path, sizeof(path), "pfs%d:/res", slot);
    int ret = fileXioMkdir(path, 0777);
    if (ret >= 0) {
        snprintf(path, sizeof(path), "pfs%d:/res/info.sys", slot);
        int n = snprintf(info, sizeof(info),
                "title = %s\ntitle_id = %s\ntitle_sub_id = 0\nrelease_date = \ndeveloper_id = \n"
                "publisher_id = \nnote = \ncontent_web = \nimage_topviewflag = 0\nimage_type = 0\n"
                "image_count = 1\nimage_viewsec = 600\ncopyright_viewflag = 0\ncopyright_imgcount = 0\n"
                "genre = \nparental_lock = 1\neffective_date = 0\nexpire_date = 0\nviolence_flag = 0\n"
                "content_type = 255\ncontent_subtype = 0\n", game->title, game->serial);
        ret = writeMiniResource(path, info, n);
        if (ret >= 0) {
            const void *cover = assets->cover ? assets->cover : game->ps2 ? game_mini_ps2 : game_mini_ps1;
            unsigned size = assets->cover ? (unsigned)assets->cover_size :
                            game->ps2 ? size_game_mini_ps2 : size_game_mini_ps1;
            snprintf(path, sizeof(path), "pfs%d:/res/jkt_001.png", slot);
            ret = writeMiniResource(path, cover, size);
        }
    }
    unmountParty(slot);
    return ret >= 0 && mountedParty[slot][0] ? -EBUSY : ret;
}

static void installMini(void *context)
{
    GameMini *game = context;
    char final[40], settings[576];
    iox_stat_t stat;
    int zone = 8192;

    if (!gameMenuInstalled()) { game->result = -ENOENT; game->problem = "HOSDMenu or PSBBN DP was not found."; return; }
    game->result = prepareMini(game);
    if (game->result < 0) return;

    snprintf(final, sizeof(final), "hdd0:%s", game->partition);
    int ret = fileXioGetStat(final, &stat);
    if (ret != -ENOENT) {
        game->result = ret < 0 ? ret : -EEXIST;
        game->problem = ret < 0 ? NULL : "A launcher with this partition name already exists.";
        return;
    }
    ret = hddCheckAllocation(8u * 2048);
    if (ret >= 0) {
        MiniAssets assets = {0};
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
        downloadMiniAssets(game, &assets);
#endif
        dashWorkerStatus("Writing game launcher", 0, 0);
        int fd = fileXioOpen(MINI_PENDING ",,,8M,PFS", FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL, 0);
        ret = fd < 0 ? fd : fileXioClose(fd);
        if (ret >= 0) ret = fileXioFormat("pfs:", MINI_PENDING, (const char *)&zone, sizeof(zone));
        if (ret >= 0) ret = writeInfo(game, &assets);
        snprintf(settings, sizeof(settings),
            "PS2X\ntitle0=%.64s\ntitle1=%s\nbgcola=58\nbgcol0=0,3,43\nbgcol1=0,0,10\n"
            "bgcol2=1,0,9\nbgcol3=0,1,19\nlightdir0=1.0,-1.0,1.0\nlightdir1=-1.0,1.0,-1.0\n"
            "lightdir2=0.0,0.0,0.0\nlightcolamb=64,64,64\nlightcol0=64,64,64\nlightcol1=16,16,16\n"
            "lightcol2=0,0,0\nuninstallmes0=\nuninstallmes1=\nuninstallmes2=\n",
            game->title, game->id);
        const void *icon = assets.icon ? assets.icon : game_mini_icon;
        unsigned icon_size = assets.icon ? (unsigned)assets.icon_size : size_game_mini_icon;
        if (ret >= 0) ret = InjectHddAppAssets("LS.GameMini", game->cnf, settings, icon, icon_size, icon, icon_size);
        if (ret >= 0) ret = fileXioRename(MINI_PENDING, final);
        if (ret < 0 && fd >= 0) game->cleanup = fileXioRemove(MINI_PENDING);
        free(assets.cover);
        free(assets.icon);
    }
    game->result = ret;
}

static int isDuplicateBin(char **paths, int count, int index)
{
    const char *path = paths[index];
    if (!genCmpFileExt(path, "BIN")) return 0;
    size_t stem = strlen(path) - 4;
    for (int i = 0; i < count; i++)
        if (strlen(paths[i]) == stem + 4 && genCmpFileExt(paths[i], "CUE") &&
            !strncasecmp(path, paths[i], stem)) return 1;
    return 0;
}

int dashGameMiniPicker(void)
{
    char **paths = NULL, count_text[24], text[224];
    int created = 0, failed = 0, needs_refresh = 0;
    DashGameMetadata downloads = {0};
    int count = dashPickFiles("Choose PS2 or PS1 images", "", "ISO VCD CUE BIN", &paths);
    if (!count) return 0;

    snprintf(count_text, sizeof(count_text), "%d selected", count);
    DashTableRow rows[] = {
        {"Images", count_text},
        {"PS2 ISO", "ata0:/CD or ata0:/DVD"},
        {"PS1 VCD", "hdd0:/__.POPS"},
        {"PS1 BIN/CUE", "ata0:/Ember/games/<Game>"},
        {"Space", "8 MiB of APA space per launcher"},
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
        {"Artwork", "Online when available, built-in fallback"}
#endif
    };
    if (dashModalConfirmTable("Create game mini partitions", rows, sizeof(rows) / sizeof(rows[0]), "Create", 0)) {
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
        dashGameMetadataStart(&downloads, "Preparing game asset downloads");
#endif
        for (int i = 0; i < count; i++) {
            GameMini game = {.path = paths[i], .downloads = &downloads, .result = -EBUSY};
            if (isDuplicateBin(paths, count, i)) continue;
            if (!dashWorkerAwaitAll("Preparing HDD launcher")) break;
            const char *source = ataRelativePath(game.path) ? game.path : "hdd0:";
            if (prepareTransferDeviceStacks(source, "hdd0:") < 0) {
                game.result = -ENODEV;
                game.problem = "The internal HDD could not be opened.";
            } else {
                runMiniJob("Creating game launcher", installMini, &game);
            }
            if (game.result == 0) created++;
            else {
                failed++;
                snprintf(text, sizeof(text), "%s (error %d)%s",
                         game.problem ? game.problem : "Could not create the mini partition.", game.result,
                         game.cleanup < 0 ? " The LS.GameMini partition could not be removed." : "");
                dashModalMessage(DI_WARNING, "Game launcher skipped", text, paths[i]);
                if (game.cleanup < 0) {
                    needs_refresh = 1;
                    break;
                }
            }
        }
        snprintf(text, sizeof(text), "%d created, %d failed, %d skipped.", created, failed, count - created - failed);
        dashModalMessage(failed ? DI_WARNING : DI_CHECK, "Game mini partitions", text, NULL);
    }
    for (int i = 0; i < count; i++) free(paths[i]);
    free(paths);
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
    dashGameMetadataFree(&downloads);
#endif
    return created > 0 || needs_refresh;
}
