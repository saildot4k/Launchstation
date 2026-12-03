"""Match launcher assets by disc ID and fall back independently on missing data."""
from pathlib import Path
import shutil
import subprocess
import tempfile


root = Path(__file__).resolve().parents[1]
source = (root / "src/dash_game_mini.c").read_text()
shared = (root / "src/dash_game_metadata.c").read_text()
types = source[source.index("typedef struct {"):source.index("static int readableElf(")]
limits = source[source.index("#define MINI_ASSET_MAX"):source.index("static int miniValidCover(")]
limits += shared[shared.index("#define TITLES_URL"):shared.index("void dashGameMetadataStart(")]
lookup = shared[shared.index("void dashGameMetadataFree("):shared.rindex("#endif")]
downloads = source[source.index("static int miniValidCover("):source.index("#endif\n\nstatic int writeMiniResource(")]
metadata = source[source.index("static int writeInfo("):source.index("static void installMini(")]
program = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dash_game_metadata.h"
typedef uint32_t u32;
''' + types + limits + r'''
#define MINI_PENDING "hdd0:LS.GameMini"
static unsigned char game_mini_ps1[] = {1}, game_mini_ps2[] = {2};
static unsigned size_game_mini_ps1 = 1, size_game_mini_ps2 = 1;
static char mountedParty[2][16];
static int requests, catalogs[2], scenario, live;
static const void *written_cover;
static int mountParty(const char *path) {
    assert(!strcmp(path, MINI_PENDING));
    return 1;
}
static void unmountParty(int slot) { assert(slot == 1); }
static int fileXioMkdir(const char *path, int mode) {
    assert(!strcmp(path,"pfs1:/res") && mode == 0777);
    return 0;
}
static int writeMiniResource(const char *path, const void *data, unsigned size) {
    assert(size);
    if (!strcmp(path,"pfs1:/res/info.sys")) assert(strstr(data,"image_count = 1\n"));
    else {
        assert(!strcmp(path,"pfs1:/res/jkt_001.png"));
        written_cover = data;
    }
    return 0;
}
static void dashWorkerStatus(const char *label, int done, int total) {
    assert(label && !done && !total);
}
static void httpsSetCaBundle(const unsigned char *data, unsigned size) { assert(!data && !size); }
static void httpsDownloadBatchBegin(void) { assert(!live++); }
static void httpsDownloadBatchEnd(void) { assert(live-- == 1); }
static int dashPngDecode(const unsigned char *png, int size, int max_w, int max_h, u32 **pixels, int *w, int *h) {
    assert(png && size >= 25 && max_w == 256 && max_h == 256);
    *pixels = malloc(4);
    *w = *h = 256;
    return 0;
}
static int httpsDownloadMemory(const char *url, void *data, int capacity, int *size,
                               const char *ca, char *error, int error_size) {
    assert(live && !*ca && !error && !error_size);
    requests++;
    if (strstr(url, "TitlesDB_PS")) {
        int ps2 = strstr(url,"TitlesDB_PS2.csv") != NULL;
        const char *title = ps2 ? "Wrong row\nSLUS_123.45|PS2 Title|Publisher|\r\n" :
                                  "SLUS_123.45|PS1 Title|Publisher|";
        catalogs[ps2]++;
        *size = strlen(title);
        assert(capacity >= *size);
        memcpy(data,title,*size);
        return 0;
    }
    assert(strstr(url,"SLUS_123.45."));
    if (strstr(url,"/ico/")) {
        if (scenario == 1) return -ENOENT;
        const unsigned char icon[128] = {0,0,1,0,1,0,0,0,6,0,0,0,0,0,128,63,3};
        *size = sizeof(icon); memcpy(data,icon,*size);
        return 0;
    }
    assert(strstr(url,"/art/"));
    const char cover[] = "\211PNG\r\n\032\n\0\0\0\rIHDR\0\0\1\0\0\0\1\0\10\2";
    *size = sizeof(cover);
    memcpy(data,cover,*size);
    if (scenario == 2) ((unsigned char *)data)[0] = 0;
    return 0;
}
''' + lookup + downloads + metadata + r'''
int main(void) {
    DashGameMetadata network = {.online = 1};
    GameMini game = {.id = "SLUS_123.45", .title = "Mislabeled", .downloads = &network,
                     .ps2 = 1, .id_from_disc = 1};
    MiniAssets assets = {0};
    downloadMiniAssets(&game,&assets);
    assert(!strcmp(game.title,"PS2 Title") && assets.icon && assets.cover && !live);
    assert(!writeInfo(&game,&assets) && written_cover == assets.cover);
    free(assets.icon); free(assets.cover);

    scenario = 1;
    assets = (MiniAssets){0};
    game.ps2 = 0;
    downloadMiniAssets(&game,&assets);
    assert(!strcmp(game.title,"PS1 Title") && !assets.icon && assets.cover);
    free(assets.cover);

    scenario = 2;
    assets = (MiniAssets){0};
    downloadMiniAssets(&game,&assets);
    assert(assets.icon && !assets.cover && catalogs[0] == 1 && catalogs[1] == 1);
    assert(!writeInfo(&game,&assets) && written_cover == game_mini_ps1);
    free(assets.icon);

    int before = requests;
    assets = (MiniAssets){0};
    game.id_from_disc = 0;
    strcpy(game.title,"Local filename");
    downloadMiniAssets(&game,&assets);
    assert(requests == before && !strcmp(game.title,"Local filename"));
    game.ps2 = 1;
    assert(!writeInfo(&game,&assets) && written_cover == game_mini_ps2);
    char existing[] = "SLUS_999.00";
    before = requests;
    assert(!dashGameMetadataTitle(&network,0,existing,existing,sizeof(existing)));
    assert(requests == before && !strcmp(existing,"SLUS_999.00"));
    dashGameMetadataFree(&network);
    puts("PASS: disc ID lookups, platform titles, title cache, and independent icon and cover fallbacks");
}
'''
with tempfile.TemporaryDirectory(prefix="hdd-mini-assets-") as tmp:
    tmp = Path(tmp)
    (tmp / "test.c").write_text(program)
    subprocess.run([shutil.which("cc") or shutil.which("gcc"), "-std=c99", "-Wall", "-Wextra", "-Werror",
                    "-I", str(root / "include"), str(tmp / "test.c"), "-o", str(tmp / "test")], check=True)
    subprocess.run([str(tmp / "test")], check=True)
