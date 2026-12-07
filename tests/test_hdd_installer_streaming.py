"""Run the real PSBBN extraction flow with gzip archives and disk/FS facades."""
from pathlib import Path
import gzip
import io
import random
import re
import subprocess
import tarfile
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / 'src/hdd_install_psbbn.c').read_text()


def function(signature, source=source):
    a = source.index(signature)
    depth = 0
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*|[{}]', source[a:], re.S):
        depth += (token.group() == '{') - (token.group() == '}')
        if not depth and token.group() == '}':
            return source[a:a + token.end()] + '\n'
    raise AssertionError(signature)


code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "hdd_install.h"
#include "hdd_install_overlay.h"
#include "install_ext2.h"
#define MAX_PATH 1025
#define FIO_O_RDONLY O_RDONLY
#define FIO_O_WRONLY O_WRONLY
#define FIO_O_CREAT O_CREAT
#define FIO_O_TRUNC O_TRUNC
#define FIO_MT_RDWR 1
#define FIO_S_ISDIR S_ISDIR
#define FIO_S_ISREG S_ISREG
typedef struct {unsigned mode, size, hisize, private_0, private_5, attr;} iox_stat_t;
static const char *const linux_names[HDD_INSTALL_LINUX_PARTITIONS];
static const char *work;
static unsigned mounted,unmounted,created,finished,config_writes,entries,archive_opens,slots=4;
static HddInstall settings;
static unsigned destinations,linux1,linux4,archive_seeks;
static unsigned rebuilt,overlay_opens,replays,swap_writes;
static int fail_rebuild;
static int scenario, pauses;
int DIntr(void){return 1;}
int EIntr(void){return 1;}
int DelayThread(int usec){
 assert(usec==1000&&hddInstallCancelState()==HDD_INSTALL_PAUSED);
 pauses++;hddInstallCancelRespond(1);return 0;
}
static unsigned archive_offset, archive_log_lines, archive_log_flushes, raw_flushes, full_archive_reads;
static int archive_fd=-1;
struct InstallExt2 {unsigned entries, route;};
int installExt2Open(InstallExt2 **out,const HddFormatIo *io,uint32_t a,uint32_t b,uint32_t c){
    (void)c;assert(scenario==24&&io&&!settings.update_rebuild&&overlay_opens==1);
    assert(a==settings.linux[2].start+8192&&b==settings.linux[2].sectors-8192);
    *out=calloc(1,sizeof(**out));assert(*out);(*out)->route=2;return 0;
}
int installExt2Create(InstallExt2 **out,const HddFormatIo *io,uint32_t a,uint32_t b,uint32_t serial){
 (void)serial;assert(io);*out=calloc(1,sizeof(**out));assert(*out);
 unsigned route=(a-8192-(scenario>=20?262144:2048))/10000000;
 assert(route<HDD_INSTALL_LINUX_PARTITIONS);
 assert(a==settings.linux[route].start+8192&&b==settings.linux[route].sectors-8192);
 if(scenario>=20&&scenario<=25)assert(settings.update_rebuild&&!overlay_opens&&raw_flushes);
 (*out)->route=route;rebuilt|=1u<<route;created++;return 0;
}
int installExt2Begin(InstallExt2 *fs,const InstallTarEntry *e){
 assert(fs&&e);entries++;fs->entries++;
 if(fail_rebuild&&fs->route==0)return -EIO;
 return scenario==9&&!strcmp(e->name,"etc/httpd/conf/httpd.conf")?-EINVAL:0;
}
int installExt2Data(InstallExt2 *fs,const void *p,unsigned n){
 assert(fs&&p&&n);
 if(scenario==17&&fs->route==0)hddInstallCancelRequest();
 return 0;
}
int installExt2End(InstallExt2 *fs){
 assert(fs);return scenario==16&&fs->route==0&&fs->entries==100?-EIO:0;
}
int installExt2Finish(InstallExt2 *fs){assert(fs);finished++;return 0;}
void installExt2Free(InstallExt2 *fs){free(fs);}
int installPsbbnSwap(const HddFormatIo *io,uint32_t a,uint32_t b){
 assert(io&&a==settings.linux[1].start+8192&&b==settings.linux[1].sectors-8192);
 swap_writes++;return 0;
}
int installPsbbnMusic(const HddFormatIo *io,uint32_t a,uint32_t b,uint32_t c){(void)io;(void)a;(void)b;(void)c;return 0;}
int hddInstallResumeSave(HddInstall *in){assert(in);return 0;}
int hddInstallOverlayOpen(HddInstallOverlay **out,HddInstall *in,const HddFormatIo *io,HddFormatIo *staged){
 assert(scenario==24&&in==&settings);*out=(HddInstallOverlay*)1;*staged=*io;overlay_opens++;return 0;
}
int hddInstallOverlaySeal(HddInstallOverlay *o){assert(scenario==24&&o);return 0;}
int hddInstallOverlayReplay(HddInstall *in,const HddFormatIo *io){assert(in==&settings&&io);replays++;return 0;}
void hddInstallOverlayFree(HddInstallOverlay *o){assert(!o||scenario==24);}
void hddInstallLog(const char *s,...){
 assert(s);
 if(!strcmp(s,"Archive destination: %s (%s)")){
  va_list a;va_start(a,s);const char *name=va_arg(a,const char*),*type=va_arg(a,const char*);
  destinations++;
  if(!strcmp(name,"__linux.1")){linux1++;assert(!strcmp(type,"ext2/raw HDD"));}
  if(!strcmp(name,"__linux.4")){linux4++;assert(!strcmp(type,"ext2/raw HDD"));}
  va_end(a);
 }
 if(archive_fd>=0){
  assert(!strncmp(s,"%s %s",5)||!strncmp(s,"ARCHIVE completed",17)||!strncmp(s,"Archive destination",19));
  archive_log_lines++;
 }
}
void hddInstallLogFlush(HddInstall *in){
 assert(in==&settings);
 if(archive_fd>=0){
  assert(archive_log_lines==archive_log_flushes+1);
  archive_log_flushes++;
 }
}
void hddInstallStatus(const char *s,int a,int b){assert(s&&a>=0&&b>=a);}
void hddInstallProgress(const char *s,int a,int b){assert(s&&a>=0&&b>=a);}
void hddInstallOverall(uint64_t a,uint64_t b){assert(b&&a<=b);}
int hddInstallWriteConfigs(HddInstall *in){assert(in);config_writes++;return scenario==8?-EINVAL:0;}
static const char *translate(const char *p){
 static char path[2048];
 if(!strncmp(p,"pfs",3)){assert(slots&(1u<<(p[3]-'0')));assert(p[3]>='0'&&p[3]<='3'&&p[4]==':');snprintf(path,sizeof(path),"%s/pfs%c%s",work,p[3],p+5);return path;}
 if(!strncmp(p,"ata0:",5)){snprintf(path,sizeof(path),"%s/ata%s",work,p+5);return path;}
 return p;
}
static int genOpen(const char *p,int flags){
 int fd=open(translate(p),flags,0600);
 if(fd<0)return -errno;
 if(strstr(p,".tar.gz")){
  assert(flags==O_RDONLY&&archive_fd<0);archive_fd=fd;archive_opens++;
  archive_offset=0;
 }
 return fd;
}
static int genRead(int fd,void *p,unsigned n){
 if(fd==archive_fd){
  assert(n<=128*1024);
  if(n==128*1024){assert(!((uintptr_t)p&63)&&!(archive_offset%(128*1024)));full_archive_reads++;}
  if(n>4093)n=4093;
 }
 int r=read(fd,p,n);if(r>0&&fd==archive_fd)archive_offset+=r;return r<0?-errno:r;
}
static int genWrite(int fd,void *p,unsigned n){int r=write(fd,p,n);return r<0?-errno:r;}
static int64_t genLseek(int fd,int offset,int whence){
 if(fd==archive_fd){archive_seeks++;assert(whence==SEEK_SET&&offset>=0&&(unsigned)offset==archive_offset);}
 return lseek(fd,offset,whence);
}
static int genClose(int fd){
 assert(fd>=0);if(fd==archive_fd)archive_fd=-1;return close(fd);
}
static int genMkdir(const char *p,int mode){return mkdir(translate(p),mode)<0?-errno:0;}
static int fileXioGetStat(const char *p,iox_stat_t *out){
 memset(out,0,sizeof(*out));
 if(!strncmp(p,"hdd0:",5)){
  for(unsigned i=0;i<HDD_INSTALL_LINUX_PARTITIONS;i++){
   if(strcmp(p+5,linux_names[i]))continue;
   out->mode=0x83;out->size=settings.linux[i].sectors;out->private_5=settings.linux[i].start;return 0;
  }
  return -ENOENT;
 }
 struct stat st;if(stat(translate(p),&st)<0)return -errno;out->mode=st.st_mode;out->size=st.st_size;return 0;
}
#define genGetStat fileXioGetStat
static int genRemove(char *p){return unlink(translate(p))<0?-errno:0;}
static int fileXioRename(const char *from,const char *to){
 char src[2048];strcpy(src,translate(from));return rename(src,translate(to))<0?-errno:0;
}
static int fileXioMount(const char *p,const char *partition,int mode){
 unsigned slot=p[3]-'0';assert(slot<4&&!(slots&(1u<<slot))&&mode==1);
 assert(!strcmp(partition,slot==0?"hdd0:__system":slot==1?"hdd0:__sysconf":"hdd0:__contents"));
 slots|=1u<<slot;mounted++;return 0;
}
static int fileXioUmount(const char *p){
 unsigned slot=p[3]-'0';assert(slot<4&&slot!=2&&(slots&(1u<<slot))&&archive_fd<0);
 slots&=~(1u<<slot);unmounted++;return 0;
}
'''
a = source.index('static const char *const linux_names')
code += source[a:source.index('static uint32_t le32(', a)] + function('static uint32_t le32(')
output = (root / 'src/hdd_install_ps2.c').read_text()
for sig in ('static int pathJoin(', 'static int readAll(', 'static int writeAll(', 'static int closeResult(',
            'static int validLanguage('):
    code += function(sig, output)
code += output[output.index('static int outputPath('):output.index('void hddInstallRelease(')]
code += function('int hddInstallEnsureDirectory(', output)
end_record = output.index('} UpdateRebuild;') + len('} UpdateRebuild;')
code += output[output.rindex('typedef struct {', 0, end_record):end_record] + '\n'
code += function('int hddInstallUpdateSaveRebuild(', output) + function('static int readRebuild(', output)
a = source.index('typedef struct PendingPfsFile {')
code += source[a:source.index('} Payload;', a) + len('} Payload;')]
for sig in ('static int routePath(', 'static int mkdirParents(', 'static int stagePfsFile(',
            'static int mountTargets(', 'static int unmountTargets(', 'static int finishPfsFiles(',
            'static int checkRequiredEntry(', 'static int begin(', 'static int data(',
            'static int end(', 'static int readArchive(', 'static int archives(', 'static int verifyRequired(',
            'int hddInstallPsbbnPayload(', 'static int updateExtents(', 'int hddInstallPsbbnUpdatePayload('):
    code += function(sig)
code += r'''
static void put32(unsigned char *p,uint32_t n){for(unsigned i=0;i<4;i++)p[i]=n>>(8*i);}
static int rawRead(void *ctx,uint32_t lba,unsigned n,void *p){
 HddInstall *in=ctx;unsigned char *bytes=p;assert(n==2);memset(p,0,1024);
 unsigned i=0;while(i<10&&in->linux[i].start!=lba)i++;assert(i<10);
 put32(bytes+4,0x00415041);strcpy((char*)bytes+16,linux_names[i]);
 put32(bytes+64,lba);put32(bytes+68,in->linux[i].sectors);put32(bytes+72,i==1?0x82:0x83);
 uint32_t sum=0;for(unsigned w=1;w<256;w++)sum+=le32(bytes+w*4);put32(bytes,sum);return 0;
}
static int rawFlush(void *ctx){assert(ctx);raw_flushes++;return 0;}
int main(int argc,char **argv){
 assert(argc==3);work=argv[1];scenario=atoi(argv[2]);int linux=scenario==5||scenario==6||scenario==19||scenario>=26;
 settings.flags=(scenario>=26?HDD_INSTALL_HOSD|HDD_INSTALL_APPS|HDD_INSTALL_JAIL_HOSD:7)|
                (linux?HDD_INSTALL_PS2LINUX:0);settings.jail=1;
 settings.stage_on_ata=scenario==14||scenario>=20;slots=settings.stage_on_ata?0:4;
 strcpy(settings.stage,settings.stage_on_ata?"ata0:/tmp":"pfs2:/tmp");
 if(scenario>=20&&scenario<=25)strcpy(settings.stage,HDD_INSTALL_UPDATE_STAGE);
 settings.apa_sectors=131072*2048;
 for(unsigned i=0;i<10;i++){
  settings.linux[i].start=(scenario>=20?262144:2048)+i*10000000;
  settings.linux[i].sectors=hddInstallPartitionMb(&settings,i)*2048;
 }
 if(scenario==28){
  settings.flags=(settings.flags&~HDD_INSTALL_JAIL_HOSD)|HDD_INSTALL_EXISTING|HDD_INSTALL_KEEP_HOME;
  settings.jail=settings.stage_on_ata=0;slots=4;strcpy(settings.stage,"pfs2:/tmp");
 }
 const unsigned assets[]={HI_SYSTEM,HI_LANGUAGE,HI_PS2LINUX};
 for(unsigned i=0;i<(linux?3u:2u);i++){
  char path[2048];struct stat st;
  snprintf(path,sizeof(path),"%s/%s",settings.stage,hddInstallAssetName(assets[i]));
  if(scenario>=26&&assets[i]==HI_LANGUAGE)continue;
  assert(!stat(translate(path),&st));settings.sizes[assets[i]]=st.st_size;
 }
 HddFormatIo io={.context=&settings,.read=rawRead,.flush=rawFlush};
 if(scenario>=20&&scenario<=25){
  /* The real updater starts with empty cached extents for protected volumes. */
  for(unsigned i=0;i<10;i++)if(!((1u<<i)&(SYSTEM_REBUILD|CHANNEL_REBUILD|(1u<<4))))settings.linux[i].sectors=0;
  strcpy(settings.language.code,"eng");
  settings.update_assets=(1u<<HI_SYSTEM)|(1u<<HI_LANGUAGE);
  if(scenario==23){
   char path[2048];struct stat st;
   snprintf(path,sizeof(path),"%s/%s",settings.stage,hddInstallAssetName(HI_CHANNELS));
   assert(!stat(translate(path),&st));settings.sizes[HI_CHANNELS]=st.st_size;
   settings.update_assets=1u<<HI_CHANNELS;strcpy(settings.language.code,"jpn");
  }
  if(scenario==24)settings.update_assets=1u<<HI_LANGUAGE;
  fail_rebuild=scenario==25;
  int ret=hddInstallPsbbnUpdatePayload(&settings,&io);
  if(scenario==25){
   assert(ret==-EIO&&settings.update_rebuild&&!finished&&raw_flushes==1);
   settings.update_assets=0;
   memset(settings.sizes,0,sizeof(settings.sizes));
   strcpy(settings.language.code,"jpn");
   assert(readRebuild(&settings)==0&&!strcmp(settings.language.code,"eng")&&settings.sizes[HI_SYSTEM]);
   fail_rebuild=0;
   created=mounted=unmounted=replays=raw_flushes=0;
   ret=hddInstallPsbbnUpdatePayload(&settings,&io);
  }
  if(scenario==21||scenario==22){
   assert(ret<0&&!created&&!mounted&&!settings.update_rebuild&&!overlay_opens&&!raw_flushes);
  }else{
   assert(!ret&&!slots&&mounted==2&&unmounted==2&&!config_writes);
   if(scenario==24)assert(!created&&!settings.update_rebuild&&overlay_opens==1&&replays==2&&finished==1);
   else assert(rebuilt==(scenario==23?CHANNEL_REBUILD:SYSTEM_REBUILD)&&
               settings.update_rebuild&&replays==1&&raw_flushes==1&&finished==created&&!overlay_opens);
  }
  return 0;
 }
 if(scenario==17){hddInstallRecoveryBegin();hddInstallCancelStart();}
 int ret=hddInstallPsbbnPayload(&settings,&io);
 if(scenario>=26){
  unsigned installed=scenario==28?1:2;
  assert(created==installed&&rebuilt==(scenario==28?(1u<<8):((1u<<8)|(1u<<9)))&&swap_writes==1);
  assert(!config_writes&&!linux1&&!linux4);
  assert(!archive_seeks&&archive_fd<0&&slots==(scenario==28?4u:0u)&&mounted==unmounted);
  if(scenario!=27)assert(!ret&&settings.populated&&finished==installed&&archive_opens==2&&raw_flushes==1);
  else assert(ret==-EINVAL&&!settings.populated&&!finished&&archive_opens==1&&!raw_flushes);
  return 0;
 }
 if(scenario==17){
  assert(ret==-ECANCELED&&pauses==1&&!settings.populated&&!settings.error[0]&&archive_opens==1);
  hddInstallRecoveryEnd();
 }
 if(scenario==13||scenario==14){
  assert(!ret&&finished==created&&config_writes==1&&archive_opens==2&&entries>6000&&settings.populated);
  assert(full_archive_reads==settings.sizes[HI_SYSTEM]/(128*1024)&&full_archive_reads>1);
 }
 else if(scenario==0||scenario==5){assert(!ret&&finished==created&&config_writes==1&&archive_opens==(linux?3u:2u)&&destinations>=6&&linux1==2&&linux4==2);}
 else{
  assert(ret<0&&!finished&&config_writes==(scenario==8));
  assert(!strstr(settings.error,"Boot MBR"));
  if(scenario==1)assert(strstr(settings.error,"required archive entry")&&strstr(settings.error,"__system/osd100/TEXIMAGE"));
  if(scenario==2)assert(strstr(settings.error,"language.tar.gz")&&!strstr(settings.error,"__linux.1/revisit"));
  if(scenario==6)assert(strstr(settings.error,"required archive entry")&&strstr(settings.error,"PS2Linux.tar.gz bin/sh"));
  if(scenario==7)assert(strstr(settings.error,"after extracting __linux.1/etc/httpd/conf/httpd.conf"));
  if(scenario==8)assert(strstr(settings.error,"Installing launchers and boot configuration")&&!strstr(settings.error,"httpd.conf"));
  if(scenario==9)assert(strstr(settings.error,"while processing __linux.1/etc/httpd/conf/httpd.conf"));
  if(scenario==15)assert(archive_opens==1&&strstr(settings.error,"Reading or validating system.tar.gz"));
  if(scenario==16)assert(ret==-EIO&&strstr(settings.error,"while processing __linux.1/bulk/first95"));
  if(scenario==18)assert(ret==-EINVAL&&!settings.populated&&strstr(settings.error,"language.tar.gz __system/p2lboot/vmlinux"));
  if(scenario==19)assert(ret==-EINVAL&&!settings.populated&&strstr(settings.error,"PS2Linux.tar.gz bin/sh"));
 }
 assert(mounted==3&&unmounted==mounted&&(entries>0||scenario>=11)&&slots==(settings.stage_on_ata?0u:4u));
 assert(archive_fd<0&&!archive_seeks&&raw_flushes==(ret==0));
 assert(archive_log_flushes==archive_log_lines&&archive_log_flushes==2*archive_opens+destinations);
 puts("PASS: single-pass extraction checks CRCs, required boot files, protected paths and capacity before clean/boot commit");
}
'''


def archive(path, entries, bad_padding=False):
    payload = io.BytesIO()
    with tarfile.open(fileobj=payload, mode='w') as t:
        for name, content in entries:
            e = tarfile.TarInfo(name)
            if content is None:
                e.type = tarfile.DIRTYPE
                e.mode = 0o755
                t.addfile(e)
            else:
                e.mode = 0o644
                e.size = len(content)
                t.addfile(e, io.BytesIO(content))
    tar_data = payload.getvalue()
    if bad_padding:
        tar_data = tar_data[:-1] + b"X"
    path.write_bytes(gzip.compress(tar_data, mtime=0))


with tempfile.TemporaryDirectory(prefix='hdd-installer-streaming-') as directory:
    d = Path(directory)
    (d / 'test.c').write_text(code)
    (d / 'kernel.h').write_text('int DIntr(void); int EIntr(void);')
    (d / 'delaythread.h').write_text('int DelayThread(int);')
    subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    '-D_EE', '-I', str(d), '-I', str(root / 'include'), str(d / 'test.c'), str(root / 'src/hdd_install_plan.c'), str(root / 'src/hdd_install_recovery.c'),
                    str(root / 'src/install_tar.c'), '-lz', '-o', str(d / 'test')], check=True)
    required = ['__system/p2lboot/osdboot.elf', '__system/p2lboot/vmlinux', '__linux.1/sbin/init',
                '__linux.1/bin/sh', '__linux.1/etc/fstab', '__linux.4/bn/script/utility/sysconf.xml']
    required += ['__system/osd100/' + name for name in ('OSDSYS_A.XLF', 'FNTOSD', 'ICOIMAGE', 'JISUCS', 'SKBIMAGE', 'SNDIMAGE', 'TEXIMAGE')]
    for scenario in range(26):
        work = d / str(scenario)
        work.mkdir()
        for i in range(4): (work / f'pfs{i}').mkdir()
        stage = work / ('ata/PSBBN_DP_UPDATE' if scenario >= 20 else 'ata/tmp' if scenario == 14 else 'pfs2/tmp')
        stage.mkdir(parents=True)
        names = required[:-1] if scenario == 1 else required
        entries = [(name, b'fixture') for name in names]
        if scenario == 3: entries.append(('__system/osdmenu/hosdmenu.elf', b'protected'))
        if scenario == 4: entries.append(('__system/oversized', bytes(33 * 1024 * 1024)))
        entries.append(('__contents/fixture', b'contents data'))
        entries.append(('__linux.1/revisit', b'partition revisited later in the same archive'))
        if scenario in (0, 5):
            entries.extend((('__contents/fixture', b'last entry wins'), ('__contents/empty', b'')))
        kernel = work / 'pfs0/p2lboot/vmlinux'
        if scenario == 0:
            kernel.parent.mkdir()
            (kernel.parent / 'keep').write_bytes(b'existing contents')
            entries.append(('__system/p2lboot', None))
        if 13 <= scenario <= 17:
            rng = random.Random(0)
            entries.extend((f'__linux.1/bulk/first{i}', rng.randbytes(96)) for i in range(1995))
            entries.extend((f'__linux.4/bulk/independent{i}', rng.randbytes(96)) for i in range(1998))
            entries.extend((f'__linux.1/bulk/second{i}', rng.randbytes(96)) for i in range(2002))
        if scenario in (15, 16, 17):
            kernel.parent.mkdir()
            kernel.write_bytes(b'previous good kernel')
        if scenario >= 20:
            kernel.parent.mkdir()
            kernel.write_bytes(b'previous good kernel')
            (work / 'pfs3/fixture').write_bytes(b'existing contents')
            if scenario != 22:
                entries.append(('__linux.5/payload', b'net'))
            entries.extend((('__sysconf/conf/system.ini', b'archive configuration'),
                            ('__sysconf/replace', b'updated file'),
                            ('__linux.7/keep', b'protected volume')))
            (work / 'pfs1/conf').mkdir()
            (work / 'pfs1/conf/system.ini').write_bytes(b'existing configuration')
            (work / 'pfs1/replace').write_bytes(b'existing file')
        archive(stage / 'system.tar.gz', entries, bad_padding=scenario == 15)
        if scenario in (11, 12):
            kernel.parent.mkdir()
            kernel.write_bytes(b'previous good kernel')
            entry = tarfile.TarInfo('__system/p2lboot/vmlinux')
            entry.size = 65536
            partial = b'X' * (0 if scenario == 11 else 32768)
            (stage / 'system.tar.gz').write_bytes(gzip.compress(entry.tobuf() + partial, mtime=0))
        language = [('__linux.4/translation', b'localized')]
        if scenario == 10:
            language.extend((('__system/p2lboot/vmlinux', b'bad overlay'), ('__contents/unpublished', b'new file')))
        if 7 <= scenario <= 17:
            language.append(('__linux.1/etc/httpd/conf/httpd.conf', b'httpd fixture'))
        if scenario == 18:
            language.append(('__system/p2lboot/vmlinux', b''))
        archive(stage / 'language.tar.gz', language, bad_padding=scenario == 7)
        if scenario in (2, 10, 21):
            p = stage / 'language.tar.gz'
            corrupted = bytearray(p.read_bytes()); corrupted[-8] ^= 1; p.write_bytes(corrupted)
        if scenario in (5, 6, 19):
            linux_entries = [('sbin/init', b'init')]
            if scenario != 6:
                linux_entries.append(('bin/sh', b'' if scenario == 19 else b'shell'))
            archive(stage / 'PS2Linux.tar.gz', linux_entries)
        if scenario == 23:
            archive(stage / 'channels.tar.gz', [('__linux.9/channel', b'full channel pack')])
        subprocess.run([str(d / 'test'), str(work), str(scenario)], check=True)
        if scenario in (0, 5):
            assert (work / 'pfs3/fixture').read_bytes() == b'last entry wins'
            assert (work / 'pfs3/empty').read_bytes() == b''
            assert not (work / 'pfs2/fixture').exists()
        if scenario == 0:
            assert kernel.read_bytes() == b'fixture'
            assert (kernel.parent / 'keep').read_bytes() == b'existing contents'
        if scenario == 10:
            assert kernel.read_bytes() == b'fixture'
            assert not (work / 'pfs3/unpublished').exists()
        if scenario in (11, 12, 15, 16):
            assert kernel.read_bytes() == b'previous good kernel'
        if scenario in (13, 14):
            assert (work / 'pfs3/fixture').read_bytes() == b'contents data'
            assert kernel.read_bytes() == b'fixture'
        if scenario == 18:
            assert kernel.read_bytes() == b'fixture'
        if scenario >= 20:
            assert kernel.read_bytes() == (b'fixture' if scenario in (20, 25) else b'previous good kernel')
            assert (work / 'pfs1/replace').read_bytes() == (b'updated file' if scenario in (20, 25) else b'existing file')
            assert (work / 'pfs1/conf/system.ini').read_bytes() == b'existing configuration'
            assert (work / 'pfs3/fixture').read_bytes() == b'existing contents'
        assert not list(work.rglob('.LSINST-*'))
    for scenario in (26, 27, 28):
        work = d / str(scenario)
        for part in ('pfs0', 'pfs1', 'pfs3'):
            (work / part).mkdir(parents=True)
        stage = work / ('pfs2/tmp' if scenario == 28 else 'ata/tmp')
        stage.mkdir(parents=True)
        loader = bytearray(128)
        loader[:6] = b'\x7fELF\x01\x01'
        loader[18] = 0 if scenario == 27 else 8
        archive(stage / 'system.tar.gz', [
            ('__linux.1/bin/sh', b'Navigator payload'),
            ('__system/p2lboot/osdboot.elf', loader),
            ('__system/p2lboot/vmlinux', b'Navigator kernel'),
        ])
        archive(stage / 'PS2Linux.tar.gz', [('sbin/init', b'init'), ('bin/sh', b'shell')])
        subprocess.run([str(d / 'test'), str(work), str(scenario)], check=True)
        target = work / 'pfs0/p2lboot/linuxboot.elf'
        if scenario != 27:
            assert target.read_bytes() == loader
        else:
            assert not target.exists()
        assert not (work / 'pfs0/p2lboot/osdboot.elf').exists()
        assert not (work / 'pfs0/p2lboot/vmlinux').exists()
        assert not list(work.rglob('.LSINST-*'))
    print('PASS: standalone Linux initializes swap, writes its loader and root, and preserves an existing ext2 home')
    print('PASS: large archives stream once from PFS and ATA staging, with logs saved at archive and destination boundaries')
    print('PASS: archive and ext2 write failures preserve existing PFS files without publishing partial files')
    print('PASS: required files survive invalid overlays and archive reads handle short reads without seeking')
    print('PASS: full updates rebuild only the target ext2 filesystems, verify archives before writes, and commit PFS files individually')
