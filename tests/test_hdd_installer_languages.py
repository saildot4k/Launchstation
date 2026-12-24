"""Dynamic upstream localization discovery and cancellation before disk erase."""
from pathlib import Path
import json
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
native = (root / 'src/hdd_install_ps2.c').read_text()
ui = (root / 'src/dash_hdd_install.c').read_text()


def function(source, signature):
    a = source.index(signature)
    depth = 0
    for token in re.finditer(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*|[{}]', source[a:], re.S):
        depth += (token.group() == '{') - (token.group() == '}')
        if not depth and token.group() == '}':
            return source[a:a + token.end()] + '\n'
    raise AssertionError(signature)


script = '\nURL="https://archive.org/download/psbbn-test-v5"\ncase "$LANG_FILE" in\n'
for code, key in [('eng', 2), ('fre', 4), ('jpn', 3), ('zzz', 19), ('rus', 18)]:
    script += f'    {code})\n        lang="{code}"\n        LANG_DISPLAY="${{UI_TEXT[CHANGE_LANGUAGE_{key}]}}"\n        ;;\n'
script += '    *)\n        lang="eng"\n        ;;\nesac\n'
english = 'CHANGE_LANGUAGE_2=English\nCHANGE_LANGUAGE_4=French\nCHANGE_LANGUAGE_3=Japanese\nCHANGE_LANGUAGE_19=New language\nCHANGE_LANGUAGE_18=Russian\n'
metadata = {'files': [
    {'name': f'language-pak-{code}-v2.0.1.tar.gz', 'sha1': 'b' * 40, 'size': '7000000'}
    for code in ('eng', 'fre', 'jpn', 'zzz')
] + [{'name': 'channels-jpn-v1.1.0.tar.gz', 'sha1': 'c' * 40, 'size': '979061613'},
     {'name': 'psbbn-definitive-patch-v5.0.0.tar.gz', 'sha1': 'd' * 40, 'size': '140000000'}]}
linux_file = {'name': 'PS2Linux.tar.gz', 'size': '269864865'}
extras = """\nURL="https://archive.org/download/psbbn-test-v5"
download_linux() {
    if axel -a https://archive.org/download/ps2-linux-only/PS2Linux.tar.gz -o "${ASSETS_DIR}"; then
        return 0
    fi
}\n"""
code = r'''
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hdd_install.h"
#include "https_client.h"
static const unsigned char *bundle;
static unsigned requests,fail_request,shared_item,missing_linux;
void httpsSetCaBundle(const unsigned char *data,unsigned size){assert((data!=NULL)==(size!=0));bundle=data;}
void hddInstallStatus(const char *s,int a,int b){assert(s&&a>=0&&b>=0);}
void hddInstallLog(const char *s,...){assert(s);}
void hddInstallLogFlush(HddInstall *in){assert(in);}
'''
code += '\nstatic const char script[] = ' + json.dumps(script) + ';\n'
code += 'static const char english[] = ' + json.dumps(english) + ';\n'
code += 'static const char metadata[] = ' + json.dumps(json.dumps(metadata)) + ';\n'
code += '\nstatic const char extras[] = ' + json.dumps(extras) + ';\n'
code += '\nstatic const char extras_shared[] = ' + json.dumps(extras.replace('ps2-linux-only', 'psbbn-test-v5')) + ';\n'
code += '\nstatic const char metadata_linux[] = ' + json.dumps(json.dumps({'files': [linux_file]})) + ';\n'
code += '\nstatic const char metadata_shared[] = ' + json.dumps(json.dumps({'files': metadata['files'] + [linux_file]})) + ';\n'
code += r'''
int httpsRequest(const char *method,const char *host,const char *path,const char *headers,
 const void *body,int bytes,const char *ca,HttpsResponse *r,char *error,int error_size){
 const char *text=NULL;(void)headers;(void)error;(void)error_size;
 assert(bundle&&!strcmp(method,"GET")&&!body&&!bytes&&ca&&*ca);requests++;
 if(requests==fail_request)return -EIO;
 if(!strcmp(host,"api.github.com")){
  assert(!strcmp(path,HDD_INSTALL_API "/git/ref/heads/main"));
  text="{\"object\":{\"type\":\"commit\",\"sha\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}}";
 }else if(!strcmp(host,"raw.githubusercontent.com")){
  assert(strstr(path,"/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/"));
  if(strstr(path,"/scripts/assets/osdmenu/version.txt"))text="1.3.0";
  else if(strstr(path,"/scripts/PSBBN-Installer.sh"))text=script;
  else if(strstr(path,"/scripts/Extras.sh"))text=shared_item?extras_shared:extras;
  else{assert(strstr(path,"/scripts/assets/lang/eng.txt"));text=english;}
 }else{
  assert(!strcmp(host,"archive.org"));
  if(!strcmp(path,"/metadata/psbbn-definitive-english-patch-v2"))text=metadata;
  else if(!strcmp(path,"/metadata/psbbn-test-v5"))text=shared_item?metadata_shared:metadata;
  else{assert(!shared_item&&!strcmp(path,"/metadata/ps2-linux-only"));text=missing_linux?"{\"files\":[]}":metadata_linux;}
 }
 r->status=200;r->body=strdup(text);r->body_len=strlen(text);return 0;
}
void httpsResponseFree(HttpsResponse *r){free(r->body);memset(r,0,sizeof(*r));}
'''
for sig in ['static int request(', 'static int upstreamText(', 'static int archiveMetadata(', 'int hddInstallCheckHosdSources(', 'int hddInstallLanguageChoices(',
            'static int linuxArchiveSource(', 'static int psbbnArchiveManifest(']:
    code += function(native, sig)
code += r'''
#define ETH
#define WLE_NATIVE_HTTPS
#define DI_WARNING 1
#define DASH_JOB_VISIBLE 1
static int ready=1,worker_error,worker_runs,cancel_choice,releases,modal_errors;
static int dashWorkerAwaitAll(const char *s){assert(s);return 1;}
static char LaunchElfBootDir[128]="udpfs:/apps/Launchstation/";
typedef struct { int unused; } iox_stat_t;
static int source_ready,source_reads,snapshot_ready;
static void dashSoundMaintain(void){assert(!source_ready&&snapshot_ready);}
static int ensurePathDeviceStackReady(const char *p){assert(strstr(p,"udpfs:")||strstr(p,"mc0:"));source_ready=1;return 1;}
static int wleExists(const char *p){assert(source_ready&&strstr(p,"LAUNCHSTATION-CA.PEM"));return 1;}
static int genGetStat(const char *p,iox_stat_t *s){(void)p;(void)s;return -ENOENT;}

'''
code += function((root / 'src/dash_tools.c').read_text(), 'void dashHttpsCaPath(')
code += r'''
int hddInstallLoadCa(HddInstall *in){assert(source_ready&&strstr(in->ca_path,"udpfs:"));source_reads++;snapshot_ready=1;in->ca_data=(unsigned char*)"CA";in->ca_size=2;return 0;}
void hddInstallRelease(HddInstall *in){in->ca_data=NULL;in->ca_size=0;releases++;}
static int dashPrepareHttpsNetwork(void){assert(snapshot_ready&&source_reads);source_ready=0;return ready;}
static const char *dashboardIpNetworkError(void){return "offline";}
static void dashModalMessage(int icon,const char *title,const char *body,const char *detail){assert(icon==DI_WARNING&&title&&body&&!detail);modal_errors++;}
static int elapsed_paused,log_active;
int hddInstallLogEnabled(void){return log_active;}
void hddInstallLogPauseElapsed(int paused){assert(paused!=elapsed_paused);elapsed_paused=paused;}
static int dashWorkerSubmit(const char *s,int flags,void(*run)(void*),void(*done)(void*),void *arg){
 assert(s&&flags==1&&run&&!done&&!elapsed_paused);if(worker_error)return -1;run(arg);worker_runs++;return 1;
}
int dashHddInstallAwait(int id,const char *title,int show_fault_log){assert(id==1&&title&&!show_fault_log);return 1;}
static int dashModalSelect(const char *title,const char *const *items,int count,int initial){
 assert(elapsed_paused);
 assert(!strcmp(title,"Choice 6 of 6: PSBBN language")&&count==4&&initial==0&&!strcmp(items[0],"English")&&!strcmp(items[3],"New language"));
 return cancel_choice?-1:3;
}
void hddInstallOverall(uint64_t a,uint64_t b){assert(a==1&&b==1&&!elapsed_paused);}
'''
a = ui.index('typedef struct {\n    HddInstall *install;')
code += ui[a:ui.index('#endif', a)]
code += function(ui, 'const char *dashHddInstallChoiceTitle(')
code += function(ui, 'int dashHddInstallPrepare(')
code += r'''
int main(void){
 HddInstall in={.flags=7,.jail=1};HddInstallLanguage langs[32];char item[96],out[4096],name[128];uint32_t size;
 assert(hddInstallLanguages(script,english,langs,32)==5&&!strcmp(langs[3].code,"zzz"));
 assert(hddInstallLanguages(script,english,langs,4)<0);
 assert(hddInstallLanguages("case \"$OTHER\" in\n",english,langs,32)<0);
 assert(hddInstallLanguages(script,"",langs,32)<0);
 assert(hddInstallArchiveItem(script,item)&&!strcmp(item,"psbbn-test-v5"));
 assert(!hddInstallArchiveItem("\nURL=\"https://archive.org/download/../bad\"",item));
 assert(!hddInstallArchiveItem("\nURL=\"https://elsewhere/download/item\"",item));
 assert(hddInstallArchiveMetadata(metadata,"channels-jpn-v",name,&size)&&size==979061613);
 strcpy(in.ca_path,"pfs0:/CA");in.ca_data=(unsigned char*)"CA";in.ca_size=2;
 assert(hddInstallLanguageChoices(&in,langs,32)==4&&requests==4&&!bundle);
 assert(!strcmp(in.commit,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")&&!strcmp(in.archive_item,"psbbn-test-v5"));
 assert(!strcmp(langs[2].name,"Japanese")&&!strcmp(langs[3].code,"zzz"));
 for(fail_request=1;fail_request<=4;fail_request++){
  requests=0;in.error[0]=0;assert(hddInstallLanguageChoices(&in,langs,32)<0&&!bundle&&in.error[0]);
 }
 fail_request=0;requests=0;
 assert(dashHddInstallPrepare(&in)==1&&source_reads==1&&!source_ready&&worker_runs==1&&!strcmp(in.language.code,"zzz")&&in.ca_data);
 cancel_choice=1;assert(dashHddInstallPrepare(&in)==-ECANCELED&&!in.ca_data&&!modal_errors&&!elapsed_paused);cancel_choice=0;
 worker_error=1;assert(dashHddInstallPrepare(&in)==0&&!in.ca_data&&modal_errors==1);worker_error=0;
 ready=0;assert(dashHddInstallPrepare(&in)==0&&!in.ca_data&&modal_errors==2);ready=1;
 strcpy(in.language.code,"jpn");
 assert(hddInstallSelectedAsset(&in,HI_CHANNELS)&&hddInstallSelectedAsset(&in,HI_KERNEL_JPN));
 assert(hddInstallConfig(&in,1,out,sizeof(out))>0&&strstr(out,"osd_language = jap\n"));
 assert(hddInstallConfig(&in,0,out,sizeof(out))>0&&!strstr(out,"osd_language"));
 strcpy(in.language.code,"fre");
 assert(!hddInstallSelectedAsset(&in,HI_CHANNELS)&&!hddInstallSelectedAsset(&in,HI_KERNEL_JPN));
 assert(hddInstallConfig(&in,1,out,sizeof(out))>0&&strstr(out,"osd_language = fre\n"));
 assert(hddInstallConfig(&in,0,out,sizeof(out))>0&&!strstr(out,"osd_language"));
 in.game_launcher=HDD_GAME_RIPTOPL_NEUTRINO;
 strcpy(in.language.code,"jpn");
 assert(hddInstallAppConfig(&in,HDD_CONFIG_GAME_LAUNCHER,out,sizeof(out))>0&&strstr(out,"language_text=japanese\nswap_select_btn=0\n")&&strstr(out,"default_core=1\n"));
 assert(hddInstallAppConfig(&in,HDD_CONFIG_WLE,out,sizeof(out))>0&&!strcmp(out,"language = english\nGUI_Swap_Keys = 0\n"));
 assert(hddInstallAppConfig(&in,HDD_CONFIG_R3CONFIG,out,sizeof(out))>0&&strstr(out,"default_language = en\n")&&strstr(out,"swap_buttons = 1\n"));
 strcpy(in.language.code,"por");
 assert(hddInstallAppConfig(&in,HDD_CONFIG_GAME_LAUNCHER,out,sizeof(out))>0&&strstr(out,"language_text=Portuguese_BR\nswap_select_btn=1\n"));
 assert(hddInstallAppConfig(&in,HDD_CONFIG_WLE,out,sizeof(out))>0&&!strcmp(out,"language = brazilian\nGUI_Swap_Keys = 1\n"));
 assert(hddInstallAppConfig(&in,HDD_CONFIG_R3CONFIG,out,sizeof(out))>0&&strstr(out,"default_language = pt\n")&&strstr(out,"swap_buttons = 0\n"));
 strcpy(in.language.code,"hun");assert(hddInstallConfig(&in,1,out,sizeof(out))>0&&strstr(out,"osd_language = eng\n"));
 const char *phase=NULL;
 assert(hddInstallLinuxArchiveItem(extras,item)&&!strcmp(item,"ps2-linux-only"));
 assert(!hddInstallLinuxArchiveItem(script,item));
 assert(!hddInstallLinuxArchiveItem("download_linux() {\n if axel -a https://archive.org/download/../PS2Linux.tar.gz -o .; then\n fi\n}",item));
 assert(!hddInstallLinuxArchiveItem("download_linux() {\n if axel -a https://example.org/download/item/PS2Linux.tar.gz -o .; then\n fi\n}",item));
 assert(!hddInstallLinuxArchiveItem("download_linux() {\n if axel -a https://archive.org/download/item/PS2Linux.tar.gz?x -o .; then\n fi\n}",item));
 assert(!hddInstallLinuxArchiveItem("download_linux() {\n if axel -a https://archive.org/download/one/PS2Linux.tar.gz -o .; then\n fi\n if axel -a https://archive.org/download/two/PS2Linux.tar.gz -o .; then\n fi\n}",item));
 strcpy(in.language.code,"eng");in.error[0]=0;item[0]=0;requests=0;bundle=(unsigned char*)"CA";
 assert(psbbnArchiveManifest(&in,item,&phase)==0&&requests==1&&!item[0]&&!in.sizes[HI_PS2LINUX]);
 in.flags|=HDD_INSTALL_PS2LINUX;
 requests=0;
 assert(psbbnArchiveManifest(&in,item,&phase)==0&&requests==3&&!strcmp(item,"ps2-linux-only"));
 assert(!strcmp(in.archive_item,"psbbn-test-v5")&&in.sizes[HI_SYSTEM]==140000000&&in.sizes[HI_PS2LINUX]==269864865);
 requests=0;item[0]=0;
 assert(linuxArchiveSource(&in,item)==0&&requests==1&&!strcmp(item,"ps2-linux-only"));
 requests=0;missing_linux=1;
 assert(psbbnArchiveManifest(&in,item,&phase)==-EINVAL&&requests==3&&strstr(in.error,"ps2-linux-only"));
 requests=0;missing_linux=0;shared_item=1;in.error[0]=0;
 assert(psbbnArchiveManifest(&in,item,&phase)==0&&requests==2&&!strcmp(item,"psbbn-test-v5"));
 bundle=NULL;
 in.flags=HDD_INSTALL_HOSD|HDD_INSTALL_APPS;
 requests=0;in.commit[0]=0;
 assert(dashHddInstallPrepare(&in)==1&&requests==3&&!bundle&&in.commit[0]);
 log_active=1;
 for(fail_request=1;fail_request<=3;fail_request++){
  requests=0;in.error[0]=0;
  assert(!dashHddInstallPrepare(&in)&&!in.ca_data&&!bundle&&in.error[0]&&modal_errors==2);
 }
 fail_request=0;requests=0;in.flags|=HDD_INSTALL_EXISTING;
 assert(dashHddInstallPrepare(&in)==1&&!requests);
 in.flags=0;requests=worker_runs=0;assert(dashHddInstallPrepare(&in)==1&&!requests&&!worker_runs);
 puts("PASS: dynamic language additions, unavailable-pack filtering, Japanese dependencies, pinned and separately hosted Linux archives, network failure, cancellation and matching OSD configuration");
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-installer-languages-') as directory:
    d = Path(directory)
    (d / 'test.c').write_text(code)
    subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    '-I', str(root / 'include'), str(d / 'test.c'), str(root / 'src/hdd_install_plan.c'), str(root / 'src/hdd_install_recovery.c'),
                    '-o', str(d / 'test')], check=True)
    subprocess.run([str(d / 'test')], check=True)
