"""Exercise the actual diagnostic renderer and log navigation with bounded draws."""
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
s=(root/'src/dash_hdd_install.c').read_text()
def function(signature,source=s):
 a=source.index(signature);b=source.index('{',a)+1;depth=1
 while depth: depth+=(source[b]=='{')-(source[b]=='}');b+=1
 return source[a:b]+'\n'
code=r'''
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "hdd_install.h"
#include "hdd_install_recovery.h"
typedef int DashColor;
typedef struct {unsigned pressed;} DashInput;
#define DASH_IN_UP 1
#define DASH_IN_DOWN 2
#define DASH_IN_LEFT 4
#define DASH_IN_RIGHT 8
#define DASH_IN_FAV 16
#define DI_WARNING 1
#define DI_CHECK 2
#define DI_HDD 3
#define DI_BTN_UP 4
#define DI_BTN_DOWN 5
#define DI_BTN_SQUARE 6
#define DASH_C_DANGER 1
#define DASH_C_ACCENT 2
#define DASH_C_TEXT 3
#define DASH_C_TEXT2 4
#define DASH_C_TEXT3 5
#define DASH_FS_LABEL 1.0f
#define DASH_FS_SMALL 0.66f
#define DASH_FS_CAPTION 0.6f
#define DASH_VW 640
static int SCREEN_WIDTH=640;
#define DASH_VH view_h
static float view_h=448;
static int debug_review,debug_result,debug_rows=8,debug_top=-1,debug_fault,debug_update;
static HddInstallLogSnapshot snapshot;
static unsigned first_drawn,drawn;
static int clipped,closed_hint,cancel_hint,cancel_state;
int hddInstallCancelState(void){return cancel_state;}
static float scrollbar_first,scrollbar_height;
static int scrollbar_visible,scrollbar_total,scrollbar_calls;
static float overall_pixels,current_pixels;
static int overall_tracks,current_tracks;
static jmp_buf fault_done;
static int fault_frames,watchdog,pad_updates,file_seen,raw_seen,restart_seen,stage_seen;
static const char *fault_line;
static const char *debug_fault_stage;
const char *hddFormatRawStage(void){return watchdog?"Entered DEV9 DMA":NULL;}
typedef uint32_t u32;
typedef uint16_t u16;
#define PAD_UP 0x0010
#define PAD_RIGHT 0x0020
#define PAD_DOWN 0x0040
#define PAD_LEFT 0x0080
#define PAD_SQUARE 0x8000
#define PAD_STATE_STABLE 6
#define PAD_STATE_FINDCTP1 2
struct padButtonStatus {u16 btns;};
static int padGetState(int port,int slot){assert(port>=0&&port<2&&!slot);return !port&&pad_updates?PAD_STATE_STABLE:0;}
static int padRead(int port,int slot,struct padButtonStatus *pad){
 assert(!port&&!slot);
 unsigned buttons=fault_frames==1||fault_frames==2?PAD_UP:fault_frames==3?PAD_SQUARE:0;
 pad->btns=(u16)~buttons;return sizeof(*pad);
}
int hddInstallRecoveryResetRequested(void){return watchdog;}
void hddInstallLog(const char *fmt,...){fault_line=fmt;snapshot.next++;}
static int DC(int r,int g,int b,int a){assert(!r&&!g&&!b&&a==255);return 0;}
static void dashGfxBeginFrame(void){assert(debug_fault);drawn=0;file_seen=raw_seen=restart_seen=stage_seen=0;}
void hddInstallLogSnapshot(HddInstallLogSnapshot *out){*out=snapshot;}
int hddInstallLogRead(unsigned n,char out[HDD_INSTALL_LOG_COLS],int *danger){*danger=n%2;assert(n>=snapshot.first&&n<snapshot.next);if(!drawn)first_drawn=n;drawn++;snprintf(out,HDD_INSTALL_LOG_COLS,"row %u",n);return 1;}
static void dashRenderScene(void){assert(!debug_fault);}
static void dashModalBackdrop(float k){assert(k==1);}
static void dashModalPanel(float x,float y,float w,float h,float k){assert(x>=0&&y>=0&&x+w<=640&&y+h<=view_h&&k==1);}
static void dashIcon(int icon,float x,float y,float size,int c){(void)icon;(void)c;assert(x>=20&&y>=20&&x+size<=620&&y+size<=view_h-20);}
static float dashTextFit(float x,float y,float w,const char*s,float scale,int color){
 unsigned row;
 if(sscanf(s,"row %u",&row)==1){
  assert(color==(row%2?DASH_C_DANGER:DASH_C_TEXT));
  assert(w==SCREEN_WIDTH-94);
 }
 (void)scale;assert(x>=20&&x+w<=620&&y>=20&&y+14<=view_h-20);
 if(debug_fault){
  if(y==38)assert(strstr(s,watchdog?"RPC timeout":"ATA timeout"));
  file_seen|=!strcmp(s,snapshot.status);
  raw_seen|=!strcmp(s,snapshot.io);
  stage_seen|=!strcmp(s,"Last IOP stage: Entered DEV9 DMA");
  restart_seen|=strstr(s,"Restart the console to resume")!=NULL;
 }
 return x+w;
}
static void dashText(float x,float y,const char*s,float scale,int c){dashTextFit(x,y,400,s,scale,c);}
static float dashTextS(float x,float y,const char*s,float scale,int c){float width=strlen(s)*7;dashTextFit(x,y,width,s,scale,c);return x+width;}
static void dashDrawSpinner(float x,float y,float radius,int c){(void)c;assert(!debug_fault);assert(x-radius>=20&&x+radius<=620&&y-radius>=20);}
static void dashRect(float x,float y,float w,float h,int c){if(debug_fault&&!x&&!y){assert(w==DASH_VW&&h==DASH_VH);return;}assert(w>=0&&x>=20&&x+w<=620&&y>=20&&y+h<=view_h-20);
 if(h==5&&y==88){if(c==DASH_C_ACCENT)overall_pixels=w;else overall_tracks++;}
 if(h==5&&y==124){if(c==DASH_C_ACCENT)current_pixels=w;else current_tracks++;}
}
static int dashColorA(int c,float a){(void)a;return c;}
static float dashClampf(float x,float a,float b){return x<a?a:x>b?b:x;}
static void dashGfxScissorPush(float x,float y,float w,float h){assert(w==SCREEN_WIDTH-94&&!clipped&&h==debug_rows*24&&x>=20&&x+w<=620&&y+h<view_h-70);clipped=1;}
static void dashGfxScissorPop(void){assert(clipped);clipped=0;}
static void dashDrawScrollbar(float x,float y,float h,float first,int visible,int total){
 assert(!clipped&&x>=20&&x+5<=620&&y>=20&&y+h<view_h-70);
 assert(first>=0&&first<=(total>visible?total-visible:0));
 scrollbar_first=first;scrollbar_height=h;scrollbar_visible=visible;scrollbar_total=total;scrollbar_calls++;
}
static float dashDrawButton(float x,float y,int icon,const char*key){float w=key?48:22;(void)icon;assert(x>=20&&x+w<=620&&y+22<=view_h-20);return w;}
static float dashButtonTextY(float y,float scale){return y+11-16*scale;}
static int dashOkIcon(void){return 0;}
static int dashBackIcon(void){return 1;}
static void dashModalHintRow(float x,float y,int icon,const char*a,int back,const char*b){
 if(a){assert(!strcmp(a,"Close")&&icon==0&&back==-1&&!b);closed_hint++;}
 else{assert(icon==-1&&back==1&&b&&!strcmp(b,"Cancel install"));cancel_hint++;}
 assert(x+100<=620&&y+22<=view_h-20);
}
static void dashGfxPresent(void){
 assert(!clipped);
 if(debug_fault){
  unsigned tail=snapshot.next-debug_rows;
  assert(file_seen&&raw_seen&&restart_seen&&stage_seen==watchdog);
  assert(first_drawn==tail-(pad_updates&&(fault_frames==1||fault_frames==2)));
  if(++fault_frames==4)longjmp(fault_done,1);
 }
}
'''
code+=function('static float debugPanelWidth(')+function('static float debugLogWidth(')
code+=function('static void debugInput(')+function('static void debugDraw(')+function('static u32 debugFaultButtons(')+function('static void debugShowFault(')
code+=r'''
int main(void){
 snapshot.first=100;snapshot.next=150;snapshot.done=100;snapshot.total=1000;
 snapshot.overall=250;strcpy(snapshot.phase,"Downloading");
 strcpy(snapshot.status,"TLS handshake: system.tar.gz");strcpy(snapshot.io,"RAW cmd=3 LBA=8192 sectors=64 rc=0");
 DashInput in={.pressed=DASH_IN_UP};debugInput(&in);assert(debug_top==141);
 snapshot.next++;in.pressed=0;debugInput(&in);assert(debug_top==141); /* new lines do not move a paused viewport */
 in.pressed=DASH_IN_RIGHT;debugInput(&in);assert(debug_top==-1);
 in.pressed=DASH_IN_LEFT;debugInput(&in);assert(debug_top==135);
 in.pressed=DASH_IN_FAV;debugInput(&in);assert(debug_top==-1);
 for(int height=384;height<=576;height+=32){
  view_h=height;drawn=closed_hint=0;debug_review=0;debugDraw("PSBBN installer");assert(drawn==(unsigned)debug_rows&&!closed_hint);
  assert(first_drawn==snapshot.next-(unsigned)debug_rows&&scrollbar_first==first_drawn-snapshot.first);
  assert(overall_tracks&&current_tracks&&overall_pixels==140&&current_pixels==56);
  assert(scrollbar_height==debug_rows*24&&scrollbar_visible==debug_rows&&scrollbar_total==50+1);
  debug_review=1;debug_result=-1;drawn=0;debugDraw("Installer failed");assert(closed_hint==1&&drawn==(unsigned)debug_rows);
 }
 SCREEN_WIDTH=608;drawn=0;debugDraw("Narrow viewport");assert(debugLogWidth()==514);
 SCREEN_WIDTH=640;
 debug_review=0;cancel_state=HDD_INSTALL_CANCEL_READY;debugDraw("Installer");assert(cancel_hint==1);
 cancel_state=HDD_INSTALL_CANCEL_DISABLED;debug_review=1;
 snapshot.first=300;snapshot.next=556;debug_top=100;drawn=0;debugDraw("History rollover");assert(first_drawn==300);
 assert(scrollbar_first==0&&scrollbar_total==256&&scrollbar_calls>0);
 snapshot.first=0;snapshot.next=2;debug_top=100;drawn=0;debugDraw("Short log");assert(first_drawn==0&&scrollbar_first==0&&scrollbar_total==2);
 snapshot.total=0;debug_review=0;drawn=0;debugDraw("Preparing connection");assert(current_pixels==112&&overall_pixels==140);
 snapshot.next=50;snapshot.total=2048;snapshot.done=1024;
 strcpy(snapshot.status,"__linux.1/usr/lib/example.so");
 strcpy(snapshot.io,"RAW cmd=2 LBA=4457272 sectors=8 WAITING 60 s");
 for(watchdog=0;watchdog<=1;watchdog++){
  pad_updates=!watchdog;fault_frames=debug_fault=0;debug_top=0;
  if(!setjmp(fault_done))debugShowFault();
  assert(fault_frames==4&&strstr(fault_line,watchdog?"Last IOP stage":"ATA timeout"));
 }
 puts("PASS: installer fault opens at the latest line with file and raw I/O, including with a frozen controller; fresh wired buttons scroll");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-log-view-') as directory:
 d=Path(directory);(d/'check.c').write_text(code)
 subprocess.run(['gcc','-std=c99','-Wall','-Wextra','-Werror','-I',str(root/'include'),str(d/'check.c'),'-o',str(d/'check')],check=True)
 subprocess.run([str(d/'check')],check=True,timeout=10)

# Exercise the actual finalization path after an IOP reset. The PFS filesystem
# must be restored before the log-saving job runs; no network is required.
finish = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "hdd_install.h"
#define EXFAT
#define DASH_IN_OK 1
#define DASH_IN_BACK 2
typedef struct {unsigned pressed;} DashInput;
typedef void (*DashLoadingView)(const char *);
static DashLoadingView debug_previous_view;
static int debug_open=1,debug_review,debug_result,debug_top,debug_update;
static int drivers,saves,fail_driver,phase,stopped,polls;
static char last_line[256],saved_line[256],review_title[80];
static int loadHddModules(void){drivers=1;return !fail_driver;}
void hddInstallLog(const char *fmt,...){va_list args;va_start(args,fmt);vsnprintf(last_line,sizeof(last_line),fmt,args);va_end(args);}
void hddInstallProgress(const char *s,int done,int total){assert(s&&!done&&!total);}
int hddInstallMountStage(HddInstall*in){assert(in&&drivers==1);return 0;}
int hddInstallUnmountStage(HddInstall*in){assert(in);return 0;}
void hddInstallLogFlush(HddInstall*in){assert(in&&drivers==1);strcpy(saved_line,last_line);saves++;}
static int dashWorkerSubmit(const char*s,int flags,void(*fn)(void*),void(*done)(void*),void*arg){assert(s&&!flags&&!done&&drivers==1);fn(arg);return 1;}
int dashHddInstallAwait(int id,const char*s,int show_fault_log){assert(id==1&&s&&!show_fault_log);return 1;}
void hddInstallPhase(unsigned p){assert(p==HDD_INSTALL_PHASE_COMPLETE);phase++;}
void hddInstallLogStop(void){stopped++;}
static void dashLoadingEnd(void){}
static void dashInputFlush(void){}
static void dashInputPoll(DashInput*in){in->pressed=polls++?DASH_IN_OK:0;}
static void debugInput(DashInput*in){assert(in);}
static void dashVisualUpdate(void){}
static void debugDraw(const char*s){snprintf(review_title,sizeof(review_title),"%s",s);}
static void dashLoadingSetView(DashLoadingView view){assert(view==debug_previous_view);}
static void dashGfxSetPopup(int value){assert(!value);}
'''
log_source=(root/'src/hdd_install_log.c').read_text()
finish+=function('void hddInstallLogResult(',log_source)
finish+=function('static void debugSave(')+function('void dashHddInstallDebugEnd(')
finish+=r'''
static void reset(void){debug_open=1;drivers=saves=phase=stopped=fail_driver=debug_update=polls=0;last_line[0]=saved_line[0]=review_title[0]=0;}
int main(void){
 HddInstall in={0};in.owned=in.stage_ready=in.jail=1;
 reset();dashHddInstallDebugEnd(&in,0);assert(drivers==1&&saves==1&&phase==1&&stopped==1&&!debug_open);
 assert(!strcmp(saved_line,HDD_INSTALL_LOG_COMPLETE));
 reset();strcpy(in.error,"test failure");dashHddInstallDebugEnd(&in,-EIO);
 assert(saves==1&&!phase&&!strcmp(saved_line,"Installation incomplete."));
 reset();fail_driver=1;dashHddInstallDebugEnd(&in,0);assert(!saves&&!strcmp(last_line,HDD_INSTALL_LOG_COMPLETE));
 reset();dashHddInstallDebugEnd(&in,-502);assert(!drivers&&!saves&&!strcmp(last_line,"Installation incomplete."));
 reset();in.owned=0;dashHddInstallDebugEnd(&in,-ECANCELED);assert(!drivers&&!saves&&!strcmp(last_line,"Installation cancelled."));
 in.owned=1;in.stage_on_ata=1;in.update_done=1u<<HI_SYSTEM;
 reset();debug_update=1;dashHddInstallDebugEnd(&in,0);
 assert(saves==1&&phase==1&&!strcmp(saved_line,"Update finished successfully."));
 assert(!strcmp(review_title,"PSBBN DP update complete"));
 in.update_done=0;in.owned=0;
 reset();debug_update=1;dashHddInstallDebugEnd(&in,0);
 assert(!saves&&phase==1&&!strcmp(last_line,"PS2 system software is up to date.")&&!debug_open);
 reset();debug_update=1;dashHddInstallDebugEnd(&in,-EIO);
 assert(!phase&&!strcmp(last_line,"Update incomplete.")&&!strcmp(review_title,"PSBBN DP update failed"));
 reset();debug_update=1;dashHddInstallDebugEnd(&in,-ECANCELED);
 assert(!review_title[0]&&!strcmp(last_line,"Update cancelled.")&&!debug_open);
 puts("PASS: shared log finalizes and restores HDD access for installation and update reviews");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-log-finish-') as directory:
 d=Path(directory);(d/'check.c').write_text(finish)
 subprocess.run(['gcc','-std=c99','-Wall','-Wextra','-Werror','-I',str(root/'include'),str(d/'check.c'),'-o',str(d/'check')],check=True)
 subprocess.run([str(d/'check')],check=True,timeout=10)
