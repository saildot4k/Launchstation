"""Run the real PFSAPA codec and EE adapter against simulated fileXio disks."""
from pathlib import Path
import struct
import subprocess
import tempfile
import zlib

root = Path(__file__).resolve().parents[1]
source = (root / "src/hdd_backup_ps2.c").read_text()
code = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include "hdd_backup.h"
#include "hdd_game_io.h"
#define MAX_PATH 1025
#define SECTORS 16384
#define SIZE (SECTORS*512)
#define START 262144
enum {FIO_O_RDONLY=1,FIO_O_WRONLY=2,FIO_O_CREAT=4,FIO_O_EXCL=8};
enum {HIOCNSUB=1,HIOCGETSIZE,HIOCGETPARTSTART,HIOCADDSUB,HIOCFLUSH,HDIOC_MAXSECTOR};
typedef int iox_stat_t;
static unsigned char src[2][SIZE], dst[2][SIZE], archive[2*SIZE+8192];
static unsigned cursor, slice, pos, len, commits, creates, removed, writeFail, fileExists, exists;
static unsigned estimating, opened, updates, archiveClosed, partitionClosed;
static int disconnected;
static void dashWorkerStatus(const char*s,unsigned n,unsigned total){
    assert(s&&total&&n<=total);
    if(estimating)assert(!strcmp(s,"Reading allocation map"));
    if(!strncmp(s,"Backup size: ",13)){
        char expected[32];hddBackupFormatSize(expected,sizeof(expected),len);
        assert(!strcmp(s+13,expected));
        updates++;
    }
}
static int genGetStat(const char*p,int*s){(void)p;(void)s;return fileExists?0:-ENOENT;}
static int genDclose(int fd){(void)fd;return 0;}
static int genDopen(char*p){(void)p;return -ENOENT;}
static int genOpen(const char*p,int mode){
    (void)p;pos=0;opened++;
    if(mode!=1){assert(mode==14);len=0;}
    return 8;
}
static int genWrite(int fd,const void*p,unsigned n){
    assert(fd==8&&pos+n<=sizeof(archive));if(n>4373)n=4373;
    if(disconnected && pos>=1048576)return -ETIMEDOUT;
    memcpy(archive+pos,p,n);pos+=n;len=pos;return n;
}
static int genRead(int fd,void*p,unsigned n){
    assert(fd==8);if(n>len-pos)n=len-pos;if(n>997)n=997;
    if(disconnected && pos>=1048576)return -ETIMEDOUT;
    memcpy(p,archive+pos,n);pos+=n;return n;
}
static int genClose(int fd){assert(fd==8);archiveClosed++;return 0;}
static int genRenameNoReplace(const char*a,const char*b){assert(strstr(a,".tmp")&&strstr(b,".BIN"));return 0;}
static int genRemove(char*p){(void)p;return disconnected?-ETIMEDOUT:0;}
static void filerSizeCacheInvalidate(const char*p){(void)p;}
static int fileXioGetStat(const char*p,int*s){(void)s;assert(!strcmp(p,"hdd0:+TEST"));return exists?0:-ENOENT;}
static int fileXioOpen(const char*p,int mode,int a){
    assert(!a);
    if(mode!=1){assert(mode==14&&strstr(p,",,,8M,PFS"));creates++;commits=0;}
    return 9;
}
static int fileXioClose(int fd){assert(fd==9);partitionClosed++;return 0;}
static int fileXioRemove(const char*p){assert(strstr(p,"hdd0:LS.PFS.")==p);removed++;return 0;}
static int fileXioIoctl2(int fd,int cmd,void*p,unsigned n,void*out,int size){
    assert(fd==9&&!out&&!size);
    switch(cmd){
        case HIOCNSUB:return 1;
        case HIOCGETSIZE:return SECTORS;
        case HIOCGETPARTSTART:return START;
        case HIOCADDSUB:assert(!strcmp(p,"8M"));return 0;
        case HIOCFLUSH:return 0;
        case HDD_IOC_PFS_CURSOR:{
            HddPfsCursor*c=p;assert(n==sizeof(*c)&&c->slice<2);
            slice=c->slice;cursor=c->sector*512;return 0;
        }
        case HDD_IOC_PFS_COMMIT:{
            HddPfsCommit*c=p;assert(n==sizeof(*c)&&c->slice==1-commits);
            assert(!memcmp(c->header,src[c->slice],1024));commits++;return 0;
        }
        default:abort();
    }
}
static int fileXioRead(int fd,void*p,unsigned n){
    assert(fd==9&&!((uintptr_t)p&63)&&cursor+n<=SIZE);
    if(estimating){
        unsigned sector=cursor/512;
        assert((sector==0&&n==1024) || (slice==0&&sector==8192&&n==512) ||
               (slice==0&&sector==8208&&n==1024) || (sector==(slice?8:8200)&&n==512));
    }
    /* Fail if the reader fetches free zones, even in a mixed chunk. */
    unsigned char*map=src[slice]+(slice?8:8200)*512;
    for(unsigned z=cursor/4096;z<=(cursor+n-1)/4096;z++)assert(map[z/8]&(1u<<(z%8)));
    memcpy(p,src[slice]+cursor,n);cursor+=n;return n;
}
static int fileXioWrite(int fd,void*p,unsigned n){
    assert(fd==9&&!((uintptr_t)p&63)&&cursor>=1024&&cursor+n<=SIZE);
    if(writeFail&&slice)return -EIO;
    memcpy(dst[slice]+cursor,p,n);cursor+=n;return n;
}
static int fileXioDevctl(const char*p,int cmd,void*a,int n,void*b,int m){
    assert(!strcmp(p,"hdd0:")&&cmd==HDIOC_MAXSECTOR&&!a&&!n&&!b&&!m);return SECTORS;
}
static int hddCheckAllocation(uint32_t n){assert(n==SECTORS);return 0;}
static int Timer(void){return 1;}
'''
code += source[source.index("typedef struct {"):]
code += r'''
static void makeDisk(void){
    memset(src,0x5c,sizeof(src));memset(dst,0xcc,sizeof(dst));
    for(unsigned i=0;i<2;i++){
        uint32_t *a=(void*)src[i];memset(a,0,1024);
        a[1]=0x415041;a[16]=START+i*SECTORS;a[17]=SECTORS;a[18]=0x100|(i<<16);
        if(i){a[22]=START;a[23]=1;}
        else{memcpy(a+4,"+TEST",5);a[12]=1234;a[20]=999;a[19]=1;a[128]=START+SECTORS;a[129]=SECTORS;}
        for(int k=1;k<256;k++)a[0]+=a[k];
        unsigned char*map=src[i]+(i?8:8200)*512;
        memset(map,0,4096);
        for(unsigned z=0;z<(i?2:1060);z++)map[z/8]|=1<<(z%8);
        map[1900/8]|=1<<(1900%8);
    }
    uint32_t super[]={0x50465300,3,0,0,4096,1,1026,32<<16,1058,1<<16};
    memcpy(src[0]+8192*512,super,sizeof(super));
    uint32_t *log=(void*)(src[0]+1026*4096);memset(log,0,1024);log[0]=0x5046534c;
}
/* The same 8 GiB partition fits FAT32 when sparse, but must be refused
 * before opening an output file when allocated data crosses UINT32_MAX. */
