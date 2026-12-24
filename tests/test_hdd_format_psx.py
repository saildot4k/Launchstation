"""Run the DESR formatter and dashboard action against a simulated DVR/APA disk."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
dashboard = (root / 'src/dash_hdd.c').read_text()
code = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include "hdd_format_psx.h"
#define DVRP
#define APA_IDMAX 32
#define MAX_PARTITIONS 16
enum { APA_TYPE_FREE, APA_TYPE_MBR, APA_TYPE_PFS, APA_FLAG_SUB = 1 };
enum { HDIOC_PRESETMAXLBA28 = 1, HDIOC_SETMAXLBA28, HDIOC_POSTSETMAXLBA28 = 10, HDIOC_STATUS, HDIOC_TOTALSECTOR, HDIOC_FLUSH };
enum { FIO_MT_RDONLY, FIO_O_RDONLY, FIO_O_RDWR=2, FIO_O_CREAT=4, FIO_O_TRUNC=8 };
typedef struct { char name[40]; struct { unsigned mode,attr,private_5,size; } stat; } iox_dirent_t;
static int console_is_PSX=1, custom, high, pos, closed, step, fail, missing, fallback, old, short_write;
static uint32_t capacity, expected;
static int status, rebuild, defaults_only, formatted, bad_geometry, bad_result, format_fail;
static int menu_choice, confirmations, ui, returned, menus;
static jmp_buf exit_point;
static const char *fresh[]={"__mbr","__net","__system","__sysconf","__common"};
static int event(int id) {
    assert(++step == id);
    return step == fail ? -EIO : 0;
}
static int fileXioDevctl(const char *dev, int cmd, void *arg, int n, void *out, int len) {
    if(cmd==0x5691) {
        assert(!strcmp(dev,"dvr_misc:") && n==2 && !*(uint16_t*)arg && len==10);
        uint16_t *r=out; r[0]=capacity; r[1]=capacity>>16; r[2]=high;
        return custom ? 0 : -EINVAL;
    }
    if(!strcmp(dev,"hdd0:")){
        if(cmd==HDIOC_STATUS)return status;
        if(cmd==HDIOC_TOTALSECTOR){assert(step==3 && rebuild);return expected+bad_geometry;}
        assert(cmd==HDIOC_FLUSH);
        if(!rebuild){
            assert(!formatted);
            if(defaults_only){assert(step==3);step=5;} /* no user partitions to remove */
            return event(6);
        }
        assert(formatted==5);return event(5);
    }
    if(ui)assert(confirmations==2);
    assert(!strcmp(dev,"dvr_hdd0:") && (closed||status==1) && !out && !len);
    if(cmd==2) assert(n==4 && *(uint32_t*)arg==expected);
    else assert(!arg && !n);
    return event(cmd);
}
static int fileXioDopen(const char *path) { assert(!strcmp(path,"hdd0:") && (status==0 || formatted==5)); pos=0; return 7; }
static int fileXioDread(int fd, iox_dirent_t *e) {
    const char *names[]={"__mbr","__net","__system","__sysconf","__common","+A","+A","empty","+B"};
    const unsigned offsets[]={0,0x40000,0x80000,0x100000,0x200000,0x400000,0x500000,0x600000,0x700000,0x800000};
    assert(fd==7);
    if(formatted==5){
        assert(step==5);
        if(pos==5)return 0;
        memset(e,0,sizeof(*e));
        strcpy(e->name,bad_result&&pos==4?"wrong":fresh[pos]);
        e->stat.mode=pos?APA_TYPE_PFS:APA_TYPE_MBR;
        e->stat.size=0x40000;
        e->stat.private_5=pos++*0x40000;
        return 1;
    }
    if(pos==9 || (defaults_only && pos==5))return missing==2?-EIO:0;
    memset(e,0,sizeof(*e));
    if(missing==1)names[4]="__commonBad";
    if(missing==3)names[8]="bad,name";
    if(missing==4)names[6]="__common"; /* subpartition beyond the minimum size */
    if(missing==5){names[3]="+B";names[8]="__sysconf";}
    strcpy(e->name,names[pos]);
    e->stat.attr=pos==6?APA_FLAG_SUB:0;
    e->stat.mode=pos==7?APA_TYPE_FREE:pos?APA_TYPE_PFS:APA_TYPE_MBR;
    e->stat.private_5=offsets[pos];
    e->stat.size=offsets[pos+1]-offsets[pos];
    pos++; return 1;
}
static int fileXioDclose(int fd){ assert(fd==7);closed++;return formatted==5&&!bad_result?event(6):0; }
static int fileXioMount(const char *a,const char *b,int mode){
    assert(!status&&!strcmp(a,"pfs0:")&&!strcmp(b,"hdd0:__system")&&mode==FIO_MT_RDONLY);return 0;
}
static int fileXioUmount(const char *a){assert(!strcmp(a,"pfs0:"));return 0;}
static int fileXioOpen(const char *path,int mode){
    if(mode==FIO_O_RDONLY) {
        if(!strcmp(path,"rom0:ROMVER")){assert(fallback);return 5;}
        assert(!strcmp(path,"pfs0:/version.txt"));return fallback?-ENOENT:4;
    }
    assert(!strcmp(path,"xfrom0:/BIEXEC-SYSTEM/bootflag.txt") && mode==14);
    return 6;
}
static int fileXioRead(int fd,void *buf,int len) {
    assert(len==4 && fd==(fallback?5:4));
    memcpy(buf,old?"1.30":fallback?"0210":"2.10",4);return 4;
}
static int fileXioClose(int fd){assert(fd>=4&&fd<=6);return 0;}
static int fileXioMkdir(const char *path,int mode){
    assert(!strcmp(path,"xfrom0:/BIEXEC-SYSTEM")&&mode==0777);return -EEXIST;
}
static int fileXioWrite(int fd,const void *buf,int len){
    const unsigned char *flag=buf;
    assert(fd==6&&len==512&&!memcmp(flag+20,"BOOTMODE=Normal\0contents=1",27));
    for(int i=47;i<len;i++)assert(!flag[i]);
    return event(11)<0?-EIO:short_write?511:512;
}
static int resetPsxFormatIop(int reload){return reload?event(3):0;}
static int fileXioRemove(const char *path){
    assert(!defaults_only&&!rebuild&&!strcmp(path,step==3?"hdd0:+B":"hdd0:+A"));return event(step+1);
}
static int fileXioFormat(const char *dev,const char *path,const void *arg,int len){
    if(!strcmp(dev,"hdd0:")){
        assert(rebuild&&!formatted&&!path&&!arg&&!len);
        formatted++;
        return format_fail==1?-EIO:event(4);
    }
    if(!strcmp(dev,"pfs:")){
        assert(rebuild&&step==4 && formatted>=1 && formatted<5 && len==4 && *(const int*)arg==8192);
        assert(!strncmp(path,"hdd0:",5)&&!strcmp(path+5,fresh[formatted]));
        return ++formatted==format_fail?-EIO:0;
    }
    if(!strcmp(dev,"dvr_hdd0:")){assert(!path&&!arg&&!len);return event(7);}
    assert(len==4 && *(const uint32_t*)arg==(step==7?0x100000:0x2000));
    assert(!strcmp(dev,"dvr_pfs:"));
    if(!strcmp(path,"dvr_hdd0:__xcontents"))return event(8);
    assert(!strcmp(path,"dvr_hdd0:__xdata"));return event(9);
}
static void dashLoadingFrame(const char *s,int done,int total){assert(s&&done<total);}
static int hddStatusCurrent=1;
static const int pfsFormatArg[]={8192};
static void hddUpdateInfo(void){assert(formatted==5);}
'''
library = (root / 'ee_libs/hdd/libhdd.c').read_text()
code += library[library.index('int hddFormat()'):library.index('int hddGetFilesystemList(')]
code += (root / 'src/hdd_format_psx.c').read_text()
code += r'''
enum { DI_WARNING, DI_INFO, DI_HDD, DI_CLOSE, SIZE_PSX_LBA28, SIZE_PSX_LBA48 };
typedef struct {int icon;const char *label,*detail;int disabled;} DashMenuItem;
static int dashModalMenu(const char *title,const char *sub,const DashMenuItem *items,int n,int initial){
    assert(title&&sub&&n==2&&!initial);
    assert(!strcmp(items[0].label,status==1||missing==1?"Cancel":"Keep default partitions"));
    assert(items[1].icon==DI_WARNING&&strstr(items[1].label,"Erase entire HDD"));
    menus++;return menu_choice;
}
typedef struct {const char *label,*value;} DashTableRow;
static struct {int status,scan_error,filesystem_error;} hm;
static int cancel, restored, busy;
static void dashModalMessage(int icon,const char *title,const char *body,const char *detail){
    (void)detail;assert((icon==DI_WARNING||icon==DI_INFO)&&title&&body);
}
static int dashWorkerAwaitAll(const char *s){assert(s);return 1;}
static void dashSoundShutdown(void){}
static void dashSoundMaintain(void){}
static void dashBgmStart(void){}
static int unmountForFormat(void){return busy?-EBUSY:0;}
static void dashLoadingBegin(const char *s){assert(s);}
static void dashLoadingEnd(void){}
static int pickSizeMenu(const char *title,int min,int max,int start,int mode){
    assert(title&&min==2&&max==135&&start==40);
    assert(mode==(custom?SIZE_PSX_LBA48:SIZE_PSX_LBA28));
    assert(strstr(title,custom?"DVRP LBA48":"LBA28 limit"));
    return cancel==0?-1:40;
}
static int dashModalConfirmTable(const char *title,const DashTableRow *rows,int n,const char *ok,int danger){
    assert(title&&n>=4&&strstr(rows[0].value,"40 GB")&&ok&&danger);
    assert(strstr(rows[2].value,rebuild?"Erase":"Keep all, including __common"));
    assert(strstr(rows[3].value,rebuild?"Erase all":"after __common"));return ++confirmations!=cancel;
}
static int dashModalConfirm(const char *title,const char *body,const char *ok,int danger){
    assert(title&&strstr(body,"DVR recordings")&&strstr(body,rebuild?"XMB system files":"user partitions after __common")&&danger);
    assert(!strcmp(ok,rebuild?"Erase all":"Format"));
    return ++confirmations!=cancel;
}
static void rebootIopAndReloadCoreStackSilent(void){restored++;}
static void loadHddModules(void){}
static void CleanUpForExec(void){assert(ui && confirmations==2 && step==11);}
static void ExecOSD(int n,void *arg){assert(!n&&!arg);returned++;longjmp(exit_point,1);}
static void Exit(int n){(void)n;assert(0);}
'''
code += dashboard[dashboard.index('static void actFormatPsx('):dashboard.index('\n#endif',dashboard.index('static void actFormatPsx('))]
code += r'''
int main(void) {
    PsxFormatLimits l;
    const char *stage;
    int started;
    assert(!psxFormatProbe(&l)&&!l.lba48&&l.max_gb==135);
    assert(!psxFormatTarget(&l,1)&&!psxFormatTarget(&l,136));
    assert(psxFormatTarget(&l,2)==0x400000&&psxFormatTarget(&l,40)==78125000);
    assert(psxFormatTarget(&l,135)==0xfbfffff);
    assert(l.layout==PSX_LAYOUT_PRESERVABLE&&l.min_keep_gb==2);
    ui=1;menu_choice=-1;
    actFormatPsx();assert(!step&&restored==1&&menus==1);
    /* Equal upper bounds exercise the firmware capability check independently of size. */
    for(custom=0;custom<=1;custom++) {
        capacity=custom?0x0fffffff:0;
        for(menu_choice=0;menu_choice<=1;menu_choice++) {
            rebuild=menu_choice;
            for(cancel=0;cancel<=2;cancel++) {
                restored=confirmations=0;actFormatPsx();
                assert(!step&&restored==1&&confirmations==cancel);
            }
        }
    }
    custom=capacity=0;
    restored=confirmations=0;busy=1;actFormatPsx();assert(!restored&&!confirmations&&!step);
    busy=0;menus=0;hm.status=2;actFormatPsx();assert(!menus&&!step);
    hm.status=0;hm.scan_error=-EIO;actFormatPsx();assert(!menus&&!step);hm.scan_error=0;
    status=hm.status=1;menu_choice=0;actFormatPsx();assert(menus==1&&!step&&!confirmations);
    status=hm.status=0;missing=1;actFormatPsx();assert(menus==2&&!step&&!confirmations);
    missing=0;cancel=-1;expected=78125000;
    for(int run=0;run<3;run++){
        menu_choice=rebuild=run!=0;status=hm.status=fallback=run==2;
        closed=step=formatted=confirmations=0;
        if(!setjmp(exit_point)){actFormatPsx();assert(0);}
        assert(returned==run+1 && formatted==(rebuild?5:0));
    }
    ui=status=hm.status=fallback=formatted=step=rebuild=0;
    defaults_only=1;
    assert(!psxFormatProbe(&l)&&l.layout==PSX_LAYOUT_PRESERVABLE);
    assert(!psxFormatExecute(&l,40,PSX_KEEP_SYSTEM,&started,&stage)&&step==11&&!formatted);
    step=defaults_only=0;
    custom=1;
    assert(psxFormatProbe(&l)<0);
    capacity=UINT32_MAX; high=1;assert(psxFormatProbe(&l)<0);high=0;
    assert(!psxFormatProbe(&l)&&l.lba48&&l.max_gb==2196);
    assert(psxFormatTarget(&l,2196)==UINT32_MAX-0x400000);
    capacity--;assert(psxFormatExecute(&l,40,PSX_KEEP_SYSTEM,&started,&stage)<0&&!started&&!step);capacity++;
    for(missing=1;missing<=4;missing++) {
        closed=0;assert(psxFormatExecute(&l,2,PSX_KEEP_SYSTEM,&started,&stage)<0&&!step&&!started&&closed==1);
    }
    missing=0;expected=78125000;
    for(fail=1;fail<=11;fail++) {
        step=closed=0;
        assert(psxFormatExecute(&l,40,PSX_KEEP_SYSTEM,&started,&stage)==-EIO&&started&&step==fail&&stage);
    }
    fail=0;step=0;short_write=1;assert(psxFormatExecute(&l,40,PSX_KEEP_SYSTEM,&started,&stage)<0&&step==11);
    short_write=0;step=0;fallback=1;assert(!psxFormatExecute(&l,40,PSX_KEEP_SYSTEM,&started,&stage)&&step==11);
    old=1;step=0;fallback=0;assert(!psxFormatExecute(&l,40,PSX_KEEP_SYSTEM,&started,&stage)&&step==10);
    old=0;step=0;rebuild=1;status=1;fallback=1;
    assert(!psxFormatProbe(&l)&&l.layout==PSX_LAYOUT_UNFORMATTED);
    assert(psxFormatExecute(&l,40,PSX_KEEP_SYSTEM,&started,&stage)<0&&!started&&!step);
    status=0;assert(psxFormatExecute(&l,40,PSX_REBUILD,&started,&stage)<0&&!started&&!step);
    status=2;assert(psxFormatProbe(&l)<0);status=1;assert(!psxFormatProbe(&l));
    bad_geometry=1;assert(psxFormatExecute(&l,40,PSX_REBUILD,&started,&stage)<0&&step==3&&!formatted);
    bad_geometry=0;
    for(format_fail=1;format_fail<=5;format_fail++){
        step=formatted=0;
        assert(psxFormatExecute(&l,40,PSX_REBUILD,&started,&stage)==-EIO&&started&&formatted==format_fail&&step<5);
    }
    format_fail=0;step=formatted=0;bad_result=1;
    assert(psxFormatExecute(&l,40,PSX_REBUILD,&started,&stage)<0&&step==5);
    bad_result=0;expected=0x400000;step=formatted=0;
    assert(!psxFormatExecute(&l,2,PSX_REBUILD,&started,&stage)&&step==11);
    status=0;formatted=step=0;missing=4;assert(!psxFormatProbe(&l)&&l.min_keep_gb==4);
    missing=5;assert(!psxFormatProbe(&l)&&l.layout==PSX_LAYOUT_PRESERVABLE&&l.min_keep_gb==5);
    assert(psxFormatExecute(&l,2,PSX_KEEP_SYSTEM,&started,&stage)<0&&!started&&!step);
    console_is_PSX=0;step=0;assert(psxFormatExecute(&l,40,PSX_KEEP_SYSTEM,&started,&stage)<0&&!started&&!step);
    puts("PASS: DESR preserve/rebuild, blank drives, limits, cancellations, layout guards, DVR sequence, failure stops and XMB restore flag");
}
'''
with tempfile.TemporaryDirectory(prefix="psx-format-") as tmp:
    d = Path(tmp)
    for header in ['launchelf.h', 'init.h', 'dash_internal.h']:
        (d / header).touch()
    (d / 'test.c').write_text(code)
    subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(root/'include'),
                    str(d/'test.c'), '-o', str(d/'test')], check=True)
    subprocess.run([str(d/'test')], check=True, timeout=10)
