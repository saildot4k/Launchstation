"""Run the PSX module loader and input code against a simulated IR receiver."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
init = (root / "src/init.c").read_text()
for name in ("pad.c", "pad_ds34.c"):
    pad = (root / "src" / name).read_text()
    assert "psxRemoteStart();" in pad[pad.index("int setupPad(void)"):]
    assert "psxRemoteClear();" in pad
    for fn, repeat in (("readpad_noKBnoRepeat", 0), ("readpad_no_KB", 1)):
        body = pad.split(f"int {fn}(void)", 1)[1].split("\n}", 1)[0]
        assert body.index("paddata =") < body.index(f"psxRemoteMerge(&paddata, &new_pad, {repeat})")

for source in (init, (root / "src/main_actions.c").read_text()):
    assert "psxRemoteStop();" in source.split("padPortClose(1, 0);")[0].split("\n}")[-1]
reset = init.split("static void clearIopModuleState(void)\n{")[1].split("\n}")[0]
for name in ("dvrdrv", "dvrmisc", "rmmanx"):
    assert f"have_{name} = 0;" in reset

code = r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef struct { void *server; } SifRpcClientData_t;
struct remote_data { u32 status, button, front_button; };
enum { PAD_UP=16, PAD_RIGHT=32, PAD_DOWN=64, PAD_LEFT=128, PAD_CIRCLE=8192, PAD_CROSS=16384 };
enum { RM_DESR_MODE_1=0x93, RM_DESR_MODE_2=0x9b, RM_DESR_MODE_3=0xa3,
       RM_DESR_SELECT=0xd593, RM_PS2_SELECT=0xd5da, RM_DESR_ENTER=0xd693,
       RM_DVD_ENTER=0xb0d049, RM_DESR_RETURN=0x30d493, RM_DVD_RETURN=0xe0d049,
       RM_DVD_UP=0x90d749, RM_DVD_DOWN=0xa0d749, RM_DVD_LEFT=0xb0d749, RM_DVD_RIGHT=0xc0d749,
       RM_KEYPRESSED=0x145a12ff, RMMANX_RPC_ID=0x80000c02 };
#define DRIVER(name, id) static u8 have_##name, name##_irx[]={id}; enum {size_##name##_irx=1}
DRIVER(dvrdrv, 1);
DRIVER(dvrmisc, 2);
DRIVER(rmmanx, 3);
static int swapKeys, console_is_PSX, dev9, loads, fail, binds, server, starts, opens, closes, ends, reads;
static unsigned generation;
static u64 now;
static struct remote_data sample;
static u64 Timer(void) { return now; }
static unsigned getIopResetGeneration(void) { return generation; }
static int load_ps2dev9(void) { assert(console_is_PSX); return dev9; }
static int SifExecModuleBuffer(u8 *image, int size, int argc, void *arg, int *status) {
    assert(dev9 && size == 1 && !argc && !arg);
    loads = loads * 10 + image[0];
    *status = fail == image[0] ? 1 : (image[0] == 2 ? 2 : 0);
    return 10;
}
static int sceSifBindRpc(SifRpcClientData_t *p, u32 id, int mode) {
    assert(id == RMMANX_RPC_ID && !mode && have_rmmanx);
    ++binds;
    p->server = server ? p : NULL;
    return 0;
}
static void DelayThread(int us) { assert(us > 0 && binds < 100); }
static int RMMan_Init(void) { ++starts; return 1; }
static void SyncDCache(u8 *p, u8 *end) { assert(end-p == 256); }
static int RMMan_Open(int port, int slot, u8 *buf) {
    assert(!port && !slot && !((uintptr_t)buf & 63));
    for (int i=0;i<256;++i) assert(!buf[i]);
    memset(buf, 0xff, 256);
    return ++opens > 1;
}
static void RMMan_Read(int port, int slot, struct remote_data *out) {
    assert(!port && !slot);
    ++reads;
    *out = sample;
}
static void RMMan_Close(int port, int slot) { assert(!port && !slot); ++closes; }
static void RMMan_End(void) { ++ends; }
"""
code += init[init.index("static int psxModuleResident("):init.index("static int __attribute__((unused)) load_ps2atad_stack(")]
code += "\n".join(line for line in (root / "src/psx_remote.c").read_text().splitlines()
                  if not line.startswith("#include"))
code += r"""
int main(void) {
    u32 held=0, pressed=0;
    psxRemoteStart();
    console_is_PSX=1;
    psxRemoteStart();
    assert(!loads && !binds);
    dev9=1; fail=2;
    psxRemoteStart();
    assert(loads==12 && !binds);
    fail=0;
    psxRemoteStart();
    assert(loads==1223 && binds && !starts);
    server=1;
    psxRemoteStart();
    assert(opens==1 && ends==1 && !psxRemoteMerge(&held,&pressed,1) && !reads);
    psxRemoteStart();
    psxRemoteStart();
    assert(starts==2 && loads==1223 && loadDvrControl() && loads==1223);
    for (unsigned i=0;i<16;i++) {
        assert(remoteButton(0xd593 | i<<20)==(1u<<i));
        assert(remoteButton(0xd5da | i<<20)==(1u<<i));
    }
    assert(remoteButton(0x40d59b)==PAD_UP && remoteButton(0x40d5a3)==PAD_UP);
    assert(remoteButton(RM_DESR_ENTER)==PAD_CIRCLE && remoteButton(RM_DESR_RETURN)==PAD_CROSS);
    swapKeys=1;
    assert(remoteButton(RM_DESR_ENTER)==PAD_CROSS && remoteButton(RM_DVD_RETURN)==PAD_CIRCLE);
    assert(!remoteButton(0x50d193) && !remoteButton(0xd0d193));
    sample.button=0x40d593; sample.status=RM_KEYPRESSED;
    assert(psxRemoteMerge(&held,&pressed,0) && held==PAD_UP && pressed==PAD_UP);
    pressed=0; now=250;
    assert(psxRemoteMerge(&held,&pressed,1) && !pressed);
    now=401;
    assert(psxRemoteMerge(&held,&pressed,0) && !pressed);
    assert(psxRemoteMerge(&held,&pressed,1) && pressed==PAD_UP);
    sample.status=0; pressed=held=PAD_LEFT;
    assert(!psxRemoteMerge(&held,&pressed,1) && held==PAD_LEFT && pressed==PAD_LEFT);
    sample.status=RM_KEYPRESSED;
    assert(psxRemoteMerge(&held,&pressed,1) && pressed==(PAD_LEFT|PAD_UP) && held==pressed);
    psxRemoteClear(); pressed=0;
    assert(psxRemoteMerge(&held,&pressed,0) && pressed==PAD_UP);
    ++generation;
    have_dvrdrv=have_dvrmisc=have_rmmanx=0;
    assert(!psxRemoteMerge(&held,&pressed,0));
    psxRemoteStart();
    assert(!closes && opens==3 && loads==1223123);
    pressed=0;
    assert(psxRemoteMerge(&held,&pressed,0) && pressed==PAD_UP);
    psxRemoteStop(); psxRemoteStop();
    assert(closes==1 && ends==2 && !psxRemoteMerge(&held,&pressed,1));
}
"""
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "remote.c"
    path.write_text(code)
    subprocess.run(["gcc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(path),
                    "-o", str(path.with_suffix(""))], check=True)
    subprocess.run([str(path.with_suffix(""))], timeout=5, check=True)
print("PASS PSX remote startup, input, driver reuse and reset recovery")
