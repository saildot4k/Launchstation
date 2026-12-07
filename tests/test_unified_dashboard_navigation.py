"""Exercise production section routing with Files as a first-class tab."""
from source_groups import component_source
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
main = (root / "src/dash_main.c").read_text()
home = (root / "src/dash_home.c").read_text()
tools = (root / "src/dash_tools.c").read_text()
apps = (root / "src/dash_apps.c").read_text()
settings = component_source('src/dash_settings.c')
widgets = (root / "src/dash_widgets.c").read_text()
filer = (root / "src/filer.c").read_text()
tool_paths = "\n".join(line for line in (root / "include/dash.h").read_text().splitlines()
                       if line.startswith("#define DASH_TOOLS_"))

assert "DASH_SEC_APPS" not in main[main.index("static const int visible_sections[]"):main.index("#define DASH_VISIBLE_SEC_COUNT")]
assert 'showMiscCommands' not in tools
assert 'TA_MISC_MENU' not in tools
assert 'CHIP_LAST_FOLDER' in home and 'CHIP_LIBRARY' in home
assert 'dashNavigateFilesTab(dir);' in home
assert 'dashNavigateFilesTab(dir);' in (root / "src/dash_apps.c").read_text()
assert 'dashAppsScreen.input(in)' in home and 'dashAppsScreen.draw()' in home
assert 'dashAppsScreen.update(dt)' in home and 'dashAppsScreen.hints()' in home
assert 'library_open = 0;' in home and 'if (in->pressed & DASH_IN_BACK)' in home
assert 'DASH_VIEW_COUNT' in apps and 'FILTER_COUNT' in apps
assert '"Home", "Applications", "Files", "Tools", "Settings"' in settings
assert 'S_FILES_MODE, "Files / Devices view"' not in settings

def function(source,signature):
    start=source.index(signature)
    pos=source.index("{",start)+1
    depth=1
    while depth:
        depth += (source[pos]=="{") - (source[pos]=="}")
        pos+=1
    return source[start:pos]+"\n"

# pickOpen also has a forward declaration before pickListDone. Select its
# definition so these assertions inspect the picker, not the callback's body.
pick_open = function(widgets, 'static void pickOpen(const char *dir)\n{')
assert 'if (pk.mode == DASH_PICK_LAUNCH)' in pick_open
assert 'dashStrCopy(d->browse, DASH_TOOLS_DIR,' in pick_open
assert 'DASH_PICK_LAUNCH, "ELF"' in function(settings, 'static void editLaunchKey(')
assert 'S_LK_0 + SETTING_LK_AUTO, "Automatic start target"' in settings

defs=main[main.index("static const int visible_sections[]"):main.index("const char *dashSectionName")]
code=String = r'''
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>
#define stricmp strcasecmp
#define ETH
#define WLE_NATIVE_HTTPS
typedef struct { void (*enter)(void); } DashScreen;
enum { DASH_SEC_HOME=0, DASH_SEC_APPS, DASH_SEC_FILES, DASH_SEC_DEVICES,
       DASH_SEC_TOOLS, DASH_SEC_SETTINGS, DASH_SEC_COUNT };
enum { DASH_SND_TRANSITION=1 };
static int section = DASH_SEC_HOME,prev_section=DASH_SEC_HOME;
static float section_anim=1.0f;
static int section_dir=1, leave_ok=1, enter_count, sound_count, focus_count, tab_closes;
static int dashConfirmLeave(void) { return leave_ok; }
static void dashFileBrowserTabClose(void) { assert(section==DASH_SEC_FILES); tab_closes++; }
static void dashUiFocusPoke(void) { focus_count++; }
static void dashSoundPlay(int sound) { assert(sound==DASH_SND_TRANSITION); sound_count++; }
static void entered(void) { enter_count++; }
static const DashScreen item = {entered};
static const DashScreen *const screens[DASH_SEC_COUNT] = {
    &item,&item,&item,&item,&item,&item
};
'''
code+=defs
for fn in ("int dashVisibleSectionCount(void)","int dashVisibleSectionAt(int index)",
           "int dashVisibleSectionIndex(int s)","int dashAdjacentSection(int s, int direction)",
           "void dashSwitchSection(int s)"):
    code+=function(main,fn)
