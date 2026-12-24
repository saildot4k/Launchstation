"""Exercise packaged payloads and the actual updater parser with hostile archives."""
import importlib.util
import datetime
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import zipfile

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("packages", root / "scripts/package_apps.py")
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)
compiler = shutil.which("gcc") or shutil.which("clang")
assert compiler, "Host C compiler required"
with tempfile.TemporaryDirectory(prefix="app-packages-") as tmp:
    tmp = Path(tmp)
    elf = bytearray(6001)
    elf[:7] = b"\x7fELF\x01\x01\x01"
    struct.pack_into("<H", elf, 18, 8)
    elf[52:] = bytes(i % 251 for i in range(len(elf) - 52))
    (tmp / "elf").write_bytes(elf)
    p.package(tmp / "elf", tmp / "elf", tmp / "out", "a" * 40, 1791500000, tmp / "upgrade")
    assert len(list((tmp / "upgrade").iterdir())) == 2
    try:
        p.package(tmp / "elf", tmp / "elf", tmp / "out", "a" * 40, 1791500000, tmp / "out")
    except ValueError:
        pass
    else:
        raise AssertionError("Upgrade-only PSUs would overwrite full installs")
    assert len(list((tmp / "out").iterdir())) == 4
    # Same Git identity must produce byte-identical packages on repeated runs.
    p.package(tmp / "elf", tmp / "elf", tmp / "repeat", "a" * 40, 1791500000)
    for archive in (tmp / "out").iterdir():
        assert archive.read_bytes() == (tmp / "repeat" / archive.name).read_bytes()
    # A later release must regenerate VERSION, using commit time rather than wall time.
    p.package(tmp / "elf", tmp / "elf", tmp / "next", "b" * 40, 1791500123)
    (tmp / "launchelf.h").write_text('''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#ifndef O_BINARY
#define O_BINARY 0
#endif
#define MAX_PATH 1024
#define MAX_NAME 256
#define FIO_O_RDONLY O_RDONLY
#define FIO_O_WRONLY O_WRONLY
#define FIO_O_CREAT O_CREAT
#define FIO_O_TRUNC O_TRUNC
#define genOpen(p,f) open(p,(f)|O_BINARY,0600)
static inline int mock_close(int fd) {
    int output = (fcntl(fd, F_GETFL) & O_ACCMODE) == O_WRONLY;
    int result = close(fd);
    if(output && getenv("UPDATE_FAIL_CLOSE"))return -1;
    return result;
}
#define genClose mock_close
#define genLseek lseek
#define genRemove unlink
/* Deliberately short transfers exercise both retry loops. */
#define genRead(fd,p,n) read(fd,p,(n)>17?17:(n))
static inline int mock_write(int fd,const void *p,int n) {
    static int calls;
    if(getenv("UPDATE_FAIL_WRITE") && calls++ > 0)return -1;
    return write(fd,p,n>13?13:n);
}
#define genWrite mock_write
''')
    (tmp / "main.c").write_text('''
#include "launchelf.h"
#include "self_update.h"
#include <assert.h>
static int progress_calls,progress_done,progress_total;
static void progress(const char *name,int done,int total) {
    assert(name && *name && done>=progress_done && done<=total && total>0);
    progress_calls++;progress_done=done;progress_total=total;
}
int main(int argc,char **argv) {
    int fd=open(argv[1],O_RDONLY), size=lseek(fd,0,SEEK_END), result; close(fd);
    selfUpdateSetProgressCallback(progress);
    if(argc==6)
        result=selfUpdateExtractPsuAppInfo(argv[1],argv[2],size,argv[3],argv[4]);
    else if(argc==5)
        result=selfUpdateExtractPsuTitle(argv[1],argv[2],size,argv[3]);
    else if(argc==4)
        result=selfUpdateExtractPsuSidecar(argv[1],argv[2],argv[3],size);
    else
        result=selfUpdateExtractPsu(argv[1],argv[2],size);
    if(result>0)assert(progress_calls>=2 && progress_done==progress_total);
    selfUpdateSetProgressCallback(NULL);
    printf("%d",result);
    return 0;
}
''')
    for index, (folder, name, title) in enumerate(p.VARIANTS):
        archive = (tmp / "out" / (folder + ".psu")).read_bytes()
        # A PSU restore takes the app folder's dates from its directory records.
        sas_date = struct.pack("<BBBBBBH", 0, 58, 30, 14, 31, 12, 2098)
        for directory_offset in (0, 512, 1024):
            directory = p.ENTRY.unpack_from(archive, directory_offset)
            assert directory[3] == directory[6] == sas_date
        # Every file restores with the same SAS creation and modification date.
        position = 1536
        while position < len(archive):
            entry = p.ENTRY.unpack_from(archive, position)
            assert entry[3] == entry[6] == sas_date
            position += 512 + (entry[2] + 1023) // 1024 * 1024
        with zipfile.ZipFile(tmp / "out" / (folder + ".zip")) as z:
            assert set(z.namelist()) == {
                folder + "/" + filename for filename in
                (name, "title.cfg", "BGM.ADP",
                 "icon.sys", "list.icn", "copy.icn", "del.icn", "APPINFO.PBT")
            }
            assert z.read(folder + "/BGM.ADP") == (root / "res/music.sad").read_bytes()
            assert z.read(folder + "/" + name) == elf
            cfg = z.read(folder + "/title.cfg").decode().splitlines()
            assert "boot=" + name in cfg
            assert "Title=" + title in cfg
            assert "Source=github.com/saildot4k/R3LaunchELF" in cfg
            zipped_members = {key.split("/", 1)[1]: z.read(key) for key in z.namelist()}
        packaged_folder, packaged_members = p.inspect_psu(archive)
        assert packaged_folder == folder
        assert packaged_members == zipped_members
        assets = root / "res/app"
        for asset in ("icon.sys", "list.icn", "copy.icn", "del.icn"):
            assert packaged_members[asset] == (assets / asset).read_bytes()
        assert len(packaged_members["icon.sys"]) == 964
        icon_sys = packaged_members["icon.sys"]
        line_break = int.from_bytes(icon_sys[6:8], "little")
        first_line = icon_sys[192:192 + line_break].decode("shift_jis")
        assert first_line == "Ｒ３ＬａｕｎｃｈＥＬＦ"
        for icon in (b"list.icn\0", b"copy.icn\0", b"del.icn\0"):
            assert icon in packaged_members["icon.sys"]
        script = packaged_members["APPINFO.PBT"].decode()
        stamp = datetime.datetime.fromtimestamp(1791500000, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        fields = {"TITLE": title, "VERSION": f"aaaaaaa {stamp}", "ELF": name, "SAS": folder}
        for key, value in fields.items():
            assert script.splitlines().count(f'SET "{key}" "{value}"') == 1
        assert "@VERSION@" not in script and "433a2f04" not in script
        # All script logic and compatibility defaults remain as supplied.
        identity_prefixes = tuple(f'SET "{key}" ' for key in fields)
        assert [line for line in script.splitlines() if not line.startswith(identity_prefixes)] == [
            line for line in (assets / "APPINFO.PBT").read_text().splitlines()
            if not line.startswith(identity_prefixes)
        ]
        with zipfile.ZipFile(tmp / "next" / (folder + ".zip")) as z:
            later = z.read(folder + "/APPINFO.PBT").decode()
            next_stamp = datetime.datetime.fromtimestamp(1791500123, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
            assert f'SET "VERSION" "bbbbbbb {next_stamp}"' in later
            assert f'SET "ELF" "{name}"' in later
        assert len(packaged_members) == 8 and not any(key.lower().endswith(".pem") for key in packaged_members)
        assert packaged_members["BGM.ADP"] == (root / "res/music.sad").read_bytes()
        binary = tmp / ("parser" + str(index) + ".exe")
        subprocess.run([compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                        "-Wno-unused-parameter", "-I" + str(tmp), "-I" + str(root / "include"),
                        *(["-DDS34"] if index else []), str(root / "src/update_psu.c"),
                        str(tmp / "main.c"), "-o", str(binary)], check=True)
        def check(data, good=False):
            path, stage = tmp / "candidate.psu", tmp / "stage.elf"
            stage.unlink(missing_ok=True)
            path.write_bytes(data)
            result = int(subprocess.check_output([str(binary), str(path), str(stage)]))
            if good:
                assert result == len(elf) and stage.read_bytes() == elf
            else:
                assert result == -1 and not stage.exists()
        check(archive, True)
        upgrade = (tmp / "upgrade" / (folder + ".psu")).read_bytes()
        assert p.inspect_psu(upgrade) == (folder, {name: bytes(elf), "title.cfg": packaged_members["title.cfg"]})
        check(upgrade, True)
        # Older archives can still be read, but their CA files are never installed.
        old_members = {
            name: packaged_members[name],
            "title.cfg": packaged_members["title.cfg"],
            "WLE-UPDATE-CA.PEM": (root / "res/R3LAUNCHELF-CA.PEM").read_bytes(),
            "BGM.ADP": packaged_members["BGM.ADP"],
        }
        old_archive = p.make_psu(folder, old_members, bytes(8))
        check(old_archive, True)
        previous = dict(packaged_members)
        previous["WLE-UPDATE-CA.PEM"] = old_members["WLE-UPDATE-CA.PEM"]
        previous_archive = p.make_psu(folder, previous, bytes(8))
        check(previous_archive, True)
        # Each optional file is bounded, unique and recognized when present.
        for asset in ("APPINFO.PBT", "icon.sys", "list.icn", "copy.icn", "del.icn"):
            missing = dict(packaged_members); del missing[asset]
            check(p.make_psu(folder, missing, bytes(8)), True)
            unknown = dict(packaged_members); unknown["unknown"] = unknown.pop(asset)
            check(p.make_psu(folder, unknown, bytes(8)))
            invalid = dict(packaged_members); invalid[asset] = b""
            check(p.make_psu(folder, invalid, bytes(8)))
        for asset, length in (("APPINFO.PBT", 16385), ("icon.sys", 963),
                              ("list.icn", 1024 * 1024 + 1)):
            invalid = dict(packaged_members); invalid[asset] = b"x" * length
            check(p.make_psu(folder, invalid, bytes(8)))
        # Rename one same-length icon record to duplicate another without changing count.
        duplicate = bytearray(archive); pos = 1536
        while pos < len(duplicate):
            entry = p.ENTRY.unpack_from(duplicate, pos)
            if entry[-1].split(b"\0", 1)[0] == b"copy.icn":
                duplicate[pos + 64:pos + 73] = b"list.icn\0"
                break
            pos += 512 + (entry[2] + 1023) // 1024 * 1024
        check(duplicate)
        def check_title(data, leaf, expected):
            path, stage = tmp / "title_candidate.psu", tmp / "title.stage"
            path.write_bytes(data)
            stage.unlink(missing_ok=True)
            got = int(subprocess.check_output([str(binary), str(path), str(stage), leaf, "title"]))
            if isinstance(expected, bytes):
                assert got == len(expected) and stage.read_bytes() == expected
                stage.unlink()
            else:
                assert got == expected and not stage.exists()
        cfg = packaged_members["title.cfg"]
        # A partially written or unfinalized metadata file cannot be published.
        for fault in ("UPDATE_FAIL_WRITE", "UPDATE_FAIL_CLOSE"):
            path, stage = tmp / "title_fault.psu", tmp / "title_fault.stage"
            path.write_bytes(archive)
            got = int(subprocess.check_output([str(binary), str(path), str(stage), name, "title"],
                                             env=dict(os.environ, **{fault: "1"})))
            assert got == -1 and not stage.exists()
        check_title(archive, name, cfg)
        check_title(old_archive, name, cfg)
        check_title(archive, "BOOT.ELF", cfg.replace(("boot=" + name).encode(), b"boot=BOOT.ELF"))
        for invalid in ("", "../BOOT.ELF", "mc0:BOOT.ELF", "bad\\name", "bad\nname", "X" * 256):
            check_title(archive, invalid, -1)
        legacy_cfg = ("Title=New release\r\nboot=" + name + "\r\nVersion=new\r\n").encode()
        legacy_psu = p.make_psu(folder, {name: bytes(elf), "title.cfg": legacy_cfg}, bytes(8))
        check_title(legacy_psu, "custom.elf", legacy_cfg.replace(name.encode(), b"custom.elf"))
        for invalid in (b"Title=missing boot\n", b"boot=wrong.elf\n", cfg + b"boot=x\n",
                        cfg + b"\0", b"x" * 4097):
            check_title(p.make_psu(folder, {name: bytes(elf), "title.cfg": invalid}, bytes(8)), name, -1)
        check_title(p.make_psu(folder, {"title.cfg": cfg, name: bytes(elf)}, bytes(8))[:1536+512+len(cfg)-1], name, -1)
        # The native sidecar helper reads the already-verified PSU without
        # changing existing user files. Both assets stream under short IO.
        def check_sidecar(data, asset, expected):
            path, stage = tmp / "sidecar_candidate.psu", tmp / "sidecar.stage"
            path.write_bytes(data)
            stage.unlink(missing_ok=True)
            got = int(subprocess.check_output([str(binary), str(path), asset, str(stage)]))
            if isinstance(expected, bytes):
                assert got == len(expected) and stage.read_bytes() == expected
                stage.unlink()
            else:
                assert got == expected and not stage.exists()
        check_sidecar(archive, "R3LAUNCHELF-CA.PEM", -1)
        check_sidecar(archive, "BGM.ADP", (root / "res/music.sad").read_bytes())
        check_sidecar(old_archive, "WLE-UPDATE-CA.PEM", -1)
        check_sidecar(previous_archive, "WLE-UPDATE-CA.PEM", -1)
        check_sidecar(old_archive, "BGM.ADP", old_members["BGM.ADP"])
        for asset in ("icon.sys", "list.icn", "copy.icn", "del.icn", "APPINFO.PBT"):
            check_sidecar(archive, asset, packaged_members[asset])
            check_sidecar(old_archive, asset, 0)
        check_sidecar(archive, "R3LAUNCHELF.CNF", -1)
        def check_appinfo(data, boot_leaf, folder_leaf, expected, fault=None):
            path, stage = tmp / "appinfo.psu", tmp / "appinfo.stage"
            path.write_bytes(data); stage.unlink(missing_ok=True)
            env = dict(os.environ, **{fault: "1"}) if fault else None
            got = int(subprocess.check_output([str(binary), str(path), str(stage),
                                              boot_leaf, folder_leaf, "appinfo"], env=env))
            if isinstance(expected, bytes):
                assert got == len(expected) and stage.read_bytes() == expected
                stage.unlink()
            else:
                assert got == expected and not stage.exists()
        appinfo = packaged_members["APPINFO.PBT"]
        check_appinfo(archive, name, folder, appinfo)
        renamed = appinfo.replace(f'SET "ELF" "{name}"'.encode(), b'SET "ELF" "BOOT.ELF"')
        renamed = renamed.replace(f'SET "SAS" "{folder}"'.encode(), b'SET "SAS" "APP_CUSTOM"')
        check_appinfo(archive, "BOOT.ELF", "APP_CUSTOM", renamed)
        check_appinfo(old_archive, name, folder, 0)
        for fault in ("UPDATE_FAIL_WRITE", "UPDATE_FAIL_CLOSE"):
            check_appinfo(archive, name, folder, -1, fault)
        for invalid in ("", "../BOOT.ELF", 'bad"name', "bad\\name", "X" * 256):
            check_appinfo(archive, invalid, folder, -1)
            check_appinfo(archive, name, invalid, -1)
        for invalid in (appinfo + f'SET "ELF" "{name}"\n'.encode(),
                        appinfo.replace(f'SET "ELF" "{name}"'.encode(), b'SET "ELF" "wrong.elf"'),
                        appinfo.replace(b'SET "SAS"', b'# SAS'), appinfo + b"\0"):
            malformed = dict(packaged_members);malformed["APPINFO.PBT"] = invalid
            check_appinfo(p.make_psu(folder, malformed, bytes(8)), name, folder, -1)
        # Every subset, including four-file packages without the legacy CA.
        # Put the required files last so lookup cannot assume any record order.
        options = ["BGM.ADP", "APPINFO.PBT", "icon.sys", "list.icn", "copy.icn", "del.icn"]
        for mask in range(1 << len(options)):
            members = {key: packaged_members[key] for i, key in enumerate(options) if mask & (1 << i)}
            if "BGM.ADP" in members:
                members["BGM.ADP"] = members["BGM.ADP"][:32]
            members["title.cfg"] = cfg
            members[name] = bytes(elf)
            candidate = p.make_psu(folder, members, bytes(8))
            check(candidate, True)
            check_title(candidate, name, cfg)
            check_appinfo(candidate, name, folder, members.get("APPINFO.PBT", 0))
            for key in options:
                check_sidecar(candidate, key, members.get(key, 0))
        # A missing required file, a bad count, or an invalid entry is never
        # treated as a valid package with an omitted optional asset.
        for required in (name, "title.cfg"):
            missing = dict(packaged_members)
            del missing[required]
            candidate = p.make_psu(folder, missing, bytes(8))
            check(candidate)
            check_sidecar(candidate, "BGM.ADP", -1)
        for bad_name in ("../list.icn", "mc0:copy.icn", "icons/list.icn", "icons\\del.icn",
                         "R3LAUNCHELF.CNF", "BGM.adp"):
            # The producer rejects path separators, so alter a valid record directly.
            corrupt = bytearray(p.make_psu(folder, {"list.icn": b"x", name: bytes(elf), "title.cfg": cfg}, bytes(8)))
            corrupt[1600:2048] = bad_name.encode().ljust(448, b"\0")
            check(corrupt)
        for count in (0, 1, 2, 3, 9, 11, 12, 0xffffffff):
            corrupt = bytearray(archive)
            struct.pack_into("<I", corrupt, 4, count)
            check(corrupt)
        check_sidecar(duplicate, "BGM.ADP", -1)
        check_sidecar(archive, "wrong.name", -1)
        check_sidecar(archive, name, -1)
        check_sidecar(archive, "title.cfg", -1)
        check_sidecar(old_archive[:-1], "BGM.ADP", -1)
        # A local CA override must never be an update asset.
        check(p.make_psu(folder, {**packaged_members, "R3LAUNCHELF-CA.PEM": b"x"}, bytes(8)))
        invalid_bgm = dict(packaged_members)
        invalid_bgm["BGM.ADP"] = b"X" * 32
        check_sidecar(p.make_psu(folder, invalid_bgm, bytes(8)), "BGM.ADP", -1)
        check(archive[:-1])
        check(archive + b"trailing")
        bad = bytearray(archive); struct.pack_into("<I", bad, 4, 5); check(bad)
        bad = bytearray(archive); bad[64:64+448] = b"x" * 448; check(bad)
        bad = bytearray(archive); struct.pack_into("<I", bad, 1540, 0xffffffff); check(bad)
        bad = bytearray(archive); bad[1600:1600+448] = b"x" * 448; check(bad)
        check((tmp / "out" / (p.VARIANTS[1-index][0] + ".psu")).read_bytes())
        date = bytes(8)
        # Legacy two-file packages continue to work after the parser upgrade.
        check(p.make_psu(folder, {"title.cfg": b"boot=x\n", name: bytes(elf)}, date), True)
        check_sidecar(p.make_psu(folder, {"title.cfg": b"boot=x\n", name: bytes(elf)}, date),
                      "WLE-UPDATE-CA.PEM", -1)
        check_sidecar(p.make_psu(folder, {"title.cfg": b"boot=x\n", name: bytes(elf)}, date),
                      "BGM.ADP", 0)
        check(p.make_psu(folder, {name: bytes(elf), "wrong.cfg": b"x"}, date))
        # A legacy CA is ignored, but still subject to its archive size limit.
        check(p.make_psu(folder, {name: bytes(elf), "title.cfg": cfg,
                                  "WLE-UPDATE-CA.PEM": b"x" * 32769}, date))
        check(p.make_psu(folder, {name: bytes(elf), "title.cfg": b"x",
                                  "WLE-UPDATE-CA.PEM": b"x", "bogus": b"x"}, date))
        # Duplicate ELF records, which a dictionary-based producer cannot represent.
        two = p.make_psu(folder, {name: bytes(elf), "title.cfg": cfg}, date)
        elf_record = two[1536:1536 + 512 + (len(elf) + 1023) // 1024 * 1024]
        duplicate_elf = bytearray(two[:1536] + elf_record + two[1536:])
        struct.pack_into("<I", duplicate_elf, 4, 5)
        check(duplicate_elf)
print("App package payloads and both native PSU parsers passed")
