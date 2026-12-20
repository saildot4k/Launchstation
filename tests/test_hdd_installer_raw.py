"""Exercise production IOP install sessions and bounds without a physical disk."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
s = (root / 'iop/hdd_format/main.c').read_text()
functions = s[s.index('static int transfer('):s.index('static void serve(')]
code = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hdd_format_rpc.h"
#define EXFAT
#define ATA_DIR_READ 0
#define ATA_DIR_WRITE 1
#define HDIOC_READSECTOR 1
#define HDIOC_WRITESECTOR 2
#define HDIOC_FLUSH 3
#define ATA_RES_ERR_TIMEOUT (-502)
typedef struct { unsigned short version; char name[8]; } iop_library_t;
static unsigned reported_timeouts;
static int trace_driver=1;
static volatile unsigned int raw_trace, *bound_trace;
static void bind_trace(volatile unsigned int *word) { bound_trace=word; }
static HddRawTraceBind bind_raw_trace;
static void take_timeout(HddAtaTimeout *t) {
    *t=(HddAtaTimeout){HDD_ATA_WAIT_DMA_COMPLETE,0x25,0x80,0,0x02,0x01,0x03};
    reported_timeouts++;
}
static void *QueryLibraryEntryTable(iop_library_t *lib) {
    static void *exports[5];
    assert(lib->version==0x0101);
    if(!strcmp(lib->name,HDD_RAW_TRACE_LIBRARY)) { exports[4]=bind_trace; return exports; }
    assert(!strcmp(lib->name,HDD_ATA_DIAG_LIBRARY));
    exports[4]=take_timeout;
    return trace_driver?exports:NULL;
}
typedef struct { unsigned lba,size;unsigned char data[]; } hddAtaTransfer_t;
typedef struct { unsigned total_sectors;int exists,has_packet; } ata_devinfo_t;
struct block_device {const char *name; unsigned devNr,parNr,sectorSize,sectorOffset,sectorCount; int (*read)(struct block_device*,uint64_t,void*,unsigned);};
static unsigned capacity,write_limit;
static int active,installing,detached,synchronized,disk_error;
static unsigned reads,writes,flushes,disconnects;
static unsigned char root_header[1024];
static ata_devinfo_t info={100u*1024*2048,1,0};
static int probe_read(struct block_device *dev,uint64_t sector,void *buf,unsigned count){
    assert(dev&&sector==0&&count==1);memcpy(buf,root_header,512);return 1;
}
static struct block_device bd={"ata",0,0,512,0,100u*1024*2048,probe_read};
static ata_devinfo_t *ata_get_devinfo(int unit){assert(!unit);return &info;}
static int ata_device_sector_io(int unit,void*p,unsigned lba,unsigned n,int dir){
    assert(!unit&&n&&lba<info.total_sectors&&n<=info.total_sectors-lba);
    if(installing)assert(synchronized); /* all install I/O uses HDD/PFS locking */
    if(disk_error)return disk_error;
    if(dir==ATA_DIR_READ){reads++;if(lba==0&&n==2)memcpy(p,root_header,1024);else memset(p,0,n*512);}
    else {assert(dir==ATA_DIR_WRITE);writes++;}
    return 0;
}
static int ata_device_flush_cache(int unit){assert(!unit);if(installing)assert(synchronized);flushes++;return disk_error?-1:0;}
static int iomanX_devctl(const char*dev,int op,void*arg,unsigned size,void*out,unsigned outsize){
    hddAtaTransfer_t *t=arg;int ret;assert(!strcmp(dev,"hdd0:")&&!synchronized);synchronized=1;
    if(bound_trace)assert((*bound_trace & HDD_RAW_TRACE_STAGE_MASK)==HDD_RAW_HDD_DEVCTL);
    if(op==HDIOC_FLUSH){assert(!arg&&!size&&!out&&!outsize);ret=ata_device_flush_cache(0);}
    else if(op==HDIOC_READSECTOR){assert(size==8&&out&&outsize==t->size*512);ret=ata_device_sector_io(0,out,t->lba,t->size,ATA_DIR_READ);}
    else {assert(op==HDIOC_WRITESECTOR&&size==8+t->size*512&&!out&&!outsize);ret=ata_device_sector_io(0,t->data,t->lba,t->size,ATA_DIR_WRITE);}
    synchronized=0;return ret==ATA_RES_ERR_TIMEOUT?ret:ret<0?-EIO:0;
}
static void bdm_get_bd(struct block_device **list,unsigned n){assert(n==32);list[0]=&bd;}
static void bdm_disconnect_bd(struct block_device *p){assert(p==&bd);detached=1;disconnects++;}
'''
code += functions
code += r'''
static HddFormatPacket packet;
static void put(unsigned at,unsigned v){memcpy(root_header+at,&v,4);}
static void checksum(void){unsigned sum=0;for(unsigned i=4;i<1024;i+=4){unsigned v;memcpy(&v,root_header+i,4);sum+=v;}put(0,sum);}
static void setup(int jail){
    unsigned apa=10u*1024*2048,recovery=apa+2048,exfat=recovery+65536;
    memset(root_header,0,sizeof(root_header));put(4,0x00415041);
    if(jail){root_header[510]=0x55;root_header[511]=0xaa;root_header[450]=root_header[466]=0x17;root_header[482]=7;
        put(454,2048);put(458,apa);put(470,recovery);put(474,65536);put(486,exfat);put(490,info.total_sectors-exfat-33);}
    checksum();memset(&packet,0,sizeof(packet));packet.sectors=info.total_sectors;packet.write_limit=jail?exfat:0;
    active=installing=detached=synchronized=disk_error=0;reads=writes=flushes=disconnects=0;
}
static int request(int op,unsigned lba,unsigned n){packet.lba=lba;packet.count=n;command(op,&packet,op==HF_WRITE?64+n*512:64);return packet.result;}
int main(void){
    unsigned limit;
    setup(0);strcpy((char*)packet.data,"ata");
    root_header[510]=0x55;root_header[511]=0xaa;memcpy(root_header+3,"EXFAT   ",8);
    command(HF_EXFAT_PROBE,&packet,80);assert(packet.result==1&&!active&&!detached&&!writes);
    strcpy((char*)packet.data,"ata");memcpy(root_header+3,"MSDOS5.0",8);
    root_header[0]=0xeb;root_header[13]=8;root_header[16]=2;
    command(HF_EXFAT_PROBE,&packet,80);assert(!packet.result&&!active&&!detached&&!writes);
    setup(1);limit=packet.write_limit;assert(!request(HF_INSTALL_BEGIN,0,0)&&active&&!detached&&write_limit==limit);
    assert(packet.trace_address==(unsigned)(uintptr_t)&raw_trace&&raw_trace==HDD_RAW_TRACE_SIGNATURE);
    packet.trace_request=HDD_RAW_TRACE_REQUEST_STEP;
    assert(!request(HF_READ,info.total_sectors-1,1)&&!detached); /* archive/recovery tail reads */
    assert(raw_trace==(HDD_RAW_TRACE_REQUEST_STEP | HDD_RAW_REPLY_READY)&&!bound_trace);
    assert(sizeof(packet.data)==64*1024);
    memset(packet.data,0x5a,sizeof(packet.data));
    assert(!request(HF_WRITE,limit-128,128)&&writes==1);
    command(HF_WRITE,&packet,sizeof(packet)-1);
    assert(packet.result==-EINVAL&&writes==1);
    assert(!request(HF_READ,limit-128,128)&&packet.data[sizeof(packet.data)-1]==0);
    assert(request(HF_READ,8192,129)==-EINVAL&&reads==3);
    assert(request(HF_WRITE,8192,129)==-EINVAL&&writes==1);
    assert(request(HF_WRITE,limit-127,128)==-EINVAL&&writes==1);
    assert(!request(HF_ZERO,limit-129,129)&&writes==3);
    assert(request(HF_ZERO,limit,1)==-EINVAL&&writes==3);
    assert(!request(HF_FINISH,0,0)&&!active&&!detached&&disconnects==0);
    assert(request(HF_WRITE,8192,1)==-EPERM);
    setup(1);packet.write_limit++;assert(request(HF_INSTALL_BEGIN,0,0)<0&&!active&&!detached&&!writes);
    setup(1);root_header[500]^=1;assert(request(HF_INSTALL_BEGIN,0,0)<0&&!active&&!detached);
    setup(1);put(474,65535);checksum();assert(request(HF_INSTALL_BEGIN,0,0)<0&&!active&&!detached);
    setup(1);packet.write_limit=0;assert(request(HF_INSTALL_BEGIN,0,0)<0&&!active&&!detached);
    setup(0);assert(!request(HF_INSTALL_BEGIN,0,0)&&!detached&&write_limit==info.total_sectors);
    assert(!request(HF_WRITE,8192,1));disk_error=-1;assert(request(HF_ZERO,8192,64)==-EIO);
    disk_error=ATA_RES_ERR_TIMEOUT;
    assert(request(HF_READ,4466144,8)==disk_error&&reported_timeouts==1);
    assert(packet.timeout.stage==HDD_ATA_WAIT_DMA_COMPLETE&&packet.timeout.command==0x25&&packet.timeout.dma_status==3);
    trace_driver=0;
    assert(request(HF_READ,4466144,8)==disk_error&&!packet.timeout.stage&&reported_timeouts==1);
    disk_error=0;assert(!request(HF_FINISH,0,0));
    setup(1);assert(!request(HF_BEGIN,0,0)&&detached&&disconnects==1&&write_limit==info.total_sectors);
    assert(!request(HF_WRITE,packet.write_limit,1)); /* full formatting still owns all sectors */
    assert(!request(HF_FINISH,0,0)&&!active);
    puts("PASS: internal ATA source stays mounted; install I/O shares HDD/PFS locking; raw writes cannot enter exFAT; format sessions still detach ATA");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-installer-raw-') as directory:
    d = Path(directory); (d/'check.c').write_text(code)
    subprocess.run(['gcc','-std=c99','-Wall','-Wextra','-Werror','-I',str(root/'include'),str(d/'check.c'),'-o',str(d/'check')],check=True)
    subprocess.run([str(d/'check')],check=True,timeout=10)

ee = (root / 'src/hdd_format_ps2.c').read_text()
trace = r'''
#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hdd_format_rpc.h"
#include "hdd_install_recovery.h"
static HddFormatPacket packet;
static int client, fail, lines, observed;
static char log_lines[8][128];
static unsigned int iop_trace, smem_reads;
static unsigned int smem_read(void *address, void *buffer, unsigned int size) {
    assert((uintptr_t)address == 4 && size == sizeof(iop_trace));
    memcpy(buffer, &iop_trace, size);
    smem_reads++;
    return size;
}
static volatile unsigned int raw_trace_address;
static volatile unsigned int raw_trace_request;
static unsigned int raw_trace_sequence;
const char *hddFormatRawStage(void);
static int SifCallRpc(int *c,int cmd,int mode,void *send,unsigned n,void *receive,unsigned m,void *callback,void *arg){
    assert(c==&client&&!mode&&send==&packet&&receive==&packet&&n>=64&&m>=64&&!callback&&!arg);
    assert(!packet.timeout.stage);
    if(cmd==HF_WRITE) {
        assert(n==64+packet.count*512&&m==64);
        if(packet.count==128) assert(packet.data[0]==0x5a&&packet.data[65535]==0x5a);
    } else if(cmd==HF_READ) {
        assert(n==64&&m==64+packet.count*512);
        if(!fail&&packet.count==128) memset(packet.data,0xa5,65536);
    }
    if(cmd==HF_INSTALL_BEGIN) {
        assert(!packet.trace_request);
        packet.trace_address=4;
        iop_trace=HDD_RAW_TRACE_SIGNATURE;
    } else {
        assert(packet.trace_request&&strstr(hddFormatRawStage(),"No formatter stage"));
        iop_trace=packet.trace_request | HDD_RAW_DEV9_DMA_ENTER;
        assert(!strcmp(hddFormatRawStage(),"Entered DEV9 DMA"));
    }
    if(fail==2)return HDD_INSTALL_ATA_TIMEOUT;
    packet.result=fail?HDD_INSTALL_ATA_TIMEOUT:0;
    if(fail==1)
        packet.timeout=(HddAtaTimeout){HDD_ATA_WAIT_DMA_COMPLETE,0x25,0x80,0x40,0x20,0x01,0x03};
    assert(!fail||cmd==HF_READ);
    return 0;
}
static void hddInstallLog(const char *s,...){
    va_list a;va_start(a,s);assert(lines<8);vsnprintf(log_lines[lines++],128,s,a);va_end(a);
}
void hddInstallRecoveryObserve(int result){observed=result;}
static void hddInstallRawTrace(int cmd,uint32_t lba,unsigned count,int pending,int result){
    (void)cmd;(void)lba;(void)count;
    assert(pending?result==0:result==observed);
}
'''
trace += ee[ee.index('static const char *rawCommandName('):ee.index('int hddFormatLoad(')]
trace += ee[ee.index('static int call('):ee.index('static int zeroDisk(')]
trace += r'''
int main(void){
    assert(!call(HF_INSTALL_BEGIN,0,0,64,64) && smem_reads == 1);
    assert(!call(HF_WRITE,4620048,16,64+16*512,64) && !lines && smem_reads == 3);
    fail=1;assert(call(HF_READ,4466144,8,64,64+8*512)==HDD_INSTALL_ATA_TIMEOUT);
    assert(lines==4&&strstr(log_lines[0],"raw read LBA=4466144 sectors=8"));
    assert(strstr(log_lines[1],"DMA completion")&&strstr(log_lines[1],"status=0x80 error=0x40"));
    assert(strstr(log_lines[2],"IRQ status=0x0020 mask=0x0001 DMA FIFO=0x0003"));
    assert(strstr(log_lines[3],"Prior raw write LBA=4620048 sectors=16 rc=0"));
    lines=0;fail=2;assert(call(HF_READ,4466144,8,64,64+8*512)==HDD_INSTALL_ATA_TIMEOUT&&!lines);
    assert(!hddFormatRawStage());
    fail=0;
    static unsigned char data[64*1024];
    memset(data,0x5a,sizeof(data));
    assert(!writeDisk(NULL,8192,128,data));
    assert(!readDisk(NULL,8192,128,data)&&data[0]==0xa5&&data[65535]==0xa5);
    assert(writeDisk(NULL,8192,129,data)==-EINVAL&&readDisk(NULL,8192,129,data)==-EINVAL);
    puts("PASS: full 64 KiB EE read/write transfers and ATA timeout diagnostics without stale RPC data");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-installer-raw-trace-') as directory:
    d = Path(directory); (d/'check.c').write_text(trace)
    subprocess.run(['gcc','-std=c99','-Wall','-Wextra','-Werror','-I',str(root/'include'),str(d/'check.c'),'-o',str(d/'check')],check=True)
    subprocess.run([str(d/'check')],check=True,timeout=10)
