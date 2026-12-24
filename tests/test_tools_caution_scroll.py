"""Run wrapped Tools cautions through their full upward-scroll/pause cycle."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
font = (root / "src/dash_font.c").read_text()
tools = (root / "src/dash_tools.c").read_text()
ui = (root / "src/dash_ui.c").read_text()


def function(source, signature):
    start = source.index(signature)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end] + "\n"


draw = function(tools, "static void toolsDraw(")
assert "dashTextWrapScrollTimed(dx + 42, dy + dh - 58, dw - 62, 36, t->note," in draw
assert "18, dashUiFocusAge()" in draw
assert re.search(r"if \(t->action == TA_EDITOR\)\s*drawEditorExtensions\(", draw)
literal = r'"(?:\\.|[^"\\])*"'
table = tools[tools.index("static const Tool all_tools[]"):tools.index("#define NTOOLS")]
notes = re.findall(r"\{TA_\w+,\s*\w+,\s*(" + literal + r"),\s*" + literal +
                   r",\s*(" + literal + r"),", table)
assert notes and any(name == '"FTP Server"' for name, note in notes)
hdd_warning = next(note for name, note in notes if name == '"HDD exploit installer"')
console_fixture = "static char ROMVER_data[16];\nstatic int console_is_PSX;\n"
console_fixture += function((root / "src/init.c").read_text(), "int isPcCardCfEligible(")
console_fixture += function((root / "src/main_console_info.c").read_text(), "int IsDtlConsoleIdentity(")

code = r'''
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int DashColor;
typedef struct { float x,y,w,h; } Clip;
typedef struct { float x,y;char text[256]; } Line;
static Line rendered[512];
static int rendered_count,fits,pushes,pops,depth,require_clip;
static int font_scale=100,font_face;
static float viewport_w,viewport_h;
static Clip clip={400,320,200,58},saved_clip;
static float dashTextWidthN(const char *s,int n,float scale) {
    float width=0;
    for(int i=0;s[i] && (n<0 || i<n);i++) {
        float units=10;
        if(!font_face)units=s[i]==' '?5:(s[i]=='i' || s[i]=='.')?5:s[i]=='W'?14:9;
        width+=units*scale*font_scale/100;
    }
    return width;
}
static float dashTextLineH(float scale) { return 26*scale*font_scale/100; }
static float dashTextS(float x,float y,const char *s,float scale,DashColor color) {
    (void)color;
    assert(rendered_count<512 && (!require_clip || depth==1));
    if(require_clip)assert(clip.x==414 && clip.y==330 && clip.w==viewport_w && clip.h==viewport_h+4);
    Line *line=&rendered[rendered_count++];line->x=x;line->y=y;
    snprintf(line->text,sizeof(line->text),"%s",s);
    return x+dashTextWidthN(s,-1,scale);
}
static float dashTextFit(float x,float y,float w,const char *s,float scale,DashColor color) {
    (void)w;(void)s;fits++;
    return dashTextS(x,y,"...",scale,color);
}
static void dashGfxScissorPush(float x,float y,float w,float h) {
    assert(!depth);saved_clip=clip;clip=(Clip){x,y,w,h};depth++;pushes++;
}
static void dashGfxScissorPop(void) { assert(depth==1);depth--;clip=saved_clip;pops++; }
'''
for signature in ("static int textWrap(", "int dashTextWrap(", "void dashTextWrapScrollTimed("):
    code += function(font, signature)
code += r"""
#define DASH_FS_CAPTION 0.60f
#define DASH_C_ACCENT 1
#define DASH_C_TEXT2 2
static void dashText(float x,float y,const char *s,float scale,DashColor color) {
    dashTextS(x,y,s,scale,color);
}
"""
code += function((root / "src/main_fileops.c").read_text(), "const char *const *textEditorFileExtensions(")
code += function(tools, "static void drawEditorExtensions(")
code += "static const char *const notes[]={\n" + ",\n".join(note for _, note in notes) + "\n};\n"
code += "static const char hdd_warning[] = " + hdd_warning + ";\n"
code += console_fixture + function(tools, "static void formatHddExploitNote(")
code += r'''
static float ui_time,focus_since,focus_pop;
static struct { int anim; } dashCfg={100};
static float dashTime(void) { return ui_time; }
'''
code += function(ui, "void dashUiFocusPoke(") + function(ui, "float dashUiFocusAge(")
code += r'''
#define TA_HEADER 0
static const struct { int action; } tools[]={{TA_HEADER},{1},{1}};
#define NTOOLS 3
static int tsel=1;
static float tsel_anim=1,ttop_anim=-1;
static void filterTools(void) {}
'''
code += function(tools, "static int tMove(") + function(tools, "static void toolsEnter(")
code += r'''
static void clear(void) { rendered_count=fits=pushes=pops=0;assert(!depth); }
static void compact(char *out,const char *in) {
    while(*in) { if(*in!=' ' && *in!='\n')*out++=*in;in++; }*out=0;
}
static void drawAt(const char *text,float age,float w,float h) {
    Clip before=clip;clear();require_clip=1;viewport_w=w;viewport_h=h;
    dashTextWrapScrollTimed(414,332,w,h,text,0.57f,1,18,age);
    require_clip=0;
    assert(!depth && pushes==1 && pops==1 && !fits);
    assert(!memcmp(&clip,&before,sizeof(clip)));
    assert(saved_clip.x==400 && saved_clip.y==320);
    /* All source text is wrapped and rendered, even beyond the visible box. */
    char joined[8192]={0},expected[8192],actual[8192];
    for(int i=0;i<rendered_count;i++) {
        assert(rendered[i].x==414);
        assert(dashTextWidthN(rendered[i].text,-1,0.57f)<=w+0.001f);
        strcat(joined,rendered[i].text);
    }
    compact(expected,text);compact(actual,joined);assert(!strcmp(actual,expected));
}
static void checkCycle(const char *text,float w,float h) {
    drawAt(text,0,w,h);
    int lines=rendered_count;assert(lines>0);
    assert(rendered[0].y==332);
    float last_bottom=rendered[lines-1].y+dashTextLineH(0.57f);
    float travel=last_bottom-(332+h);
    if(travel<=0) {
        drawAt(text,120,w,h);assert(rendered_count==lines && rendered[0].y==332);
        return;
    }
    float duration=travel/8;
    drawAt(text,duration*0.25f,w,h);
    assert(fabsf(rendered[0].y-(332-travel*0.25f))<0.001f);
    /* At the end, the entire final line is visible for a full two seconds. */
    drawAt(text,duration+0.001f,w,h);
    float at_end=rendered[0].y;
    assert(fabsf(rendered[lines-1].y+dashTextLineH(0.57f)-(332+h))<0.001f);
    drawAt(text,duration+1.999f,w,h);assert(rendered[0].y==at_end);
    /* Restart from the top, rather than scrolling back down. */
    drawAt(text,duration+2+0.001f,w,h);
    assert(fabsf(rendered[0].y-(332-0.008f))<0.002f);
    drawAt(text,2*(duration+2)+0.125f,w,h);
    assert(fabsf(rendered[0].y-331)<0.002f);
    drawAt(text,-5,w,h);assert(rendered[0].y==332);
}
int main(void) {
    char pcmcia_note[384], slim_note[384];
    formatHddExploitNote(pcmcia_note,sizeof(pcmcia_note),hdd_warning,"DTL-H10000S");
    formatHddExploitNote(slim_note,sizeof(slim_note),hdd_warning,"SCPH-70012");
    for(font_face=0;font_face<2;font_face++)for(font_scale=90;font_scale<=115;font_scale+=5) {
        for(unsigned i=0;i<sizeof(notes)/sizeof(notes[0]);i++)checkCycle(notes[i],166,36);
        checkCycle(pcmcia_note,166,36);
        checkCycle(slim_note,166,36);
        clear();
        drawEditorExtensions(380,302,210);
        assert(!strcmp(rendered[0].text,"Supported extensions")&&!fits);
        char list[128]={0};
        for(int i=1;i<rendered_count;i++) {
            char row[128];
            compact(row,rendered[i].text);strcat(list,row);
            assert(rendered[i].y+dashTextLineH(DASH_FS_CAPTION)<=390);
        }
        assert(!strcmp(list,".ARG,.CFG,.CHT,.CNF,.INI,.JS,.LOG,.LUA,.PBT,.TOML,.TXT,.XML,.YAML,.YML"));
        checkCycle("Short warning",166,36);
        checkCycle("First line\nSecond line\nThird line\nFinal line",166,36);
        char word[401];memset(word,'W',400);word[400]=0;checkCycle(word,40,36);
    }
    font_face=0;font_scale=100;clear();
    dashTextWrapScrollTimed(414,332,166,36,NULL,0.57f,1,18,0);
    dashTextWrapScrollTimed(414,332,166,36,"",0.57f,1,18,0);
    dashTextWrapScrollTimed(414,332,0,36,notes[0],0.57f,1,18,0);
    dashTextWrapScrollTimed(414,332,166,0,notes[0],0.57f,1,18,0);
    dashTextWrapScrollTimed(414,332,166,36,notes[0],0.57f,1,0,0);
    assert(!rendered_count && !pushes && !pops);
    /* Existing static wrapped labels retain their last-line ellipsis. */
    assert(dashTextWrap(414,332,50,2,"A fairly long static label that needs more lines",0.57f,1,18)==2);
    assert(fits==1 && rendered_count==2);
    clear();
    assert(textWrap(414,332,50,100,"Measure without drawing any text",0.57f,1,18,0)>2);
    assert(!rendered_count && !fits);
    /* Actual Tools focus changes restart the caution's elapsed-time clock. */
    ui_time=5;dashUiFocusPoke();ui_time=15;assert(dashUiFocusAge()==10);
    tMove(1);assert(tsel==2 && dashUiFocusAge()==0);
    drawAt(notes[0],dashUiFocusAge(),166,36);assert(rendered[0].y==332);
    ui_time=30;tMove(1);assert(tsel==1 && dashUiFocusAge()==0);
    tsel=0;ui_time=50;toolsEnter();assert(tsel==1 && dashUiFocusAge()==0);
    puts("PASS: every Tools caution, all font scales, full text/no ellipsis, slow upward motion, exact two-second end hold, restart and short-text stability");
    puts("PASS: focus reset, clip restore, newlines/long words, empty bounds, measurement and unchanged static wrapping");
}
'''
compiler = shutil.which("gcc") or shutil.which("cc")
assert compiler, "Host C compiler required"
with tempfile.TemporaryDirectory(prefix="tools-caution-scroll-") as folder:
    path = Path(folder)
    (path / "scroll.c").write_text(code)
    executable = path / "scroll"
    subprocess.run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                    str(path / "scroll.c"), "-lm", "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True, timeout=10)

# The same filtered list drives display, focus and invocation.
profiles = tools[tools.index("enum ToolAction"):tools.index("static int tsel =")]
icons = sorted(set(re.findall(r"\bDI_[A-Z_]+\b", profiles)))
visibility = r'''
#include <assert.h>
#include <string.h>
#include <stddef.h>
#include <stdio.h>
static const char *console_model = "Unknown";
static const char *dashConsoleModelName(void) { return console_model; }
'''
fields = sorted(set(re.findall(r"MISC\((Misc_\w+)\)", profiles)))
visibility += "typedef struct { " + "".join(f"char {field}[64]; " for field in fields) + "} SETTING;\n"
visibility += console_fixture + "enum {" + ", ".join(icons) + "};\n" + profiles
visibility += r'''
static int installerRow(const char *rom, int psx)
{
    strcpy(ROMVER_data, rom);
    console_is_PSX=psx;
    filterTools();
    for(int i=0;i<NTOOLS;i++){
        if(tools[i].action!=TA_HDD_EXPLOIT)continue;
        assert(i>0&&tools[i].icon==DI_HDD);
        assert(!strcmp(tools[i-1].name,"Memory card exploit installer"));
        assert(!strcmp(tools[i].name,"HDD exploit installer"));
        assert(!strcmp(tools[i].desc,"Install HDD system update to APA or APA-JAIL formatted drive. Requires internet access."));
        assert(strstr(tools[i].note,"OSDMenu MBR and HOSDMenu by pcm720"));
        return i;
    }
    return -1;
}
int main(void)
{
    assert(!strcmp(DashToolName(0),"File Browser"));
    assert(!strcmp(DashToolName(3),"CDVD Ripper"));
    assert(!strcmp(DashToolName(4),"USB unit diagnostics"));
#if defined(ETH) && defined(WLE_NATIVE_HTTPS) && !defined(NO_IOP_RESET)
    assert(installerRow("0100JC",0)>0);
    assert(!strcmp(DashToolName(7),"HDD exploit installer"));
    const struct {
        const char *model;
        const char *rom;
        const char *early_name;
        int slim;
    } models[] = {
        {"SCPH-10000", "0100JC", " (SCPH-10000)", 0},
        {"SCPH-15000", "0101JC", " (SCPH-15000)", 0},
        {"SCPH-18000", "0120JC", " (SCPH-18000)", 0},
        {"Unknown", "0120JC", "", 0},
        {"DTL-H10000", "0100JD", " (DTL-H10000)", 0},
        {"DTL-H10000S", "0101JD", " (DTL-H10000S)", 0},
        {"SCPH-10000", "0100JD", " (DTL-H10000)", 0},
        {"Unknown", "0101JD", "", 0},
        {"Unknown", "0101XD", " (DTL-H10000)", 0},
        {"SCPH-70012", "0190AC", NULL, 1},
        {"DTL-H70002", "0190ED", NULL, 1},
        {"SCPH-39004", "0160EC", NULL, 0},
        {"SCPH-50001", "0190AC", NULL, 0},
        {"DTL-H50002", "0170ED", NULL, 0},
        {"SCPH-75001", "0190AC", NULL, 0},
        {"Unknown", "0180EC", NULL, 0},
    };
    for(unsigned i=0;i<sizeof(models)/sizeof(models[0]);i++) {
        console_model=models[i].model;
        int row=installerRow(models[i].rom,0);
        assert(row>0);
        const char *note=tools[row].note;
        const char *base="Installs or replaces the drive's system update with OSDMenu MBR and HOSDMenu by pcm720.";
        char expected[384];
        if(models[i].early_name) {
            snprintf(expected,sizeof(expected),
                     "%s For HDD boot, this model%s needs hddload.irx, dev9.irx and atad.irx in mc?:/BIEXEC-SYSTEM.",
                     base,models[i].early_name);
        } else if(models[i].slim) {
            snprintf(expected,sizeof(expected),
                     "%s HDD autoboot requires an IDE mod and an HDD-capable replacement boot ROM based on a late 1.90 boot ROM.",
                     base);
        } else {
            snprintf(expected,sizeof(expected),"%s",base);
        }
        assert(!strcmp(note,expected));
    }
    console_model="SCPH-70012";
    assert(installerRow("0200AC",0)==-1);
    assert(installerRow("0180JC",0)==-1);
    assert(installerRow("0170JC",1)==-1);
    assert(installerRow("0200JC",0)==-1);
    assert(installerRow("0210JC",0)==-1);
    assert(installerRow("",0)==-1);
    assert(installerRow("018xJC",0)==-1);
#else
    assert(installerRow("0100JC",0)==-1);
#endif
    int ftp=0, update=0, visible=0;
    for(int i=0;i<NTOOLS;i++) {
        if(tools[i].action==TA_HEADER)continue;
        assert(!strcmp(DashToolName(visible++),tools[i].name));
        ftp+=!strcmp(tools[i].name,"FTP Server");
        update+=tools[i].action==TA_CHECK_UPDATES;
    }
    assert(!DashToolName(visible));
#ifdef ETH
    assert(ftp==1);
#else
    assert(ftp==0);
#endif
#if defined(ETH) && defined(WLE_NATIVE_HTTPS)
    assert(update==1);
#else
    assert(update==0);
#endif
}
'''

with tempfile.TemporaryDirectory(prefix="hdd-tools-eligibility-") as temp:
    source = Path(temp) / "visibility.c"
    binary = Path(temp) / "visibility"
    source.write_text(visibility)
    for options in ([], ["-DETH"], ["-DETH", "-DWLE_NATIVE_HTTPS"],
                    ["-DETH", "-DWLE_NATIVE_HTTPS", "-DNO_IOP_RESET"]):
        subprocess.run([compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                        *options, str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
print("PASS: HDD installer warnings match console models and availability follows ROM and build eligibility")
