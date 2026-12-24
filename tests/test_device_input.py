"""Execute production controller and storage probes with mocked hardware.

Optional git ref runs the same assertions against a baseline. This verifies
event/state handling, not PS2 controller latency or a console storage crash.
"""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]


def read(path):
    if len(sys.argv) > 1:
        return subprocess.check_output(["git", "show", f"{sys.argv[1]}:{path}"],
                                       cwd=root, text=True)
    return (root / path).read_text()


def function(source, signature):
    start = source.index(signature)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end] + "\n"


common = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
static u64 now_ms = 1000;
static u64 Timer(void) { return now_ms; }
"""
header = read("include/dash_internal.h")
pad = read("src/pad.c")
ui = read("src/dash_ui.c")
inputs = header[header.rfind("enum {", 0, header.index("DASH_IN_UP")):
                header.index("void dashInputPoll(DashInput")]
padcode = common + inputs + r"""
enum { PAD_STATE_STABLE=1, PAD_STATE_FINDCTP1=2, PAD_STATE_DISCONN=0 };
enum { PAD_SELECT=1, PAD_L3=2, PAD_R3=4, PAD_START=8,
       PAD_UP=16, PAD_RIGHT=32, PAD_DOWN=64, PAD_LEFT=128,
       PAD_L2=256, PAD_R2=512, PAD_L1=1024, PAD_R1=2048,
       PAD_TRIANGLE=4096, PAD_CIRCLE=8192, PAD_CROSS=16384, PAD_SQUARE=32768 };
