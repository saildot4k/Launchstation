"""Durable installer journals: interrupted writes, corruption, ownership and layout."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "hdd_install_resume.h"
#define MAX_PATH 1025
#define EXFAT
#define FIO_O_RDONLY O_RDONLY
#define FIO_O_WRONLY O_WRONLY
#define FIO_O_CREAT O_CREAT
#define FIO_O_TRUNC O_TRUNC
#define FIO_MT_RDONLY 2
#define HDIOC_FLUSH 1
#define HDIOC_TOTALSECTOR 2
#define HDIOC_READSECTOR 3
typedef int64_t s64;
typedef struct { unsigned mode,attr,private_0,private_5,size; } iox_stat_t;
typedef struct {uint32_t lba,size;} hddAtaTransfer_t;
static const char *directory;
static int mounted,fail_after=-1,written,wrong_owner,wrong_disk,wrong_serial,flushes;
static HddFormatPlan actual;
static const char *expected_stage;
static int sync_error;
static unsigned synced;
static int fileXioSync(const char *dev,int flags){assert(mounted&&!strcmp(dev,"pfs2:")&&!flags);synced++;return sync_error;}
static int genOpen(const char *path,int flags){
 char local[2048];const char *p=strrchr(path,'/');assert(p&&p[1]);
 if(strncmp(path,expected_stage,strlen(expected_stage))||path[strlen(expected_stage)]!='/')return !strncmp(path,"ata0:",5)?-5:-ENOENT;
 if(!strncmp(path,"pfs2:",5))assert(mounted);
 snprintf(local,sizeof(local),"%s/%s",directory,p+1);int fd=open(local,flags,0600);
 return fd<0?(errno==ENOENT&&!strncmp(path,"ata0:",5)?-4:-errno):fd;
}
static int genRead(int fd,void *p,unsigned n){return read(fd,p,n>37?37:n);}
static int genWrite(int fd,const void*p,unsigned n){
 if(fail_after>=0&&written>=fail_after)return -EIO;
 if(n>31)n=31;written+=n;return write(fd,p,n);
}
#define genLseek lseek
#define genClose close
static int genRemove(char *path){char local[2048];snprintf(local,sizeof(local),"%s/%s",directory,strrchr(path,'/')+1);if(unlink(local)==0)return 0;return errno==ENOENT&&!strncmp(path,"ata0:",5)?-4:-errno;}
static int fileXioMount(const char *m,const char*p,int flags){assert(!strcmp(m,"pfs2:")&&!strcmp(p,"hdd0:__common")&&flags==2&&!mounted);mounted=1;return 0;}
static int mountParty(const char *p){assert(!strcmp(p,"hdd0:__common"));mounted=1;return 2;}
static int fileXioUmount(const char *m){assert(!strcmp(m,"pfs2:")&&mounted);mounted=0;return 0;}
static void put32(unsigned char*p,unsigned n){for(unsigned i=0;i<4;i++)p[i]=n>>(i*8);}
static int fileXioDevctl(const char *dev,int cmd,void *arg,unsigned n,void *out,unsigned size){
 assert(!strcmp(dev,"hdd0:"));
 if(cmd==HDIOC_FLUSH){assert(!arg&&!n&&!out&&!size);flushes++;return 0;}
 if(cmd==HDIOC_TOTALSECTOR)return actual.sectors+wrong_disk;
 assert(cmd==HDIOC_READSECTOR&&arg&&n==8&&out&&size==512);
 hddAtaTransfer_t *r=arg;assert(r->lba==actual.exfat_start&&r->size==1);
 unsigned char *p=out;memset(p,0,512);memcpy(p+3,"EXFAT   ",8);
 put32(p+64,actual.exfat_start);put32(p+72,actual.exfat_sectors);put32(p+100,actual.serial+wrong_serial);return 0;
}
int hddInstallExistingDisk(HddFormatPlan *plan) {
 *plan=actual;
 plan->serial+=wrong_serial;
 return wrong_disk?-EINVAL:0;
}
int hddInstallValidateExistingPartitions(const HddInstall *in) {
 assert(in->flags&HDD_INSTALL_EXISTING);
 return 0;
}
static const HddInstall *disk_layout;
static unsigned launcher_mb;
static int fileXioGetStat(const char *path, iox_stat_t *st) {
 const char *const linux[] = {"__linux.1", "__linux.2", "__linux.4", "__linux.5", "__linux.6",
     "__linux.7", "__linux.9", "__linux.8", "__linux.3", "__linux.10"};
 assert(!strncmp(path, "hdd0:", 5));
 if (!disk_layout) return -ENOENT;
 const char *name = path + 5;
 for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
  if (strcmp(name, linux[i])) continue;
  *st = (iox_stat_t){.mode = i == 1 ? 0x82 : 0x83, .private_5 = disk_layout->linux[i].start,
                    .size = disk_layout->linux[i].sectors};
  return 0;
 }
 if (!strcmp(name, "__contents"))
  *st = (iox_stat_t){.mode = 0x100, .private_5 = 2048, .size = disk_layout->contents_mb * 2048};
 else if (!strcmp(name, "PP.APP_WLE-R3Z") || !strcmp(name, "PP.SYS_R3CONFIGURATOR") || !strcmp(name, "PP.LAUNCHER"))
  *st = (iox_stat_t){.mode = 0x100, .private_5 = 2048, .size = launcher_mb * 2048};
 else
  return -ENOENT;
 return 0;
}
int hddGetApaCapacity(uint32_t *limit){*limit=actual.kind==HDD_FORMAT_APA_JAIL?actual.apa_sectors:actual.sectors;return 0;}
int hddInstallFindStage(HddInstall *in){assert(!strcmp(in->stage,expected_stage));return in->owned&&!wrong_owner?0:-ENOENT;}
int hddInstallLoadCa(HddInstall *in){assert(mounted==!in->stage_on_ata&&!strncmp(in->ca_path,expected_stage,strlen(expected_stage)));assert(strstr(in->ca_path,"/INSTALL_CA.PEM"));in->ca_data=malloc(2);in->ca_size=2;return 0;}
void hddInstallRelease(HddInstall *in){free(in->ca_data);free(in->launcher_files);in->ca_data=NULL;in->launcher_files=NULL;in->launcher_count=in->ca_size=0;}
void hddInstallLog(const char *s,...){assert(s);}
'''
code += (root / 'src/hdd_install_resume.c').read_text()
code += (root / 'src/hdd_install_resume_ps2.c').read_text().replace('#include "launchelf.h"', '')
code += r'''
static void logText(const char *text){
 char path[2048];snprintf(path,sizeof(path),"%s/INSTALLER.LOG",directory);
 FILE*f=fopen(path,"wb");assert(f);assert(fwrite(text,1,strlen(text),f)==strlen(text));assert(!fclose(f));
}
static int available(int jail){int result=hddInstallResumeAvailable(jail);mounted=0;return result;}
static void original(HddInstall *in,int jail){
 memset(in,0,sizeof(*in));in->flags=3;in->jail=jail;in->owned=in->stage_ready=1;
 strcpy(in->stage,jail?"pfs2:/tmp":"pfs2:/PSBBN_DP_TEMP");
 expected_stage=jail?"pfs2:/tmp":"pfs2:/PSBBN_DP_TEMP";
 memset(in->owner,0x62,sizeof(in->owner));
 assert(!hddFormatPlan(&actual,jail?HDD_FORMAT_APA_JAIL:HDD_FORMAT_APA,1000215216u,jail?40960:0,12345));
}
int main(int argc,char **argv){
 assert(argc==2);directory=argv[1];
 for(int jail=0;jail<2;jail++){
  HddInstall in={0},loaded={0};HddFormatPlan plan={0};unsigned sequence=0;
  original(&in,jail);mounted=1;hddInstallResumeBegin(&in,&actual,0);
  sync_error=-EIO;assert(hddInstallResumeSave(&in)==-EIO&&!current_sequence);sync_error=0;
  assert(!hddInstallResumeSave(&in)&&flushes>=2&&synced>=3); /* seq 1 */
  in.downloaded_assets=1<<HI_MBR;assert(!hddInstallResumeSave(&in)); /* seq 2 */
  in.downloaded_assets|=1<<HI_HOSD;fail_after=31;written=0;
  assert(hddInstallResumeSave(&in)==-EIO); /* torn seq 3 cannot replace seq 2 */
  fail_after=-1;hddInstallResumeEnd();mounted=0;
  assert(!hddInstallResumeLoad(&loaded,&plan,&sequence)&&sequence==2&&loaded.resumed&&!loaded.recovery_attempts);
  assert(loaded.downloaded_assets==(1u<<HI_MBR)&&!memcmp(&plan,&actual,sizeof(plan))&&loaded.ca_data);
  hddInstallRelease(&loaded);memset(&loaded,0,sizeof(loaded));
  wrong_disk=1;assert(hddInstallResumeLoad(&loaded,&plan,&sequence)==-EINVAL&&!loaded.ca_data);wrong_disk=0;
  wrong_owner=1;assert(hddInstallResumeLoad(&loaded,&plan,&sequence)==-EINVAL);wrong_owner=0;
  if(jail){wrong_serial=1;assert(hddInstallResumeLoad(&loaded,&plan,&sequence)==-EINVAL);wrong_serial=0;}
  char log_path[2048];snprintf(log_path,sizeof(log_path),"%s/INSTALLER.LOG",directory);unlink(log_path);
  assert(!available(jail)); /* missing log hides Resume despite valid journals */
  logText("[ 1.000] Downloading system software\n");assert(available(jail)==1);
  wrong_owner=1;assert(!available(jail));wrong_owner=0;
  logText("[ 1.000] " HDD_INSTALL_LOG_COMPLETE "\r\n\r\n");assert(!available(jail));
  char long_log[1600];memset(long_log,'x',1000);strcpy(long_log+1000,"\n[ 2.000] " HDD_INSTALL_LOG_COMPLETE "\n");
  logText(long_log);assert(!available(jail)); /* bounded tail read, not a full log scan */
  logText("[ 1.000] SESSION COMPLETE: result=0\n");assert(!available(jail)); /* old builds */
  logText("[ 1.000] " HDD_INSTALL_LOG_COMPLETE "\n[ 2.000] Installation incomplete.\n");assert(available(jail)==1);
  logText("[ 1.000] Installation cancelled.\n");assert(available(jail)==1);
  /* The newest committed record wins over an older unfinished slot, even
   * when cleanup/log finalization did not finish after the actual install. */
  in.manifest_ready=in.applied=in.populated=in.committed=1;memset(in.commit,'a',40);
  mounted=1;hddInstallResumeBegin(&in,&actual,3);assert(!hddInstallResumeSave(&in));hddInstallResumeEnd();mounted=0;
  assert(!available(jail));
  mounted=1;assert(!hddInstallResumeRemove(&in));mounted=0;
  assert(!available(jail)); /* an incomplete log alone cannot be resumed */
  assert(hddInstallResumeLoad(&loaded,&plan,&sequence)==-ENOENT);hddInstallRelease(&loaded);
 }
 /* The ATA cache uses the existing journal format, without mounting or
  * syncing PFS for writes, and accepts FatFs missing-file results. */
 for(int hosd=0;hosd<2;hosd++){
  HddInstall in={0},loaded={0};HddFormatPlan plan={0};unsigned sequence=0;
  original(&in,1);
  in.flags=HDD_INSTALL_HOSD|HDD_INSTALL_APPS|(hosd?HDD_INSTALL_JAIL_HOSD:HDD_INSTALL_PSBBN);
  in.stage_on_ata=1;in.music_mb=in.contents_mb=1024;
  if(hosd){
   in.game_launcher=HDD_GAME_RIPTOPL_NEUTRINO;
   in.sizes[HI_EMBER_DEPS]=12345;in.downloaded_assets=1u<<HI_EMBER_DEPS;
  }else{
   strcpy(in.language.code,"eng");strcpy(in.language.name,"English");strcpy(in.archive_item,"fixture");
  }
  expected_stage="ata0:/tmp";strcpy(in.stage,expected_stage);
  unsigned sync_count=synced;int flush_count=flushes;
  hddInstallResumeBegin(&in,&actual,0);
  assert(!hddInstallResumeSave(&in)&&synced==sync_count&&flushes==flush_count+2);
  hddInstallResumeEnd();
  logText("[ 1.000] Downloading system software\n");
  assert(hddInstallResumeAvailable(1)==1&&!mounted);
  assert(!hddInstallResumeLoad(&loaded,&plan,&sequence)&&!mounted&&sequence==1);
  assert(loaded.resumed&&loaded.stage_on_ata&&loaded.ca_data&&!strcmp(loaded.stage,"ata0:/tmp"));
  assert(loaded.flags==in.flags&&loaded.sizes[HI_EMBER_DEPS]==in.sizes[HI_EMBER_DEPS]&&
         loaded.downloaded_assets==in.downloaded_assets&&loaded.game_launcher==in.game_launcher);
  hddInstallRelease(&loaded);
  assert(!hddInstallResumeRemove(&in)&&synced==sync_count&&flushes==flush_count+3);
  assert(!available(1)&&hddInstallResumeLoad(&loaded,&plan,&sequence)==-ENOENT);
 }
 /* Applied PSBBN journals must resume on both current and legacy launchers. */
 {
  HddInstall in = {0}, loaded = {0};
  HddFormatPlan plan;
  unsigned sequence;
  original(&in, 1);
  in.flags = HDD_INSTALL_HOSD | HDD_INSTALL_APPS | HDD_INSTALL_PSBBN;
  in.music_mb = in.contents_mb = 1024;
  in.ready = in.manifest_ready = 1;
  memset(in.commit, 'a', 40);
  strcpy(in.language.code, "eng");
  strcpy(in.language.name, "English");
  strcpy(in.archive_item, "fixture");
  for (unsigned i = 0, start = 4096; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
   unsigned mb = hddInstallPartitionMb(&in, i);
   if (!mb) continue;
   in.linux[i].start = start;
   in.linux[i].sectors = mb * 2048;
   start += in.linux[i].sectors;
  }
  mounted = 1;
  hddInstallResumeBegin(&in, &actual, 108);
  assert(!hddInstallResumeSave(&in));
  in.applied = 1;
  assert(!hddInstallResumeSave(&in));
  hddInstallResumeEnd();
  mounted = 0;
  disk_layout = &in;

  const unsigned sizes[] = {HDD_INSTALL_APP_MB, 128, 16};
  for (unsigned i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
   launcher_mb = sizes[i];
   assert(!hddInstallResumeLoad(&loaded, &plan, &sequence));
   assert(loaded.applied == (i < 2) && sequence == (i < 2 ? 110u : 109u));
   hddInstallRelease(&loaded);
  }
  disk_layout = NULL;
  mounted = 1;
  assert(!hddInstallResumeRemove(&in));
  mounted = 0;
 }
 for(int jail=0;jail<2;jail++){
  HddInstall in={0},loaded={0};HddFormatPlan plan={0};unsigned sequence=0;
  original(&in,jail);
  in.flags=HDD_INSTALL_EXISTING|HDD_INSTALL_HOSD|HDD_INSTALL_APPS;
  if(jail)in.flags|=HDD_INSTALL_JAIL_HOSD;
  expected_stage=jail?HDD_INSTALL_EXISTING_ATA:"pfs2:/" HDD_INSTALL_EXISTING_DIR;
  in.stage_on_ata=jail;strcpy(in.stage,expected_stage);
  actual.serial=1;
  if(jail)actual.exfat_sectors-=2048; /* Existing geometry comes from disk, not a reconstructed format plan. */
  mounted=!jail;hddInstallResumeBegin(&in,&actual,0);
  assert(!hddInstallResumeSave(&in));
  hddInstallResumeEnd();mounted=0;
  logText("[ 0.010] Downloading system software\n");
  assert(available(jail)==1);
  assert(!hddInstallResumeLoad(&loaded,&plan,&sequence)&&sequence==1);
  assert(loaded.flags==in.flags&&loaded.stage_on_ata==jail&&!memcmp(&plan,&actual,sizeof(plan)));
  hddInstallRelease(&loaded);memset(&loaded,0,sizeof(loaded));
  wrong_serial=1;
  assert(hddInstallResumeLoad(&loaded,&plan,&sequence)==-EINVAL);
  wrong_serial=0;
  mounted=!jail;assert(!hddInstallResumeRemove(&in));mounted=0;
 }
 HddInstall in={0},out={0};HddFormatPlan p;unsigned seq;
 unsigned char buffer[HDD_INSTALL_RESUME_MAX],copy[HDD_INSTALL_RESUME_MAX];
 original(&in,1);in.manifest_ready=1;memset(in.commit,'a',40);
 in.launcher_count=1;in.launcher_files=calloc(1,sizeof(*in.launcher_files));assert(in.launcher_files);
 strcpy(in.launcher_files[0].path,"scripts/assets/neutrino/modules/ata_bd.irx");in.launcher_files[0].size=100;
 int size=hddInstallResumeEncode(&in,&actual,22,buffer,sizeof(buffer));assert(size>24);
 assert(!hddInstallResumeDecode(&out,&p,&seq,buffer,size)&&seq==22&&out.launcher_count==1);
 assert(!strcmp(out.launcher_files[0].path,in.launcher_files[0].path));hddInstallRelease(&out);memset(&out,0,sizeof(out));
 for(int n=0;n<size;n++)assert(hddInstallResumeDecode(&out,&p,&seq,buffer,n)<0&&!out.launcher_files);
 for(int n=0;n<size;n++){
  memcpy(copy,buffer,size);copy[n]^=1;
  assert(hddInstallResumeDecode(&out,&p,&seq,copy,size)<0&&!out.launcher_files);
 }
 const char *modern[]={"scripts/assets/Ember/ember.elf","scripts/assets/OPL/RIPTOPL-RA-UNPAKT.ELF",
  "scripts/licenses/EMBER-LICENSE-BETA.txt","scripts/licenses/RiptOPL.txt","scripts/licenses/neutrino.txt",
  "icons/ico/APP_RIPTOPL_LST.ico","icons/art/APP_RIPTOPL.png"};
 for(unsigned core=HDD_GAME_RIPTOPL;core<=HDD_GAME_RIPTOPL_NEUTRINO;core++)for(unsigned i=0;i<sizeof(modern)/sizeof(*modern);i++){
  in.game_launcher=core;strcpy(in.launcher_files[0].path,modern[i]);
  size=hddInstallResumeEncode(&in,&actual,23,buffer,sizeof(buffer));assert(size>24);
  assert(!hddInstallResumeDecode(&out,&p,&seq,buffer,size)&&out.game_launcher==core&&seq==23);
  assert(!strcmp(out.launcher_files[0].path,modern[i]));hddInstallRelease(&out);memset(&out,0,sizeof(out));
 }
 const char *bad[]={"scripts/assets/neutrino/../evil","scripts/assets/neutrino//evil","scripts/assets/neutrino/evil/","../../elsewhere","scripts/assets/OPL/./bad","scripts/assets/neutrino/x:bad"};
 for(unsigned i=0;i<sizeof(bad)/sizeof(*bad);i++){
  strcpy(in.launcher_files[0].path,bad[i]);assert(hddInstallResumeEncode(&in,&actual,1,buffer,sizeof(buffer))<0);
 }
 hddInstallRelease(&in);
 puts("PASS: journal persistence/validation, log-based Resume visibility, legacy/new completion markers, newest committed checkpoints, staging ownership and restricted runtime paths");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-installer-resume-') as directory:
    d = Path(directory)
    (d / 'test.c').write_text(code)
    subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-Wno-misleading-indentation',
                    '-fsanitize=undefined', '-I', str(root / 'include'), str(d / 'test.c'),
                    str(root / 'src/hdd_format.c'), str(root / 'src/hdd_format_recovery.c'),
                    str(root / 'src/hdd_format_upcase.c'), str(root / 'src/hdd_install_plan.c'),
                    str(root / 'src/hdd_install_recovery.c'), '-lz', '-o', str(d / 'test')], check=True)
    subprocess.run([str(d / 'test'), str(d)], check=True, timeout=20)

# Run the actual resume action. No format command/service exists in this
# facade, so accidentally routing resume through formatting fails to compile.
source = (root / 'src/dash_hdd.c').read_text()
a = source.index('static void actResume(void)')
depth = 0
for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*|[{}]', source[a:], re.S):
    depth += (token.group() == '{') - (token.group() == '}')
    if not depth and token.group() == '}':
        action = source[a:a + token.end()]
        break
ui = r'''
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hdd_install_resume.h"
#define ETH
#define EXFAT
#define DI_WARNING 1
#define DI_INFO 3
#define DASH_TOAST_OK 2
enum { HOP_RESUME_LOOKUP=1,HOP_DOWNLOAD_INSTALLER,HOP_INSTALL_SOFTWARE };
typedef struct { const char *label,*value; } DashTableRow;
typedef struct {int op,ret,format_started;unsigned resume_sequence;HddInstall *installer;HddFormatPlan format_plan;} HddJob;
static int console_is_PSX,sel,top,ftp,cancel,lookup_error,committed,download_error,network_error;
static float top_anim;
static int confirmation,lookups,downloads,installs,network,rawloads,resets,starts,ends,finished,cancelled;
static int isFtpServerRunning(void){return ftp;}
static int dashWorkerAwaitAll(const char*s){assert(s);return 1;}
static void dashSoundShutdown(void){}
static void releaseMounts(void){}
static int loadHddModules(void){return 1;}
static HddJob *jobNew(int op){HddJob*j=calloc(1,sizeof(*j));assert(j);j->op=op;return j;}
static void hddJobFree(HddJob*j){free(j);}
int hddFormatLoad(void);
static int runJob(HddJob*j,const char *s,int cancelable){
 assert(s&&!cancelable);
 if(j->op==HOP_RESUME_LOOKUP){
  lookups++;j->ret=lookup_error;if(j->ret)return 1;
  HddInstall*in=j->installer;in->flags=7;in->jail=1;in->owned=in->stage_ready=in->resumed=1;
  in->committed=committed;strcpy(in->stage,"pfs2:/tmp");strcpy(in->language.name,"English");
  in->music_mb=in->contents_mb=1024;j->resume_sequence=9;j->format_plan.kind=HDD_FORMAT_APA_JAIL;
 }else if(j->op==HOP_DOWNLOAD_INSTALLER){assert(confirmation&&!committed&&network);downloads++;j->ret=download_error;}
 else{assert(j->op==HOP_INSTALL_SOFTWARE&&confirmation);if(!committed)assert(hddFormatLoad()==0);installs++;j->format_started=!committed;j->ret=0;}
 return 1;
}
static void dashModalMessage(int icon,const char *title,const char *body,const char *detail){
 if(icon==DI_INFO){assert(!strcmp(title,"Installation cancelled")&&strstr(body,"Resume"));cancelled++;}
 else assert(icon==DI_WARNING&&title&&body);
 (void)detail;
}
static int dashModalConfirmTable(const char *title,const DashTableRow *rows,int n,const char *button,int danger){
 assert(!strcmp(title,"Resume HDD installation")&&!strcmp(button,"Resume")&&!danger&&n>=9&&n<=14&&lookups==1);
 assert(!strcmp(rows[n-1].label,"Formatting")&&!strcmp(rows[n-1].value,"Keep existing drive layout"));
 assert(!starts&&!network&&!downloads&&!installs);confirmation++;return !cancel;
}
static void dashSoundMaintain(void){}
static void dashBgmStart(void){}
void hddInstallRelease(HddInstall *in){assert(in);}
void dashHddInstallDebugBegin(HddInstall *in,const HddFormatPlan *p){assert(in&&p&&confirmation);}
void hddInstallLog(const char *s,...){assert(s);}
void hddInstallResumeBegin(HddInstall *in,const HddFormatPlan *p,unsigned sequence){assert(in&&p&&sequence==9&&confirmation);starts++;}
void hddInstallResumeEnd(void){ends++;}
int dashHddInstallPrepareStorage(HddInstall *in){assert(in&&confirmation&&starts);network++;return network_error;}
int hddFormatLoad(void){assert(confirmation&&!committed&&downloads);rawloads++;return 0;}
static void rebootIopAndReloadCoreStackSilent(void){assert(installs);resets++;}
static void dashToast(int icon,const char*s){assert(icon==2&&s);finished++;}
void dashHddInstallDebugEnd(HddInstall *in,int ret){assert(in&&starts);(void)ret;}
static void afterChange(void){}
const char *hddInstallGameName(unsigned n){(void)n;return "Neutrino";}
'''
job_start = source.index("static int runInstallerJob(")
ui += source[job_start:source.index("\n#endif", job_start)] + "\n"
ui += action + r'''
static void reset(void){confirmation=lookups=downloads=installs=network=rawloads=resets=starts=ends=finished=cancelled=0;cancel=lookup_error=committed=download_error=network_error=0;}
int main(void){
 reset();actResume();assert(lookups==1&&confirmation==1&&network==1&&downloads==1&&installs==1&&rawloads==1&&resets==1&&starts==1&&ends==1&&finished==1);
 reset();committed=1;actResume();assert(installs==1&&!network&&!downloads&&!rawloads&&!resets&&finished==1);
 reset();cancel=1;actResume();assert(lookups==1&&confirmation==1&&!starts&&!network&&!downloads&&!installs);
 reset();lookup_error=-EINVAL;actResume();assert(lookups==1&&!confirmation&&!starts&&!network&&!installs);
 reset();download_error=-EIO;actResume();assert(downloads==1&&!installs&&ends==1&&!finished);
 reset();download_error=-ECANCELED;actResume();assert(downloads==1&&!installs&&ends==1&&!finished&&cancelled==1);
 reset();network_error=-EIO;actResume();assert(network==1&&!downloads&&!installs&&ends==1&&!finished);
 reset();ftp=1;actResume();assert(!lookups&&!confirmation&&!starts);
 puts("PASS: resume reads before confirmation, shows saved choices, has no format path, skips completed boot/download work and preserves cache on cancel/failure");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-resume-ui-') as directory:
    d = Path(directory)
    (d / 'test.c').write_text(ui)
    subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'include'),
                    str(d / 'test.c'), '-o', str(d / 'test')], check=True)
    subprocess.run([str(d / 'test')], check=True, timeout=10)
