"""Exercise PSX flash listings and folder changes against scripted XFROMSERV replies."""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]


def function(filename, signature):
    source = (root / 'src' / filename).read_text()
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2] + '\n'


code = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#define MAX_PATH 128
#define MAX_NAME 64
#define XFROM 1
#define MAX_ENTRY 16
#define MC_BROWSER_RETRY_COUNT 4
#define MC_BROWSER_RETRY_DELAY_US 100000
#define sceMcResSucceed 0
#define sceMcResChangedCard -1
#define sceMcResFailDetect -12
#define sceMcResFailDetect2 -13
#define sceMcFileAttrSubdir 0x20
typedef struct { unsigned AttrFile, FileSizeByte; char EntryName[32]; } sceMcTblGetDir;
typedef struct { char name[64]; sceMcTblGetDir stats; } FILEINFO;
static int console_is_PSX, loaded, worker, time_valid, size_valid;
static int pending, calls, reads, delays, info_start, dir_start, info_result, dir_result, failed_sync;
static const char *pattern;
static int blocked(void) { return worker; }
static int (*iopResetBlocked)(void) = blocked;
static int isPathDeviceStackLoaded(const char *path) { (void)path;return loaded; }
static int loadFlashModules(void) { assert(!worker && console_is_PSX);return loaded=1; }
static void DelayThread(int us) { assert(!pending && us==100000);delays++; }
static int xfromGetInfo(int port,int slot,int *type,int *space,int *format) {
    assert(!pending && loaded && !port && !slot && !space && !format);
    calls++; *type=2;
    if(!info_start) pending=1;
    return info_start;
}
static int xfromGetDir(int port,int slot,const char *path,int flags,int max,sceMcTblGetDir *out) {
    assert(!pending && !port && !slot && !flags && !strcmp(path,pattern));
    assert(max==MAX_ENTRY-2);
    reads++;
    if(dir_start) return dir_start;
    pending=2;
    out[0]=(sceMcTblGetDir){sceMcFileAttrSubdir,0,"."};
    out[1]=(sceMcTblGetDir){sceMcFileAttrSubdir,0,".."};
    out[2]=(sceMcTblGetDir){sceMcFileAttrSubdir,0,"BIEXEC-SYSTEM"};
    out[3]=(sceMcTblGetDir){0x8497,1024,"xosdmain.elf"};
    memset(out[4].EntryName,'A',32);
    return 0;
}
static int xfromSync(int mode,int *cmd,int *result) {
    assert(!mode && !cmd);
    if(!pending) return -1;
    int stage=pending;
    pending=0;
    if(failed_sync==stage) return -1;
    assert(result);
    *result=stage==1?info_result:dir_result;
    if(info_result==-12) info_result=0;
    if(stage==2 && dir_result==-1) dir_result=5;
    return 1;
}
static int changes, change_start, invalidations;
static int change(int port,int slot,const char *path,int stage) {
    assert(!port && !slot && !pending && !strcmp(path,pattern));
    changes++;
    if(!change_start) pending=stage;
    return change_start;
}
static int xfromMkDir(int p,int s,const char *path) { return change(p,s,path,3); }
static int xfromDelete(int p,int s,const char *path) { return change(p,s,path,4); }
#define ensurePathDeviceStackReady(path) loaded
#define filerSizeCacheInvalidate(path) invalidations++
#define DashFileDeleteProgress(name) ((void)0)
#define genLimObjName(path,reserve) ((void)0)
static int getHddParty(const char *p,const FILEINFO *f,char *party,char *out) {
    (void)p; (void)f; (void)party; (void)out;
    assert(0); return -1;
}
#define mountParty(party) (assert(0),-1)
#define fileXioRmdir(path) (assert(0),-1)
#define fileXioRemove(path) (assert(0),-1)
#define fileXioMkdir(path,mode) (assert(0),-1)
#define filerMkdirNoOverwrite(path) (assert(0),-1)
#define genRmdir(path) (assert(0),-1)
#define genRemove(path) (assert(0),-1)
#define ensureMemoryCardPortAccessible(port) assert(0)
#define mcSync(mode,cmd,out) assert(0)
#define mcMkDir(p,s,path) assert(0)
#define mcDelete(p,s,path) assert(0)
'''
code += function('filer_fileops.c', 'const char *filerXfromRelativePath(')
code += function('filer.c', 'int readXFROM(')
code += function('filer_actions.c', 'static int finishXfromChange(')
code += function('filer_actions.c', 'static int deleteTreeEntry(')
code += function('filer_actions.c', 'int newdir(')
code += r'''
int main(void) {
    FILEINFO files[MAX_ENTRY]={0};
    const char *root="xfrom0:/";
    assert(readXFROM(root,files,MAX_ENTRY)==-ENODEV && !loaded);
    console_is_PSX=worker=1;
    assert(readXFROM(root,files,MAX_ENTRY)==-ENODEV && !calls);
    worker=0;pattern="/*";info_result=-12;dir_result=-1;
    assert(readXFROM(root,files,MAX_ENTRY)==3 && calls==3 && reads==2 && delays==2);
    assert(!strcmp(files[0].name,"BIEXEC-SYSTEM") && files[0].stats.AttrFile==sceMcFileAttrSubdir);
    assert(!strcmp(files[1].name,"xosdmain.elf") && files[1].stats.FileSizeByte==1024);
    assert(strlen(files[2].name)==32 && time_valid && size_valid);
    worker=1;info_result=-1;dir_result=0;
    assert(readXFROM("xfrom:/",files,MAX_ENTRY)==0);
    pattern="/BIEXEC-SYSTEM/*";dir_result=4;
    assert(readXFROM("xfrom0:/BIEXEC-SYSTEM/",files,MAX_ENTRY)==2);
    assert(!strcmp(files[1].name,"xosdmain.elf"));
    assert(readXFROM("xfrom:BIEXEC-SYSTEM/",files,MAX_ENTRY)==2);
    pattern="/*";info_result=-2;reads=delays=0;
    assert(readXFROM(root,files,MAX_ENTRY)==-2 && !reads && !delays);
    info_result=-13;calls=0;
    assert(readXFROM(root,files,MAX_ENTRY)==-13 && calls==4 && !reads && delays==3);
    info_result=0;info_start=-7;
    assert(readXFROM(root,files,MAX_ENTRY)==-7 && !reads);
    info_start=0;failed_sync=1;
    assert(readXFROM(root,files,MAX_ENTRY)==-EIO && !reads);
    failed_sync=2;
    assert(readXFROM(root,files,MAX_ENTRY)==-EIO);
    failed_sync=0;dir_start=-8;
    assert(readXFROM(root,files,MAX_ENTRY)==-8);
    dir_start=0;dir_result=-4;
    assert(readXFROM(root,files,MAX_ENTRY)==-4 && delays==3 && !pending);
    puts("PASS: PSX flash aliases, rooted listings, metadata, bounded detection retries and RPC errors");
    worker=0;dir_result=0;pattern="TEST";
    assert(newdir(root,"TEST")==0);
    pattern="TEST/SUB";
    assert(newdir("xfrom:/TEST/","SUB")==0);
    FILEINFO entry={.name="SUB"};
    assert(deleteTreeEntry("xfrom0:/TEST/",&entry,NULL)==0);
    pattern="TEST/SUB/";
    entry.stats.AttrFile=sceMcFileAttrSubdir;
    assert(deleteTreeEntry("xfrom:/TEST/",&entry,NULL)==0);
    assert(changes==4 && invalidations==4);
    change_start=-7;
    assert(deleteTreeEntry("xfrom0:/TEST/",&entry,NULL)==-7);
    pattern="TEST";
    assert(newdir(root,"TEST")==-7);
    change_start=0;failed_sync=3;
    assert(newdir(root,"TEST")==-EIO);
    failed_sync=0;dir_result=-52;
    assert(newdir(root,"TEST")==-52);
    dir_result=-4;
    assert(newdir(root,"TEST")==-EEXIST);
    assert(!pending && changes==9 && invalidations==4);
    puts("PASS: XFROM create/delete paths and rejected, missing or failed write completions");
}
'''
with tempfile.TemporaryDirectory(prefix='xfrom-directory-') as folder:
    path = Path(folder)
    (path / 'test.c').write_text(code)
    subprocess.run([shutil.which('gcc') or 'cc', '-std=c99', '-Wall', '-Wextra', '-Werror',
                    str(path / 'test.c'), '-o', str(path / 'test')], check=True)
    subprocess.run([str(path / 'test')], check=True, cwd=path, timeout=10)
