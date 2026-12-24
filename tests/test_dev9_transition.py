"""Execute shared DEV9/ATA loading and exclusive network session transitions."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "src/init.c").read_text()
yaml = (root / "ps2.yaml").read_text()
clock = (root / "src/dash_clock_sync.c").read_text()
make = (root / "Makefile").read_text()
embed = (root / "embed.make").read_text()
assert "      - WLE_NETMAN_IP\n" in yaml
for module in ("netman", "smap:ps2smap", "ps2ip-nm:ps2ip", "ps2ips_rpc:ps2ips"):
    assert "      - " + module + "\n" in yaml, module
assert "      - smap-ps2ip:ps2smap\n" not in yaml
assert "ps2ips_irx.o" in make and "iop/irx/ps2ips.irx" in embed
assert "have_ps2ips = 0;" in source[source.index("static void clearIopModuleState(void)\n{"):]
assert "have_netman = 0;" in source[source.index("static void clearIopModuleState(void)\n{"):]

def function(name, source=source):
    match = re.search(r"(?:static )?(?:int |void |const char \*)" + name + r"\([^)]*\)\n\{", source)
    assert match, name
    pos = source.index("{", match.start()) + 1
    depth = 1
    while depth:
        depth += (source[pos] == "{") - (source[pos] == "}")
        pos += 1
    return source[match.start():pos] + "\n"

code = r'''
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#define ETH 1
#ifndef TEST_ETH_ONLY
#define UDPFS 1
#endif
#define IPCONF_MAX_LEN (3*16)
#define TRUE 1
#define DPRINTF(...) ((void)0)
typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long long u64;
/* CLOCK_QUERY_DECLARATIONS */
static u64 Timer(void) { return 1000; }
static int query_calls, clock_writes;
static void dashLoadingFrame(const char *text,int done,int total) { (void)text;(void)done;assert(total==SNTP_ATTEMPTS); }
static int sntpQuery(const char *host,SntpSample *out) {
    assert(!strcmp(host,"0.pool.ntp.org"));query_calls++;out->unix_ms=1700000000000ULL;out->received_ms=1000;return SNTP_OK;
}
typedef long long s64;
static int clockSetThisSession;
static int refreshRuntimeClock(s64 t){return t==1700000000LL;}
static int hddInstallLogEnabled(void){return 0;}
static void hddInstallStatus(const char *s,int i,int n){(void)s;(void)i;(void)n;assert(0);}
static int dashLoadingActive(void){return 1;}
static int writePs2Clock(u64 stamp,int automatic) { assert(!automatic&&stamp==1700000000ULL);clock_writes++;return 1; }
static int menuTitleLoadSavedClockSettings(void){return 1;}
static int menuTitleUpdateAsync(int force) { assert(force==1);return 0; }
typedef struct { u32 addr; } DashboardDnsAddress;
static DashboardDnsAddress dns_servers[2];
static const char *dashboard_ip_error;
static int dns_writes, client_result, socket_calls;
static const void *failed_module;
static int failed_id, failed_result;
static char ip[16], netmask[16], gw[16], netConfig[IPCONF_MAX_LEN+64];
static int ip_config_cached;
#define LNG(x) "Network"
#ifdef WLE_NETMAN_IP
static int have_netman;
static u8 netman_irx[1];
static int size_netman_irx=1;
#define BASE_NETWORK_CALLS 4
#else
#define BASE_NETWORK_CALLS 3
#endif
static const DashboardDnsAddress *ps2ipc_dns_getserver(u8 n) { assert(n<2); return &dns_servers[n]; }
static void ps2ipc_dns_setserver(u8 n, const DashboardDnsAddress *ip) {
    assert(n<2); dns_servers[n]=*ip; dns_writes++;
}
static u8 ps2dev9_irx[1], ata_bd_irx[1];
static int size_ps2dev9_irx=1, size_ata_bd_irx=1;
static u8 ps2ip_irx[1], ps2ips_irx[1], ps2smap_irx[1], ps2host_irx[1], ps2ftpd_irx[1];
static int size_ps2ip_irx=1, size_ps2ips_irx=1, size_ps2smap_irx=1, size_ps2host_irx=1, size_ps2ftpd_irx=1;
static int have_ps2ip, have_ps2ips, have_ps2smap, have_ps2host, have_ps2ftpd, network_calls;
static int client_calls, if_conf_len, have_NetModules;
static unsigned int generation;
#ifdef UDPFS
static int have_udpfs_smap, have_udpfs_ministack, have_udpfs_ioman;
static u8 udpfs_smap_irx[1], udpfs_ministack_irx[1], udpfs_ioman_irx[1];
static int size_udpfs_smap_irx=1, size_udpfs_ministack_irx=1, size_udpfs_ioman_irx=1;
static char ministack_ip[32];
#endif
static int console_is_PSX, have_Flash_modules, extflash_loaded, xfromman_loaded, xfromserv_loaded;
int loadFlashModules(void);
static int power_calls, flash_calls, bind_calls, bind_result, binding_reset;
static char flash_start_error[64];
static u8 extflash_irx[1], xfromman_irx[1], xfromserv_irx[1];
static int size_extflash_irx=1, size_xfromman_irx=1, size_xfromserv_irx=1;
#define MC_TYPE_MC 0
static int hide_hdd_ata_devices=-1;
static char ROMVER_data[16]="0190AC20030623";
static void uLE_InitializeRegion(void) {}
int shouldHideHddAtaDevices(void);
static char if_conf[IPCONF_MAX_LEN];
/* NETWORK_MODE_DECLARATIONS */
/* RUNTIME_IP_CONFIGURATION */
static int ps2dev9_loaded, have_ps2dev9, have_ata_bd;
static int cf_owned, allow_reset, resets, bdm_live, bdm_ok, bdm_calls, ata_calls, dev9_calls, settle_calls;
static int module_id=1, module_result;
static int pcCardCfOwnsBus(void) { return cf_owned; }
#ifdef UDPFS
static unsigned int getIopResetGeneration(void) { return generation; }
#endif
static void showLoadingModulesMsg(const char *name) { (void)name; }
static int core_ready, usb_live, hdd_prepared, storage_calls, mc_poll_pending, mc_drain_calls;
#ifdef DVRP
static int have_DVRP_HDD_modules;
static int loadDVRPHddModules(void) {
    assert(console_is_PSX && hdd_prepared && !have_ps2ftpd);
    return have_DVRP_HDD_modules=1;
}
#endif
static void ensureCoreIoStackReady(void) { core_ready=1; }
static void loadUsbModules(void) {
    assert(core_ready && network_stack_mode==NETWORK_STACK_FTP && !have_ps2ftpd);
    usb_live=1;storage_calls++;
}
static int loadHddModules(void) {
    assert(!shouldHideHddAtaDevices());
    assert(core_ready && network_stack_mode==NETWORK_STACK_FTP && !have_ps2ftpd);
    hdd_prepared=1;storage_calls++;return 0; /* Absent HDD must not block FTP. */
}
#ifdef EXFAT
#define FTP_STORAGE_CALLS 3
static int loadAtaModules(void) {
    assert(!shouldHideHddAtaDevices());
    assert(core_ready && network_stack_mode==NETWORK_STACK_FTP && !have_ps2ftpd);
    storage_calls++;return 0;
}
#else
#define FTP_STORAGE_CALLS 2
#endif
static void filerRootMcPollIdle(void) { mc_poll_pending=0;mc_drain_calls++; }
static void setupPowerOff(void) { power_calls++; }
static int xfromReset(void) { binding_reset=1;return 0; }
static int xfromInit(int type) {
    assert(type==MC_TYPE_MC && xfromserv_loaded && binding_reset);
    binding_reset=0;bind_calls++;return bind_result;
}
static void getIpConfig(void) { assert(ip_config_cached);refreshIpConfigRuntimeState(); }
static int ps2ip_init(void) {
    /* Binding without this IOP RPC server can wait forever on hardware. */
    assert(have_ps2ip && have_ps2smap && have_ps2ips);
    client_calls++; return client_result;
}
static void resetRuntimeDeviceState(int show) {
    assert(show == TRUE); resets++;
    if (allow_reset) {
        generation++;have_NetModules=0;core_ready=usb_live=hdd_prepared=0;
#ifdef UDPFS
        have_udpfs_smap=have_udpfs_ministack=have_udpfs_ioman=0;
#endif
        have_ps2dev9=ps2dev9_loaded=have_ata_bd=bdm_live=0;
        have_ps2ip=have_ps2ips=have_ps2smap=have_ps2host=have_ps2ftpd=0;
        network_stack_mode=0;
        memset(dns_servers,0,sizeof(dns_servers));
#ifdef WLE_NETMAN_IP
        have_netman=0;
#endif
    }
}
static int loadBdmCoreModules(void) { bdm_calls++; bdm_live=bdm_ok; return bdm_live; }
static int SifExecModuleBuffer(const void *module, int size, int len, const void *args, int *ret) {
    assert(size==1);
#ifdef UDPFS
    if(module==udpfs_ministack_irx) {
        assert(len==(int)strlen(args)+1 && len<=(int)sizeof(ministack_ip));
        memcpy(ministack_ip,args,len);
    }
#endif
    if(module==ps2ip_irx) {
#ifdef WLE_NETMAN_IP
        assert(have_netman && have_ps2smap && len==if_conf_len && args==if_conf);
#else
        assert(!len && !args);
#endif
    }
    if(module==ps2smap_irx) {
#ifdef WLE_NETMAN_IP
        assert(have_netman && !len && !args);
#else
        assert(have_ps2ip && len==if_conf_len && args==if_conf);
#endif
    }
#ifdef WLE_NETMAN_IP
    if(module==netman_irx) assert(!have_ps2ip && !have_ps2smap && !len && !args);
#endif
    if (module==ata_bd_irx) { assert(ps2dev9_loaded && have_ps2dev9); ata_calls++; if (!bdm_live) return -1; }
    else if (module==ps2dev9_irx) dev9_calls++;
    else if (module==extflash_irx || module==xfromman_irx || module==xfromserv_irx) {
        assert(ps2dev9_loaded && !have_Flash_modules);
        assert(module==(!extflash_loaded?extflash_irx:!xfromman_loaded?xfromman_irx:xfromserv_irx));
        assert(!xfromserv_loaded);
        flash_calls++;
    }
    else {
        if(module==ps2ips_irx) {
            assert(have_ps2ip && have_ps2smap);
            socket_calls++;
        }
        network_calls++;
    }
    if(module==ps2ftpd_irx) {
        int unsupported=shouldHideHddAtaDevices();
        assert(core_ready && usb_live && !!hdd_prepared==!unsupported && !mc_poll_pending);
        assert(mc_drain_calls>0);
        assert(args && !strcmp(args,"-anonymous"));
        int offset=strlen(args)+1;
        if(unsupported) {
            assert(len>offset && !strcmp((const char *)args+offset,"-no-hdd"));
            offset+=sizeof("-no-hdd");
        }
#ifdef DVRP
        if(console_is_PSX && !unsupported) {
            assert(have_DVRP_HDD_modules && len>offset && !strcmp((const char *)args+offset,"-dvr"));
            offset+=sizeof("-dvr");
        }
#endif
#ifdef XFROM
        if(console_is_PSX && have_Flash_modules) {
            assert(len>offset && !strcmp((const char *)args+offset,"-xfrom"));
            offset+=sizeof("-xfrom");
        }
#endif
        assert(len==offset);
    }
    if(module==failed_module) { *ret=failed_result;return failed_id; }
    *ret=module_result; return module_id;
}
static void pauseAfterAtaBlockDriverLoad(void) { settle_calls++; }
'''
# Preserve the real feature guard: Ethernet-only builds need the gate too.
enum_start = source.rfind("#if", 0, source.index("enum network_stack_mode {"))
enum_lines = []
guard_depth = 0
for line in source[enum_start:].splitlines(keepends=True):
    enum_lines.append(line)
    if re.match(r"\s*#if(?:def|ndef)?\b", line):
        guard_depth += 1
    elif re.match(r"\s*#endif\b", line):
        guard_depth -= 1
        if guard_depth == 0:
            break
code = code.replace("/* NETWORK_MODE_DECLARATIONS */", "".join(enum_lines))
switch_source = function("switchNetworkStack")
switch_pos = source.index(switch_source.rstrip())
switch_guard = source[source.rfind("#if", 0, switch_pos):switch_pos].strip()
code += switch_guard + "\n" + switch_source + "#endif\n"
startup = (root / "src/main_startup.c").read_text()
code = code.replace("/* RUNTIME_IP_CONFIGURATION */",
                    function("refreshIpConfigRuntimeState", startup) + function("updateIpConfigRuntimeState", startup))
code += function("getRomverPrefixNumber", startup)
code += function("shouldHideHddAtaDevices", startup)
for name in ("load_ps2dev9", "loadAtaBlockDriver", "load_ps2ip", "load_ps2host",
             "load_ps2ftpd", "loadNetModules", "isFtpServerRunning", "isFtpNetworkReady", "configureDashboardDns", "dashboardIpNetworkError", "ensureDashboardIpNetworkReady", "flashStartupError", "startFlashDriver", "load_pflash", "loadFlashModules"):
    code += function(name)
code += "#ifdef UDPFS\n"
for name in ("load_udpfs_stack", "load_udpfs", "reloadUdpfsModules"):
    code += function(name)
code += "#endif\n"
# This integration fixture mocks only the query; the packet/elapsed-time path
# is exercised by test_clock_sync.py against the production socket functions.
sample_end = clock.index("} SntpSample;") + len("} SntpSample;")
sample = clock[clock.rfind("typedef struct", 0, sample_end):sample_end] + "\n"
status_start = clock.index("enum {", sample_end)
query_types = sample + clock[status_start:clock.index("};", status_start) + 2] + "\n"
for constant in ("SNTP_ATTEMPTS",):
    query_types += re.search(r"^#define " + constant + r" .+$", clock, re.M).group() + "\n"
code = code.replace("/* CLOCK_QUERY_DECLARATIONS */", query_types)
code += function("sntpStatusText", clock)
code += function("syncInternetClock", clock)
code += function("dashClockSyncInternet", clock)
code += r'''
static void reset(void) {
    ps2dev9_loaded=have_ps2dev9=have_ata_bd=cf_owned=resets=bdm_live=0;
    bdm_calls=ata_calls=dev9_calls=settle_calls=module_result=0;
    allow_reset=bdm_ok=module_id=1;
    have_ps2ip=have_ps2ips=have_ps2smap=have_ps2host=have_ps2ftpd=network_calls=client_calls=0;
    network_stack_mode=0;generation=0;have_NetModules=0;
#ifdef UDPFS
    have_udpfs_smap=have_udpfs_ministack=have_udpfs_ioman=0;
#endif
    client_result=socket_calls=dns_writes=query_calls=clock_writes=0;
    strcpy(ip,"192.168.1.10");strcpy(netmask,"255.255.255.0");
#ifdef WLE_NETMAN_IP
    have_netman=0;
#endif
    failed_module=NULL;failed_id=-1;failed_result=0;
    dashboard_ip_error=NULL;core_ready=usb_live=hdd_prepared=storage_calls=mc_drain_calls=0;mc_poll_pending=1;
    memset(dns_servers,0,sizeof(dns_servers));
    strcpy(gw,"192.168.1.1");updateIpConfigRuntimeState();
    console_is_PSX=have_Flash_modules=extflash_loaded=xfromman_loaded=xfromserv_loaded=0;
    power_calls=flash_calls=bind_calls=bind_result=binding_reset=0;
    strcpy(ROMVER_data,"0190AC20030623");hide_hdd_ata_devices=-1;
}
static int startNetworkMode(int mode) {
    switch(mode) {
        case NETWORK_STACK_FTP: loadNetModules();return isFtpNetworkReady();
        case NETWORK_STACK_HOST: load_ps2host();return have_ps2host && networkConfigCurrent();
#ifdef UDPFS
        case NETWORK_STACK_UDPFS: return load_udpfs();
#endif
        case NETWORK_STACK_CLIENT: return ensureDashboardIpNetworkReady();
    }
    assert(0);return 0;
}
static void assertOnlyMode(int mode) {
    assert(network_stack_mode==mode);
    assert(!!have_NetModules==(mode==NETWORK_STACK_FTP));
    assert(!!have_ps2ftpd==(mode==NETWORK_STACK_FTP));
    assert(!!have_ps2host==(mode==NETWORK_STACK_HOST));
    assert(!!have_ps2ips==(mode==NETWORK_STACK_CLIENT));
    assert(!!have_ps2ip==(mode!=NETWORK_STACK_UDPFS));
    assert(!!have_ps2smap==(mode!=NETWORK_STACK_UDPFS));
#ifdef UDPFS
    assert(!!have_udpfs_smap==(mode==NETWORK_STACK_UDPFS));
    assert(!!have_udpfs_ministack==(mode==NETWORK_STACK_UDPFS));
    assert(!!have_udpfs_ioman==(mode==NETWORK_STACK_UDPFS));
#endif
}
int main(void) {
    /* ATA reuses resident DEV9 without resetting or loading it again. */
    reset(); have_ps2dev9=ps2dev9_loaded=1; allow_reset=0;
    assert(loadAtaBlockDriver());
    assert(!resets && !dev9_calls && bdm_calls==1 && ata_calls==1 && settle_calls==1);
    /* A cold ATA stack loads DEV9 and BDM before ATA, once per IOP. */
    reset(); assert(loadAtaBlockDriver());
    assert(!resets && dev9_calls==1 && bdm_calls==1 && ata_calls==1 && settle_calls==1);
    assert(loadAtaBlockDriver());
    assert(!resets && dev9_calls==1 && bdm_calls==2 && ata_calls==1 && settle_calls==1);
    /* Internet and ATA share DEV9 and can reuse each other's resident stack. */
    assert(ensureDashboardIpNetworkReady());
    assert(!resets && dev9_calls==1 && have_ata_bd && bdm_live);
    assert(loadAtaBlockDriver() && !resets && dev9_calls==1 && ata_calls==1);
    reset(); assert(ensureDashboardIpNetworkReady());
    assert(loadAtaBlockDriver() && !resets && dev9_calls==1 && bdm_calls==1 && ata_calls==1);
    resetRuntimeDeviceState(TRUE); assert(!have_ata_bd && !ps2dev9_loaded);
    assert(loadAtaBlockDriver() && resets==1 && dev9_calls==2 && bdm_calls==2 && ata_calls==2);
    /* CF ownership, module rejection and BDM failure stop dependent loads. */
    reset(); cf_owned=1; assert(!loadAtaBlockDriver());
    assert(!dev9_calls && !bdm_calls && !ata_calls);
    reset(); module_id=-1; assert(!loadAtaBlockDriver() && !bdm_calls && !ata_calls);
    reset(); module_result=-1; assert(!loadAtaBlockDriver() && !bdm_calls && !ata_calls);
    reset(); bdm_ok=0; assert(!loadAtaBlockDriver() && !ata_calls);
    /* Refused network-mode resets stop dependent service loads. */
    reset(); network_stack_mode=NETWORK_STACK_UDPFS;allow_reset=0;
    load_ps2host(); load_ps2ftpd();
    assert(!ensureDashboardIpNetworkReady() && !network_calls && !dev9_calls && !client_calls);
    char clock_result[160];
    reset(); assert(dashClockSyncInternet(clock_result,sizeof(clock_result)));
    assert(query_calls==1 && clock_writes==1 && strstr(clock_result,"synchronized"));
    assert(dev9_calls==1 && network_calls==BASE_NETWORK_CALLS && client_calls==1 && socket_calls==1);
    /* Repeated clients share resident modules and preserve configured DNS. */
    assert(dns_writes==2 && !memcmp(&dns_servers[0].addr,"\xC0\xA8\x01\x01",4));
    assert(!memcmp(&dns_servers[1].addr,"\x01\x01\x01\x01",4));
    assert(ensureDashboardIpNetworkReady());
    assert(socket_calls==1 && network_calls==BASE_NETWORK_CALLS && dns_writes==2);
    /* Module failures stop before binding, including positive nonresident returns. */
    const void *modules[]={ps2ip_irx,ps2smap_irx,ps2ips_irx,
#ifdef WLE_NETMAN_IP
        netman_irx,
#endif
    };
    const char *errors[]={"PS2IP","SMAP","PS2IPS","NetMan"};
    for(unsigned i=0;i<sizeof(modules)/sizeof(modules[0]);i++) for(int nonresident=0;nonresident<2;nonresident++) {
        reset();failed_module=modules[i];failed_id=nonresident?1:-1;failed_result=nonresident;
        assert(!dashClockSyncInternet(clock_result,sizeof(clock_result)) && !client_calls && !dns_writes);
        assert(!query_calls && !clock_writes && strstr(clock_result,errors[i]));
        assert(strstr(dashboardIpNetworkError(),errors[i]));
        assert(!have_ps2host && !have_ps2ftpd);
        failed_module=NULL;assert(ensureDashboardIpNetworkReady());
        assert(client_calls==1 && socket_calls==(i==2?2:1) && dns_writes==2);
    }
    /* A failed RPC bind is retryable without loading another server. */
    reset();client_result=-1;assert(!ensureDashboardIpNetworkReady());
    assert(strstr(dashboardIpNetworkError(),"connect") && !dns_writes && socket_calls==1);
    client_result=0;assert(ensureDashboardIpNetworkReady() && socket_calls==1 && dns_writes==2);
    /* An IOP reset discards server residency and resolver state. */
    resetRuntimeDeviceState(TRUE);assert(!have_ps2ips);
    assert(ensureDashboardIpNetworkReady() && socket_calls==2 && dns_writes==4);
    /* Fresh static-IP stacks get DNS, but an existing resolver is retained. */
    reset();dns_servers[0].addr=123;assert(ensureDashboardIpNetworkReady() && !dns_writes);
    const char *invalid_gateways[]={"0.0.0.0","999.1.1.1","bad","192.168.1.1oops","224.0.0.1"};
    for(unsigned i=0;i<sizeof(invalid_gateways)/sizeof(invalid_gateways[0]);i++) {
        reset();strcpy(gw,invalid_gateways[i]);assert(ensureDashboardIpNetworkReady());
        assert(!memcmp(&dns_servers[0].addr,"\x01\x01\x01\x01",4));
        assert(!memcmp(&dns_servers[1].addr,"\x08\x08\x08\x08",4));
    }
    reset();cf_owned=1;assert(!ensureDashboardIpNetworkReady());
    assert(strstr(dashboardIpNetworkError(),"CompactFlash") && !network_calls);
    reset();network_stack_mode=NETWORK_STACK_UDPFS;allow_reset=0;assert(!ensureDashboardIpNetworkReady());
    assert(strstr(dashboardIpNetworkError(),"Internet"));
    reset();module_id=-1;assert(!ensureDashboardIpNetworkReady());
    assert(strstr(dashboardIpNetworkError(),"DEV9"));
    /* Storage is prepared in the surviving IOP session and pending card
     * status is drained before the FTP thread can run. An absent HDD is OK. */
    reset();assert(!isFtpServerRunning());
    assert(startNetworkMode(NETWORK_STACK_FTP));
    assert(isFtpServerRunning() && usb_live && hdd_prepared && storage_calls==FTP_STORAGE_CALLS);
    assert(!mc_poll_pending && mc_drain_calls==1);
    assert(startNetworkMode(NETWORK_STACK_FTP) && storage_calls==FTP_STORAGE_CALLS && mc_drain_calls==1);
    /* FTP residency continues to gate MCMAN polling during partial startup. */
    have_NetModules=0;
    assert(isFtpServerRunning() && !isFtpNetworkReady());
    resetRuntimeDeviceState(TRUE);assert(!isFtpServerRunning());
    /* Reuse the actual ROM capability policy, including the early Slim
     * revisions whose ATA support must remain available. USB and Ethernet
     * still start when the console cannot support the HDD/ATA services. */
    const struct { const char *rom; int unsupported; } hardware[]={
        {"0190AC20030623",0},{"0200HC20040614",0},{"0210EC20050516",0},
        {"0220EC20050620",1},{"0230AC20060210",1},{"0250EC20100415",1},{"",0}
    };
    for(unsigned i=0;i<sizeof(hardware)/sizeof(hardware[0]);i++) {
        reset();strcpy(ROMVER_data,hardware[i].rom);
        assert(startNetworkMode(NETWORK_STACK_FTP));
        assert(shouldHideHddAtaDevices()==hardware[i].unsupported);
        assert(usb_live && !mc_poll_pending && isFtpNetworkReady());
        assert(!!hdd_prepared==!hardware[i].unsupported);
        assert(storage_calls==(hardware[i].unsupported?1:FTP_STORAGE_CALLS));
        assert(ps2dev9_loaded && have_ps2smap && dev9_calls==1);
    }
    /* Exercise the real entry points and reset gate for every mode pair. */
    const int modes[]={NETWORK_STACK_FTP,NETWORK_STACK_HOST,NETWORK_STACK_CLIENT,
#ifdef UDPFS
        NETWORK_STACK_UDPFS,
#endif
    };
    /* Edit and discard through the real runtime configuration refresh. */
    char *fields[]={ip,netmask,gw};
    const char *changed[]={"192.168.1.2","255.255.0.0","192.168.1.254"};
    for(unsigned from=0;from<sizeof(modes)/sizeof(modes[0]);from++) {
        int mode=modes[from];
        for(unsigned field=0;field<3;field++) {
            reset();assert(startNetworkMode(mode));
            char original[16];strcpy(original,fields[field]);
            strcpy(fields[field],changed[field]);updateIpConfigRuntimeState();
            assert(!networkConfigCurrent() && !resets);
            strcpy(fields[field],original);updateIpConfigRuntimeState();
            assert(networkConfigCurrent() && startNetworkMode(mode) && !resets);
            strcpy(fields[field],changed[field]);updateIpConfigRuntimeState();
            int before=network_calls;
            allow_reset=0;assert(!startNetworkMode(mode));
            assert(!networkConfigCurrent() && !generation && network_calls==before);
            allow_reset=1;assert(startNetworkMode(mode));assertOnlyMode(mode);
            assert(networkConfigCurrent() && generation==1 && network_calls>before);
            if(mode==NETWORK_STACK_CLIENT && field==2)
                assert(!memcmp(&dns_servers[0].addr,"\xc0\xa8\x01\xfe",4));
#ifdef UDPFS
            if(mode==NETWORK_STACK_UDPFS && field==0)
                assert(!strcmp(ministack_ip,"ip=192.168.1.2"));
#endif
            before=network_calls;
            assert(startNetworkMode(mode) && generation==1 && network_calls==before);
            /* Discard after using a changed value reapplies the original. */
            strcpy(fields[field],original);updateIpConfigRuntimeState();
            assert(startNetworkMode(mode) && generation==2 && networkConfigCurrent());
        }
        for(unsigned to=0;to<sizeof(modes)/sizeof(modes[0]);to++) {
            reset();assert(startNetworkMode(modes[from]));assertOnlyMode(modes[from]);
            assert(!resets);int modules_before=network_calls,dev9_before=dev9_calls;
            allow_reset=0;
            if(from==to) {
                assert(startNetworkMode(modes[to]));assertOnlyMode(modes[to]);
                assert(!resets && network_calls==modules_before && dev9_calls==dev9_before);
            } else {
                assert(!startNetworkMode(modes[to]));assertOnlyMode(modes[from]);
                assert(resets==1 && !generation && network_calls==modules_before && dev9_calls==dev9_before);
                allow_reset=1;assert(startNetworkMode(modes[to]));assertOnlyMode(modes[to]);
                assert(resets==2 && generation==1 && network_calls>modules_before);
                int modules_after=network_calls;
                assert(startNetworkMode(modes[to]));assertOnlyMode(modes[to]);
                assert(resets==2 && network_calls==modules_after);
            }
        }
        reset();cf_owned=1;assert(!startNetworkMode(modes[from]));
        assert(!resets && !network_calls && !dev9_calls);
    }
#ifdef UDPFS
    reset();assert(load_udpfs());allow_reset=0;
    assert(!reloadUdpfsModules());assertOnlyMode(NETWORK_STACK_UDPFS);
    assert(!generation);allow_reset=1;
    assert(reloadUdpfsModules() && generation==1);assertOnlyMode(NETWORK_STACK_UDPFS);
    reset();cf_owned=1;assert(!reloadUdpfsModules() && !resets && !network_calls);
#endif
#if defined(XFROM) && defined(DVRP)
    reset();console_is_PSX=1;have_DVRP_HDD_modules=0;
    assert(startNetworkMode(NETWORK_STACK_FTP) && have_DVRP_HDD_modules && have_Flash_modules);
    reset();console_is_PSX=1;have_DVRP_HDD_modules=0;failed_module=xfromserv_irx;
    assert(startNetworkMode(NETWORK_STACK_FTP) && have_DVRP_HDD_modules && !have_Flash_modules);
    reset();console_is_PSX=1;have_DVRP_HDD_modules=0;hide_hdd_ata_devices=1;
    assert(startNetworkMode(NETWORK_STACK_FTP) && !have_DVRP_HDD_modules && have_Flash_modules);
#endif
    /* XFROM boot registers power-off even if DEV9 rejects initialization. */
    reset(); console_is_PSX=1; module_id=-1;
    assert(!loadFlashModules() && power_calls==1 && !flash_calls);
    assert(strstr(flashStartupError(),"DEV9"));
    reset();assert(!loadFlashModules() && !flash_calls && !dev9_calls);
    u8 *drivers[]={extflash_irx,xfromman_irx,xfromserv_irx};
    const char *stages[]={"EXTFLASH","XFROMMAN","XFROMSERV"};
    for(int i=0;i<3;i++) {
        reset();console_is_PSX=1;failed_module=drivers[i];
        if(i==1){failed_id=5;failed_result=1;} /* non-resident */
        assert(!loadFlashModules() && !have_Flash_modules && !bind_calls && flash_calls==i+1);
        assert(strstr(flashStartupError(),stages[i]) && strstr(flashStartupError(),i==1?"(1)":"(-1)"));
        failed_module=NULL;
        assert(loadFlashModules() && have_Flash_modules && flash_calls==4 && bind_calls==1);
    }
    reset();console_is_PSX=1;bind_result=-120;
    assert(!loadFlashModules() && !have_Flash_modules && power_calls==1 && flash_calls==3);
    assert(strstr(flashStartupError(),"xfromInit") && strstr(flashStartupError(),"-120"));
    bind_result=0;
    assert(loadFlashModules() && loadFlashModules() && have_Flash_modules);
    assert(flash_calls==3 && bind_calls==2 && dev9_calls==1);
    puts("PASS: lazy socket-server startup, DNS, module failures, retries, IOP resets, shared DEV9, BDM ordering, dependent services, XFROM power-off and CF ownership");
}
'''
with tempfile.TemporaryDirectory(prefix="dev9-transition-") as folder:
    path = Path(folder)
    (path / "test.c").write_text(code)
    exe = path / "test.exe"
    cc = shutil.which("gcc") or shutil.which("clang")
    assert cc, "Host C compiler required"
    for flags in ([], ["-DWLE_NETMAN_IP"], ["-DTEST_ETH_ONLY"],
                  ["-DTEST_ETH_ONLY", "-DWLE_NETMAN_IP"], ["-DUDPTTY"], ["-DEXFAT", "-DWLE_NETMAN_IP"],
                  ["-DEXFAT", "-DXFROM", "-DDVRP"]):
        subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", *flags,
                        str(path / "test.c"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=10)
print("PASS: exclusive FTP/Host/UDPFS/Internet sessions, refused reboots, same-mode reuse, direct/NetMan and Ethernet-only builds")
