"""Verbose log ring, disk checkpoints and GUI snapshots use real production code."""
from pathlib import Path
import re
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
s=(root/'src/hdd_install_log.c').read_text().replace('#include "launchelf.h"','').replace('#include "dash_internal.h"','')
code=r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "hdd_install.h"
typedef uint64_t u64;
typedef struct {int init_count,max_count;} ee_sema_t;
static u64 now=1000;
static int locked,fail_write,fail_sync,syncs,log_open;
static int fileXioSync(const char *dev,int flags){assert(!locked&&!strcmp(dev,"pfs2:")&&!flags);syncs++;return fail_sync?-EIO:0;}
static const char *filename;
static u64 Timer(void){return now;}
static int CreateSema(ee_sema_t*s){assert(s->init_count==1&&s->max_count==1);return 1;}
static int WaitSema(int id){assert(id==1&&!locked);locked=1;return 0;}
static int SignalSema(int id){assert(id==1&&locked);locked=0;return 0;}
#define MAX_PATH 1025
#define FIO_O_WRONLY O_WRONLY
#define FIO_O_CREAT O_CREAT
#define FIO_O_APPEND O_APPEND
static int genOpen(const char*path,int flags){
 assert(!locked&&!log_open&&(!strcmp(path,"pfs2:/tmp/INSTALLER.LOG")||!strcmp(path,"ata0:/tmp/INSTALLER.LOG")));
 int fd=open(filename,flags,0600);if(fd>=0)log_open=1;return fd;
}
static int genWrite(int fd,void*data,unsigned n){assert(!locked);if(fail_write)return -EIO;if(n>3)n=3;return write(fd,data,n);}
static int genClose(int fd){assert(!locked&&log_open);log_open=0;return close(fd);}
static void dashWorkerStatus(const char*s,int done,int total){(void)s;(void)done;(void)total;}
'''
# Run the same face selection, glyph metrics and bitmap construction as the UI.
font=(root/'src/dash_font.c').read_text()
header=(root/'include/dash_internal.h').read_text()
code+="""
typedef uint8_t u8;
typedef int8_t s8;
typedef uint16_t u16;
typedef int GSTEXTURE;
static struct {int font,font_scale,bold,text_shadow;} dashTheme;
static float dashClampf(float v,float lo,float hi){return v<lo?lo:v>hi?hi:v;}
"""
start=header.index('enum DashFontFace {')
code+=header[start:header.index('};',start)+2]+'\n'
code+=re.search(r'^#define DASH_FS_SMALL .+$',header,re.M).group()+'\n'
code+=(root/'include/dash_font_data.h').read_text().replace('#include <tamtypes.h>','')
for name in ('font_uLE','dash_font_data','dash_font_emotion_engine','dash_font_emotion_engine_bold'):
 code+=(root/f'src/{name}.c').read_text().replace('#include "dash_font_data.h"','')+'\n'
code+=font[font.index('#define FONT_CELL_W'):font.index('static GSTEXTURE font_tex;')]
code+='static GlyphMetric metrics[FONT_GLYPHS];static int font_ready=1;\n'
code+='static GSTEXTURE font_tex,face_tex[DASH_FONT_FACES];\n'
code+=font[font.index('static const u8 *glyphBits'):font.index('static u32 hashFont')]
code+=font[font.index('static void buildGlyph'):font.index('void dashFontRebuild')]
code+='static void loadSystemFont(void){static u8 mem[FONT_TEX_W*FONT_TEX_H]; unsigned c;int digit_adv=0;\n'
code+='memcpy(FontBuffer,font_uLE,sizeof(FontBuffer));\n'
code+=font[font.index('for (c = FONT_FIRST;'):font.index('for (i = 0; i < 256; i++) {',font.index('void dashFontRebuild'))]+'}\n'
code+=font[font.index('static int nextGlyphs'):font.index('static GSTEXTURE face_tex')]
code+=font[font.index('static const DashFaceData *fontFaces'):font.index('static void facesShutdown(void)\n{')]
code+=font[font.rindex('typedef struct',0,font.index('} FaceSel;')):font.index('float dashTextLineH')]
code+=s
code+=r'''
int main(int argc,char**argv){
 HddInstall in={0};HddInstallLogSnapshot snapshot;char line[HDD_INSTALL_LOG_COLS];
 assert(argc==2);filename=argv[1];in.owned=1;strcpy(in.stage,"pfs2:/tmp");
 const char *check="CHECK ata0:/PSBBN_DP_UPDATE/system.tar.gz (141464443 compressed bytes)";
 loadSystemFont();
 for(int face=0;face<DASH_FONT_COUNT;face++)for(int size=90;size<=115;size+=5)
 for(int bold=0;bold<2;bold++)for(int shadow=0;shadow<2;shadow++){
  dashTheme.font=face;dashTheme.font_scale=size;dashTheme.bold=bold;dashTheme.text_shadow=shadow;
  for(int width=514;width<=546;width+=32){
   hddInstallLogStart(width);now+=8849;hddInstallLog("%s",check);
   hddInstallLogSnapshot(&snapshot);
   const char *full="[    8.849] CHECK ata0:/PSBBN_DP_UPDATE/system.tar.gz (141464443 compressed bytes)";
   float pen=0,right=0;
   for(const unsigned char *p=(const unsigned char *)full;*p;p++){
    float edge=pen+log_state.right[*p];if(edge>right)right=edge;
    pen+=log_state.advance[*p];
   }
   assert((snapshot.next==1)==(right<=width));
   for(unsigned row=0;row<snapshot.next;row++){
    assert(hddInstallLogRead(row,line,NULL)&&dashTextWidth(line,DASH_FS_SMALL)<=width);
    float x=0;
    for(const unsigned char *p=(const unsigned char *)line;*p;p++){
     assert(x+log_state.right[*p]<=width);
     x+=log_state.advance[*p];
    }
   }
   hddInstallLogStop();
  }
 }
 puts("PASS: installer wrapping across three fonts, six sizes, both weights, shadows and two panel widths");
 /* The narrowest bundled face can fit more than 255 bytes. */
 dashTheme.font=DASH_FONT_EMOTION_ENGINE;dashTheme.font_scale=90;dashTheme.bold=1;dashTheme.text_shadow=0;
 char thin[251];memset(thin,'i',250);thin[250]=0;
 hddInstallLogStart(546);now+=8849;hddInstallLog("%s",thin);hddInstallLogSnapshot(&snapshot);
 assert(snapshot.next==1&&hddInstallLogRead(0,line,NULL)&&strstr(line,thin)&&dashTextWidth(line,DASH_FS_SMALL)<=546);
 hddInstallLogStop();
 dashTheme.font=DASH_FONT_ROBOTO;dashTheme.font_scale=100;dashTheme.bold=dashTheme.text_shadow=0;
 now=1000;hddInstallLogStart(546);now=9849;hddInstallLog("%s",check);
 hddInstallLogSnapshot(&snapshot);
 assert(snapshot.next==1&&hddInstallLogRead(0,line,NULL));
 assert(strlen(line)==82&&strstr(line,check)&&dashTextWidth(line,DASH_FS_SMALL)<=546);
 hddInstallLogStop();
 dashTheme.font_scale=105;hddInstallLogStart(546);hddInstallLog("%s",check);
 hddInstallLogSnapshot(&snapshot);assert(snapshot.next==2);
 assert(hddInstallLogRead(0,line,NULL)&&strstr(line,"compressed")&&!strstr(line,"byt"));
 assert(hddInstallLogRead(1,line,NULL)&&!strcmp(line,"[    0.000] bytes)"));
 hddInstallLogStop();
 dashTheme.font_scale=100;hddInstallLogStart(546);
 char wide[301],narrow[121];memset(wide,'W',300);wide[300]=0;memset(narrow,'i',120);narrow[120]=0;
 hddInstallLog("%s",narrow);hddInstallLogSnapshot(&snapshot);assert(snapshot.next==1);
 hddInstallLog("%s",wide);hddInstallLogSnapshot(&snapshot);
 unsigned total=0;
 for(unsigned i=1;i<snapshot.next;i++){
  assert(hddInstallLogRead(i,line,NULL)&&dashTextWidth(line,DASH_FS_SMALL)<=546);
  const char *part=strchr(line,'W');assert(part&&strspn(part,"W")==strlen(part));total+=strlen(part);
 }
 assert(total==300);hddInstallLogStop();
 puts("PASS: screenshot line fits, larger font breaks before bytes, narrow runs fit and wide tokens wrap without loss");
 hddInstallLogStart(546);hddInstallLog("URL: https://archive.org/a-very-long-download-path-with-enough-characters-to-wrap-over-multiple-lines.tar.gz");
 hddInstallStatus("Downloading system.tar.gz",100,1000);now+=2300;hddInstallStatus("Downloading system.tar.gz",200,1000);
 hddInstallLogSnapshot(&snapshot);unsigned initial_lines=snapshot.next;
 for(int i=201;i<=1000;i++){now+=10;hddInstallStatus("Downloading system.tar.gz",i,1000);}
 hddInstallLogSnapshot(&snapshot);assert(snapshot.next==initial_lines&&snapshot.done==1000);
 hddInstallProgress("Receiving download headers",0,0);hddInstallLogSnapshot(&snapshot);assert(snapshot.next==initial_lines);
 hddInstallProgress("Downloading system.tar.gz",200,1000);
 hddInstallLogFlush(&in);hddInstallLogSnapshot(&snapshot);assert(!snapshot.disk_error&&snapshot.path[0]&&snapshot.elapsed==10300&&snapshot.idle==0);
 hddInstallRawTrace(3,8192,64,1,0);now+=7000;hddInstallLogSnapshot(&snapshot);assert(strstr(snapshot.io,"WAITING 7 s"));assert(snapshot.idle==7000&&snapshot.done==200&&snapshot.total==1000);
 hddInstallRawTrace(3,8192,64,0,-EIO);hddInstallLogSnapshot(&snapshot);assert(strstr(snapshot.io,"rc=-5"));
 for(unsigned i=0;i<600;i++)hddInstallLog("row %u",i);
 hddInstallLogSnapshot(&snapshot);assert(snapshot.next-snapshot.first==HDD_INSTALL_LOG_ROWS&&!hddInstallLogRead(snapshot.first-1,line,NULL));
 assert(hddInstallLogRead(snapshot.next-1,line,NULL)&&strstr(line,"row 599"));hddInstallLogFlush(&in);
 hddInstallLog("checkpoint retry");fail_write=1;hddInstallLogFlush(&in);hddInstallLogSnapshot(&snapshot);assert(snapshot.disk_error==-EIO);
 fail_write=0;hddInstallLogFlush(&in);hddInstallLogSnapshot(&snapshot);assert(!snapshot.disk_error);
 hddInstallLog("PFS sync failure");fail_sync=1;hddInstallLogFlush(&in);hddInstallLogSnapshot(&snapshot);assert(snapshot.disk_error==-EIO);
 fail_sync=0;hddInstallLogFlush(&in);hddInstallLogSnapshot(&snapshot);assert(!snapshot.disk_error&&syncs>0);
 int pfs_syncs=syncs;
 hddInstallLog("save on PFS");hddInstallLogFlush(&in);
 assert(syncs==pfs_syncs+1);
 hddInstallLogFlush(&in);assert(syncs==pfs_syncs+1);
 strcpy(in.stage,"ata0:/tmp");in.stage_on_ata=1;
 hddInstallLog("save on ATA");hddInstallLogFlush(&in);hddInstallLogSnapshot(&snapshot);
 assert(!snapshot.disk_error&&syncs==pfs_syncs+1);
 unsigned count=snapshot.next;hddInstallLogStop();hddInstallLog("must not appear");hddInstallLogSnapshot(&snapshot);assert(snapshot.next==count&&!hddInstallLogEnabled()&&!locked);
 /* Independent overall progress never resets with the current file, survives
  * log checkpoints, and reaches 100% only on an explicit successful finish. */
 hddInstallLogStart(546);hddInstallLogSnapshot(&snapshot);assert(!snapshot.overall&&!strcmp(snapshot.phase,"Preparing"));
 hddInstallOverall(1,1);hddInstallPhase(HDD_INSTALL_PHASE_FORMAT);hddInstallOverall(1,2);
 hddInstallLogSnapshot(&snapshot);assert(snapshot.overall==60&&!strcmp(snapshot.phase,"Formatting"));
 hddInstallPhase(HDD_INSTALL_PHASE_DOWNLOAD);hddInstallOverall(3,4);
 hddInstallLogSnapshot(&snapshot);assert(snapshot.overall==325);unsigned overall=snapshot.overall;
 hddInstallProgress("next file",0,100);hddInstallOverall(0,4);hddInstallPhase(HDD_INSTALL_PHASE_PREPARE);
 hddInstallLogSnapshot(&snapshot);assert(snapshot.overall==overall&&!strcmp(snapshot.phase,"Downloading"));
 hddInstallPhase(HDD_INSTALL_PHASE_CHECK);hddInstallOverall(UINT64_C(3000000000),UINT64_C(4000000000));
 hddInstallLogSnapshot(&snapshot);assert(snapshot.overall==475);
 hddInstallPhase(HDD_INSTALL_PHASE_INSTALL);hddInstallOverall(1,2);
 hddInstallLogSnapshot(&snapshot);assert(snapshot.overall==725);
 hddInstallPhase(HDD_INSTALL_PHASE_FINISH);hddInstallOverall(1,1);
 hddInstallLogSnapshot(&snapshot);assert(snapshot.overall==999);
 hddInstallLogStop();hddInstallPhase(HDD_INSTALL_PHASE_COMPLETE);hddInstallLogSnapshot(&snapshot);assert(snapshot.overall==999); /* failed/stopped session */
 hddInstallLogStart(546);hddInstallPhase(HDD_INSTALL_PHASE_COMPLETE);hddInstallLogSnapshot(&snapshot);
 assert(snapshot.overall==1000&&!strcmp(snapshot.phase,"Complete")&&snapshot.done==snapshot.total);
 hddInstallLogResult(-EIO);hddInstallLogSnapshot(&snapshot);assert(hddInstallLogRead(snapshot.next-1,line,NULL)&&strstr(line,"Installation incomplete."));
 hddInstallLogResult(-ECANCELED);hddInstallLogSnapshot(&snapshot);assert(hddInstallLogRead(snapshot.next-1,line,NULL)&&strstr(line,"Installation cancelled."));
 hddInstallLogResult(0);hddInstallLogSnapshot(&snapshot);assert(hddInstallLogRead(snapshot.next-1,line,NULL)&&strstr(line,HDD_INSTALL_LOG_COMPLETE));
 hddInstallLogFlush(&in);
 hddInstallLogStop();
 puts("PASS: timestamped wrapped lines, live progress/idle time, bounded history, short writes, disk-error recovery and no file I/O under the log lock");

 hddInstallLogStart(546);
 int danger;
 hddInstallLog("ERROR: %0300d\nSet the clock in Settings.",1);
 hddInstallLogSnapshot(&snapshot);assert(snapshot.next>=4);
 for(unsigned i=0;i<snapshot.next;i++){
  assert(hddInstallLogRead(i,line,&danger)&&danger);
  const char *prefix="[    0.000] ";
  assert(!strncmp(line,prefix,strlen(prefix))&&line[strlen(prefix)]!=' ');
 }
 hddInstallLog("Next entry");assert(hddInstallLogRead(snapshot.next,line,&danger)&&!danger);
 hddInstallLog("WARNING\nsecond line");assert(hddInstallLogRead(snapshot.next+2,line,&danger)&&danger);
 assert(!strcmp(line,"[    0.000] second line"));
 hddInstallLog("SESSION FAILED");assert(hddInstallLogRead(snapshot.next+3,line,&danger)&&danger);
 for(unsigned i=0;i<HDD_INSTALL_LOG_ROWS;i++)hddInstallLog("ordinary row");
 assert(hddInstallLogRead(snapshot.next+3+HDD_INSTALL_LOG_ROWS,line,&danger)&&!danger);
 hddInstallLogStop();
 puts("PASS: wrapped errors and multiline warnings retain color until the next message, including ring reuse");

 now=0;hddInstallLogStart(546);
 hddInstallLogPauseElapsed(1);
 now=5000;hddInstallLogSnapshot(&snapshot);assert(!snapshot.elapsed&&snapshot.idle==5000);
 hddInstallLogPauseElapsed(0);
 now=7000;hddInstallLogPauseElapsed(1);
 now=10000;hddInstallLogPauseElapsed(1);
 now=14000;hddInstallLog("selection confirmed");hddInstallLogSnapshot(&snapshot);
 assert(snapshot.elapsed==2000&&hddInstallLogRead(snapshot.next-1,line,NULL)&&strstr(line,"14.000"));
 hddInstallLogPauseElapsed(0);
 now=14700;hddInstallLogSnapshot(&snapshot);assert(snapshot.elapsed==2700);
 hddInstallLogPauseElapsed(1);
 now=22000;hddInstallLogStop();
 now=30000;hddInstallLogPauseElapsed(0);hddInstallLogSnapshot(&snapshot);assert(snapshot.elapsed==2700);
 hddInstallLogStart(546);
 now=30500;hddInstallLogSnapshot(&snapshot);assert(snapshot.elapsed==500);
 hddInstallLogStop();
 puts("PASS: prompt time is excluded from elapsed time while diagnostic timestamps retain wall time");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-log-') as directory:
 d=Path(directory);(d/'check.c').write_text(code)
 subprocess.run(['gcc','-std=c99','-Wall','-Wextra','-Werror','-I',str(root/'include'),str(d/'check.c'),str(root/'src/hdd_install_recovery.c'),'-o',str(d/'check')],check=True)
 subprocess.run([str(d/'check'),str(d/'INSTALLER.LOG')],check=True,timeout=10)
 log=(d/'INSTALLER.LOG').read_text()
 assert 'https://archive.org/' in log and 'older lines left the RAM buffer' in log and 'row 599' in log and 'LOG WRITE ERROR' in log
 assert ']  ' not in log
 assert 'must not appear' not in log
 assert 'done=' not in log and 'total=' not in log and log.count('Downloading system.tar.gz')==1
 assert log.splitlines()[-1].endswith('Installation finished successfully.')
