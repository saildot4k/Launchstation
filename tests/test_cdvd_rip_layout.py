"""Check CD/VCD and HDLoader layouts and the title suggested for a rip."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
dashboard = (root / "src/dash_cdvd_rip.c").read_text()
validate = dashboard[dashboard.index("static const char invalidFilenameChars[]"):
                     dashboard.index("typedef struct {\n    DashGameMetadata")].split("#if defined", 1)[0]
apply_title = dashboard[dashboard.index("static void applyRipTitle("):
                        dashboard.index("static void lookupRipTitle(")]
choose = dashboard[dashboard.index("static void chooseRip("):]
assert choose.index("suggestRipTitle(job)") < choose.index("loadHddModules()")
assert choose.index("suggestRipTitle(job)") < choose.index("chooseRipFolder(job)")
program = r'''
#include "cdvd_rip.h"
#include <assert.h>
#include <errno.h>
#include <string.h>

enum { RIP_ISO, RIP_HDL, RIP_BIN, RIP_VCD };
typedef struct { char title[65]; int format; } DiscRip;
''' + validate + apply_title + r'''

static uint32_t le32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

int main(void) {
    DiscRip job = {.title = "SLUS_123.45", .format = RIP_ISO};
    applyRipTitle(&job, "  .Game: C\303\263ver / Part 2? .  ");
    assert(!strcmp(job.title, "Game Cover Part 2"));
    for (int format = RIP_BIN; format <= RIP_VCD; format++) {
        job.format = format;
        applyRipTitle(&job, "Name/Subtitle");
        assert(!strcmp(job.title, "Name Subtitle"));
    }
    job.format = RIP_HDL;
    applyRipTitle(&job, "  .Game: C\303\263ver  ");
    assert(!strcmp(job.title, ".Game: Cover"));
    assert(!validTitle("Name/Subtitle", 1) && validTitle("Name/Subtitle", 0));
    assert(!validTitle("Game\177title", 0));
    job.format = RIP_ISO;
    strcpy(job.title, "SLUS_123.45");
    applyRipTitle(&job, "./:?");
    assert(!strcmp(job.title, "SLUS_123.45"));

    RipLayout disc = {0};
    uint8_t toc[1024] = {
        [2] = 0xa0, [7] = 1, [12] = 0xa1, [17] = 2, [22] = 0xa2,
        [27] = 0x20, [28] = 0x02, [29] = 0x03,
        [30] = 0x41, [32] = 1, [38] = 2,
        [40] = 0x01, [42] = 2, [47] = 0x10, [48] = 0x02
    };
    assert(ripParseCdToc(toc, &disc) == 0);
    assert(disc.track_count == 2 && disc.sectors == 90003);
    assert(disc.tracks[0].lba == 0 && disc.tracks[0].control == 4);
    assert(disc.tracks[1].lba == 45000 && disc.tracks[1].control == 0);

    uint8_t header[2048];
    ripVcdHeader(&disc, header);
    assert(!memcmp(header + 0x400, "kHn ", 4));
    assert(le32(header + 0x408) == 90003 && le32(header + 0x40c) == 90003);
    assert(!memcmp(header + 27, toc + 27, 3));
    assert(header[8] == 0x20 && header[10] == 1 && header[17] == 2);
    assert(header[38] == 0 && header[47] == 0x10 && header[48] == 0);

    toc[48] = 0x60;
    assert(ripParseCdToc(toc, &disc) == -EINVAL);
    toc[17] = 0;
    assert(ripParseCdToc(toc, &disc) == -EINVAL);
    toc[17] = 2;
    toc[48] = 2;

    uint8_t pvd[2048] = {1, 'C', 'D', '0', '0', '1', 1, [80] = 0x34,
                         [81] = 0x12, [86] = 0x12, [87] = 0x34};
    assert(ripIsoVolumeSectors(pvd) == 0x1234);
    pvd[87] ^= 1;
    assert(ripIsoVolumeSectors(pvd) == 0);

    /* First full HDL extent is 124 MiB, then a partial subpartition. */
    RipHdlExtent blocks[] = {{0x82000, 63488}, {0x100800, 26515}};
    disc.layer_break = 65536;
    job.format = RIP_HDL;
    applyRipTitle(&job, "Example: Disc 2");
    assert(ripHdlHeader(header, &disc, 1, job.title, "SLUS_123.45", blocks, 2) == 0);
    assert(le32(header) == 0xdeadfeed && le32(header + 4) == 0x10000);
    assert(!strcmp((char *)header + 8, "Example: Disc 2") && !strcmp((char *)header + 0xac, "SLUS_123.45"));
    assert(le32(header + 0xe8) == 65536 && header[0xec] == 0x14 && header[0xf0] == 2);
    assert(le32(header + 0xf5) == 0 && le32(header + 0xf9) == 0x820);
    assert(le32(header + 0xfd) == 63488 * 8);
    assert(le32(header + 0x101) == 248 && le32(header + 0x105) == 0x1008);
    assert(le32(header + 0x109) == 26515 * 8);
    blocks[1].sectors--;
    assert(ripHdlHeader(header, &disc, 0, "Example", "SLUS_123.45", blocks, 2) == -EINVAL);
    blocks[1].sectors++;
    blocks[0].lba++;
    assert(ripHdlHeader(header, &disc, 0, "Example", "SLUS_123.45", blocks, 2) == -EINVAL);
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="cdvd-layout-") as tmp:
    source = Path(tmp) / "test.c"
    binary = Path(tmp) / "test"
    source.write_text(program)
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(root / "include"),
                    str(source), str(root / "src/cdvd_rip_layout.c"), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True, timeout=10)