static int largeDisk(void*ctx,unsigned i,uint32_t at,void*p,unsigned n){
    assert(!i);
    memset(p,0,n*512);
    if(!at){
        uint32_t*a=p;
        a[1]=0x415041;a[16]=a[17]=1u<<24;a[18]=0x100;
        memcpy(a+4,"+LARGE",6);
        for(int k=1;k<256;k++)a[0]+=a[k];
    }else if(at==8192){
        uint32_t sb[]={0x50465300,3,0,0,4096,0,1089,32<<16,1121,1<<16};
        memcpy(p,sb,sizeof(sb));
    }else if(at==1089*8){
        *(uint32_t*)p=0x5046534c;
    }else if(at>=8200&&at<8712){
        if(ctx)memset(p,0xff,n*512);
        else if(at==8200)memset(p,0xff,141);
    }else *(unsigned char*)p=1;
    return 0;
}
int main(int argc,char**argv){
    assert(argc==2);makeDisk();
    char label[32];
#define CHECK_SIZE(n,s) do{hddBackupFormatSize(label,sizeof(label),n);assert(!strcmp(label,s));}while(0)
    CHECK_SIZE(0,"0 bytes");CHECK_SIZE(1,"1 byte");CHECK_SIZE(1023,"1023 bytes");
    CHECK_SIZE(1024,"1.00 KiB");CHECK_SIZE(1536,"1.50 KiB");CHECK_SIZE(2047,"2.00 KiB");
    CHECK_SIZE((1u<<20)-1,"1.00 MiB");CHECK_SIZE(1u<<20,"1.00 MiB");CHECK_SIZE(1300234,"1.24 MiB");CHECK_SIZE(1u<<30,"1.00 GiB");
    CHECK_SIZE(9ULL<<30,"9.00 GiB");CHECK_SIZE(1537ULL<<30,"1537.00 GiB");
    assert(!hddBackupDevice("mc0:/")&&!hddBackupDevice("vmc1:/")&&!hddBackupDevice("hdd0:/+TEST/"));
    assert(hddBackupDevice("ata0:/")&&hddBackupDevice("usb1:/")&&hddBackupDevice("udpfs:/"));
    assert(!pfsBackupNameValid("bad,name")&&!pfsBackupNameValid("__mbr"));
    HddBackupJob j={.name="+TEST",.source_lba=START};
    const char*p="usb0:TEST.BIN";
    fileExists=1;assert(hddBackupRun(&j,HDD_BACKUP_SAVE,p)==-EEXIST);fileExists=0;
    src[0][1026*4096+4]=1;assert(hddBackupRun(&j,HDD_BACKUP_SAVE,p)<0);
    src[0][1026*4096+4]=0;
    opened=len=updates=0;
    estimating=1;
    assert(!hddBackupRun(&j,HDD_BACKUP_ESTIMATE,p));
    assert(!opened&&!len&&!creates&&j.mib==16&&j.used==(1061+3)*4096ULL);
    uint64_t predicted=j.bytes;
    /* 6 main and 2 sub chunks, including two short final chunks. */
    assert(predicted==320+2048+16*8+8+8*1048576ULL-2048);
    estimating=0;
    /* A failed network write closes both handles. The server may also
     * reject cleanup, so the dashboard needs the separate cleanup status. */
    HddBackupJob interrupted=j;
    disconnected=1;archiveClosed=partitionClosed=0;
    assert(hddBackupRun(&interrupted,HDD_BACKUP_SAVE,"udpfs:/TEST.BIN")==-ETIMEDOUT);
    assert(archiveClosed==1&&partitionClosed==1&&interrupted.cleanup==-ETIMEDOUT);
    disconnected=0;updates=0;
    assert(!hddBackupRun(&j,HDD_BACKUP_SAVE,p));assert(len==j.bytes&&len==predicted&&updates==17);
    FILE*f=fopen(argv[1],"wb");assert(f&&fwrite(archive,1,len,f)==len&&!fclose(f));
    memset(&j,0,sizeof(j));p="udpfs:/TEST.BIN";
    for(unsigned i=0;i<5;i++){
        unsigned off[]={0,321,2400,len-1,320+2048};
        archive[off[i]]^=1;assert(hddBackupRun(&j,HDD_BACKUP_VERIFY,p)<0);archive[off[i]]^=1;
    }
    len--;assert(hddBackupRun(&j,HDD_BACKUP_VERIFY,p)<0);len+=2;
    assert(hddBackupRun(&j,HDD_BACKUP_VERIFY,p)<0);len--;
    exists=1;assert(hddBackupRun(&j,HDD_BACKUP_VERIFY,p)==-EEXIST);exists=0;
    assert(!hddBackupRun(&j,HDD_BACKUP_VERIFY,p)&&j.slices==2&&j.mib==16&&!creates);
    exists=1;assert(hddBackupRun(&j,HDD_BACKUP_RESTORE,p)==-EEXIST&&!creates);exists=0;
    writeFail=1;assert(hddBackupRun(&j,HDD_BACKUP_RESTORE,p)==-EIO&&removed==1&&!commits);writeFail=0;
    archive[len-1]^=1;assert(hddBackupRun(&j,HDD_BACKUP_RESTORE,p)<0&&removed==2&&!commits);
    archive[len-1]^=1;
    disconnected=1;archiveClosed=partitionClosed=0;
    assert(hddBackupRun(&j,HDD_BACKUP_VERIFY,p)==-ETIMEDOUT);
    assert(archiveClosed==1&&!partitionClosed&&removed==2);
    assert(hddBackupRun(&j,HDD_BACKUP_RESTORE,p)==-ETIMEDOUT);
    assert(archiveClosed==2&&partitionClosed==1&&removed==3&&!commits);
    disconnected=0;
    assert(!hddBackupRun(&j,HDD_BACKUP_RESTORE,p)&&commits==2);
    for(unsigned i=0;i<2;i++){
        unsigned char*map=src[i]+(i?8:8200)*512;
        for(unsigned k=0;k<SIZE;k++){
            unsigned z=k/4096;
            assert(dst[i][k]==(k<1024?0xcc:(map[z/8]&(1<<(z%8)))?src[i][k]:0));
        }
    }
    Transfer t={.partition=9,.saving=1};
    PfsBackupIO io={&t,NULL,disk,NULL};uint32_t sizes[]={SECTORS,SECTORS};
    PfsBackup*b=memalign(64,sizeof(*b));assert(b);
    assert(pfsBackupSave(b,&io,"+TEST",2,sizes,len-1)==-EFBIG);
    assert(!pfsBackupSave(b,&io,"+TEST",2,sizes,len)&&b->bytes==len);
    /* An allocated but all-zero chunk is counted in the bound, omitted on save. */
    memset(src[1]+1900*4096,0,4096);
    uint64_t used;
    assert(!pfsBackupEstimate(b,&io,"+TEST",2,sizes,&used)&&b->bytes==predicted);
    assert(!pfsBackupSave(b,&io,"+TEST",2,sizes,len)&&b->bytes==predicted-1048576+1024);
    /* An allocated zone spanning two archive chunks is counted only once. */
    src[1][8*512+256/8]|=1;
    assert(!pfsBackupEstimate(b,&io,"+TEST",2,sizes,&used));
    assert(used==1065*4096ULL&&b->bytes==predicted+1048576);
    uint32_t big=1u<<24;
    io.disk=largeDisk;io.ctx=NULL;
    assert(!pfsBackupSave(b,&io,"+LARGE",1,&big,UINT32_MAX)&&b->bytes<10*1024*1024);
    io.ctx=&t;
    assert(!pfsBackupEstimate(b,&io,"+LARGE",1,&big,&used));
    assert(used==(8ULL<<30)&&b->bytes==used+320+8+8192*8);
    assert(pfsBackupSave(b,&io,"+LARGE",1,&big,UINT32_MAX)==-EFBIG&&b->bytes<=UINT32_MAX);
    free(b);
}
'''
with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    (work / "test.c").write_text(code)
    subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                    "-I", str(root / "include"), str(work / "test.c"),
                    str(root / "src/hdd_backup.c"), "-lz", "-o", str(work / "run")], check=True)
    archive = work / "TEST.BIN"
    subprocess.run([str(work / "run"), str(archive)], check=True)
    # Independent reader following the supplied pfsshell v2 wire layout.
    with archive.open("rb") as f:
        head = f.read(320)
        assert struct.unpack_from("<8sII33s", head) == (b"PFSAPA\r\n", 2, 2, b"+TEST".ljust(33, b"\0"))
        assert zlib.crc32(head[:316]) == struct.unpack_from("<I", head, 316)[0]
        assert zlib.crc32(f.read(2048)) == struct.unpack_from("<I", head, 312)[0]
        for sectors in struct.unpack_from("<II", head, 52):
            for start in range(2, sectors, 2048):
                n = min(2048, sectors - start) * 512
                present, crc = struct.unpack("<II", f.read(8))
                data = f.read(n) if present else bytes(n)
                assert len(data) == n and zlib.crc32(data) == crc
        assert f.read() == b"PFSAPEND"
print("PASS: sparse PFSAPA v2 round trip, free zones, CRCs, size limit, duplicate and failure cleanup")
