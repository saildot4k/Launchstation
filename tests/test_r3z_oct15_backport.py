"""Host regression for the selective Oct 2026 wLaunchELF_R3Z backport.

Exercises HDD partition priority and Shift-JIS title joining, plus timestamp UI and language IDs.
"""
from source_groups import component_source
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
sort = (root / "src/gui_sort.c").read_text()
copy = (root / "src/filer_copy.c").read_text()
actions = component_source('src/filer_actions.c')
dash = (root / "src/dash_browser.c").read_text()
header = (root / "include/launchelf.h").read_text()

def c_function(text, prefix):
    start = text.index(prefix)
    first = text.index("{", start)
    depth = 1
    pos = first + 1
    while depth:
        depth += (text[pos] == "{") - (text[pos] == "}")
        pos += 1
    return text[start:pos]

join = c_function(copy, "static void joinIconSysTitleLines(")
test = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
'''
test += '#define stricmp strcasecmp\n' + c_function(sort, "int hddPartitionPriority(") + "\n" + join
test += r'''
int main(void) {
    const char *system_partitions[] = {"__MBR", "__net", "__system", "__sysconf", "__common"};
    for (int i = 0; i < 5; i++)
        assert(hddPartitionPriority(system_partitions[i]) == i);
    assert(hddPartitionPriority("+GAMES") == 5);

    unsigned char title[66]={0};
    strcpy((char*)title, "HelloWorld");
    joinIconSysTitleLines(title,5);
    assert(!strcmp((char*)title,"Hello World"));
    joinIconSysTitleLines(title,5);
    assert(!strcmp((char*)title,"Hello World"));
    strcpy((char*)title,"Hello World");
    joinIconSysTitleLines(title,6);
    assert(!strcmp((char*)title,"Hello World"));
    title[0]=0x81;title[1]=0x40;
    memcpy(title+2,"Start",6);
    joinIconSysTitleLines(title,1); /* midway through Shift-JIS character */
    assert(title[0]==0x81 && title[1]==0x40 && title[2]=='S');
    memset(title,'X',64);title[64]=0;
    joinIconSysTitleLines(title,32);
    assert(strlen((char*)title)==65 && title[65]==0);
    puts("PASS: HDD partition ordering and SJIS/PSU title join");
    return 0;
}
'''
assert "unsigned char title[32 * 2 + 2]" in header
assert "joinIconSysTitleLines(out, title_line_break);" in copy
assert 'memcmp(icon_header, "PS2D", 4)' in copy
assert 'title_line_break = icon_header[6] | (icon_header[7] << 8)' in copy
assert "TIMESTAMP_ORGANIZE_TUNA" in actions
assert "isMemoryCardRootPath(path) && filerCanSetCustomTimestamp(path, file)" in actions
assert "if (mode == TIMESTAMP_ORGANIZE_TUNA)" in actions
assert "count = allow_tuna ? TIMESTAMP_ORGANIZE_COUNT : TIMESTAMP_ORGANIZE_TUNA" in actions
assert "F_TUNA" not in dash and "en[TIMEMANIP]" not in dash
assert "F_DATES" in dash and "opTimestamps();" in dash
for path in sorted((root / "Lang").glob("*.LNG")):
    s = path.read_text()
    ids = [int(n) for n in re.findall(r"^lang\((\d+),",s,re.M)]
    assert len(ids)==len(set(ids)), f"duplicate translation ID in {path}"
    assert ids == list(range(len(ids))), f"translation slots shifted in {path}"
    assert 'lang(466, Old_to_New,' in s and 'lang(467, New_to_Old,' in s
    for number in range(453, 466):
        assert f'lang({number}, unused_{number}, "")' in s

with tempfile.TemporaryDirectory(prefix="r3z-oct15-") as td:
    src=Path(td)/"test.c"
    exe=Path(td)/"test"
    src.write_text(test)
    subprocess.run(["cc","-std=gnu11","-Wall","-Wextra","-Werror",
                    str(src),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
print("PASS: native browser wiring, Tuna gating, no localization ID collision")