code += r'''
typedef struct { char Misc_PS2Disc[64],Misc_FileBrowser[64],Misc_PS2Browser[64],Misc_PS2Net[64],Misc_PS2PowerOff[64],Misc_HddManager[64],Misc_TextEditor[64],Misc_Configure[64],Misc_ShowFont[64],Misc_Debug_Info[64],Misc_About_uLE[64],Misc_Show_Build_Info[64],Misc_OSDSYS[64],Misc_Exploit_Installer[64],Misc_Reboot_IOP[64]; } SETTING;
static SETTING config,*setting=&config;
static int dash_active=1,modal_opens,tab_opens,ripper_opens;
static int native_called=-1,misc_runs;
static char last_misc[64];
static const char *command_paths[15];
static void nativeTool(int id) { native_called=id; }
static void dashFileBrowserTabOpen(const char *path) {if(path && *path)tab_opens++;}
void dashOpenBrowser(const char *path) {(void)path;modal_opens++;}
static int dashOpenTextEditor(const char *path) {(void)path;nativeTool(6);return 0;}
static void dashHddManager(void) { nativeTool(5); }
static void dashShowFontViewer(void) { nativeTool(8); }
static void dashShowSystemInfo(void) { nativeTool(9); }
static void dashShowAbout(void) { nativeTool(10); }
static void dashShowBuildInfo(void) { nativeTool(11); }
static void dashExploitInstaller(void) { nativeTool(13); }
static void runMiscCommand(const char *path) {
    misc_runs++;snprintf(last_misc,sizeof(last_misc),"%s",path);
}
static void initMisc(const char *prefix) {
    char *paths[]={setting->Misc_PS2Disc,setting->Misc_FileBrowser,setting->Misc_PS2Browser,setting->Misc_PS2Net,setting->Misc_PS2PowerOff,setting->Misc_HddManager,setting->Misc_TextEditor,setting->Misc_Configure,setting->Misc_ShowFont,setting->Misc_Debug_Info,setting->Misc_About_uLE,setting->Misc_Show_Build_Info,setting->Misc_OSDSYS,setting->Misc_Exploit_Installer,setting->Misc_Reboot_IOP};
    for(int i=0;i<15;i++) {
        snprintf(paths[i],64,"%sCommand%d",prefix,i);command_paths[i]=paths[i];
    }
}
static int dashModalConfirm(const char *t,const char *b,const char *a,int d) {
 (void)t;(void)b;(void)a;(void)d;return 1;
}
static void dashCdvdRipper(void) { ripper_opens++; }
static int usb_diagnostics_opens, update_opens, hdd_exploit_opens, warnings;
static int console_is_PSX;
static char ROMVER_data[16] = "0200AC";
static void dashToolsUsbUnitDiagnostics(void) { usb_diagnostics_opens++; }
static void dashToolsCheckUpdates(void) { update_opens++; }
static void dashHddExploitInstaller(void) { hdd_exploit_opens++; }
enum { DASH_TOAST_WARN };
static void dashToast(int type,const char *message) {
    assert(type==DASH_TOAST_WARN && *message);
    warnings++;
}
static void dashRunConfiguredCommand(const char *path);
'''
tool_table = tools[tools.index("enum ToolAction {"):tools.index("static Tool tools[")]
icons = sorted(set(re.findall(r"\bDI_[A-Z_]+\b", tool_table)))
code += tool_paths + "\nenum {" + ", ".join(icons) + "};\n" + tool_table
code += function(main,"int DashOpenSettings(")
code += function(main,"void dashNavigateFilesTab(")
for name in ("static int hddExploitAvailable", "static int toolAvailable", "const char *DashToolName",
             "static void runTool", "static const Tool *findToolPath", "int DashIsToolPath",
             "int DashRunToolPath"):
    code += function(tools, name + "(")
code += function(main,"void dashRunConfiguredCommand(")
code += function(main,"void dashRunMisc(")
code += r'''
#define PICK_MAX 32
#define MAX_NAME 64
enum { DASH_PICK_FILE, DASH_PICK_FOLDER, DASH_PICK_LAUNCH };
static struct { int mode,n;struct {char name[MAX_NAME];int dir;} entries[PICK_MAX]; } pk;
static void dashStrCopy(char *out,const char *in,int n) { snprintf(out,n,"%s",in); }
typedef struct { char name[MAX_NAME],title[MAX_NAME]; struct { int AttrFile; } stats; } FILEINFO;
enum { sceMcFileAttrSubdir=1,sceMcFileAttrFile=2 };
enum { NON_CNF, LK_ELF_CNF, USBD_IRX_CNF };
'''