#define PAD_R3_V0 0x010000
#define PAD_R3_V1 0x020000
#define PAD_R3_H0 0x040000
#define PAD_R3_H1 0x080000
#define PAD_L3_V0 0x100000
#define PAD_L3_V1 0x200000
#define PAD_L3_H0 0x400000
#define PAD_L3_H1 0x800000
struct padButtonStatus { u32 btns; int rjoy_h,rjoy_v,ljoy_h,ljoy_v; };
static int connected[2]={1,0}, good[2]={1,1}, keys[2], kb, busy, swapKeys;
static int left_h=0x80,left_v=0x80,right_h=0x80,right_v=0x80;
static int padGetState(int p,int s) { (void)s; return connected[p]; }
static int padRead(int p,int s,struct padButtonStatus *b) {
    (void)s; b->btns=0xffff ^ keys[p];
    b->rjoy_h=right_h;b->rjoy_v=right_v;b->ljoy_h=left_h;b->ljoy_v=left_v;return good[p];
}
static void dashWorkerParkPoint(void) {}
static int dashIopParked(void) { return 0; }
static int dashWorkerIoBusy(void) { return busy; }
static int pad_wait_calls;
static void waitAnyPadReady(void) { pad_wait_calls++; }
"""
padcode += pad[pad.index("static char padBuf_t"):pad.index("int simPadKB(void)")]
padcode += r"""
static int simPadKB(void) { new_pad=kb; kb=0; return new_pad!=0; }
static int readpad(void) { int r=readpad_no_KB(); return r&&new_pad?r:simPadKB(); }
static int readpad_noRepeat(void) {
    int r=readpad_noKBnoRepeat(); return r&&new_pad?r:simPadKB();
}
static u64 last_input_ms;
static u32 held_prev;
static u32 text_repeat_armed;
static u32 shoulder_repeat_armed, shoulder_repeat;
"""
padcode += function(ui, "void dashInputPollEx(") + function(ui, "void dashInputFlush(") + function(ui, "u32 dashInputShoulderRepeat(")
padcode += r"""
static int repeatTimes(int port,int button,int text_action,int *times) {
    DashInput in;int count=0,presses=0;
    clearPadPressState();held_prev=text_repeat_armed=0;
    connected[0]=port==0;connected[1]=port==1;
    good[0]=good[1]=1;keys[0]=keys[1]=0;padtype_t[0]=padtype_t[1]=0;
    kb=0;keys[port]=button;
    for(int ms=0;ms<=3200;ms++) {
        now_ms=20000+ms;dashInputPollEx(&in,0);
        if(text_action) {
            presses+=!!(in.pressed & text_action);
            if(!(in.text_repeat & text_action))continue;
            assert(in.text_repeat==text_action && last_input_ms==now_ms);
        } else if(!(in.pressed & DASH_IN_DOWN))continue;
        assert(count<128);times[count++]=ms;
    }
    if(text_action)assert(presses==1); /* ordinary confirmations never repeat */
    keys[port]=0;now_ms++;dashInputPollEx(&in,0);assert(!in.text_repeat);
    return count;
}
static void checkTextRepeat(void) {
    int scroll[128],text[128];DashInput in;
    for(int port=0;port<2;port++)for(swapKeys=0;swapKeys<=1;swapKeys++) {
        int count=repeatTimes(port,PAD_DOWN,0,scroll);
        assert(count>22 && scroll[1]==401 && scroll[2]-scroll[1]==84);
        assert(scroll[22]-scroll[21]==41); /* same acceleration as navigation */
        const int actions[]={DASH_IN_OK,DASH_IN_BACK};
        const int buttons[]={swapKeys?PAD_CROSS:PAD_CIRCLE,swapKeys?PAD_CIRCLE:PAD_CROSS};
        for(int i=0;i<2;i++) {
            int typed=repeatTimes(port,buttons[i],actions[i],text);
            assert(typed==count && !memcmp(scroll,text,count*sizeof(int)));
            keys[port]=buttons[i];now_ms++;dashInputPollEx(&in,0);assert(in.text_repeat==actions[i]);
            dashInputFlush();now_ms+=1000;dashInputPollEx(&in,0);
            assert(!in.text_repeat && !(in.pressed & actions[i])); /* no held press crosses dialogs */
            keys[port]=0;dashInputPollEx(&in,0);
            keys[port]=buttons[i];dashInputPollEx(&in,0);assert(in.text_repeat==actions[i]);
            now_ms+=401;dashInputPollEx(&in,0);assert(in.text_repeat==actions[i]);
            good[port]=0;dashInputPollEx(&in,0);assert(!in.text_repeat);
            good[port]=1;now_ms+=401;dashInputPollEx(&in,0);assert(in.text_repeat==actions[i]);
            keys[port]=0;dashInputPollEx(&in,0);
        }
    }
    connected[0]=1;connected[1]=0;keys[0]=keys[1]=0;
    clearPadPressState();held_prev=text_repeat_armed=0;
    puts("PASS: Type/Delete repeat matches every scroll event through delay and acceleration, both mappings/ports, release, failed reads and dialog flushes");
}
static void checkShoulderRepeat(void) {
    int navigation[128],actual[128];DashInput in;
    for(int port=0;port<2;port++) for(int direction=0;direction<2;direction++) {
        int count=repeatTimes(port,PAD_DOWN,0,navigation),found=0,presses=0;
        int pad=direction?PAD_R1:PAD_L1,button=direction?DASH_IN_R1:DASH_IN_L1;
        clearPadPressState();held_prev=text_repeat_armed=shoulder_repeat_armed=0;
        keys[port]=pad;
        for(int ms=0;ms<=3200;ms++) {
            now_ms=20000+ms;dashInputPollEx(&in,0);
            presses+=!!(in.pressed&button);
            if(dashInputShoulderRepeat()&button)actual[found++]=ms;
        }
        assert(presses==1 && found==count && !memcmp(actual,navigation,count*sizeof(int)));
        dashInputFlush();now_ms+=1000;dashInputPollEx(&in,0);
        assert(!dashInputShoulderRepeat() && !(in.pressed&button));
        keys[port]=0;dashInputPollEx(&in,0);keys[port]=pad;dashInputPollEx(&in,0);
        assert(dashInputShoulderRepeat()==(u32)button);
        keys[port]=0;dashInputPollEx(&in,0);assert(!dashInputShoulderRepeat());
    }
    puts("PASS: L1/R1 adjustments use the exact navigation delay/ramp on both ports; tabs stay one press and flush suppresses held shoulders");
}
int main(void) {
    DashInput in;
    connected[0]=connected[1]=3;
    dashInputPollEx(&in,0); dashInputFlush();
    assert(!in.any && pad_wait_calls==0 && now_ms==1000);
    connected[0]=1; connected[1]=0;
    /* A successful press followed by failed reads must not replay it. */
    keys[0]=PAD_TRIANGLE;
    assert(readpad_no_KB() && new_pad==PAD_TRIANGLE);
    good[0]=0; assert(!readpad_no_KB() && new_pad==0 && paddata==0);
    good[0]=1; clearPadPressState();
    assert(readpad_noKBnoRepeat() && new_pad==PAD_TRIANGLE);
    good[0]=0; assert(!readpad_noKBnoRepeat() && new_pad==0 && paddata==0);
    connected[0]=0; assert(!readpad_no_KB() && !readpad_noKBnoRepeat());
    /* Port 2 works on its own; no stale held bits survive port 1. */
    connected[1]=1; keys[1]=PAD_DOWN;
    assert(readpad_no_KB() && new_pad==PAD_DOWN && paddata==PAD_DOWN);
    connected[1]=0; connected[0]=1; good[0]=1;
    /* no-repeat/flush must give a new held key its full repeat delay. */
    keys[0]=0; now_ms=2000; readpad_no_KB();
    now_ms=3000; keys[0]=PAD_UP; readpad_noKBnoRepeat();
    now_ms=3016; assert(readpad_no_KB() && new_pad==0);
    now_ms=3401; assert(readpad_no_KB() && new_pad==PAD_UP);
    clearPadPressState(); held_prev=0;
    keys[0]=PAD_TRIANGLE; now_ms=4000; dashInputPollEx(&in,1);
    assert(in.pressed==DASH_IN_MENU);
    now_ms=4600; dashInputPollEx(&in,1); assert(!in.any);
    keys[0]=0; dashInputPollEx(&in,1);
    keys[0]=PAD_TRIANGLE; dashInputPollEx(&in,1); assert(in.pressed==DASH_IN_MENU);
    /* A menu flush suppresses held actions, while directions still repeat. */
    dashInputFlush(); now_ms=5200; dashInputPollEx(&in,1); assert(!in.any);
    keys[0]=PAD_DOWN; dashInputPollEx(&in,1); assert(in.pressed==DASH_IN_DOWN);
    now_ms+=401; dashInputPollEx(&in,1); assert(in.pressed==DASH_IN_DOWN);
    /* Both configured face-button mappings feed the direct popup actions. */
    for(swapKeys=0;swapKeys<=1;swapKeys++) {
        keys[0]=0; dashInputPollEx(&in,1);
        keys[0]=swapKeys?PAD_CROSS:PAD_CIRCLE; dashInputPollEx(&in,1);
        assert(in.pressed==DASH_IN_OK);
        keys[0]=0; dashInputPollEx(&in,1);
        keys[0]=swapKeys?PAD_CIRCLE:PAD_CROSS; dashInputPollEx(&in,1);
        assert(in.pressed==DASH_IN_BACK);
    }
    keys[0]=PAD_CROSS; swapKeys=1; dashInputPollEx(&in,1); assert(in.pressed==DASH_IN_OK);
    now_ms+=600; dashInputPollEx(&in,1); assert(!in.any);
    keys[0]=0; dashInputPollEx(&in,1);
    kb=PAD_CROSS; dashInputPollEx(&in,1); assert(in.pressed==DASH_IN_OK);
    kb=PAD_CROSS; dashInputPollEx(&in,1); assert(in.pressed==DASH_IN_OK);
    busy=1; kb=PAD_CROSS; dashInputPollEx(&in,1); assert(!in.any && kb);
    busy=0; dashInputPollEx(&in,0); assert(!in.any && kb);
    /* START reaches the active screen once, preserving other buttons in a chord. */
    keys[0]=PAD_START|PAD_SELECT|PAD_CROSS;clearPadPressState();held_prev=0;
    dashInputPollEx(&in,0);
    assert(in.any && in.pressed==(DASH_IN_START|DASH_IN_SELECT|DASH_IN_OK));
    assert(in.raw_new==(PAD_START|PAD_SELECT|PAD_CROSS) && in.text_repeat==DASH_IN_OK);
    now_ms+=600;dashInputPollEx(&in,0);assert(!in.any && in.text_repeat==DASH_IN_OK);
    keys[0]=0;dashInputPollEx(&in,0);keys[0]=PAD_START|PAD_SELECT|PAD_CROSS;
    dashInputPollEx(&in,1);
    assert(in.any && in.pressed==(DASH_IN_START|DASH_IN_SELECT|DASH_IN_OK));
    dashInputFlush();
    now_ms+=600;dashInputPollEx(&in,0);assert(!in.any && !in.text_repeat);
    keys[0]=0;dashInputPollEx(&in,0);keys[0]=PAD_START;
    dashInputPollEx(&in,1);assert(in.any && in.pressed==DASH_IN_START && in.raw_new==PAD_START);
    for(int i=0;i<30;i++) {
        now_ms+=100;dashInputPollEx(&in,0);assert(!in.any && !in.text_repeat);
    }
    /* A tilted stick plus Triangle must not alternate held button masks. */
    kb=0; clearPadPressState(); held_prev=0; padtype_t[0]=2;
    left_v=0xff; keys[0]=PAD_TRIANGLE; now_ms=6000;
    dashInputPollEx(&in,0); assert(in.pressed==(DASH_IN_DOWN|DASH_IN_MENU));
    for(int i=0;i<20;i++) {
        now_ms+=16; dashInputPollEx(&in,0); assert(!in.any);
    }
    now_ms=6401; dashInputPollEx(&in,0); assert(in.pressed==DASH_IN_DOWN);
    /* Preserve each stick's raw direction for editor caret routing, with
     * the same held/repeat timing as D-pad navigation, on either controller. */
    const int sticks[][4]={
        {0x40,0x80,DASH_IN_LEFT,PAD_L3_H0},
        {0xbf,0x80,DASH_IN_RIGHT,PAD_L3_H1},
        {0x80,0x40,DASH_IN_UP,PAD_L3_V0},
        {0x80,0xbf,DASH_IN_DOWN,PAD_L3_V1}
    };
    for(int port=0;port<2;port++) for(int dir=0;dir<4;dir++) {
        connected[0]=port==0;connected[1]=port==1;
        keys[0]=keys[1]=0;padtype_t[port]=2;
        left_h=sticks[dir][0];left_v=sticks[dir][1];
        clearPadPressState();held_prev=0;now_ms+=1000;
        dashInputPollEx(&in,0);
        assert(in.pressed==(u32)sticks[dir][2] && in.raw_new==(u32)sticks[dir][3]);
        now_ms+=16;dashInputPollEx(&in,0);assert(!in.any && !in.raw_new);
        now_ms+=385;dashInputPollEx(&in,0);
        assert(in.pressed==(u32)sticks[dir][2] && in.raw_new==(u32)sticks[dir][3]);
        keys[port]=PAD_RIGHT;now_ms+=16;dashInputPollEx(&in,0);
        assert(in.pressed==DASH_IN_RIGHT && in.raw_new==PAD_RIGHT);
        left_h=left_v=0x80;keys[port]=0;dashInputPollEx(&in,0);
        assert(!in.any && !in.raw_new);
    }
    /* Raw right-stick cursor directions repeat without becoming GUI arrows
     * or a stick-click action; held cursor movement also keeps input active. */
    const int cursor[][3]={
        {0x40,0x80,PAD_R3_H0},{0xbf,0x80,PAD_R3_H1},
        {0x80,0x40,PAD_R3_V0},{0x80,0xbf,PAD_R3_V1}
    };
    for(int port=0;port<2;port++)for(int dir=0;dir<4;dir++) {
        connected[0]=port==0;connected[1]=port==1;
        keys[0]=keys[1]=0;padtype_t[port]=2;
        right_h=cursor[dir][0];right_v=cursor[dir][1];
        clearPadPressState();held_prev=0;now_ms+=1000;
        dashInputPollEx(&in,0);
        assert(!in.pressed && !in.any && in.raw_new==(u32)cursor[dir][2]);
        assert(last_input_ms==now_ms);
        now_ms+=16;dashInputPollEx(&in,0);assert(!in.any && !in.raw_new);
        now_ms+=385;dashInputPollEx(&in,0);
        assert(!in.pressed && in.raw_new==(u32)cursor[dir][2] && last_input_ms==now_ms);
        keys[port]=PAD_RIGHT;now_ms+=16;dashInputPollEx(&in,0);
        assert(in.pressed==DASH_IN_RIGHT && in.raw_new==PAD_RIGHT);
        right_h=right_v=0x80;keys[port]=0;dashInputPollEx(&in,0);
        assert(!in.any && !in.raw_new);
    }
    checkTextRepeat();
    checkShoulderRepeat();
    puts("PASS: failed/disconnected reads, both ports, flush timing, START pass-through/chords/hold suppression, both sticks' direction/repeat/raw bits, right-stick activity, independent D-pad navigation and keyboard");
}
"""

devices = read("src/dash_devices.c")
device_types = header[header.index("enum DashDevState"):
                      header.index("void dashDevicesInit(void)")]
library_icon = function(read("src/dash_lib.c"), "int dashLibDeviceIcon(")
symbols = sorted(set(re.findall(r"\b(?:DI_|DASH_SND_|SCECd)\w+", devices + library_icon)) | {"DI_TOOLS"})
devcode = "#define filerSizeCacheInvalidate(path) ((void)(path))\n" + common + device_types + "enum { " + ",".join(symbols) + " };\n"
devcode += r"""
#define MMCE 1
#define MX4SIO 1
#define EXFAT 1
#define UDPFS 1
#define ETH 1
#define XFROM 1
#define DVRP 1
typedef void (*DashProbeDone)(const char *,int,void *);
static unsigned int reset_generation;
static int cdmode, uLE_cdmode, vmcMounted[2], console_is_PSX;
static unsigned int getIopResetGeneration(void) { return reset_generation; }
static char LaunchElfBootDir[256], LaunchElfDir[256], netConfig[32];
static int mc_present[2],mc_types[2]={2,2},mc_free[2]={1024,1024};
static int usb_mask, usb_loaded, resident, media, loads, opens, closes;
static int failed_load, reset_on_load, reset_on_type, usb_snapshot_valid=1;
static int udpfs_reloads, udpfs_server_seen, reset_refused, worker_allowed=1;
static u64 delayed_ata;
enum { S_HDD=1, S_ATA=2, S_MX=4, S_MMCE0=8, S_MMCE1=16, S_UDPFS=32, S_HOST=64 };
static int slot(const char *p) {
    if(!strncmp(p,"hdd",3)) return S_HDD;
    if(!strncmp(p,"ata",3)) return S_ATA;
    if(!strncmp(p,"mx4sio",6)) return S_MX;
    if(!strncmp(p,"mmce",4)) return p[4]=='1'?S_MMCE1:S_MMCE0;
    if(!strncmp(p,"udpfs",5)) return S_UDPFS;
    if(!strncmp(p,"host",4)) return S_HOST;
    return 0;
}
static int isPathDeviceStackLoaded(const char *p) {
    int s=slot(p);
    return (s&(S_MMCE0|S_MMCE1))?(resident&(S_MMCE0|S_MMCE1))!=0:(resident&s)!=0;
}
static int load(int s) {
    loads++;
    if(reset_on_load || reset_on_type==s) {
        reset_generation++; resident=0; usb_loaded=0; usb_snapshot_valid=0;
        reset_on_load=0; reset_on_type=0;
    }
    if(failed_load) return 0;
    resident|=s; return 1;
}
static int loadHddModules(void) { return load(S_HDD); }
static int loadAtaModules(void) { return load(S_ATA); }
static int loadMx4sioModules(void) { usb_snapshot_valid=0; return load(S_MX); }
static int loadMmceModules(void) { return load(S_MMCE0|S_MMCE1); }
static int load_udpfs(void) {
    int was_resident=resident&S_UDPFS, ok=load(S_UDPFS);
    /* Server discovery can be latched by the resident ministack. */
    if(ok && !was_resident) udpfs_server_seen=(media&S_UDPFS)!=0;
    return ok;
}
static int ensurePathDeviceStackReady(const char *path) {
    assert(!strncmp(path,"host",4));
    return load(S_HOST) && (media & S_HOST);
}
static int loadFlashModules(void) { return 1; }
static const char *flashStartupError(void) { return "PSX flash xfromInit failed (-121)"; }
static int loadDVRPHddModules(void) { return 1; }
#define MMCE_CMD_PING 1
static int fileXioDevctl(const char *p,int cmd,void *arg,int len,void *out,int size) {
    assert(cmd==MMCE_CMD_PING && !arg && len==0 && !out && size==0);
    return (media & slot(p)) ? 0x100 : -1;
}
static int absent_hdd_units, absent_ata_units;
static char last_open[32];
static int fileXioDopen(const char *p) {
    opens++; int s=slot(p);snprintf(last_open,sizeof(last_open),"%s",p);
    if(s==S_UDPFS && !udpfs_server_seen) return -1;
    if(s==S_HDD && (absent_hdd_units & (1 << (p[3]=='1')))) return -1;
    if(s==S_ATA && (absent_ata_units & (1 << (p[3]=='1')))) return -1;
    return (media&s) && (s!=S_ATA || now_ms>=delayed_ata)?0:-1;
}
static void fileXioDclose(int dd) { assert(dd==0); closes++; }
static void DelayThread(int us) { now_ms+=us/1000; }
static int mc_polls, io_busy, parked;
static int dashWorkerIoBusy(void) { return io_busy; }
static int dashIopParked(void) { return parked; }
static void pollRootMemoryCardDevices(void) { mc_polls++; }
static void filerRootMcPollIdle(void) {}
static int filerRootMcPresent(int p,int *t,int *f) {
    if(t)*t=mc_types[p]; if(f)*f=mc_free[p]; return mc_present[p];
}
static int filerUsbDriversLoaded(void) { return usb_loaded; }
static int filerUsbDriveMask(void) { return usb_snapshot_valid?usb_mask:0; }
static int dashLoadingActive(void) { return 0; }
static void dashLoadingFrame(const char *s,int d,int n) { (void)s;(void)d;(void)n; }
static u64 usb_media_ready, usb_second_ready;
static int usb_scan_calls;
static int filerUsbRefreshDriveMask(void) {
    usb_scan_calls++;
    usb_snapshot_valid=1;
    if(usb_second_ready && now_ms>=usb_second_ready) usb_mask|=2;
    return now_ms>=usb_media_ready?usb_mask:0;
}
static int isUsbMassStackLoaded(void) { return usb_loaded; }
static void rebootIopAndReloadCoreStackSilent(void) { reset_generation++; resident=0; usb_loaded=0; }
static int reloadUdpfsModules(void) {
    udpfs_reloads++;
    if(reset_refused) return 0;
    rebootIopAndReloadCoreStackSilent();
    return load_udpfs();
}
#define DPRINTF(...) ((void)0)
static void loadUsbModules(void) { usb_loaded=1; }
static int prepareUsbRootBrowse(void) { return usb_mask?0:-1; }
static int hide_hdd0;
static int filerShowHddUnit(int p) { return p || !hide_hdd0; }
static int filerShowAtaUnit(int p) { (void)p; return 1; }
static int device_sounds[32], device_sound_count, device_view_updates;
static void dashSoundPlay(int i) {
    assert(device_sound_count<32); device_sounds[device_sound_count++]=i;
}
static void dashAppsRebuildView(void) { device_view_updates++; }
static void dashStrCopy(char *d,const char *s,int n) { snprintf(d,n,"%s",s); }
static int dashWorkerAwaitAll(const char *t) { (void)t; return worker_allowed; }
static int startup_quiet;
static int isStartupDriverStatusQuiet(void) { return startup_quiet; }
static void setStartupDriverStatusQuiet(int quiet) { startup_quiet = quiet; }
static void dashLoadingBegin(const char *t) { (void)t; }
static void dashLoadingStatus(const char *t,int d,int n) { (void)t;(void)d;(void)n; }
static void (*drawMsgOverride)(const char *msg);
static void dashLoadingEnd(void) {}
static void dashInputFlush(void) {}
static struct { int Hide_MCMMCE; } config, *setting=&config;
static int boot_show_all_devices = 0;
static int boot_safe_mode = 0;
static int isPcCardCfPath(const char *p) { return p && !strncmp(p, "cf", 2); }
static int isPcCardCfOnline(void) { return 0; }
static int cf_eligible;
static int isPcCardCfEligible(void) { return cf_eligible; }
static int isPcCardCfBusBusy(void) { return 0; }
static int isPcCardCfLoaded(void) { return 0; }
static int getPcCardCfCapacitySectors(u32 *s) { (void)s; return -1; }
static int loadPcCardCfModules(void) { return 0; }
"""
devcode += re.sub(r"^#include[^\n]*\n", "", devices, flags=re.M)
devcode += function(read("src/dash_hdd.c"), "static int partitionUdpfsReady(")
devcode += library_icon
# Compile the browser's real root-list assembly to catch duplicate VMCs and capacity loss.
browser = read("src/dash_browser.c")
a = browser.index('		fb.ndevs = dashDevicesList(')
b = browser.index('\n\t/* drivers and the HDD partition list', a)
root_body = browser[a:b].rstrip()
assert root_body.endswith('}')
devcode += r"""
static struct { DashDevice devs[DASH_MAX_DEVICES];char dir[1];int n,ndevs,hidden_slots,loading,sel,top;float sel_anim; } fb;
"""
devcode += "static float dashGfxViewportHeight(void) { return 448.0f; }\n"
for macro in ("DASH_FOOTER_INSET", "DASH_FOOTER_Y", "DASH_PANE_B", "DASH_PANE_STATUS_H", "DASH_LIST_ROW_H"):
    devcode += re.search(r"^#define " + macro + r" .+$", read("include/dash_internal.h"), re.M).group() + "\n"
devcode += re.search(r"^#define FB_ROWS .+$", browser, re.M).group() + "\n"
devcode += (root / "include/list_scroll.h").read_text() + "\n"
devcode += function(browser, "static void revealSelection(")
devcode += "static void openRoot(const char *select) {\n" + root_body[:-1] + "}\n"
devcode += r"""
#define MAX_PATH 1025
#define DASH_TOAST_INFO 1
#define DASH_TOAST_WARN 2
static int root_opens,insert_prompts,driver_starts;
static char opened_card[MAX_PATH];
static void dashModalMessage(int icon,const char *title,const char *body,const char *detail) {
    (void)icon;(void)title;(void)body;(void)detail;insert_prompts++;
}
static int browserStartDevice(const DashDevice *device) { (void)device;driver_starts++;return 0; }
static char last_warning[96];
static void dashToast(int kind,const char *msg) {
    if(kind==DASH_TOAST_WARN) snprintf(last_warning,sizeof(last_warning),"%s",msg);
    insert_prompts++;
}
static void openDir(const char *path,const char *select) {
    if(!path[0]) { opened_card[0]=0;fb.sel=0;openRoot(select);return; }
    root_opens++;snprintf(opened_card,sizeof(opened_card),"%s",path);
}
"""
devcode += function(browser, "static void browserRefreshDevices(")
activation = function(browser, "static void activate(void)")
a = activation.index("\tif (fb.dir[0] == '\\0') {")
b = activation.index("\tif (fb.loading ||", a)
devcode += 'static void activateRoot(void) { char path[MAX_PATH];\n' + activation[a:b] + '}\n'
devcode += r"""
static int state(const char *mount) {
    DashDevice ds[DASH_MAX_DEVICES]; int n=dashDevicesList(ds,DASH_MAX_DEVICES);
    for(int i=0;i<n;i++) if(!strcmp(ds[i].mount,mount)) return ds[i].state;
    return -1;
}
static int result;
static void done(const char *m,int ok,void *u) { (void)m;(void)u; result=ok; }
static void probe(const char *m) {
    DashDevice d={0}; strcpy(d.mount,m); strcpy(d.name,"test");
    assert(dashDevicesStart(&d,done,NULL)==0);
}
int main(void) {
    for(int reverse=0;reverse<2;reverse++) {
        mc_present[0]=mc_present[1]=1;mc_types[0]=reverse?2:1;mc_types[1]=reverse?1:2;
        mc_free[0]=reverse?4096:7;mc_free[1]=reverse?7:4096;
        openRoot("mc1:/");
        int selected=fb.sel;float animation=fb.sel_anim;
        for(int port=0;port<2;port++) {
            int before_opens=opens,before_loads=loads;
            mc_present[port]=0;dashDevicesRefreshMemoryCards(fb.devs,fb.ndevs);
            assert(fb.devs[port].state==DASH_DEV_ABSENT&&fb.devs[1-port].state==DASH_DEV_READY);
            mc_present[port]=1;dashDevicesRefreshMemoryCards(fb.devs,fb.ndevs);
            assert(fb.devs[port].state==DASH_DEV_READY);
            assert(!strcmp(fb.devs[port].status,mc_types[port]==1?"PS1 memory card":"PS2 memory card"));
            assert(fb.sel==selected&&fb.sel_anim==animation&&opens==before_opens&&loads==before_loads);
            for(int cached=0;cached<4;cached++) {
                DashDevice stale=fb.devs[port];stale.state=cached;
                fb.devs[port]=stale;fb.sel=port;activateRoot();
                assert(!strcmp(opened_card,stale.browse)&&!insert_prompts&&!driver_starts);
            }
            fb.sel=selected;dashDevicesRefreshMemoryCards(fb.devs,fb.ndevs);
        }
    }
    assert(root_opens==16);
    mc_types[0]=mc_types[1]=2;mc_free[0]=mc_free[1]=1024;
    puts("PASS: mixed-card row snapshots refresh after reinsertion without rebuilding navigation or issuing device I/O");
    /* An initial lazy USB load is discovery, not an attach/failure sound.
     * A missing second unit must not negate any other usable USB unit. */
    for(int unit=0;unit<10;unit++) {
        usb_loaded=usb_mask=0; device_sound_count=0;
        mc_present[0]=mc_present[1]=0;
        dashDevicesInit(); dashDevicesPoll();
        now_ms+=DEV_HOTPLUG_SETTLE_MS; dashDevicesPoll();
        assert(dev_hotplug_armed && device_sound_count==0);
        usb_mask=1<<unit;
        probe("usb:"); assert(result);
        int updates=device_view_updates;
        dashDevicesPoll();
        assert(device_sound_count==0 && device_view_updates==updates+1);
        assert(dashDevicePathReady("usb:/"));
        char path[8]; snprintf(path,sizeof(path),"usb%d:/",unit);
        assert(dashDevicePathReady(path));
        /* Losing another unit or changing its number is still usable USB. */
        usb_mask|=1<<((unit+1)%10); dashDevicesPoll();
        device_sound_count=0;
        usb_mask=1<<unit; updates=device_view_updates; dashDevicesPoll();
        assert(device_sound_count==0 && device_view_updates==updates+1);
        /* Removing the last drive still produces a real disconnect. */
        usb_mask=0; dashDevicesPoll();
        assert(device_sound_count==1 && device_sounds[0]==DASH_SND_DISCONNECT);
        device_sound_count=0;
        usb_mask=1<<unit; dashDevicesPoll();
        assert(device_sound_count==1 && device_sounds[0]==DASH_SND_CONNECT);
    }
    /* Memory-card removal remains audible while USB is present. */
    device_sound_count=0; mc_present[0]=1; dashDevicesPoll();
    assert(device_sound_count==1 && device_sounds[0]==DASH_SND_CONNECT);
    device_sound_count=0; mc_present[0]=0; dashDevicesPoll();
    assert(device_sound_count==1 && device_sounds[0]==DASH_SND_DISCONNECT);
    /* Unloading the driver also clears its discovery baseline. */
    usb_loaded=0; dashDevicesPoll(); device_sound_count=0;
    usb_loaded=1; usb_mask=1; dashDevicesPoll();
    assert(device_sound_count==0);
    /* A fresh boot/reset baseline silently absorbs delayed discovery. */
    dashDevicesResetBaseline(); usb_mask=0; dashDevicesPoll();
    usb_mask=2; dashDevicesPoll(); assert(device_sound_count==0);
    now_ms+=DEV_HOTPLUG_SETTLE_MS; dashDevicesPoll();
    usb_mask=0; dashDevicesPoll();
    assert(device_sound_count==1 && device_sounds[0]==DASH_SND_DISCONNECT);
    puts("PASS: silent lazy USB discovery for any unit, usable-USB disconnect suppression, real last-drive and memory-card hotplug sounds");
    usb_mask=usb_loaded=usb_scan_calls=0; device_sound_count=0;
    /* An absent/late USB disk must never reset unrelated IOP services. */
    strcpy(LaunchElfBootDir,"mc0:/BOOT/"); resident=63; usb_loaded=1;
    unsigned int gen=reset_generation;
    probe("usb:"); probe("usb:");
    assert(!result && reset_generation==gen && resident==63);
    /* With neither port mounted we must not hit a blocking IOP RPC twenty
     * times; the production probe is limited to four scans per request. */
    assert(usb_scan_calls==8);
    usb_scan_calls=0;
    usb_mask=1; usb_media_ready=now_ms+1800; probe("usb:");
    assert(result && reset_generation==gen && resident==63);
    assert(usb_scan_calls==4); /* preserve late-media acceptance */
    usb_scan_calls=0;
    usb_mask=1; usb_media_ready=0; usb_second_ready=now_ms+1000;
    probe("usb:");
    assert(result && usb_mask==3 && now_ms>=usb_second_ready);
    assert(usb_scan_calls==3); /* second device can arrive a second later */
    usb_scan_calls=0;
    usb_mask=1; usb_second_ready=0;
    probe("usb:"); assert(result && usb_scan_calls==3);
    usb_scan_calls=0;
    usb_second_ready=0;
    usb_media_ready=0; usb_mask=0;
    dashDevicesInit(); resident=63;
    const char *mounts[]={"hdd0:","ata0:","mx4sio:","mmce0:","mmce1:","udpfs:"};
    /* Resident drivers on an empty setup must not claim that storage exists. */
    for(int i=0;i<6;i++) assert(state(mounts[i])==DASH_DEV_PROBE);
    assert(loads==0 && opens==0);
    for(int i=0;i<6;i++) {
        probe(mounts[i]); assert(!result && state(mounts[i])==DASH_DEV_ABSENT);
        assert(isPathDeviceStackLoaded(mounts[i]));
        assert(!dashDevicePathReady(mounts[i]));
    }
    media=S_MMCE1; probe("mmce1:");
    assert(result && state("mmce1:")==DASH_DEV_READY && state("mmce0:")==DASH_DEV_ABSENT);
    media=63;
    for(int i=0;i<6;i++) { probe(mounts[i]); assert(result && state(mounts[i])==DASH_DEV_READY); }
    assert(closes>0); /* fd zero and empty roots are valid */
    reset_generation++; resident=0;
    for(int i=0;i<6;i++) assert(state(mounts[i])==DASH_DEV_PROBE);
    /* Observe a reboot performed by loading the target, before recording it. */
    reset_on_load=1; probe("mmce1:"); assert(result && state("mmce1:")==DASH_DEV_READY);
    /* BDM first-open settles without exhausting IO handles or busy spinning. */
    delayed_ata=now_ms+300; probe("ata0:"); assert(result && now_ms>=delayed_ata);
    failed_load=1; probe("udpfs:"); assert(!result && state("udpfs:")==DASH_DEV_ABSENT);
    failed_load=0;
    reset_generation++; resident=S_MMCE0|S_MMCE1;
    strcpy(LaunchElfBootDir,"mmce1:/BOOT/"); dashDevicesInit();
    assert(state("mmce1:")==DASH_DEV_READY && state("mmce0:")==DASH_DEV_PROBE);
    strcpy(LaunchElfBootDir,"usb0:/BOOT/"); strcpy(LaunchElfDir,"mc0:/SYS-CONF/");
    mc_present[0]=-1; assert(!dashMcPresent(0));
    mc_present[0]=1; assert(dashMcPresent(0));
    DashDevice ds[DASH_MAX_DEVICES]; dashDevicesList(ds,DASH_MAX_DEVICES);
    assert(strstr(ds[0].detail,"1.00 MB free"));
    int before=opens; dashDevicesList(ds,DASH_MAX_DEVICES); assert(opens==before);
    /* Listing unloaded/absent devices must preserve the lazy entry points
     * without starting drivers or probing filesystem roots. */
    reset_generation++; resident=media=usb_loaded=usb_mask=0;
    mc_present[0]=mc_present[1]=0;
    before=opens; int before_loads=loads;
    openRoot("hdd0:/");
    int all=fb.ndevs, polls=mc_polls;
    config.Hide_MCMMCE=1;
    browserRefreshDevices(0);
    assert(fb.ndevs==all-4 && !strcmp(fb.devs[fb.sel].browse,"hdd0:/") && mc_polls==polls);
    assert(state("mc0:")==-1 && state("mmce0:")==-1 && state("mc1:")==-1 && state("mmce1:")==-1);
    assert(state("mx4sio:")==DASH_DEV_PROBE);
    vmcMounted[0]=1;assert(state("vmc0:")==DASH_DEV_READY);vmcMounted[0]=0;
    mc_present[0]=1;
    io_busy=1;browserRefreshDevices(1);io_busy=0;
    parked=1;browserRefreshDevices(1);parked=0;
    assert(fb.ndevs==all-4 && mc_polls==polls);
    browserRefreshDevices(1);
    assert(fb.ndevs==all-2 && mc_polls==polls+1 && !strcmp(fb.devs[fb.sel].browse,"hdd0:/"));
    assert(state("mc0:")==DASH_DEV_READY && state("mmce0:")==DASH_DEV_PROBE && state("mc1:")==-1);
    mc_present[0]=0;mc_present[1]=1;browserRefreshDevices(0);
    assert(!strcmp(fb.devs[0].browse,"mc1:/") && !strcmp(fb.devs[fb.sel].browse,"hdd0:/"));
    assert(state("mc0:")==-1 && state("mmce0:")==-1 && state("mmce1:")==DASH_DEV_PROBE);
    mc_present[0]=-1;mc_present[1]=-2;browserRefreshDevices(0);
    assert(fb.ndevs==all && state("mc0:")==DASH_DEV_BUSY && state("mc1:")==DASH_DEV_BUSY);
    mc_present[0]=mc_present[1]=0;boot_show_all_devices=1;browserRefreshDevices(1);
    assert(fb.ndevs==all && state("mc1:")==DASH_DEV_ABSENT && state("mmce0:")==DASH_DEV_PROBE);
    boot_show_all_devices=0;browserRefreshDevices(0);assert(fb.ndevs==all-4);
    config.Hide_MCMMCE=0;browserRefreshDevices(0);assert(fb.ndevs==all);
    assert(state("usb:")==DASH_DEV_PROBE);
    assert(state("hdd0:")==DASH_DEV_PROBE);
    assert(state("mmce0:")==DASH_DEV_PROBE);
    assert(state("mx4sio:")==DASH_DEV_PROBE);
    assert(state("mc0:")==DASH_DEV_ABSENT);
    assert(opens==before && loads==before_loads);
    probe("mx4sio:"); assert(!result);
    before=opens; before_loads=loads;
    assert(state("mx4sio:")==DASH_DEV_ABSENT); /* still listed after failure */
    assert(opens==before && loads==before_loads);
    /* Disk units have separate probe results, and starting unit 1 probes unit 1. */
    media=63;resident=0;reset_generation++;absent_hdd_units=1;absent_ata_units=2;
    probe("hdd0:");assert(!result && state("hdd0:")==DASH_DEV_ABSENT);
    probe("hdd1:");assert(result && !strcmp(last_open,"hdd1:") && state("hdd1:")==DASH_DEV_READY);
    assert(state("hdd0:")==DASH_DEV_ABSENT);
    probe("ata0:");assert(result && state("ata0:")==DASH_DEV_READY);
    probe("ata1:");assert(!result && !strcmp(last_open,"ata1:/") && state("ata1:")==DASH_DEV_ABSENT);
    assert(state("ata0:")==DASH_DEV_READY && state("hdd1:")==DASH_DEV_READY);
    absent_hdd_units=absent_ata_units=0;resident=0;reset_generation++;
    dashDevicesStartForPath("hdd1:/APPS/");assert(!strcmp(last_open,"hdd1:"));
    dashDevicesStartForPath("ata1:/APPS/");assert(!strcmp(last_open,"ata1:/"));
    /* PSX exposes the PS2-side APA root separately from the recorder. */
    console_is_PSX=1;boot_show_all_devices=0;resident=0;reset_generation++;media=S_HDD;
    assert(state("hdd0:")==DASH_DEV_PROBE && state("dvr_hdd0:")==DASH_DEV_PROBE);
    assert(state("xfrom0:")==DASH_DEV_PROBE && state("hdd1:")==-1 && state("ata0:")==-1);
    probe("hdd0:");assert(result && !strcmp(last_open,"hdd0:") && dashDevicePathReady("hdd0:/"));
    hide_hdd0=1;assert(state("hdd0:")==-1 && state("dvr_hdd0:")==DASH_DEV_PROBE);
    openRoot("xfrom0:/");
    assert(!strcmp(fb.devs[fb.sel].browse,"xfrom0:/"));
    activateRoot(); /* The mock driver remains unavailable. */
    assert(!strcmp(last_warning,flashStartupError()) && !opened_card[0]);
    hide_hdd0=console_is_PSX=0;
    assert(state("xfrom0:")==-1 && state("dvr_hdd0:")==-1);
    /* Host starts on the UI thread, including a change from another network mode. */
    resident=S_UDPFS;media=S_HOST;reset_on_type=S_HOST;
    unsigned int host_gen=reset_generation;
    dashDevicesStartForPath("host:/APPS/");
    assert(reset_generation==host_gen+1 && (resident&S_HOST) && !(resident&S_UDPFS));
    before_loads=loads;dashDevicesStartForPath("host:/APPS/");assert(loads==before_loads);
    resident=media=0;reset_generation++;probe("host:");assert(!result);
    /* Every supported storage root fits, including ten USB units and both VMCs. */
    usb_loaded=usb_snapshot_valid=1;usb_mask=0x3ff;cf_eligible=boot_show_all_devices=1;
    vmcMounted[0]=vmcMounted[1]=1;
    before=opens;before_loads=loads;
    openRoot("vmc1:/");
    assert(fb.ndevs==27 && fb.ndevs<DASH_MAX_DEVICES);
    assert(!strcmp(fb.devs[fb.sel].browse,"vmc1:/"));
    assert(fb.sel>=fb.top && fb.sel<fb.top+FB_ROWS && fb.sel_anim==(float)fb.sel);
    for(int i=0;i<fb.ndevs;i++) for(int j=i+1;j<fb.ndevs;j++)
        assert(strcmp(fb.devs[i].browse,fb.devs[j].browse));
    for(int i=0;i<fb.ndevs;i++)
        assert(strcmp(fb.devs[i].browse,"TOOLS/"));
    assert(opens==before && loads==before_loads);
    puts("PASS: both HDD units probe independently; every root fits without duplicate VMCs or enumeration IO");
    /* Configured-folder menus and root pickers must use the same artwork
     * as every device the File Browser model exposes, including PSX/CF. */
    for(int all=0;all<2;all++) for(int psx=0;psx<2;psx++) {
        boot_show_all_devices=all; console_is_PSX=psx;
        int count=dashDevicesList(ds,DASH_MAX_DEVICES);
        for(int i=0;i<count;i++) assert(dashLibDeviceIcon(ds[i].mount)==ds[i].icon);
    }
    assert(dashLibDeviceIcon("mmce:/APPS")==DI_MICROSD);
    assert(dashLibDeviceIcon("mx4sio:/APPS")==DI_MICROSD);
    puts("PASS: configured-folder and picker device icons match the File Browser model across all roots");
    puts("PASS: driver-only/failed/empty/late roots, lazy device entries, MMCE units, reboot invalidation, boot source, no draw IO");
    /* Offline first attempt: cache the result without rebooting. A server
     * appearing later is not enough to repair this resident test ministack. */
    reset_generation++;resident=media=0;
    unsigned int udp_gen=reset_generation;
    int before_reloads=udpfs_reloads;
    probe("udpfs:");
    assert(!result && state("udpfs:")==DASH_DEV_ABSENT && (resident&S_UDPFS));
    assert(reset_generation==udp_gen && udpfs_reloads==before_reloads);
    media=S_UDPFS;assert(fileXioDopen("udpfs:/")<0);
    before=opens;before_loads=loads;
    for(int i=0;i<10;i++) assert(state("udpfs:")==DASH_DEV_ABSENT);
    assert(opens==before && loads==before_loads && udpfs_reloads==before_reloads);
    /* Backing out before background IO drains must not start a retry. */
    DashDevice retry={0};strcpy(retry.mount,"udpfs:");strcpy(retry.name,"Network");
    worker_allowed=0;
    assert(dashDevicesStart(&retry,done,NULL)==-1);
    assert(reset_generation==udp_gen && udpfs_reloads==before_reloads && opens==before);
    worker_allowed=1;reset_refused=1;probe("udpfs:");
    assert(!result && reset_generation==udp_gen && opens==before);
    assert(state("udpfs:")==DASH_DEV_ABSENT && udpfs_reloads==before_reloads+1);
    reset_refused=0;probe("udpfs:");
    assert(result && reset_generation==udp_gen+1 && udpfs_reloads==before_reloads+2);
    assert(udpfs_server_seen && state("udpfs:")==DASH_DEV_READY && dashDevicePathReady("udpfs:/"));
    /* Rechecking a healthy connection reuses it. Each failed explicit retry
     * does at most one reboot; enumeration never retries on its own. */
    udp_gen=reset_generation;before_reloads=udpfs_reloads;probe("udpfs:");
    assert(result && reset_generation==udp_gen && udpfs_reloads==before_reloads);
    media=0;probe("udpfs:");assert(!result && reset_generation==udp_gen);
    probe("udpfs:");assert(!result && reset_generation==udp_gen+1);
    before_reloads=udpfs_reloads;reset_generation++;resident=0;media=S_UDPFS;
    udp_gen=reset_generation;probe("udpfs:");
    assert(result && reset_generation==udp_gen && udpfs_reloads==before_reloads);
    /* HDD Manager must notice a dead session even while both modules are
     * resident. The retry restores APA/PFS even when the server stays down. */
    reset_generation++;resident=0;media=S_HDD|S_UDPFS;
    udp_gen=reset_generation;
    assert(partitionUdpfsReady() && reset_generation==udp_gen);
    assert(state("hdd0:")==DASH_DEV_READY && state("udpfs:")==DASH_DEV_READY);
    udpfs_server_seen=0;
    assert(partitionUdpfsReady() && reset_generation==++udp_gen);
    assert((resident&(S_UDPFS|S_HDD))==(S_UDPFS|S_HDD));
    media=S_HDD;
    assert(!partitionUdpfsReady() && reset_generation==++udp_gen);
    assert(state("udpfs:")==DASH_DEV_ABSENT && state("hdd0:")==DASH_DEV_READY);
    media=S_HDD|S_UDPFS;worker_allowed=0;before=opens;
    assert(!partitionUdpfsReady() && reset_generation==udp_gen && opens==before);
    worker_allowed=1;reset_refused=1;
    assert(!partitionUdpfsReady() && reset_generation==udp_gen && opens==before);
    reset_refused=0;
    assert(partitionUdpfsReady() && reset_generation==++udp_gen);
    dashDevicesUdpfsUnavailable();
    assert(state("udpfs:")==DASH_DEV_ABSENT && reset_generation==udp_gen);
    assert(partitionUdpfsReady() && reset_generation==++udp_gen);
    puts("PASS: partition transfers reconnect stale UDPFS once, reload HDD even offline and respect cancelled/refused resets");
    puts("PASS: offline UDPFS stays selectable; explicit retry reloads after failure, respects worker/reset refusal, reuses healthy sessions and forgets failures after reboot");
}
"""

compiler = shutil.which("gcc") or shutil.which("clang")
if not compiler:
    raise SystemExit("Host gcc or clang required")
failures = []
waitcode = common + r"""
enum { PAD_STATE_STABLE=1, PAD_STATE_FINDCTP1=2, PAD_STATE_DISCONN=0 };
static int states[2]={3,3}, state_reads;
static int padGetState(int p,int s) {
    (void)s;
    if (states[p] == 3 && ++state_reads >= 4)
        return PAD_STATE_STABLE;
    return states[p];
}
static void padStateInt2String(int s,char *out) { (void)s; out[0]=0; }
static void DelayThread(int us) { now_ms+=us/1000; }
"""
waitcode += function(pad, "void waitPadReady(") + function(pad, "void waitAnyPadReady(")
waitcode += r"""
int main(void) {
    int start = now_ms;
    waitPadReady(0,0); assert(now_ms == start + 3 && state_reads == 4);
    start = now_ms; state_reads = 0;
    waitAnyPadReady(); assert(now_ms == start + 1 && state_reads == 4);

    start = now_ms;
    states[0] = PAD_STATE_DISCONN;
    waitAnyPadReady(); assert(now_ms == start);
    states[0] = PAD_STATE_STABLE;
    waitPadReady(0,0); assert(now_ms == start);
    states[0] = PAD_STATE_FINDCTP1;
    waitPadReady(0,0); assert(now_ms == start);
    puts("PASS: controller waits yield during negotiation and accept ready or disconnected states");
}
"""
art = read("src/dash_art.c")
themecode = common + r"""
#include <stdlib.h>
#define ART_SLOTS 8
#define THEME_SLOTS 8
#define DASH_PATH_MAX 256
#define DASH_JOB_THEME 1
#define DASH_JOB_VISIBLE 2
typedef int GSTEXTURE;
enum { TS_EMPTY,TS_LOADED,TS_MISSING,TS_LOADING };
typedef struct { char path[256]; GSTEXTURE tex; int state,gen,max_w,max_h; } ThemeSlot;
typedef struct { char path[256]; int slot,gen,max_w,max_h; } ThemeTexJob;
static ThemeSlot theme_slots[THEME_SLOTS];
static int loading=1, submitted, foreground_io;
static int dashIoBusy(void) {return foreground_io;}
static void *submitted_arg;
static int dashLoadingActive(void) { return loading; }
static int isPathDeviceStackLoaded(const char *p) { (void)p; return 1; }
static void dashStrCopy(char *d,const char *s,int n) { snprintf(d,n,"%s",s); }
static void themeTexRun(void *a) { (void)a; }
static void themeTexDone(void *a) { (void)a; }
static int dashWorkerSubmit(const char *s,int f,void (*r)(void *),void (*d)(void *),void *a) {
    (void)s;(void)f;(void)r;(void)d; submitted++; submitted_arg=a; return 1;
}
"""
themecode += function(art, "GSTEXTURE *dashThemeTextureFile(")
themecode += r"""
int main(void) {
    assert(!dashThemeTextureFile("mc0:/THEME/new.png",64,64) && !submitted);
    strcpy(theme_slots[0].path,"mc0:/THEME/cached.png"); theme_slots[0].state=TS_LOADED; theme_slots[0].max_w=theme_slots[0].max_h=64;
    assert(dashThemeTextureFile("mc0:/THEME/cached.png",64,64)==&theme_slots[0].tex);
    loading=0;foreground_io=1;
    assert(!dashThemeTextureFile("mc0:/THEME/new.png",64,64) && !submitted);
    assert(dashThemeTextureFile("mc0:/THEME/cached.png",64,64)==&theme_slots[0].tex);
    foreground_io=0;assert(!dashThemeTextureFile("mc0:/THEME/new.png",64,64) && submitted==1);
    free(submitted_arg);
    puts("PASS: loading overlays use cached theme textures and defer new IO until loading ends");
}
"""
dialogcode = common + r"""
#define LNG(x) (x)
#define FONT_WIDTH 8
#define FONT_HEIGHT 16
#define SCREEN_WIDTH 640
#define SCREEN_HEIGHT 448
enum { FALSE,TRUE, COLOR_BACKGR,COLOR_FRAME,COLOR_TEXT, LEFT_CUR=0x10b };
enum { PAD_LEFT=128,PAD_RIGHT=32,PAD_UP=16,PAD_DOWN=64,PAD_CROSS=16384,PAD_CIRCLE=8192 };
static struct {u64 color[8];} config,*setting=&config;
static int swapKeys,new_pad,polls,direction,action,chord,cursors,rendered,box_left,box_right;
static const char *OK="OK",*CANCEL="Cancel";
static struct {int x,w,icon;} labels[4];
static int (*ynDialogOverride)(const char *);
static void waitPadReady(int port,int slot) {(void)port;(void)slot;}
static int readpad(void) {
    assert(++polls<=2);
    new_pad=polls==1?direction:action|(chord?direction:0);return 1;
}
static int printXY(const char *s,int x,int y,u64 color,int draw,int extra) {
    (void)y;(void)color;(void)extra;
    int icon=(unsigned char)s[0]==255;
    int w=icon?2*FONT_WIDTH:(int)strlen(s)*FONT_WIDTH;
    if(draw) {
        assert(x>=box_left && x+w<=box_right);
        if(icon || s==OK || s==CANCEL) {
            assert(rendered<4);
            labels[rendered++]=(__typeof__(labels[0])){x,w,icon?s[1]:0};
        }
    }
    return x+w;
}
static void drawPopSprite(u64 c,int x,int y,int r,int b) {
    (void)c;(void)y;(void)b;box_left=x;box_right=r;
}
static void drawFrame(int x,int y,int r,int b,u64 c) {(void)x;(void)y;(void)r;(void)b;(void)c;}
static void drawSprite(u64 c,int x,int y,int r,int b) {(void)c;(void)x;(void)y;(void)r;(void)b;}
static void drawChar(int c,int x,int y,u64 color) {(void)c;(void)x;(void)y;(void)color;cursors++;}
static void drawLastMsg(void) {}
static void drawScr(void) {}
"""
dialogcode += function(read("src/gui.c"), "int ynDialog(")
dialogcode += r"""
static int override_calls;
static int overridden(const char *message) {
    assert(!strcmp(message,"delegated"));override_calls++;return -1;
}
int main(void) {
    const int directions[]={0,PAD_LEFT,PAD_RIGHT,PAD_LEFT|PAD_RIGHT,PAD_UP,PAD_DOWN};
    const char *ok_labels[]={"OK","Proceed with action"};
    const char *cancel_labels[]={"Cancel","Leave without changes"};
    for(int language=0;language<2;language++) {
        OK=ok_labels[language];CANCEL=cancel_labels[language];
        for(swapKeys=0;swapKeys<=1;swapKeys++)
            for(int accept=0;accept<=1;accept++)
                for(chord=0;chord<=1;chord++)
                    for(unsigned i=0;i<sizeof(directions)/sizeof(directions[0]);i++) {
                        direction=directions[i];
                        action=(accept==swapKeys)?PAD_CROSS:PAD_CIRCLE;
                        polls=cursors=rendered=0;
                        assert(ynDialog("Apply this change?\nCheck the details.")==(accept?1:-1));
                        assert(polls==2 && !cursors && rendered==4);
                        assert(labels[0].icon==(swapKeys?'1':'0'));
                        assert(labels[2].icon==(swapKeys?'0':'1'));
                        for(int j=1;j<4;j++)assert(labels[j-1].x+labels[j-1].w<=labels[j].x);
                    }
    }
    ynDialogOverride=overridden;polls=0;
    assert(ynDialog("delegated")==-1 && override_calls==1 && !polls);
    puts("PASS: classic confirmations use direct face buttons, both mappings, D-pad/chord isolation, localized labels and no selection cursor");
}
"""
with tempfile.TemporaryDirectory(prefix="wle-device-input-") as tmp:
    for name, code in (("input", padcode), ("devices", devcode), ("pad-waits", waitcode), ("theme-io", themecode), ("confirmations", dialogcode)):
        source = Path(tmp) / f"{name}.c"
        exe = Path(tmp) / f"{name}.exe"
        source.write_text(code)
        try:
            subprocess.run([compiler, "-std=gnu11", "-O1", str(source), "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=5)
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
            failures.append(name)
if failures:
    raise SystemExit("FAILED: " + ", ".join(failures))
