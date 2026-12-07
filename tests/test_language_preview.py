"""Run the production language preview and setter with host storage/UI mocks."""
from source_groups import component_source
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
settings = component_source('src/dash_settings.c')
language = (root / "src/lang.c").read_text()


def function(source, signature):
    start = source.index(signature)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end] + "\n"


code = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
enum { LANG_Copy, LANG_Paste, LANG_Cancel, LANG_COUNT };
#define LNG(key) Lang_String[LANG_##key].String
#define BUILTIN_LANGUAGE_COUNT 3
#define DI_CHECK 1
typedef struct { const char *String; } Language;
static Language tables[3][LANG_COUNT] = {
    {{"Copy"},{"Paste"},{"Cancel"}},
    {{"Copier"},{"Coller"},{"Annuler"}},
    {{"Kopieren"},{"Einfuegen"},{"Abbrechen"}}
};
static Language Lang_String[LANG_COUNT];
static struct { int language, unrelated, external; } config, *setting=&config;
static int releases, localized, external_loads, dirty, refreshes;
static int await_ok=1, awaits, menus, result, highlights[4], highlight_count;
static void (*preview)(int);
typedef struct { int icon; const char *label, *detail; int disabled; } DashMenuItem;
static int normalizeBuiltinLanguage(int n) { return n>=0 && n<3 ? n : 0; }
static const Language *getBuiltinLanguageTable(int n) { return tables[normalizeBuiltinLanguage(n)]; }
static void releaseExternalLanguageBuffer(void) { releases++; }
static void configUpdateLocalizedCommandPaths(void) { localized=setting->language; }
'''
code += function(language, "void Set_Language(")
code += r'''
static void Load_External_Language(void) {
    external_loads++;
    if(setting->external) Lang_String[LANG_Copy].String="CUSTOM COPY";
}
static void refreshDirty(int force) {
    assert(force);refreshes++;dirty=setting->language!=0 || setting->unrelated!=42;
}
static int dashWorkerAwaitAll(const char *status) {
    assert(status && *status);awaits++;return await_ok;
}
static void dashModalSetPreview(void (*fn)(int)) { assert(!preview);preview=fn; }
static int dashModalMenu(const char *title,const char *subtitle,
                         const DashMenuItem *items,int n,int initial) {
    assert(!strcmp(title,"Language") && subtitle && n==3 && preview);
    menus++;
    for(int i=0;i<n;i++) {
        assert(items[i].label && !items[i].detail && !items[i].disabled);
        assert(items[i].icon==(i==initial ? DI_CHECK : -1));
    }
    int loads=external_loads;
    void (*callback)(int)=preview;preview=NULL;
    for(int i=0;i<highlight_count;i++) {
        int selected=highlights[i];callback(selected);
        assert(setting->language==selected && localized==selected);
        for(int key=0;key<LANG_COUNT;key++)
            assert(!strcmp(Lang_String[key].String,tables[selected][key].String));
        char expected[128];
        snprintf(expected,sizeof(expected),"%s / %s / %s",LNG(Copy),LNG(Paste),LNG(Cancel));
        assert(!strcmp(subtitle,expected));
        assert(external_loads==loads); /* no device access on highlight */
        refreshDirty(1); /* underlying Settings can update while previewing */
    }
    return result;
}
static char language_preview[128];
'''
code += function(settings, "static void languagePreview(")
code += function(settings, "static int chooseLanguage(")
# Use the same acceptance operations as the real Settings setter.
accepted = re.search(r"case S_LANGUAGE:\s*(.*?)\s*break;",
                     function(settings, "static void setChoice("), re.S).group(1)
code += "static void accept(int v) {\n" + accepted + "\n}\n"
code += r'''
static const char *const names[]={"English","Francais","Deutsch"};
static int choose(void) {
    int chosen=chooseLanguage(names,3,setting->language);
    if(chosen>=0)accept(chosen);
    return chosen;
}
int main(void) {
    setting->unrelated=42;Set_Language(0);
    highlights[0]=0;highlights[1]=1;highlights[2]=2;highlight_count=3;result=2;
    assert(choose()==2 && setting->language==2 && !strcmp(LNG(Copy),"Kopieren"));
    assert(awaits==1 && menus==1 && external_loads==1 && setting->unrelated==42);
    /* A Cancel after several live previews restores both language and
     * external overrides, including the dirty state before opening. */
    Set_Language(0);setting->external=1;Load_External_Language();
    highlights[0]=1;highlights[1]=2;highlight_count=2;result=-1;
    int loads=external_loads, refreshed=refreshes;
    assert(choose()==-1 && setting->language==0 && !strcmp(LNG(Copy),"CUSTOM COPY"));
    assert(external_loads==loads+1 && refreshes==refreshed+3 && !dirty);
    setting->unrelated=99;
    assert(choose()==-1 && dirty && setting->unrelated==99);
    /* Confirm can arrive in the same sample as a move, before the new
     * row's preview callback. The normal setter applies that final row. */
    highlights[0]=0;highlight_count=1;result=1;
    assert(choose()==1 && setting->language==1 && localized==1);
    assert(!strcmp(LNG(Copy),"CUSTOM COPY") && !strcmp(LNG(Paste),"Coller"));
    /* Immediate cancel also restores the existing external table. */
    highlight_count=0;result=-1;
    assert(choose()==-1 && setting->language==1 && !strcmp(LNG(Copy),"CUSTOM COPY"));
    /* Cancelling the storage drain never starts or mutates a preview. */
    await_ok=0;int opened=menus, released=releases;loads=external_loads;
    assert(choose()==-1 && menus==opened && releases==released && external_loads==loads);
    assert(setting->language==1 && setting->unrelated==99 && !preview);
    puts("PASS: live language tables and translated samples, acceptance, Cancel/external restoration, dirty state and storage-drain cancellation");
}
'''
with tempfile.TemporaryDirectory(prefix="language-preview-") as tmp:
    path = Path(tmp)
    (path / "test.c").write_text(code)
    compiler = shutil.which("cc") or shutil.which("gcc")
    subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                    str(path / "test.c"), "-o", str(path / "test")], check=True)
    subprocess.run([str(path / "test")], check=True)


# Exercise the same command definitions used by CNF loading, saving and language changes.
config_source = (root / "src/config.c").read_text()
classic_header = (root / "include/launchelf.h").read_text()
tools_header = (root / "include/dash.h").read_text()
paths = re.findall(r"char Misc_\w+\[\d+\];", classic_header)
launch_keys = classic_header.split("enum SETTING_LK {", 1)[1].split("};", 1)[0]
command_types = config_source[config_source.index("typedef struct"):config_source.index("#undef COMMAND") + len("#undef COMMAND")]
code = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
enum {
#define lang(id, name, value) LANG_##name,
#include "ENG.LNG"
#undef lang
    LANG_COUNT
};
typedef struct { const char *String; } Language;
static const Language Lang_Default[] = {
#define lang(id, name, value) {value},
#include "ENG.LNG"
#undef lang
};
static Language Lang_String[LANG_COUNT];
static Language localized_commands[LANG_COUNT] = {
#define lang(id, name, value) {value},
#include "SPA.LNG"
#undef lang
};
'''
code += "enum {" + launch_keys + "};\n"
code += "typedef struct { char LK_Path[SETTING_LK_COUNT][1025]; int LK_Flag[SETTING_LK_COUNT];\n"
code += "\n".join(paths) + "\n} SETTING;\n"
code += "\n".join(line for line in tools_header.splitlines() if line.startswith("#define DASH_TOOLS_")) + "\n"
code += r'''
static SETTING values, *setting = &values;
static int DashIsToolPath(const char *path) { return !strcmp(path, DASH_TOOLS_DIR "OSDSYS"); }
'''
code += command_types + "\n"
for signature in ("static char *configuredCommandPath(", "static void resetConfiguredCommandPaths(",
                  "static int scanConfiguredCommand(", "static int storeConfiguredCommands(",
                  "void configUpdateLocalizedCommandPaths("):
    code += function(config_source, signature)
