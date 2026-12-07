"""Exercise the file title policy shared by dashboard sorting and PSU saves."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
header = (root / "include/filer_shared.h").read_text(encoding="utf-8")
listing = (root / "src/filer.c").read_text(encoding="utf-8")
copy = (root / "src/filer_copy.c").read_text(encoding="utf-8")

first = header.index("enum {\n\tFILE_SHOW_NAME = 0")
end = header.index("extern int size_valid;", first)
helpers = header[first:end]

program = r"""
#include <assert.h>
""" + helpers + r"""
int file_show = FILE_SHOW_NAME_DETAILS;
int main(void)
{
    int i;
    const int titles[] = {0, 0, 1, 1};
    for (i = 0; i < 4; i++) {
        file_show = i;
        assert(fileShowTitles() == titles[i]);
    }
    return 0;
}
"""
with tempfile.TemporaryDirectory(prefix="r3z-classic-modes-") as td:
    src = Path(td) / "matrix.c"
    output = Path(td) / "matrix"
    src.write_text(program, encoding="utf-8")
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    str(src), "-o", str(output)], check=True)
    subprocess.run([str(output)], check=True)

assert "int file_show = FILE_SHOW_NAME_DETAILS;" in listing
assert "if (fileShowTitles() || setting->PSU_HugeNames)" in copy

print("PASS: shared R3Z title policy for listing state and PSU naming")
