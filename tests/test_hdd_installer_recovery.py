"""Production installer RPC watchdog: retain DMA buffers until UI reset ack."""
from pathlib import Path
import ast
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
tree = ast.parse((root / 'tests/test_cooperative_io.py').read_text())
header = next(ast.literal_eval(n.value) for n in tree.body if isinstance(n, ast.Assign)
              and any(isinstance(t, ast.Name) and t.id == 'header' for t in n.targets))
code = r'''
#include "dash_internal.h"
#include "hdd_install_recovery.h"
#include <assert.h>
#include <stdio.h>
extern int __wrap_sceSifCallRpc(SifRpcClientData_t*,int,int,void*,int,void*,int,SifRpcEndFunc_t,void*);
extern int __wrap_sceSifBindRpc(SifRpcClientData_t*,int,int);
static u64 now;
static int polls,calls,binds,resets,scenario,worker=1;
static int *live_buffer;
static SifRpcClientData_t *waiting;
u64 Timer(void){return now;}
int GetThreadId(void){return 2;}
int dashWorkerOnThread(void){return worker;}
int DashIsActive(void){return !worker;}
int dashGfxCanYield(void){return 1;}
void dashLoadingRedraw(void){assert(0);}
int __real_sceSifCallRpc(SifRpcClientData_t *cd,int cmd,int mode,void *send,int size,void *recv,int rsize,SifRpcEndFunc_t cb,void *arg){
 (void)cmd;(void)send;(void)size;(void)cb;(void)arg;calls++;assert(rsize==4&&recv==live_buffer);
 if(hddInstallRecoveryActive())assert(mode&SIF_RPC_M_NOWAIT);
 cd->busy=scenario==1?1000:0;waiting=cd;
 *(int*)recv=scenario==2?HDD_INSTALL_ATA_TIMEOUT:0;return 0;
}
int __real_sceSifBindRpc(SifRpcClientData_t *cd,int server,int mode){
 assert(server==123&&(mode&SIF_RPC_M_NOWAIT));binds++;waiting=cd;
 cd->busy=scenario==3?1000:0;cd->server=scenario==4?NULL:(void*)1;return 0;
}
int SifCheckStatRpc(SifRpcClientData_t *cd){polls++;if(cd->busy)cd->busy--;return cd->busy;}
s32 __real_DelayThread(s32 usec){
 assert(usec==(worker?1000:250));now+=10000;
 if(hddInstallRecoveryResetRequested()){
  assert(live_buffer&&waiting&&hddInstallRecoveryFault()==HDD_INSTALL_ATA_TIMEOUT);
  /* Real UI stops the old IOP/DMA while this caller's stack is still live. */
  assert(!hddInstallRecoveryWasReset());resets++;hddInstallRecoveryResetComplete();
 }
 return 0;
}
static void reset(int n){
 hddInstallRecoveryEnd();scenario=n;now=0;polls=calls=binds=resets=0;waiting=NULL;
 hddInstallRecoveryBegin();assert(!hddInstallRecoveryFault()&&!hddInstallRecoveryResetRequested());
}
int main(void){
 int output=1234;live_buffer=&output;SifRpcClientData_t cd={0};
 reset(0);assert(!__wrap_sceSifCallRpc(&cd,1,0,NULL,0,&output,4,NULL,NULL)&&calls==1&&!resets&&!hddInstallRecoveryFault());
 reset(2);assert(!__wrap_sceSifCallRpc(&cd,1,0,NULL,0,&output,4,NULL,NULL)&&hddInstallRecoveryFault()==-502);
 assert(__wrap_sceSifCallRpc(&cd,2,0,NULL,0,&output,4,NULL,NULL)==-502&&calls==1);
 assert(__wrap_sceSifBindRpc(&cd,123,0)==-502&&!binds); /* no cleanup/rebind RPC after fault */
 reset(1);assert(__wrap_sceSifCallRpc(&cd,1,0,NULL,0,&output,4,NULL,NULL)==-502);
 assert(resets==1&&hddInstallRecoveryWasReset()&&hddInstallRecoveryFault()==-502);
 for(int mode=3;mode<=4;mode++){
  reset(mode);assert(__wrap_sceSifBindRpc(&cd,123,0)==-502&&resets==1&&binds>=1);
 }
 reset(0);assert(!__wrap_sceSifBindRpc(&cd,123,0)&&binds==1&&!resets);
 hddInstallRecoveryEnd();assert(!hddInstallRecoveryActive()&&!hddInstallRecoveryFault());
 hddInstallRecoveryObserve(-502);assert(!hddInstallRecoveryFault());
 assert(!__wrap_sceSifCallRpc(&cd,1,0,NULL,0,&output,4,NULL,NULL));
 puts("PASS: returned ATA faults suppress cleanup RPCs; stalled calls/bindings retain buffers until UI reset; non-installer paths stay unchanged");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-installer-recovery-') as directory:
    d = Path(directory)
    (d / 'dash_internal.h').write_text(header)
    (d / 'test.c').write_text(code)
    subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-ffunction-sections',
                    '-fdata-sections', '-I', str(d), '-I', str(root / 'include'),
                    str(root / 'src/dash_io.c'), str(root / 'src/hdd_install_recovery.c'),
                    str(d / 'test.c'), '-Wl,--gc-sections', '-o', str(d / 'test')], check=True)
    subprocess.run([str(d / 'test')], check=True, timeout=10)


def function(source, signature):
    a = source.index(signature)
    depth = 0
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*|[{}]', source[a:], re.S):
        depth += (token.group() == '{') - (token.group() == '}')
        if not depth and token.group() == '}': return source[a:a + token.end()] + '\n'
    raise AssertionError(signature)


# Exercise the physical reset/UI handshake too: no old-server cleanup before
# reset acknowledgment, and no client reconstruction until the worker unwinds.
init = (root / 'src/init.c').read_text()
ui = (root / 'src/dash_hdd_install.c').read_text()
transport = r'''
#include <assert.h>
#include <errno.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hdd_install_recovery.h"
typedef uint64_t u64;
typedef struct { int pressed; } DashInput;
typedef struct { int icon; const char *label, *detail; int disabled; } DashMenuItem;
enum { DASH_IN_BACK=1, DI_PLAY=2, DI_WARNING=3 };
static int cancel_choice, cancel_prompts;
static int debug_open,worker_alive,done,suspended,stopped,forgot,reset_calls,sync_calls;
static int rebuilding,core_calls,pads,inputs,frames,pumps,fallback,loading,ds34;
static int fail_reset,fail_sync,fail_pad,expect_terminal,fault_log;
static int pccf_bus_owned,pccf_loaded;
static unsigned iop_reset_generation;
static u64 now;
static jmp_buf terminal;
static u64 Timer(void){return now+=1000;}
static void padSuspendForRecovery(void){assert(!rebuilding);suspended++;}
static void resetUsbHostControllerBeforeIopReset(void){assert(suspended&&!rebuilding);}
static void SifInitRpc(int n){assert(!n&&!rebuilding);}
#define SIF_REG_SMFLAG 1
#define SIF_REG_MSFLAG 2
#define SIF_SYSREG_SUBADDR 3
static int exited_rpc;
static void SifExitRpc(void){assert(!rebuilding);exited_rpc++;}
static unsigned SifGetReg(int reg){assert(reg>=1&&reg<=3);return 0x12345678;}
static int SifIopReset(const char *s,int n){
    assert(s&&!s[0]&&!n&&suspended&&!rebuilding&&exited_rpc);
    reset_calls++;return !fail_reset&&reset_calls>=2;
}
static int SifIopSync(void){assert(reset_calls>=2&&!rebuilding);sync_calls++;if(!fail_sync&&sync_calls>=2){stopped=1;return 1;}return 0;}
static void padForgetAfterRecovery(void){assert(stopped&&!rebuilding);forgot++;}
static void clearPadPressState(void){assert(stopped);}
static void fileXioExit(void){assert(stopped&&!worker_alive&&forgot);rebuilding=1;core_calls++;}
static void SifLoadFileExit(void){assert(rebuilding);}
static void clearIopModuleState(void){assert(rebuilding&&!worker_alive);}
static int SifLoadFileInit(void){assert(rebuilding);return 0;}
static int SifInitIopHeap(void){assert(rebuilding);return 0;}
static void initsbv_patches(void){assert(rebuilding);}
static void ensureCoreIoStackReady(void){assert(rebuilding);}
static void dashSoundShutdown(void){assert(rebuilding);}
#ifdef DS34
static void loadDs34InputModules(void){assert(rebuilding);ds34++;}
#endif
static int setupPad(void){assert(rebuilding&&!worker_alive);pads++;return !fail_pad;}
static void startKbd(void){assert(pads);}
void hddInstallLog(const char *s,...){assert(s);}
void hddInstallProgress(const char *s,int a,int b){assert(s&&!a&&!b);}
static void dashLoadingFrame(const char *s,int a,int b){
    if(s&&!strcmp(s,"Downloading artwork"))assert(a==2&&b==10);
    else assert(!a&&!b);
    frames++;
    if(expect_terminal&&s){assert(worker_alive&&!hddInstallRecoveryWasReset()&&!forgot&&!core_calls);longjmp(terminal,1);}
}
static int dashLoadingActive(void){return loading;}
static void dashLoadingBegin(const char *s){assert(s);loading=1;}
static void dashLoadingEnd(void){loading=0;}
static void dashWorkerGetStatus(char*s,int size,int*done,int*total){snprintf(s,size,"Downloading artwork");*done=2;*total=10;}
static int dashWorkerDone(int id){assert(id==1);return done;}
static void dashWorkerPump(void){
    pumps++;
    if(hddInstallRecoveryFault())assert(stopped&&forgot&&hddInstallRecoveryWasReset()&&!core_calls);
    if(hddInstallRecoveryFault()||pumps==2){worker_alive=0;done=1;}
}
static void dashInputPoll(DashInput *in){assert(in&&!hddInstallRecoveryFault());in->pressed=0;inputs++;}
static int dashModalMenu(const char *title,const char *body,const DashMenuItem *items,int count,int initial){
    assert(strstr(title,"Cancel PSBBN")&&strstr(body,"paused")&&count==2&&!initial);
    assert(items[0].icon==DI_PLAY&&!strcmp(items[0].label,"Continue installation"));
    assert(items[1].icon==DI_WARNING&&!strcmp(items[1].label,"Cancel installation"));
    assert(hddInstallCancelState()==HDD_INSTALL_PAUSED&&worker_alive);
    cancel_prompts++;return cancel_choice;
}
static void debugInput(DashInput *in){assert(in);}
static void debugShowFault(void){
    assert(hddInstallRecoveryFault()==HDD_INSTALL_ATA_TIMEOUT);
    assert(!reset_calls&&!suspended&&!pads&&!core_calls&&!pumps&&!inputs);
    fault_log=hddInstallRecoveryResetRequested()?2:1;
    longjmp(terminal,1);
}
static int dashWorkerAwait(int id,const char *s,int cancelable){assert(id==1&&s&&!cancelable);fallback++;return 1;}
'''
transport += init[init.index('static const char *installer_recovery_error'):init.index('int resetInstallerIopTransport(')]
transport += function(init, 'int resetInstallerIopTransport(')
transport += function(init, 'int reloadInstallerCoreAfterReset(')
transport += function(ui, 'void dashHddInstallRecoveryFailed(')
transport += function(ui, 'int dashHddInstallAwait(')
transport += r'''
int DIntr(void){return 1;}
int EIntr(void){return 1;}
int DelayThread(int usec){
    assert(usec==1000&&hddInstallCancelState()==HDD_INSTALL_PAUSED);
    assert(dashHddInstallAwait(1,"Paused installer",1));
    return 0;
}
static void reset(void){
    cancel_prompts=0;
    hddInstallRecoveryEnd();exited_rpc=0;worker_alive=1;
    done=suspended=stopped=forgot=reset_calls=sync_calls=0;
    rebuilding=core_calls=pads=inputs=frames=pumps=fallback=loading=ds34=0;
    fail_reset=fail_sync=fail_pad=expect_terminal=fault_log=0;pccf_bus_owned=pccf_loaded=1;now=0;
}
int main(void){
    reset();assert(dashHddInstallAwait(1,"Fallback",0)&&fallback==1&&!frames);
    reset();hddInstallRecoveryBegin();assert(dashHddInstallAwait(1,"Normal",1));
    assert(!worker_alive&&!core_calls&&inputs==1&&frames==1&&!loading);
    reset();hddInstallRecoveryBegin();hddInstallRecoveryRequestReset();
    unsigned generation=iop_reset_generation;
    assert(dashHddInstallAwait(1,"Recovery",0));
    assert(!worker_alive&&!inputs&&!core_calls&&hddInstallRecoveryWasReset()&&forgot==1);
    assert(iop_reset_generation==generation+1&&!pccf_bus_owned&&!pccf_loaded);
    hddInstallRecoveryEnd();assert(reloadInstallerCoreAfterReset()&&core_calls==1&&pads==1);
#ifdef DS34
    assert(ds34==1);
#else
    assert(!ds34);
#endif
    for(int failure=0;failure<2;failure++){
        reset();fail_reset=!failure;fail_sync=failure;expect_terminal=1;
        hddInstallRecoveryBegin();hddInstallRecoveryRequestReset();
        if(!setjmp(terminal)){dashHddInstallAwait(1,"Failed reset",0);assert(0);}
        assert(strstr(installerIopRecoveryError(),failure?"boot completion":"could not be queued"));
        assert(now>=15000&&worker_alive&&!forgot&&!core_calls&&!hddInstallRecoveryWasReset());
    }
    for(int mode=0;mode<3;mode++){
        reset();hddInstallRecoveryBegin();
        if(mode==1)hddInstallRecoveryRequestReset();
        else hddInstallRecoveryObserve(HDD_INSTALL_ATA_TIMEOUT);
        if(mode==2){done=1;worker_alive=0;}
        if(!setjmp(terminal)){dashHddInstallAwait(1,"PSBBN installation",1);assert(0);}
        assert(fault_log==(mode==1?2:1)&&!hddInstallRecoveryWasReset()&&hddInstallRecoveryActive());
        assert(worker_alive==(mode!=2)&&!reset_calls&&!inputs&&!core_calls&&!frames);
    }
    for(int answer=-1;answer<=1;answer++){
        reset();hddInstallRecoveryBegin();hddInstallCancelStart();cancel_choice=answer;
        hddInstallCancelRequest();
        assert(!cancel_prompts&&hddInstallCancelState()==HDD_INSTALL_PAUSE_REQUESTED);
        int ret=hddInstallCancelPoint();
        assert(ret==(answer==1?-ECANCELED:0)&&cancel_prompts==1);
        assert(hddInstallCancelState()==(answer==1?HDD_INSTALL_CANCEL_CONFIRMED:HDD_INSTALL_CANCEL_READY));
        assert(hddInstallCancelFinish()==ret);
        hddInstallCancelRequest();
        assert(hddInstallCancelState()==HDD_INSTALL_CANCEL_DISABLED);
    }
    puts("PASS: PSBBN pauses for confirmation, continues or cancels cooperatively, and halts on ATA/RPC timeout without rebooting");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-installer-reset-') as directory:
    d = Path(directory)
    (d / 'test.c').write_text(transport)
    (d / 'kernel.h').write_text('int DIntr(void); int EIntr(void);')
    (d / 'delaythread.h').write_text('int DelayThread(int);')
    for ds34 in (False, True):
        subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                        *(['-DDS34'] if ds34 else []), '-D_EE', '-I', str(d), '-I', str(root / 'include'), str(d / 'test.c'),
                        str(root / 'src/hdd_install_recovery.c'), '-o', str(d / 'test')], check=True)
        subprocess.run([str(d / 'test')], check=True, timeout=10)
