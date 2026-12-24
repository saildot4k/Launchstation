"""Production APA cache/journal/allocator on a sparse disk, including lost writes."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
apa = (root / 'iop/ps2hdd_osd/apa.c').read_text()
hdd = (root / 'iop/ps2hdd_osd/hdd.c').read_text()
fio = (root / 'iop/ps2hdd_osd/hdd_fio.c').read_text()


def function(source, signature):
    start = source.index(signature)
    depth = 0
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*|[{}]', source[start:], re.S):
        depth += (token.group() == '{') - (token.group() == '}')
        if not depth and token.group() == '}':
            return source[start:start + token.end()] + '\n'
    raise AssertionError(signature)


code = r'''
#include <assert.h>
#include <stddef.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "libapa.h"
#include "hdd_blkio.h"
#include "hdd_partition_dates.h"
#include "hdd_system_passwords.h"
#include "hdd_game_io.h"
#define FIO_O_WRONLY 2
typedef struct iomanX_iop_file { unsigned unit, mode; } iomanX_iop_file_t;
#include "hdd.h"
#define APA_TYPE_PFS 0x100
static int apaMaxOpen = 1;
static hdd_file_slot_t hddFileSlots[1];
#define MB 2048u
#define MINI (8*MB)
#define BLOCKS 8192
static apa_header_t disk[BLOCKS];
static unsigned char reserved[264*512] __attribute__((aligned(64)));
static apa_device_t hddDevices[1];
const char apaMBRMagic[]="Sony Computer Entertainment Inc.";
static u32 fail_lba, drop_write_lba;
static int failures, fail_read;
static unsigned writes;
void *apaAllocMem(int n){return malloc(n);}
void apaFreeMem(void*p){free(p);}
int apaGetTime(apa_ps2time_t*t){memset(t,0,sizeof(*t));return 0;}
int blkIoFlushCache(int device){assert(!device);return 0;}
int blkIoDmaTransfer(int device,void*data,u32 lba,u32 count,int writing){
    assert(!device&&count&&count<=2);
    if(lba==fail_lba && failures && writing!=fail_read){failures--;return -EIO;}
    if(writing && drop_write_lba && lba==drop_write_lba){drop_write_lba=0;return 0;}
    /* hddFormat clears the old PFS superblocks outside the APA headers. */
    if(lba % (128*MB) == 8192 && writing && count==2) return 0;
    void *p;
    if(lba<264 && lba>=2){assert(lba+count<=264);p=reserved+lba*512;}
    else {assert(!(lba%MINI)&&count==2&&lba/MINI<BLOCKS);p=&disk[lba/MINI];}
    if(writing){memcpy(p,data,count*512);writes++;}else memcpy(data,p,count*512);
    return 0;
}
'''
for sig in ('int apaCheckSum(', 'void apaSaveError(', 'int apaReadHeader(', 'int apaWriteHeader(',
            'apa_cache_t *apaFillHeader(', 'apa_cache_t *apaRemovePartition(',
            'apa_cache_t *apaInsertPartition(', 'void apaAddEmptyBlock(',
            'apa_cache_t *apaGetNextHeader(', 'apa_cache_t *apaFindPartition('):
    code += function(apa, sig)
code += function(hdd, 'apa_cache_t *hddAddPartitionHere(')
code += fio[fio.index('static const struct {\n    char id[APA_IDMAX]'):fio.index('#ifndef APA_8MB_PARTITION_SIZE')]
for sig in ('static int pfsCursor(', 'static int renameId(', 'static int pfsCommit('):
    code += function(fio, sig)
code += function(fio, 'int hddFormat(')
code += function(fio, 'static int devctlSystemPasswords(')
code += function(fio, 'static int devctlSetPartitionDates(')
# Exercise the production HIOCGETSIZE handler with the argument layout
# used by PFS on mount and by the EE HDLoader installer.
start = fio.index('        case HIOCGETSIZE:')
size_case = fio[start:fio.index('        case HIOCSETPARTERROR:', start)]
code += r'''
#define HIOCGETSIZE 0x6833
static int partitionSize(const hdd_file_slot_t *fileSlot, int cmd, void *argp, unsigned arglen)
{
    int rv = -EINVAL;
    switch (cmd) {
''' + size_case + r'''
    }
    return rv;
}
static void checkPartitionSize(void)
{
    hdd_file_slot_t slot = {.nsub = 1, .parts = {{0, 256 * MB}, {256 * MB, 128 * MB}}};
    u32 index = 0;
    assert(partitionSize(&slot, HIOCGETSIZE, &index, 0) == 256 * MB);
    index = 1;
    assert(partitionSize(&slot, HIOCGETSIZE, &index, 0) == 128 * MB);
    assert(partitionSize(&slot, HIOCGETSIZE, &index, sizeof(index)) == 128 * MB);
    assert(partitionSize(&slot, HIOCGETSIZE, &index, 1) == -EINVAL);
    assert(partitionSize(&slot, HIOCGETSIZE, NULL, 0) == -EINVAL);
    assert(partitionSize(&slot, HIOCGETSIZE, NULL, sizeof(index)) == -EINVAL);
    index = 2;
    assert(partitionSize(&slot, HIOCGETSIZE, &index, 0) == -EINVAL);
    assert(partitionSize(&slot, HIOCGETSIZE, &index, sizeof(index)) == -EINVAL);
}
static void restart(void){assert(!apaCacheDeinit()&&!apaCacheInit(20));}
static apa_cache_t *find(const char*name,int*err){char id[32]={0};strcpy(id,name);*err=0;return apaFindPartition(0,id,err);}
static apa_cache_t *add(const char*name,unsigned mb,int*err){
    u32 bins[32]={0},tail=0;apa_cache_t*c=apaCacheGetHeader(0,0,0,err);assert(c);
    do{tail=c->header->start;apaAddEmptyBlock(c->header,bins);c=apaGetNextHeader(c,err);}while(c);
    assert(!*err);apa_params_t p={0};strcpy(p.id,name);p.size=mb*MB;p.type=0x100;
    return hddAddPartitionHere(0,&p,bins,tail,err);
}
static u32 setup(void){
    memset(disk,0,sizeof(disk));memset(reserved,0,sizeof(reserved));failures=0;fail_read=0;
    assert(!apaCacheInit(20)&&!apaJournalReset(0));
    hddDevices[0].totalLBA=BLOCKS*MINI;
    apa_params_t m={0};m.type=1;strcpy(m.id,"__mbr");int err=0;
    apa_cache_t*c=apaFillHeader(0,&m,0,0,0,128*MB,&err);assert(c);
    memcpy(c->header->mbr.magic,apaMBRMagic,sizeof(apaMBRMagic));
    assert(!apaCacheFlushAllDirty(0));apaCacheFree(c);
    u32 tail=0;
    for(unsigned i=0;i<223;i++){
        char name[32];snprintf(name,sizeof(name),"PP.APP%03u",i);
        c=add(name,128,&err);assert(c&&!err);tail=c->header->start;apaCacheFree(c);
    }
    restart();return tail;
}
static apa_journal_t *journal(void){return (apa_journal_t*)(reserved+(APA_SECTOR_APAL)*512);}
static void checkPartitionDates(void)
{
    const u32 tail = setup();
    HddPartitionDateUpdate updates[2] = {
        {.sector = tail - 128 * MB, .id = "PP.APP221", .after = {.year = 2024, .month = 2, .day = 29, .second = 1}},
        {.sector = tail, .id = "PP.APP222", .after = {.year = 2024, .month = 2, .day = 29, .second = 2}},
    };
    apa_header_t *first = &disk[updates[0].sector / MINI], *last = &disk[tail / MINI];
    apa_header_t saved_first = *first, saved_last = *last;
    unsigned before = writes;
    updates[1].before.day = 1;
    assert(devctlSetPartitionDates(0, updates, sizeof(updates)) == -ESTALE);
    updates[1].before.day = 0;
    updates[1].after.day = 30;
    assert(devctlSetPartitionDates(0, updates, sizeof(updates)) == -EINVAL);
    updates[1].after.day = 29;
    assert(devctlSetPartitionDates(0, updates, sizeof(updates) - 1) == -EINVAL);
    assert(writes == before && !memcmp(&saved_first, first, sizeof(*first)));
    assert(!devctlSetPartitionDates(0, updates, sizeof(updates)) && !journal()->num);
    memcpy(&saved_first.created, &updates[0].after, sizeof(saved_first.created));
    memcpy(&saved_last.created, &updates[1].after, sizeof(saved_last.created));
    saved_first.checksum = apaCheckSum(&saved_first, 1);
    saved_last.checksum = apaCheckSum(&saved_last, 1);
    assert(!memcmp(&saved_first, first, sizeof(*first)) && !memcmp(&saved_last, last, sizeof(*last)));

    updates[0].before = updates[0].after;
    updates[1].before = updates[1].after;
    updates[0].after.second = 3;
    updates[1].after.second = 4;
    fail_lba = tail;
    failures = 1;
    assert(devctlSetPartitionDates(0, updates, sizeof(updates)) == -EINPROGRESS && journal()->num == 2);
    before = writes;
    assert(devctlSetPartitionDates(0, updates, sizeof(updates)) == -EINPROGRESS && writes == before);
    assert(apaCacheFlushAllDirty(0) == -EINPROGRESS && writes == before && journal()->num == 2);
    restart();
    assert(!apaJournalRestore(0) && !journal()->num);
    assert(first->created.sec == 3 && last->created.sec == 4);
    assert(!apaCacheDeinit());
}
static void clearPasswords(apa_header_t *h)
{
    memset(h->rpwd,0,8);memset(h->fpwd,0,8);
    h->checksum=apaCheckSum(h,1);
}
static void checkSystemPasswords(void)
{
    /* Documented on-disk RPWD, FPWD pairs from the PS2 Developer Wiki. */
    static const unsigned char pairs[2][16] = {
        {0xa7,0x40,0x9d,0x38,0xad,0xa7,0xd8,0x9e,0xfc,0x69,0x2d,0xc5,0x4d,0x75,0xcf,0xfb},
        {0x74,0x67,0xfc,0x34,0x40,0xd7,0xe5,0x17,0x2d,0x83,0x53,0x4a,0xd4,0x88,0xd9,0xbe}
    };
    const char *ids[]={"__mbr","__net","__system","__sysconf","__common"};
    const unsigned blocks[]={0,16,32,64,128};
    apa_header_t original[5], *net=&disk[16], *system=&disk[32];
    HddSystemPasswords req={{128*MB,256*MB},0};
    iomanX_iop_file_t fd={0};
    memset(disk,0,sizeof(disk));
    hddDevices[0].totalLBA=BLOCKS*MINI;
    hddDevices[0].partitionMaxSize=1024*MB;
    assert(!apaCacheInit(3)); /* minimum driver configuration */
    assert(!hddFormat(&fd,NULL,NULL,NULL,0));
    for(unsigned i=0;i<5;i++){
        apa_header_t *p=&disk[blocks[i]];
        original[i]=*p;
        assert(!strcmp(p->id,ids[i]) && p->checksum==(u32)apaCheckSum(p,1));
        if(i==1 || i==2){
            assert(!memcmp(p->rpwd,pairs[i-1],8) && !memcmp(p->fpwd,pairs[i-1]+8,8));
            assert(!apaPassCmp(p->rpwd,"no-check")); /* OSD access unchanged */
        }else if(i==0){
            const unsigned char mbr[]={0x8b,0xbd,0x61,0x61,0x7b,0x39,0xff,0xa5};
            assert(!memcmp(p->rpwd,mbr,8) && !memcmp(p->fpwd,mbr,8));
        }else{
            static const char blank[8];
            assert(!memcmp(p->rpwd,blank,8)&&!memcmp(p->fpwd,blank,8));
        }
    }
    unsigned before=writes;
    assert(!devctlSystemPasswords(0,&req,sizeof(req)) && writes==before);
    assert(devctlSystemPasswords(1,&req,sizeof(req))==-ENODEV);
    assert(devctlSystemPasswords(0,&req,1)==-EINVAL);
    system->checksum++;
    assert(devctlSystemPasswords(0,&req,sizeof(req))==-EIO && writes==before);
    system->checksum--;
    clearPasswords(net);
    assert(devctlSystemPasswords(0,&req,sizeof(req))==-ESTALE); /* disk differs from cache */
    restart();
    assert(devctlSystemPasswords(0,&req,sizeof(req))==1 && writes==before);
    req.repair=3;
    assert(devctlSystemPasswords(0,&req,sizeof(req))==-ESTALE && writes==before);
    req.repair=1;
    hddFileSlots[0].f=&fd;strcpy(hddFileSlots[0].id,"__net");
    assert(devctlSystemPasswords(0,&req,sizeof(req))==-EBUSY && writes==before);
    hddFileSlots[0].f=NULL;
    assert(!devctlSystemPasswords(0,&req,sizeof(req)) && !memcmp(net,&original[1],sizeof(*net)));
    clearPasswords(net);clearPasswords(system);
    system->fpwd[0]=1;system->checksum=apaCheckSum(system,1);
    restart();before=writes;req.repair=3;
    assert(devctlSystemPasswords(0,&req,sizeof(req))==-EEXIST && writes==before);
    clearPasswords(system);
    system->flags=APA_FLAG_SUB;system->checksum=apaCheckSum(system,1);restart();
    assert(devctlSystemPasswords(0,&req,sizeof(req))==-ESTALE && writes==before);
    system->flags=0;system->checksum=apaCheckSum(system,1);restart();
    req.repair=0;
    assert(devctlSystemPasswords(0,&req,sizeof(req))==3 && writes==before);
    req.repair=3;
    assert(!devctlSystemPasswords(0,&req,sizeof(req)));
    for(unsigned i=0;i<5;i++) assert(!memcmp(&original[i],&disk[blocks[i]],sizeof(apa_header_t)));
    /* A drive reporting a successful write without storing it must fail readback. */
    clearPasswords(system);restart();req.repair=2;drop_write_lba=req.sector[1];
    assert(devctlSystemPasswords(0,&req,sizeof(req))==-EIO && !drop_write_lba);
    clearPasswords(net);restart();req.repair=3;
    fail_lba=req.sector[1];failures=1;
    assert(devctlSystemPasswords(0,&req,sizeof(req))==-EINPROGRESS && journal()->num==2);
    assert(apaCacheFlushAllDirty(0)==-EINPROGRESS);
    restart();assert(!apaJournalRestore(0) && !journal()->num);
    req.repair=0;
    assert(!devctlSystemPasswords(0,&req,sizeof(req)));
    for(unsigned i=0;i<5;i++) assert(!memcmp(&original[i],&disk[blocks[i]],sizeof(apa_header_t)));
    assert(!apaCacheDeinit());
}
static void checkBackup(void){
    int err=0;
    setup();
    apa_cache_t*c=add("LS.PFS.1",8,&err);assert(c&&!err);
    iomanX_iop_file_t f={0,FIO_O_WRONLY};
    hdd_file_slot_t slot={.f=&f,.type=APA_TYPE_PFS,.parts={{c->header->start,MINI}}};
    memcpy(slot.id,c->header->id,32);
    apa_header_t original=*c->header,saved=original;
    apaCacheFree(c);
    HddPfsCursor pos={0,2};
    assert(pfsCursor(&slot,&pos)==-EACCES);
    slot.pfs_created=1;pos.sector=1;assert(pfsCursor(&slot,&pos)==-EACCES);
    pos.sector=MINI;assert(pfsCursor(&slot,&pos)==-EINVAL);
    pos.sector=2;pos.slice=1;assert(pfsCursor(&slot,&pos)==-EINVAL);
    pos.slice=0;assert(!pfsCursor(&slot,&pos));
    HddPfsCommit commit={0};
    saved.start=123;saved.prev=765;saved.next=888;saved.subs[0].start=999;
    memset(saved.id,0,32);strcpy(saved.id,"PP.APP002");
    memcpy(commit.header,&saved,sizeof(saved));assert(pfsCommit(&slot,&commit)==-EEXIST);
    strcpy(saved.id,"PP.BACKUP");saved.created.year=1999;memcpy(saved.fpwd,"12345678",8);
    memcpy(commit.header,&saved,sizeof(saved));assert(!pfsCommit(&slot,&commit));
    assert(!slot.pfs_created&&pfsCommit(&slot,&commit)==-EINVAL);
    restart();c=find("PP.BACKUP",&err);assert(c&&!err);
    assert(c->header->start==original.start&&c->header->prev==original.prev&&
           c->header->next==original.next&&!c->header->subs[0].start);
    assert(c->header->created.year==1999&&!memcmp(c->header->fpwd,saved.fpwd,8));
    apaCacheFree(c);assert(!apaCacheDeinit());
}
int main(void){
    checkBackup();
    checkSystemPasswords();
    checkPartitionSize();
    int err=0;u32 tail=setup();
    fail_lba=tail;failures=1;
    apa_cache_t*c=add("+LSAPP.9c5459c3",8,&err);
    int reported_success=c!=NULL && !err;
    if(c)apaCacheFree(c);
    assert(!reported_success&&!c&&err==-EIO);
    assert(journal()->magic==APAL_MAGIC&&journal()->num>0);
    /* Failed dirty headers must survive eviction pressure until recovery. */
    for(unsigned i=0;i<222;i++){
        char name[32];snprintf(name,sizeof(name),"PP.APP%03u",i);c=find(name,&err);assert(c);apaCacheFree(c);
    }
    c=apaCacheGetHeader(0,tail,0,&err);assert(c&&(c->flags&APA_CACHE_FLAG_DIRTY));apaCacheFree(c);
    restart();failures=1;
    assert(apaJournalRestore(0)==-EIO&&journal()->num>0); /* failed replay keeps the log */
    assert(!apaJournalRestore(0)&&!journal()->num);
    c=find("+LSAPP.9c5459c3",&err);assert(c&&!err&&c->header->length==MINI);apaCacheFree(c);
    restart();c=find("+LSAPP.9c5459c3",&err);assert(c&&!err);apaCacheFree(c);
    assert(!apaCacheDeinit());
    /* Failure before the journal commits must never update the APA chain. */
    setup();fail_lba=APA_SECTOR_APAL_HEADERS;failures=1;
    c=add("+LSAPP.FAILED",8,&err);assert(!c&&err==-EIO&&!journal()->num);
    restart();assert(!apaJournalRestore(0));c=find("+LSAPP.FAILED",&err);assert(!c&&err==-ENOENT);
    /* A read error is not a successful stat/lookup of an absent partition. */
    restart();fail_lba=128*MB;fail_read=1;failures=1;
    c=find("missing",&err);assert(!c&&err==-EIO);
    /* Invalid journal counts cannot read beyond the protected journal area. */
    journal()->num=127;unsigned before=writes;
    assert(apaJournalRestore(0)==-EIO&&journal()->num==127&&writes==before);
    assert(!apaCacheDeinit());
    checkPartitionDates();
    puts("PASS: APA password creation, repair and journal replay, PFS and HDL sizing, batch ctime writes, protection against stale edits, durable journal replay, eviction protection and lookup error propagation");
}
'''
with tempfile.TemporaryDirectory(prefix='apa-metadata-') as tmp:
    tmp=Path(tmp)
    (tmp/'types.h').write_text('#include <stdint.h>\ntypedef uint8_t u8;typedef uint16_t u16;typedef uint32_t u32;typedef int32_t s32;typedef uint64_t u64;\n')
    (tmp/'hdd-ioctl.h').write_text('#define APA_IDMAX 32\n#define APA_PASSMAX 8\n#define APA_MAXSUB 64\n#define APA_FLAG_SUB 1\n#define APA_TYPE_FREE 0\n#define APA_TYPE_MBR 1\n#define APA_IO_MODE_READ 0\n#define APA_IO_MODE_WRITE 1\n')
    (tmp/'iomanX.h').write_text('')
    (tmp/'test.c').write_text(code)
    # Legacy tracing uses the IOP's 32-bit long ABI; it is not under test.
    subprocess.run(['gcc','-std=c99','-Wall','-Wextra','-Werror','-Wno-format','-fsanitize=address,undefined',
                    '-fno-sanitize-recover=undefined','-DAPA_OSD_VER','-I',str(tmp),'-I',str(root/'iop/ps2hdd_osd'),'-I',str(root/'include'),
                    str(tmp/'test.c'),str(root/'iop/ps2hdd_osd/password.c'),str(root/'iop/ps2hdd_osd/cache.c'),str(root/'iop/ps2hdd_osd/journal.c'),
                    '-o',str(tmp/'test')],check=True)
    result = subprocess.run([str(tmp/'test')], capture_output=True, text=True, timeout=30)
    if result.returncode:
        print(result.stdout, end='')
        print(result.stderr, end='')
        result.check_returncode()
    print(result.stdout.splitlines()[-1])
