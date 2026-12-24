"""Exercise the actual HDD Manager format action without touching a drive."""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "src/dash_hdd.c").read_text()
start = source.index("static void actFormat(void)")
end = source.index("\nstatic void actResume(void)", start)
action = source[start:end]

code = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "hdd_format.h"
#include "hdd_install.h"
typedef uint32_t u32;
typedef struct { const char *label, *value; } DashTableRow;
typedef struct { HddFormatPlan format_plan; HddInstall *installer; int format_started, ret, op; } HddJob;
#define ETH
#define DI_WARNING 1
#define DI_INFO 20
#define DASH_TOAST_OK 2
#define HOP_FORMAT 3
#define HDIOC_TOTALSECTOR 4
#define HOP_DOWNLOAD_INSTALLER 5
#define HOP_INSTALL_SOFTWARE 6
#define HDIOC_MAXSECTOR 7
static int console_is_PSX, ftp, selected, reserve, total;
static int confirms, cancel_confirm, loaded, load_error, jobs, started, job_error, queue_error;
static int elapsed_paused;
void hddInstallLogPauseElapsed(int paused) { assert(paused != elapsed_paused); elapsed_paused = paused; }
static unsigned install_flags;
static int downloads, installed, download_error, install_error, cache_kept;
static int messages, toasts, reset, reloaded, maintained, bgm, stopped, changed, freed;
static int sel, top;
static float top_anim;
static HddFormatPlan actual;
static int isFtpServerRunning(void) { return ftp; }
static int fileXioDevctl(const char *dev, int op, void *a, int alen, void *b, int blen) {
    assert(!strcmp(dev, "hdd0:") && (op == HDIOC_TOTALSECTOR || op == HDIOC_MAXSECTOR) && !a && !alen && !b && !blen);
    return op == HDIOC_TOTALSECTOR ? total : 2048 * 2048;
}
static int dashModalSelect(const char *title, const char *const *options, int count, int current) {
    assert(!strcmp(title, "Format HDD") && count == 3 && current == 0);
    assert(!strcmp(options[0], "APA") && !strcmp(options[1], "exFAT") && strstr(options[2], "APA-Jail"));
    return selected;
}
static int pickSize(const char *title, int min, int max, int initial) {
    assert((strstr(title, "Additional APA") || strstr(title, "Reserved APA")) && min == (install_flags & HDD_INSTALL_JAIL_SOFTWARE ? 0 : install_flags & HDD_INSTALL_APPS ? 256 : 0) && max % 128 == 0 && initial <= max);
    if(install_flags&HDD_INSTALL_PSBBN)assert(strstr(title,"Choice 5 of 6:"));
    if(install_flags&HDD_INSTALL_JAIL_HOSD)assert(strstr(title,"Choice 5 of 5:"));
    return reserve;
}
static void dashModalMessage(int icon, const char *title, const char *body, const char *detail) {
    assert(title && body);
    assert(strcmp(title,"APA space allocation"));
    if (icon == DI_INFO) return;
    assert(icon == DI_WARNING); if(detail) cache_kept++; messages++;
}
static int dashModalConfirm(const char *title, const char *body, const char *button, int danger) {
    assert(title && body && button && danger == 1 && elapsed_paused);
    confirms++;
    assert(confirms == 2 && strstr(body,"Every partition") && !strcmp(button,"Format"));
    assert(!strcmp(title,"Are you sure?"));
    return confirms != cancel_confirm;
}
static const char *reviewValue(const DashTableRow *rows,int count,const char *label) {
    for(int i=0;i<count;i++){assert(rows[i].label&&rows[i].value);if(!strcmp(rows[i].label,label))return rows[i].value;}
    assert(0);return NULL;
}
static int dashModalConfirmTable(const char *title,const DashTableRow *rows,int count,const char *button,int danger) {
    assert(strstr(title,"Review HDD format") && count>2 && count<=18 && !strcmp(button,"Continue") && danger==1);
    assert(!strcmp(title,"Review HDD format") && elapsed_paused);
    assert(!strcmp(rows[0].label,"Format")&&!strcmp(rows[1].label,"Drive Capacity"));
    if(selected!=HDD_FORMAT_EXFAT)assert(!strcmp(rows[2].label,"APA total space"));
    assert(!confirms);confirms++;
    assert(!strcmp(reviewValue(rows,count,"Format"),selected==0?"APA":selected==1?"exFAT":"APA-Jail (APA + exFAT)"));
    if(selected!=HDD_FORMAT_APA)assert(!strcmp(reviewValue(rows,count,"exFAT label / cluster"),"PS2 / 32 KiB"));
    if(selected==HDD_FORMAT_APA_JAIL)assert(!strcmp(reviewValue(rows,count,"Recovery"),"32 MiB"));
    if(install_flags&HDD_INSTALL_PSBBN)
        assert(!strcmp(reviewValue(rows,count,"PSBBN language"),"French"));
    if(install_flags&HDD_INSTALL_JAIL_SOFTWARE){
        assert(!strcmp(reviewValue(rows,count,"Music"),"1024 MiB"));
        assert(!strcmp(reviewValue(rows,count,"Download temp location"),"ata0:/tmp"));
        assert(!strcmp(reviewValue(rows,count,"Console HDD boot"),"Enable"));
    }
    if(install_flags&HDD_INSTALL_JAIL_HOSD){
        assert(!strcmp(reviewValue(rows,count,"Software"),"MBR, HOSDMenu and apps"));
        assert(!strcmp(reviewValue(rows,count,"Contents"),"1024 MiB"));
        assert(!strcmp(reviewValue(rows,count,"Standalone PS2 Linux"),"On (2 GiB system)"));
        assert(!strcmp(reviewValue(rows,count,"PS2 Linux home"),"1024 MiB"));
        for(int i=0;i<count;i++)assert(strcmp(rows[i].label,"PSBBN language"));
    }
    return confirms!=cancel_confirm;
}
void dashHddInstallDebugBegin(HddInstall *in,const HddFormatPlan *p) { (void)in;(void)p; }
void dashHddInstallDebugEnd(HddInstall *in,int ret) { (void)in;(void)ret; assert(!elapsed_paused); }
void hddInstallLog(const char *format,...) { (void)format; }
void hddInstallPhase(unsigned phase) { assert(phase==HDD_INSTALL_PHASE_FORMAT||phase==HDD_INSTALL_PHASE_DOWNLOAD); }
int dashHddInstallChoose(HddInstall *in, int jail) { in->jail = jail; in->flags = install_flags; return 1; }
int dashHddInstallConfigure(HddInstall *in,unsigned max) {
    assert(max>=2048); in->music_mb=in->contents_mb=1024;
    if(in->flags&HDD_INSTALL_JAIL_HOSD){in->flags|=HDD_INSTALL_PS2LINUX;in->linux_home_mb=1024;}
    return 1;
}
int dashHddInstallPrepare(HddInstall *in) { assert(!confirms && !jobs); strcpy(in->language.name,"French"); return 1; }
int dashHddInstallPrepareStorage(HddInstall *in) { assert(confirms == 2 && reset == 1 && jobs == 1); in->stage_on_ata = in->jail; strcpy(in->stage, in->stage_on_ata ? "ata0:/tmp" : "pfs2:/PSBBN_DP_TEMP"); return 0; }
void hddInstallResumeBegin(HddInstall *in,const HddFormatPlan *p,unsigned n){assert(in&&p&&!n);}
void hddInstallResumeEnd(void){}
void hddInstallRelease(HddInstall *in) { (void)in; }
void hddInstallCleanup(HddInstall *in) { in->stage[0] = 0; }
static HddJob *jobNew(int operation) { HddJob *j = calloc(1, sizeof(HddJob)); j->op = operation; return j; }
static void hddJobFree(HddJob *j) { freed++; free(j); }
int hddFormatLoad(void) { assert(confirms == 2 && !elapsed_paused); loaded++; return load_error; }
static void dashSoundShutdown(void) { assert(loaded); stopped++; }
static int runJob(HddJob *j, const char *title, int cancelable) {
    assert(title && cancelable == 0);
    if (j->op == HOP_DOWNLOAD_INSTALLER) { assert(confirms == 2 && stopped && reset == 1 && jobs == 1); assert(!strcmp(j->installer->stage, selected == HDD_FORMAT_APA_JAIL ? "ata0:/tmp" : "pfs2:/PSBBN_DP_TEMP")); downloads++; j->ret = download_error; return 1; }
    if (j->op == HOP_INSTALL_SOFTWARE) { assert(reset && confirms == 2); assert(hddFormatLoad()==0); installed++; j->ret = install_error; j->format_started = 1; return 1; }
    assert(stopped); jobs++;
    actual = j->format_plan;
    if (queue_error) { hddJobFree(j); return 0; }
    j->format_started = started; j->ret = job_error;
    return 1;
}
static void rebootIopAndReloadCoreStackSilent(void) { assert(jobs && started); reset++; }
static void loadHddModules(void) { assert(reset || install_flags); reloaded++; }
static void dashSoundMaintain(void) { maintained++; }
static void dashBgmStart(void) { bgm++; }
static void dashToast(int icon, const char *text) { assert(icon == DASH_TOAST_OK && text); toasts++; }
static void afterChange(void) { changed++; }
int hddFormatRecovery(const HddFormatPlan *p, const HddFormatIo *io) { (void)p; (void)io; return 0; }
'''
titles = (root / 'src/dash_hdd_install.c').read_text()
code += titles[titles.index('const char *dashHddInstallChoiceTitle('):titles.index('\nint dashHddInstallChoose(')]
job_start = source.index("static int runInstallerJob(")
code += source[job_start:source.index("\n#endif", job_start)] + "\n"
code += action
code += r'''
static void clear(void) {
    install_flags = 0; downloads = installed = download_error = install_error = cache_kept = 0;
    console_is_PSX = ftp = 0; selected = HDD_FORMAT_APA_JAIL; reserve = 512; total = 8 * 1024 * 2048;
    confirms = cancel_confirm = loaded = load_error = jobs = job_error = queue_error = 0; started = 1;
    messages = toasts = reset = reloaded = maintained = bgm = stopped = changed = freed = 0;
    sel = top = 2; top_anim = 2;
}
int main(void) {
    clear(); console_is_PSX = 1; actFormat(); assert(messages == 1 && !confirms && !loaded && !jobs);
    clear(); ftp = 1; actFormat(); assert(messages == 1 && !confirms && !loaded && !jobs);
    for (int i = 0; i < 3; i++) {
        clear(); total = i == 0 ? -EIO : i == 1 ? 0 : -1; actFormat();
        assert(messages == 1 && !confirms && !loaded && !jobs);
    }
    clear(); selected = -1; actFormat(); assert(!confirms && !loaded && !jobs);
    clear(); reserve = -1; actFormat(); assert(!confirms && !loaded && !jobs);
    for (int i = 1; i <= 2; i++) {
        clear(); cancel_confirm = i; actFormat(); assert(confirms == i && !loaded && !jobs && !stopped);
    }
    clear(); load_error = -EIO; actFormat(); assert(confirms == 2 && loaded == 1 && !jobs && !stopped && freed == 1);
    clear(); queue_error = 1; actFormat(); assert(jobs == 1 && freed == 1 && !reset && maintained && bgm && !changed);
    for (int kind = HDD_FORMAT_APA; kind <= HDD_FORMAT_APA_JAIL; kind++) {
        clear(); selected = kind; actFormat();
        assert(confirms == 2 && loaded == 1 && jobs == 1 && freed == 1);
        assert(reset == 1 && reloaded == 1 && maintained == 1 && bgm == 1 && toasts == 1 && !messages);
        assert(actual.kind == (unsigned)kind && actual.reserve_mb == (kind == HDD_FORMAT_APA_JAIL ? 512 : 0));
        assert(sel == 0 && top == 0 && top_anim == -1 && changed == 1);
    }
    clear(); job_error = -EIO; actFormat();
    assert(messages == 1 && !toasts && reset == 1 && reloaded == 1 && changed == 1);
    clear(); job_error = -EBUSY; started = 0; actFormat();
    assert(messages == 1 && !toasts && !reset && !reloaded && changed == 1 && maintained && bgm);
    clear(); total = 100 * 1024 * 2048; reserve = 8192; install_flags = 7; actFormat();
    assert(downloads == 1 && installed == 1 && confirms == 2 && jobs == 1 && reset == 2 && !messages && toasts == 1);
    clear(); total = 100 * 1024 * 2048; reserve = 8192;
    install_flags = HDD_INSTALL_HOSD | HDD_INSTALL_APPS | HDD_INSTALL_JAIL_HOSD;
    actFormat();
    assert(downloads == 1 && installed == 1 && confirms == 2 && jobs == 1 && reset == 2 && !messages && toasts == 1);
    assert(actual.reserve_mb == 9344 + 8192);
    clear(); total = 100 * 1024 * 2048; reserve = 8192; install_flags = 7; download_error = -EIO; actFormat();
    assert(downloads == 1 && confirms == 2 && jobs == 1 && stopped && reset == 1 && !installed && !toasts && cache_kept == 1 && messages == 1);
    clear(); total = 100 * 1024 * 2048; reserve = 8192; install_flags = 7; install_error = -EIO; actFormat();
    assert(downloads == 1 && installed == 1 && jobs == 1 && reset == 2 && !toasts && cache_kept == 1 && messages == 1);
    clear(); selected = HDD_FORMAT_APA; install_flags = 3; actFormat();
    assert(downloads == 1 && installed == 1 && confirms == 2 && toasts == 1 && !messages);
    clear(); total = 100 * 1024 * 2048; reserve = 8192; install_flags = 7; cancel_confirm = 2; actFormat();
    assert(confirms == 2 && !downloads && !jobs);
    puts("PASS: format-before-download, internal staging, failed-install cache retention, three format choices, PSX/FTP/capacity guards, two confirmations, cancellation, queue/load failures and storage reload after success/failure");
}
'''
compiler = shutil.which("gcc") or shutil.which("cc")
assert compiler
with tempfile.TemporaryDirectory(prefix="hdd-format-ui-") as temp:
    cfile, executable = Path(temp) / "check.c", Path(temp) / "check"
    cfile.write_text(code)
    subprocess.run([compiler, "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(root / "include"),
                    str(cfile), str(root / "src/hdd_format.c"), str(root / "src/hdd_install_plan.c"), str(root / 'src/hdd_install_recovery.c'), str(root / "src/hdd_format_upcase.c"),
                    "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True, timeout=10)

# Every allocation path in the common EE library must check the predicted
# destination before invoking the existing driver's allocation command.
library = (root / "ee_libs/hdd/libhdd.c").read_text()
assert library.count("hddCheckAllocation((u32)partSize * 2048)") == 3
assert "libhdd.o" in (root / "Makefile").read_text()
assert "ee_libs/hdd/libhdd.c" in (root / "ps2.yaml").read_text()
assert source.index("filerUnmountVmc(i)", source.index("static int unmountForFormat(")) < source.index("case HOP_FORMAT:")
assert source.index("unmountForFormat()", source.index("case HOP_FORMAT:")) < source.index("hddFormatDisk(&j->format_plan")
print("PASS: shared create/expand guards in both builds; VMC unmount precedes formatting")

# Exercise the Tools action with a read-only disk probe and simulated installer work.
tool_start = source.index("static void actInstallExisting(")
tool_end = source.index("static void hddManagerOpen(", tool_start)
tool = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hdd_install.h"
#define ETH
#define EXFAT
#define WLE_NATIVE_HTTPS
enum { DI_WARNING, DI_INFO, DI_UPDATE, DASH_TOAST_OK, HP_PFS };
enum { HOP_INSPECT_INSTALL, HOP_DOWNLOAD_INSTALLER, HOP_INSTALL_SOFTWARE };
enum { HDD_MENU_PSBBN_DP=2, HDD_MENU_PSBBN_REBUILD=4 };
typedef struct { int icon;const char *label,*detail;int disabled; } DashMenuItem;
typedef struct { int ret,size;HddInstall *installer;HddFormatPlan format_plan; } HddJob;
typedef struct { int type; } Partition;
static Partition partitions[3];
static struct { int present,formatted,filesystem_error,scan_error,changed;unsigned filesystem;
                Partition *parts; } hm;
static int formatted, resumed, updated, warnings, confirm, jobs, done, plan_kind;
static int choice, options, profiles, linux_choice, installed, resume;
static int isFtpServerRunning(void){return 0;}
static int resumeAvailable(void){return resume;}
static void actFormat(void){formatted++;}
static void actResume(void){resumed++;}
static void actUpdatePsbbn(void){updated++;}
static int findPart(const char *name){
    if(!strcmp(name,"__system"))return 0;
    if(!strcmp(name,"__sysconf"))return 1;
    return !strcmp(name,"__common")?2:-1;
}
static HddJob *jobNew(int op){assert(op==HOP_INSPECT_INSTALL);return calloc(1,sizeof(HddJob));}
static void hddJobFree(HddJob *j){free(j);}
static int runJob(HddJob *j,const char *title,int cancel) {
    assert(title&&!cancel&&j->installer);
    j->format_plan.kind=plan_kind;
    j->installer->jail=plan_kind==HDD_FORMAT_APA_JAIL;
    j->ret=profiles;
    j->size=HDD_INSTALL_KEEP_HOME|HDD_INSTALL_KEEP_MUSIC;
    return 1;
}
static int installedSystemApps(void){return installed;}
static int dashModalMenu(const char *title,const char *body,const DashMenuItem *items,int count,int initial){
    assert(!strcmp(title,"HDD system software")&&!initial&&!strcmp(items[0].label,"HOSDMenu"));
    assert(count<=2&&!items[0].disabled);
    if(count==1)assert(body&&strstr(body,"Contents"));
    else assert(!strcmp(items[1].label,installed?"Update PSBBN DP...":"PSBBN DP, HOSDMenu"));
    options=count;
    return choice;
}
static int dashModalSelect(const char *title,const char *const *items,int count,int initial){
    assert(!strcmp(title,"Standalone PS2 Linux")&&items&&count==2&&!initial);
    return linux_choice;
}
int dashHddInstallGameCore(HddInstall *in,const char *title){assert(in->jail&&title);return 1;}
static void dashModalMessage(int icon,const char *title,const char *body,const char *detail){
    (void)detail;assert(title&&body);
    if(icon==DI_WARNING)warnings++;
}
static int dashModalConfirm(const char *title,const char *body,const char *action,int danger){
    assert(!strcmp(title,"Install HDD system update")&&!strcmp(action,"Install")&&danger);
    assert(strstr(body,"replaces the HDD system update"));
    if(linux_choice==1)assert(strstr(body,"Linux root and swap will be reinitialized"));
    return confirm;
}
static void dashSoundShutdown(void){}
static void releaseMounts(void){}
static void dashSoundMaintain(void){}
static void dashBgmStart(void){}
void dashHddInstallDebugBegin(HddInstall *in,const HddFormatPlan *plan){assert(in&&plan&&confirm);}
int dashHddInstallPrepare(HddInstall *in){assert(in&&confirm);return 1;}
void hddInstallResumeBegin(HddInstall *in,const HddFormatPlan *plan,unsigned seq){assert(in&&plan&&!seq);}
int dashHddInstallPrepareStorage(HddInstall *in){assert(in&&confirm);return 0;}
static int runInstallerJob(HddInstall *in,const HddFormatPlan *plan,int op,const char *title){
    assert(plan->kind==(unsigned)plan_kind&&title&&(in->flags&HDD_INSTALL_EXISTING));
    assert(!!(in->flags&HDD_INSTALL_PSBBN)==(choice==1));
    assert(!!(in->flags&HDD_INSTALL_PS2LINUX)==(linux_choice==1));
    assert(!!(in->flags&HDD_INSTALL_KEEP_HOME)==(linux_choice==1));
    assert(!!(in->flags&HDD_INSTALL_KEEP_MUSIC)==(choice==1));
    assert(op==(jobs?HOP_INSTALL_SOFTWARE:HOP_DOWNLOAD_INSTALLER));
    if(jobs++)in->applied=1;
    return 0;
}
void hddInstallResumeEnd(void){}
static void dashToast(int icon,const char *title){assert(icon==DASH_TOAST_OK&&title);done++;}
void dashHddInstallDebugEnd(HddInstall *in,int ret){assert(in&&!ret);}
void hddInstallRelease(HddInstall *in){assert(in);}
'''
tool += source[tool_start:tool_end]
tool += r'''
int main(void){
    hm.parts=partitions;
    for(int i=0;i<3;i++)partitions[i].type=HP_PFS;
    actInstallExisting();assert(warnings==1&&!formatted&&!jobs);
    hm.present=1;actInstallExisting();assert(formatted==1);
    hm.filesystem=HDD_FS_EXFAT;actInstallExisting();assert(formatted==2);
    hm.formatted=1;hm.filesystem=HDD_FS_APA;resume=1;
    actInstallExisting();assert(resumed==1&&!jobs);
    resume=0;actInstallExisting();assert(!jobs);
    confirm=1;actInstallExisting();assert(jobs==2&&done==1&&hm.changed&&formatted==2);
    jobs=0;hm.filesystem=HDD_FS_APA|HDD_FS_EXFAT;plan_kind=HDD_FORMAT_APA_JAIL;
    actInstallExisting();assert(options==1&&jobs==2);
    jobs=0;confirm=0;profiles=HDD_INSTALL_PAYLOAD;choice=linux_choice=1;
    actInstallExisting();assert(options==2&&!jobs);
    confirm=1;actInstallExisting();assert(jobs==2);
    jobs=0;installed=HDD_MENU_PSBBN_DP;
    actInstallExisting();assert(updated==1&&!jobs&&formatted==2);
}
'''
with tempfile.TemporaryDirectory(prefix="hdd-exploit-installer-ui-") as temp:
    cfile, executable = Path(temp) / "check.c", Path(temp) / "check"
    cfile.write_text(tool)
    subprocess.run([compiler, "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(root / "include"),
                    str(cfile), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True, timeout=10)
print("PASS: HDD exploit installer routes disk states to format, resume, update, or confirmed in-place install")