code += function(widgets,"static void pickToolsList(void)\n{")
code += function(widgets,"static int pickIsToolsDir(const char *dir)\n{")
classic_listing = function(filer, "if (cnfmode == LK_ELF_CNF && !strcmp(path, DASH_TOOLS_DIR)) {")
code += "static int classicToolsList(const char *path, FILEINFO *files, int cnfmode) { int i, nfiles=0;\n"
code += classic_listing + "return nfiles; }\n"
code+=r'''
int main(void) {
    assert(dashVisibleSectionCount()==4);
    assert(dashVisibleSectionAt(0)==DASH_SEC_HOME);
    assert(dashVisibleSectionAt(1)==DASH_SEC_FILES);
    assert(dashVisibleSectionAt(2)==DASH_SEC_TOOLS);
    assert(dashVisibleSectionAt(3)==DASH_SEC_SETTINGS);
    assert(dashVisibleSectionIndex(DASH_SEC_APPS)==0);
    assert(dashVisibleSectionIndex(DASH_SEC_DEVICES)==1);
    assert(dashAdjacentSection(section,+1)==DASH_SEC_FILES);
    dashSwitchSection(DASH_SEC_FILES);
    assert(section==DASH_SEC_FILES && tab_closes==0);
    assert(enter_count==1 && sound_count==1);
    assert(dashAdjacentSection(section,+1)==DASH_SEC_TOOLS);
    assert(dashAdjacentSection(section,-1)==DASH_SEC_HOME);
    /* Returning to the same tab doesn't open a second browser. */
    dashSwitchSection(DASH_SEC_FILES);
    assert(enter_count==1 && tab_closes==0);
    dashSwitchSection(DASH_SEC_TOOLS);
    assert(section==DASH_SEC_TOOLS && enter_count==2 && tab_closes==1);
    assert(dashAdjacentSection(section,-1)==DASH_SEC_FILES);
    /* Unsaved changes prevent the target tab from being initialized. */
    leave_ok=0;
    dashSwitchSection(DASH_SEC_FILES);
    assert(section==DASH_SEC_TOOLS && tab_closes==1 && enter_count==2);
    leave_ok=1;
    dashSwitchSection(DASH_SEC_FILES);
    assert(section==DASH_SEC_FILES && enter_count==3 && tab_closes==1);
    assert(dashAdjacentSection(section,+1)==DASH_SEC_TOOLS);
    dashSwitchSection(DASH_SEC_APPS);
    assert(section==DASH_SEC_HOME && tab_closes==2);
    assert(enter_count==4);
    assert(dashAdjacentSection(section,-1)==DASH_SEC_SETTINGS);
    dashSwitchSection(DASH_SEC_SETTINGS);
    assert(section==DASH_SEC_SETTINGS && enter_count==5);
    dashSwitchSection(DASH_SEC_SETTINGS);
    assert(enter_count==5);
    /* The remaining File Browser tool enters the persistent Files tab. */
    int before;
    {
        dashSwitchSection(DASH_SEC_TOOLS);before=enter_count;
        int opened=tab_opens;
        Tool browser={.action=TA_BROWSER};
        runTool(&browser);
        assert(section==DASH_SEC_FILES && enter_count==before+1);
        assert(!modal_opens && tab_opens==opened); /* resume the Files tab */
        dashNavigateFilesTab("usb0:/APPS/");assert(tab_opens==opened+1);
        dashSwitchSection(DASH_SEC_TOOLS);before=enter_count;leave_ok=0;
        runTool(&browser);
        assert(section==DASH_SEC_TOOLS && enter_count==before && !modal_opens);
        leave_ok=1;
    }
    /* The CDVD Ripper opens from Tools and returns to the same tab. */
    Tool ripper = {.action = TA_CDVD_RIPPER};
    runTool(&ripper);
    assert(ripper_opens == 1 && section == DASH_SEC_TOOLS && enter_count == before);
    Tool hdd_installer = {.action = TA_HDD_EXPLOIT};
    runTool(&hdd_installer);
    assert(hdd_exploit_opens == 0 && warnings == 1);
    strcpy(ROMVER_data, "0190AC");
    runTool(&hdd_installer);
    assert(hdd_exploit_opens == 1 && section == DASH_SEC_TOOLS && enter_count == before);
    initMisc(DASH_TOOLS_DIR);
    /* Removing the Tools popup leaves built-in command dispatch intact. */
    for(int choice=0;choice<15;choice++) {
        dashSwitchSection(DASH_SEC_TOOLS);before=enter_count;
        native_called=-1;misc_runs=0;last_misc[0]=0;
        int old_modals=modal_opens,old_tabs=tab_opens;
        dashRunMisc(command_paths[choice]);
        assert(modal_opens==old_modals && tab_opens==old_tabs);
        if(choice==1 || choice==7) {
            assert(section==(choice==1?DASH_SEC_FILES:DASH_SEC_SETTINGS));
            assert(enter_count==before+1 && native_called==-1 && !misc_runs);
        } else {
            assert(section==DASH_SEC_TOOLS && enter_count==before);
            if(choice==5 || choice==6 || choice==8 || choice==9 || choice==10 || choice==11 || choice==13)
                assert(native_called==choice && !misc_runs);
            else assert(native_called==-1 && misc_runs==1 && !strcmp(last_misc,command_paths[choice]));
        }
    }
    /* Refusing a tab switch leaves the current screen active. */
    dashSwitchSection(DASH_SEC_TOOLS);before=enter_count;
    leave_ok=0;dashRunMisc(command_paths[7]);
    assert(section==DASH_SEC_TOOLS && enter_count==before);
    leave_ok=1;
    const char *expected[] = {
        "File Browser", "Text Editor", "Start disc", "CDVD Ripper", "USB unit diagnostics",
        "HDD Manager", "Memory card exploit installer", "HDD exploit installer",
        "PS2 system browser", "OSDSYS", "FTP Server", "System information",
        "Build information", "Font viewer", "About Launchstation", "Check for updates",
        "Reboot IOP", "Power off"
    };
    FILEINFO classic[PICK_MAX];
    unsigned length=sizeof(expected)/sizeof(expected[0]);
    for(int eligible=0;eligible<2;eligible++) {
        strcpy(ROMVER_data,eligible?"0190AC":"0180JC");
        pk.mode=DASH_PICK_LAUNCH;
        pickToolsList();
        assert(pickIsToolsDir(DASH_TOOLS_DIR) && !pickIsToolsDir("MISC/"));
        assert((unsigned)pk.n==length-!eligible);
        assert(classicToolsList(DASH_TOOLS_DIR,classic,NON_CNF)==0);
        assert(classicToolsList(DASH_TOOLS_DIR,classic,USBD_IRX_CNF)==0);
        assert(classicToolsList(DASH_TOOLS_DIR,classic,LK_ELF_CNF)==pk.n+1);
        assert(!strcmp(classic[0].name,"..") && classic[0].stats.AttrFile==sceMcFileAttrSubdir);
        int row=0;
        for(unsigned i=0;i<length;i++) {
            if (!eligible && !strcmp(expected[i],"HDD exploit installer")) continue;
            assert(!pk.entries[row].dir && !strcmp(pk.entries[row].name,expected[i]));
            assert(classic[row+1].stats.AttrFile==sceMcFileAttrFile);
            assert(!strcmp(classic[row+1].name,expected[i]));
            row++;
        }
    }
    pk.mode=DASH_PICK_FILE;assert(!pickIsToolsDir(DASH_TOOLS_DIR));
    pk.mode=DASH_PICK_FOLDER;assert(!pickIsToolsDir(DASH_TOOLS_DIR));

    assert(!DashIsToolPath("MISC/CDVD Ripper") && !DashRunToolPath("MISC/CDVD Ripper"));
    assert(!DashIsToolPath("usb0:/CDVD Ripper") && !DashIsToolPath("TOOLS2/CDVD Ripper"));
    assert(!DashIsToolPath(DASH_TOOLS_DIR "ESSENTIALS"));
    strcpy(ROMVER_data,"0180JC");
    assert(DashIsToolPath(DASH_TOOLS_DIR "HDD exploit installer"));
    dashRunMisc(DASH_TOOLS_DIR "HDD exploit installer");
    assert(hdd_exploit_opens==1 && warnings==2);
    strcpy(ROMVER_data,"0190AC");
    dashRunMisc(DASH_TOOLS_DIR "HDD exploit installer");
    dashRunMisc(DASH_TOOLS_DIR "CDVD Ripper");
    dashRunMisc(DASH_TOOLS_DIR "USB unit diagnostics");
    dashRunMisc(DASH_TOOLS_DIR "Check for updates");
    assert(hdd_exploit_opens==2 && ripper_opens==2 && usb_diagnostics_opens==1 && update_opens==1);
    strcpy(setting->Misc_OSDSYS,DASH_TOOLS_DIR "OSDSYS");
    misc_runs=0;
    dashRunMisc(DASH_TOOLS_DIR "OSDSYS");
    assert(misc_runs==1 && !strcmp(last_misc,setting->Misc_OSDSYS));
    assert(DashRunToolPath(DASH_TOOLS_DIR "HDD Manager") && native_called==5);
    puts("PASS: unified tabs and ordered TOOLS commands in launch-target pickers");
}
'''
compiler=shutil.which("gcc") or shutil.which("clang")
assert compiler, "Host compiler required"
with tempfile.TemporaryDirectory(prefix="launchstation-unified-nav-") as tmp:
    source=Path(tmp)/"nav.c";exe=Path(tmp)/"nav"
    source.write_text(code)
    subprocess.run([compiler,"-std=c11","-Wall","-Wextra","-Werror",
                    str(source),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],timeout=5,check=True)