code += r'''
int main(void) {
    const size_t prefix = sizeof(DASH_TOOLS_DIR) - 1;
    memcpy(Lang_String, localized_commands, sizeof(Lang_String));
    Lang_String[LANG_OSDSYS].String = "Localized OSDSYS";
    resetConfiguredCommandPaths(0);
    assert(!strcmp(setting->Misc_FileBrowser + prefix, Lang_Default[LANG_FileBrowser].String));
    assert(!strcmp(setting->Misc_Show_Build_Info + prefix, Lang_String[LANG_Build_Info].String));

    assert(!scanConfiguredCommand("Unknown", "ignored"));
    assert(scanConfiguredCommand("Misc_Exploit_Installer", "Exploit Installer"));
    assert(!strcmp(setting->Misc_Exploit_Installer + prefix, Lang_Default[LANG_Exploit_Installer].String));
    assert(scanConfiguredCommand("Misc_FileBrowser", "Custom browser"));
    char saved[2048];
    assert(storeConfiguredCommands(saved) == (int)strlen(saved));
    assert(strstr(saved, "Misc_FileBrowser = Custom browser\r\n"));
    assert(strstr(saved, "Misc_Reboot_IOP = "));
    assert(!strstr(saved, DASH_TOOLS_DIR));

    strcpy(setting->LK_Path[SETTING_LK_CIRCLE], setting->Misc_FileBrowser);
    strcpy(setting->LK_Path[SETTING_LK_CROSS], DASH_TOOLS_DIR "Exploit Installer");
    strcpy(setting->LK_Path[SETTING_LK_START], DASH_TOOLS_DIR "OSDSYS");
    strcpy(setting->LK_Path[SETTING_LK_LEFT], setting->Misc_FileBrowser);
    strcpy(setting->LK_Path[SETTING_LK_RIGHT], setting->Misc_FileBrowser);
    setting->LK_Flag[SETTING_LK_RIGHT] = 1;
    strcpy(setting->LK_Path[SETTING_LK_OSDSYS], setting->Misc_FileBrowser);

    configUpdateLocalizedCommandPaths();
    assert(!strcmp(setting->Misc_FileBrowser + prefix, Lang_String[LANG_FileBrowser].String));
    assert(!strcmp(setting->LK_Path[SETTING_LK_CIRCLE], setting->Misc_FileBrowser));
    assert(!strcmp(setting->LK_Path[SETTING_LK_CROSS], setting->Misc_Exploit_Installer));
    assert(!strcmp(setting->LK_Path[SETTING_LK_START], DASH_TOOLS_DIR "OSDSYS"));
    assert(!strcmp(setting->LK_Path[SETTING_LK_LEFT], DASH_TOOLS_DIR "Custom browser"));
    assert(!strcmp(setting->LK_Path[SETTING_LK_RIGHT], setting->Misc_FileBrowser));
    assert(!strcmp(setting->LK_Path[SETTING_LK_OSDSYS], DASH_TOOLS_DIR "Custom browser"));

    char long_name[128];
    memset(long_name, 'x', sizeof(long_name) - 1);
    long_name[sizeof(long_name) - 1] = 0;
    assert(scanConfiguredCommand("Misc_FileBrowser", long_name));
    assert(strlen(setting->Misc_FileBrowser) == sizeof(setting->Misc_FileBrowser) - 1);
    assert(!strcmp(setting->Misc_OSDSYS, DASH_TOOLS_DIR "Localized OSDSYS"));
    puts("PASS: command paths round-trip through CNF, preserve saved Tools targets, and localize configured shortcuts");
}
'''
with tempfile.TemporaryDirectory(prefix="localized-command-paths-") as tmp:
    path = Path(tmp)
    (path / "test.c").write_text(code)
    subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(root / "Lang"),
                    str(path / "test.c"), "-o", str(path / "test")], check=True)
    subprocess.run([str(path / "test")], check=True)
