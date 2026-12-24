# HDD formatting

On a standard PS2, HDD Manager offers three destructive whole-drive formats. All formats erase
existing partitions and require the existing two confirmations, after the
format and its capacity summary have been selected.

| Format | Layout |
| --- | --- |
| APA | Existing APA formatter and PFS system partitions |
| exFAT | MBR, one partition starting at 1 MiB, label `PS2`, 32 KiB clusters |
| APA-Jail (APA + exFAT) | A2 marker, MBR APA area, 32 MiB ext2 `RECOVERY`, then exFAT `PS2` with 32 KiB clusters |

The APA-Jail size selector reserves **additional** space after the standard
APA system partitions. It uses 128 MiB increments and permits zero additional
space. The maximum keeps the APA area within half of the drive. The system
partition sizes follow the existing driver's capacity-dependent size cap;
on most drives they occupy 2 GiB. Creating APA layouts requires at least
8 GiB, so that the driver's cap does not fall below 128 MiB. Plain exFAT
requires at least a 64 MiB volume plus alignment and metadata space.

The formatter uses the ATA driver's existing 32-bit sector capacity. It rejects
the driver's saturated-capacity sentinel for larger drives; this is not a
formatter for disks beyond the current 2 TiB addressing limit. Disks whose
capacity cannot be distinguished from a driver error are also refused.

## APA system passwords on PS2 and PSX

New APA and APA-Jail formats and PSX full rebuilds set the read and full
access passwords for `__net` and `__system` in their APA headers. These are
the [documented defaults](https://www.psdevwiki.com/ps2/Hard_Drive#Partitions)
used by official software. `__sysconf` and `__common` remain password-free.
Launchstation's own access rules stay the same.

On an existing drive, open **HDD Manager → Options → Repair APA passwords**.
This also works after choosing **Keep default partitions** on PSX. The
check reports whether the expected passwords are already present. Review
the proposed changes and select **Repair** to fill blank password pairs.
Stop FTP and close any VMCs on these partitions first.

Both partitions must be present. If either has a different or partially set
password pair, the repair leaves both alone. Launchstation checks the
headers again before writing, commits the changes together through the APA
journal and reads them back. Repair preserves files and does not format
the drive, change the PSX area size or touch DVR recordings. It does not
install system files or configure a drive's ATA security settings.

## PSX / DESR

On a PSX, **HDD Manager → Options → Format HDD** offers two ways to
prepare the PS2 area. This requires DVR support and IOP resets.

- **Keep default partitions** is selected by default on compatible APA
  drives. It keeps `__mbr`, `__net`, `__system`, `__sysconf` and `__common`
  with their contents intact. It removes user partitions after `__common`.
  The size picker excludes sizes that would cut into retained partitions.
- **Erase entire HDD and create default partitions** rebuilds `__mbr`,
  `__net`, `__system`, `__sysconf` and `__common` from scratch. This
  erases **all HDD data**, including any XMB system files. The new
  filesystems are empty. You may need to reinstall the XMB.

For drives without a recognized APA format or with an incompatible layout,
the menu defaults to **Cancel** and offers the full rebuild. A failed
partition scan stops the operation. Launchstation never switches from
preservation to a full rebuild automatically.

**Back up both areas first.** Both options erase all DVR recordings and
other DVR data. After the size selection, review and final confirmation,
Launchstation changes the PS2/DVR boundary and reloads the storage drivers.
Before creating an APA partition table it checks that the PS2 driver sees
the selected size. It verifies all five new partitions before formatting the
DVR area, including `__xcontents` and `__xdata`. For XMB 2.x, Launchstation
writes `BIEXEC-SYSTEM/bootflag.txt` to internal flash to request restoration
of DVR system files. It then returns to the PSX menu. Interrupting the
operation can leave the disk partially formatted.

The picker starts at 40 GB. Left/right change the selection by 1 GB,
up/down or L1/R1 by 10 GB, and L2/R2 by 100 GB. The review shows the
actual allocation in MiB. As in pcm720's psxrepart, ordinary steps use
decimal GB, the minimum allocates 2 GiB, and the largest choice uses
the entire available sector range after reserving 2 GiB for the DVR.

The DVRP capacity request (`dvr_misc:` command `0x5691`) enables the
LBA48 range when supported. The fallback uses the LBA28 ceiling of
`0x0fffffff` sectors. After the reserve, that gives a maximum choice
of 135 GB. On this screen Launchstation explains the DVR reserve and links
to [DVRPwned by PCM720](https://github.com/pcm720/dvrpwned/releases) for
users who want to go beyond 137 GB or use a non-Sony HDD. The notice follows
the capacity probe, so a smaller drive with LBA48 support does not trigger it.

## Driver lifetime

Formatting preserves the HDD and ATA driver ABIs. The HDD driver also enables
its existing 8 MiB allocation mode while retaining the OSD access policy. The small, separately
loaded `iop/hdd_format` service provides checked raw transfers of up to 64 KiB.
Before writing, Launchstation stops audio, checks VMC/PFS unmount results,
refuses an active FTP server, and detaches the ATA0 BDM root and its mounted
volumes. The normal runtime IOP reset reloads controllers and the storage stack
after the worker finishes, including after a failed format. This drops stale
APA and FAT caches before the drive is accessed again. Builds that disable
IOP reset cannot use this formatter.

The portable writer in `src/hdd_format.c` validates its plan before writing,
builds exFAT allocation metadata and both boot regions, checks the generated
boot regions and final MBR by reading them back, repairs the hybrid APA header
checksum, and flushes writes. Errors are reported as partial-format failures;
they never produce a success notification.

## APA allocation boundary

`src/hdd_apa_boundary.c` reads and validates the root APA header and MBR ranges.
The shared EE HDD library checks each main/subpartition allocation against the
APA boundary before asking the HDD driver to allocate it. It follows
the driver's first eligible free-size slot, then its aligned append policy.
Both build systems use that library. Reported APA free space excludes recovery
and exFAT space. Unknown or damaged hybrid maps disable allocations rather
than treating the rest of the physical disk as available APA space.

This protects allocations made through Launchstation. Other applications and
drivers can still allocate beyond the reserved APA area. The
[PSBBN Definitive Project documentation](https://github.com/CosmicScale/PSBBN-Definitive-Project#apa-jail)
describes the same risk of overwriting exFAT when APA allocations exceed their
reserved space.

New PFS partitions can be as small as **8 MiB**. Each physical APA extent is a
power of two and aligned to its own size; mixed 8/16/32/64/128 MiB extents do
not require groups of sixteen mini partitions. Appending a larger extent
creates appropriately sized free alignment blocks. Allocation first reuses
an eligible free extent, splitting it as necessary. Occupied PFS partitions
are never split based on their filesystem free space. The size picker offers
8 MiB, then 128/256/384 MiB and larger in 128 MiB steps. Its 1/10 GiB jump
buttons use the same choices; a non-aligned free-space limit is rounded down
to a selectable size. Existing volumes retain their original size as the
minimum when expanding them. Internal create/grow requests still support
8 MiB increments so allocation can split/reuse smaller free extents without
exposing those details in the picker. The APA-Jail outer reservation and
system partition layout retain their existing 128 MiB alignment. Other apps
must also support mini APA layouts before managing these disks.

## Install an app PSU

On an APA-Jail HDD with HOSDMenu installed, choose **Install apps from PSU...**
in HDD Manager Options, or **Install app to HDD...** on a PSU in File Browser.
HDD Manager's **Install apps from PSU...** picker accepts several PSUs: Square
or Confirm toggles a file, and Start begins the selected queue (or the focused
file if none are selected). Selections survive folder/device navigation.
Apps are read and installed one at a time, with their own boot choice and
review table. An error or cancellation stops the queue and reports how many
apps completed; completed installs remain in place. Progress opens before
starting the source device and shows the app number, current task and transfer
progress throughout preparation, downloads and installation.
The HDD Manager entry is shown only when PSBBN DP's
`hdd0:__system:pfs:/p2lboot/osdboot.elf` exists.
The installer announces the required Internet connection before reading the
package. It snapshots the PSU and CA bundle before network preparation can
reset the launch device (including UDPFS).

The PSU must contain a little-endian PS2 MIPS executable. `title.cfg` can
provide its title and boot filename; multiple candidate ELFs require a choice.
`APPINFO.PBT` is not interpreted and is copied as an ordinary package file.
Dot-prefixed configuration files such as POPSLOADER's `.pldrs` are preserved.
Memory-card `icon.sys`, `list.icn` and `del.icn` are not used as HDD header
metadata/models. Matching HDD models come from DP's `icons/ico` directory or
its HDD-OSD Icon Database source, falling back to DP's generic app models.
Artwork is checked in DP's `icons/art` directory, then in
`CosmicScale/psbbn-art-database/apps`, before using DP's generic `APP.png`.
Each repository is pinned to a commit for that app's asset downloads.
The PS2X header settings are extracted from DP's pinned `Game-Installer.sh`
template as text. Downloaded scripts are never executed. Only HTTP 404 permits
an asset fallback; network/TLS errors stop the operation.

All assets are downloaded to `ata0:/LAUNCHSTATION_APP_TEMP/<identity>-<PSU-CRC>`
before the review table and installation confirmation. New app files are
staged privately and then published under `ata0:/APPS/<PSU-folder>`; a hidden
8 MiB PFS launcher partition is published as `PP.<folder>` after installing
its PATINFO `SYSTEM.CNF`, separate list/delete HDD models, `/res/info.sys`
and `/res/jkt_001.png`. The header points directly to the ATA ELF, following
HOSDMenu's PATINFO path handling. No per-app OSDMenu ELF is necessary.

Managed updates require ownership markers in both the ATA folder and PFS
partition. They retain the partition size and preserve user files absent
from the replacement PSU. The previous app folder remains in the private
staging area until the new folder and launcher are committed. Unrelated
folders/partitions with matching names are refused. Active VMCs or FTP also
prevent installation.

Two alternating CRC-protected journals record publication intents and completed
steps. If interrupted, select the same original PSU, or navigate to its staged
`PACKAGE.PSU`, to resume. A failed download is downloaded again; an unpublished
owned partition can be reformatted after an interrupted create, but a published
partition is never reformatted. The existing ATA timeout watchdog resets a
stalled IOP and retains staging for an explicit resume. A power loss before the
PSU cache finishes requires the original PSU. Successful installation removes
its private cache and old app backup. These journals do not replace a disk
backup, and hardware testing of mixed mini layouts remains necessary.

APA metadata writes now propagate failures, retain failed dirty cache entries
and preserve the on-disk journal until all headers have been written. Failed
journal replay also preserves the recovery record. The app installer reloads
the IOP and storage drivers after a create/format I/O error so the HDD driver
can replay that record before an explicit retry. If an older false-success
checkpoint outlived its missing launcher, resume validates the complete APA
chain and the package ownership of staged or published app files before
recreating only that new install's 8 MiB launcher. Existing managed updates
never recreate or reformat their published partition. Temporary `+LSAPP.*`
names still keep incomplete launchers hidden until their headers are ready.
`tests/test_hdd_metadata.py` exercises the production cache, journal and
allocator with 223 partitions and injected link/journal I/O failures;
`tests/test_hdd_app_install.py` covers interrupted missing-launcher recovery
and refusal of foreign app files or an invalid chain.

Fresh installs create their own app folder, launcher partition and ownership
markers. If the initial journal was interrupted, staging containing only
installer downloads/journals can be reused automatically. Unknown files or
staged app/backup directories are retained when no valid journal survives.
Failures identify the operation, error code and affected device/path instead
of combining PSU validation, HDD detection and ownership into one message.

## Update PSBBN DP

On an APA-Jail A2 drive with PSBBN installed, open **HDD Manager → Options →
Update PSBBN DP...** below **Partition dates...**. Internet access is required
for version checks and downloads. Launchstation checks PSBBN system software,
its installed language and Japanese channels when applicable, HOSDMenu, and
OSDMenu MBR. It applies available updates and can restore missing boot binaries.
Installations without a saved language prompt for the existing language.
The updater uses the same scrolling log and final review as the APA-Jail
installer. When update staging is available, the log is also saved to
`ata0:/PSBBN_DP_UPDATE/INSTALLER.LOG`.

For a system update, Launchstation validates the archives and recreates ext2
inside the existing `__linux.1`, `__linux.4`, and `__linux.5` partitions before
extracting the system and its language pack. A full Japanese channel update
rebuilds `__linux.9`. Rebuilt volumes lose their previous files and keep their
APA partition locations. A language-only update replaces the affected files
through exFAT staging. PFS updates replace individual files and preserve
local OSDMenu and network configuration. Games, saves, music, and optional
PS2 Linux keep their existing volumes.

If a rebuild is interrupted, select **Update PSBBN DP...** again to retry
from the cached downloads. PSBBN may be unable to boot until the rebuild
finishes. Older layouts that require partition migrations use the upstream
updater.

## Create game mini partitions

Open **HDD Manager → Options → Create game mini partitions...** just below
**Install apps from PSU...** when that entry is available. The game option
appears when either executable is present.

- **HOSDMenu** uses `hdd0:__system:pfs:/osdmenu/hosdmenu.elf`.
- **PSBBN DP** uses `hdd0:__system:pfs:/p2lboot/osdboot.elf`.

Select PS2 ISOs, POPStarter VCDs, or Ember BIN/CUE images to create an 8 MiB
APA launcher for each game.

With Internet access, Launchstation uses the game ID read from the disc image
to look up the display title, HDD Browser icon, and PSBBN cover. The title
comes from the PSBBN Definitive Project, with icons and covers from its
[HDD-OSD Icon Database](https://github.com/CosmicScale/HDD-OSD-Icon-Database)
and [PSBBN Art Database](https://github.com/CosmicScale/psbbn-art-database).
A missing title uses the local filename or Ember folder name. Missing assets
and offline installs use the built-in icon and platform cover.

## Recovery volume

The A2 recovery partition contains a creation-time snapshot of the first
128 MiB (`apa_index.gz`), the cleared final 33 sectors (`gpt_2nd.bin`), and a
`README.txt`. These files do not track later APA changes or back up user files.
The snapshot uses the existing zlib dependency and gzip instead of PSBBN DP's
xz. Decompress it before using raw recovery tools; do not pass it to a tool
that specifically expects `apa_index.xz`.

The layout is based on the
[PSBBN DP installer](https://github.com/CosmicScale/PSBBN-Definitive-Project/blob/main/scripts/PSBBN-Installer.sh).
The filesystem writer follows the
[Microsoft exFAT specification](https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification).
Unicode upper-case mappings are the standalone `ff_wtoupper` function and its
tables from ChaN's FatFs, under its permissive notice retained in
`src/hdd_format_upcase.c`; no code-page conversion tables are included.

## Verification

`tests/test_hdd_format.py` formats sparse host disk images and checks partition
bounds, exFAT boot/upcase checksums, metadata allocation, decompressed recovery
data, capacity limits and injected I/O failures. It runs `fsck.exfat` and
`e2fsck` when installed. `tests/test_hdd_format_ui.py` exercises the actual
format action, cancellation at both confirmations, failure handling and cache
reload. No test opens a physical disk. PS2 hardware validation is still needed.


## Online software installer

Native HTTPS builds offer software installation as part of formatting. All
application binaries, icons and system resources are downloaded; none are
bundled in Launchstation. A working network connection is required. Launchstation
uses its embedded HTTPS CA bundle unless `LAUNCHSTATION-CA.PEM` is beside the ELF.
After the two erase confirmations, the installer formats the HDD. APA-Jail
downloads installer files to `ata0:/tmp` automatically.
Pure APA downloads to `hdd0:__common:pfs:/PSBBN_DP_TEMP`, mounted on `pfs2:`.
The installer streams archives directly from the cache into their final
filesystems. For PFS staging, it fetches metadata first and checks available
space against the remaining downloads plus 4 MiB for metadata, logs and
journals. Completed cached downloads are excluded from this check. If the
downloads exceed the available space, the installer reports the required and
available space. The `__contents` extraction target uses `pfs3:`, which keeps
the cache mounted on `pfs2:` when resuming an older APA-Jail install staged in
`__common`. Installed APA-Jail apps and launcher runtimes go to their configured
`ata0:` destinations.
No USB or MMCE download folder is needed. The installer saves the active CA
bundle in EE memory before erasing the drive, then writes `INSTALL_CA.PEM`
in the temporary folder so an interrupted install can resume. The embedded
bundle includes the Go Daddy G2 root for Archive.org.

Installer file downloads make up to three attempts for transient TCP/TLS
transport failures, interrupted responses, and HTTP 408/502/503/504. Delays are
2 seconds before attempt 2 and another 2 seconds before attempt 3, shown as a GUI
countdown and logged with the file and error. Each attempt reconnects and
reopens only that file with truncation; completed downloads remain cached.
Certificate, malformed-response, size-limit and storage errors stop immediately.
These network retries do not reset the IOP. Metadata requests retain their
existing behavior.

The HTTPS downloader combines arbitrary TLS/HTTP fragments into 16 KiB file
writes from a 64-byte-aligned buffer. Writes start at sector boundaries and use
DMA-aligned source buffers for direct FatFs/ATA transfers; the filesystem handles
the final partial sector. Short writes finish the current sector before continuing.
This avoids the one-to-three-byte shifts caused by unaligned ATA DMA pointers.
Progress counts bytes accepted by storage, including the final buffered flush.

- **Pure APA:** **No software, format only** or **Install HOSDMenu and supporting
  apps**. The software option installs OSDMenu MBR, HOSDMenu, WLE-R3Z and
  R3CONFIGURATOR. App files share `__common/APPS`, with the HDD-OSD
  visibility attribute `0xc4a7` on APPS and each application folder. Each app
  also gets an **8 MiB PFS launcher partition** with PATINFO and its HDD icon,
  using persistent `hdd0:__common:pfs:/APPS/...` paths. The two launchers add
  16 MiB of APA allocation. No PSBBN/Linux partitions are created.
- **APA-Jail:** choose **No software, format only**, **PSBBN DP, HOSDMenu**,
  or **HOSDMenu**. Both software choices install OSDMenu MBR, HOSDMenu, WLE-R3Z,
  R3CONFIGURATOR, RiptOPL, Neutrino and Ember with their settings. Apps live on
  exFAT under `ata0:/APPS`.
  WLE-R3Z, R3CONFIGURATOR and the game frontend each get an **8 MiB PFS
  launcher partition** with PATINFO, HDD icons and PSBBN browser metadata.
  Current installs add a hidden 8 MiB launcher for the Navigator's HOSDMenu
  shortcut. The executables live on exFAT or `__system`.

Both APA-Jail software choices create the same APA layout. **HOSDMenu**
boots directly into HOSDMenu and leaves the Navigator's Linux volumes
unpopulated at the selected sizes so they are available for a future PSBBN DP
installation. With standalone PS2 Linux selected, this profile extracts just
the patched Linux bootloader from the system archive and installs the separate
Linux root and home. Hold Circle at power-on to boot PS2 Linux.

The user chooses Music and Contents sizes (both default to 1 GiB), whether to
install standalone PS2 Linux (default Off), and additional APA space to leave
free for future use (default zero). The required allocation is calculated from
the selected volumes, app launchers and standard APA allocator alignment, then
the future reserve is added. The default PSBBN/media/apps layout requires
**6272 MiB beyond the standard APA system partitions**, before any future reserve.
The APA region is capped at 128 GiB for PSBBN. The existing driver must support a
single 2 GiB APA extent (checked before download/format); smaller-capacity
configurations are refused rather than inventing a subpartition mapping.
PSBBN needs a compatible Sony Network Adapter. Before the erase confirmations,
the installer resolves the DP Git revision and reads its language choices and
English display names from the upstream installer and UI data. It offers only
languages with a published pack in the Archive.org item referenced by that
installer. English is selected initially when available. New language entries
in the same upstream format appear without rebuilding Launchstation; unavailable
packs are omitted. A network or metadata failure stops before formatting.
Downloaded scripts are parsed as data and are never executed.

Music and Contents offer power-of-two sizes from 1 GiB up to the driver's
single-extent limit (at most 32 GiB). Optional PS2 Linux adds a fixed 2 GiB
`__linux.3` root and a user-selected `__linux.10` home partition from 1 GiB up
to the lesser of 16 GiB and the driver's single-extent limit. The limits keep
the PS2 Linux mapping to one validated APA extent per filesystem. Oversized
combinations return to the size choices before any erase confirmation.
The review is a borderless two-column table containing the format, capacity,
software, language, download location, default launcher, media/Linux sizes
and future reserve.
It uses 24-pixel rows and scrolls with Up/Down or Left/Right for a visible page
when the current video mode cannot fit every row. The separate final erase
confirmation remains.

**Tools → HDD exploit installer** appears on boot ROMs below 2.00, excluding
1.80J and PSX/DESR. It requires Internet access. A connected unformatted or
exFAT-only drive opens **Format HDD**. On an existing pure APA or APA-Jail A2
drive, the installer checks the layout and asks before replacing the HDD
system update with OSDMenu MBR and HOSDMenu. It reuses compatible launcher
partitions and creates missing ones from available APA space. An installed
PSBBN DP can use the existing update flow. A new PSBBN DP installation on an
APA-Jail drive requires compatible Navigator and Contents partitions and
keeps the Contents files and an existing FAT32 Music filesystem.

Standalone PS2 Linux uses `__linux.3` for root, `__linux.10` for home, and
`__linux.2` for swap. The in-place installer offers Linux when all three
extents are compatible. It reinitializes root and swap and preserves an
existing ext2 home. A fresh HOSDMenu install initializes swap when standalone
Linux is selected.

Japanese also installs DP's Japanese PSBBN kernel and latest Japanese channel
archive into `__linux.9`. Its download can approach 1 GiB and is included in
overall/file progress and streaming archive validation. The metadata and tar
reader share a 1 GiB compressed-archive limit for the Japanese channels.
`OSDMBR.CNF` uses DP's language mapping. Japanese maps to `jap`, and
unsupported OSD languages use English.

Enabling PS2 Linux downloads `PS2Linux.tar.gz` from the same Archive.org item,
checks its metadata size and validates it during extraction along with
the PSBBN and language archives. Both Linux kernels come from the pinned DP
Git revision. Permissions, links and device nodes are preserved; the home
filesystem is prepared for first boot. Holding Circle boots the installed NTSC
Linux kernel, matching DP's default configuration. Linux requires a USB keyboard.
With Linux Off, its archive/kernels and both extra partitions are omitted.

The system archive's Unix permissions, owners, hard links, symlinks and device
nodes are preserved in ext2. The music volume is FAT32, matching DP's Linux
layout; the external-facing APA-Jail partition remains exFAT with label `PS2`.
The installer follows the PSBBN DP [system installer](https://github.com/CosmicScale/PSBBN-Definitive-Project/blob/main/scripts/PSBBN-Installer.sh)
and [game installer](https://github.com/CosmicScale/PSBBN-Definitive-Project/blob/main/scripts/Game-Installer.sh)
defaults using the installed components and paths. Pure APA boots HOSDMenu.
PSBBN installs boot PSBBN with `-dev9=NICHDD`, with Cross for HOSDMenu,
Square for RiptOPL, Start for wLaunchELF-R3Z, and Select for R3CONFIGURATOR.
Circle at boot launches PS2 Linux when installed. HOSDMenu lists RiptOPL,
BB Navigator, and the supporting apps with upstream title IDs.

Fresh PSBBN installs generate `LAUNCHELF.CNF`, `r3configurator.cnf`, and
`settings_riptopl.cfg` using the upstream language and button mappings. Circle
confirms for Japanese installs and Cross confirms for the other languages. The
R3CONFIGURATOR preset shows OSDMenu MBR and HOSDMenu. An app's supplied
configuration takes precedence over the generated defaults.

New PSBBN installations follow DP's November 2026 runtime layout. RiptOPL
is the game frontend, with **Neutrino (RiptOPL)** listed first/default and
**OPL (RiptOPL)** as the alternative PS2 core. Both selections install the same
commit-pinned RiptOPL, Neutrino and Ember packages. RiptOPL's ELF goes to
`__system/launcher/RIPTOPL-RA-UNPAKT.ELF`; Neutrino's complete runtime goes to
`ata0:/neutrino`, language assets to `ata0:/LNG`, and Ember to `ata0:/Ember`,
with `ata0:/Ember/games` created for PS1 titles. `settings_riptopl.cfg` enables
BDM HDD, apps and cover art, selects the installed language, and sets
`default_core=1` for Neutrino or `0` for OPL.

Ember's unmodified ELF and version come from DP's pinned commit, with a README crediting
[Gageformer and linking the official releases](https://github.com/Gageformer/Ember/releases).
Like DP, the installer downloads `dep.zip` from the
`psbbn-definitive-project-dependencies` Archive.org item and extracts only
`dep/bios.bin` to `ata0:/Ember/bios.bin`. Metadata supplies the bounded archive
size; extraction checks ZIP CRC and requires a 512 KiB BIOS. The shared dependency
asset retains its legacy `extras.zip` cache filename, but contains `dep.zip`
for this profile. Pure APA profiles retain their HDD-OSD resources and do not
install these game runtimes. No game images or PS1 save conversions are installed.

Launcher downloads retain their original names and subfolders under
`__common:/tmp/OPL`, `Ember` and `Neutrino`. Shared artwork/icons use
`tmp/Icons/art` and `tmp/Icons/ico`. License files are not downloaded or installed.
Old checkpoints may still list them; those entries are skipped without changing
runtime indices or requiring the cached license files to exist. Retries adopt
completed numbered files from older caches by renaming them into the app folders.
Cleanup removes manifest files and their empty parents, leaving unrelated files
and retained diagnostics alone.

Square boot, the first HOSDMenu launcher entry, and DP's `PP.LAUNCHER` partition
all launch RiptOPL with matching DP artwork, icon, title ID and Navigator shortcut.
The launcher uses an 8 MiB APA partition included in allocation calculations.
The installer reuses/splits free APA extents through the existing mini-partition
allocator, and rounds the outer APA reservation to 128 MiB. Recovery accepts
existing installer-owned 8 MiB launchers and preserves older 128 MiB launchers
without resizing their extents; other unexpected sizes are rejected. Existing journals preserve their older OPL/NHDDL enum values,
runtime paths and configuration generation; newly prepared installations no
longer request those removed upstream assets.

### Download and failure behavior

Repository assets come from
[PSBBN DP](https://github.com/CosmicScale/PSBBN-Definitive-Project) at one
resolved Git commit. HDD-OSD-only installs fetch DP's referenced `extras.zip`.
PSBBN installations fetch the newest complete system and selected language
versions from DP's
[Archive.org collection](https://archive.org/details/psbbn-definitive-patch-v4.1).
The installer checks downloaded byte counts against the published sizes.
The installer decompresses each archive once and checks CRCs, paths, required
boot files and capacity during installation. Invalid archives can leave a
partial installation. Boot activation requires a complete install. The installer
checks the size of staged files before copying them and displays download
progress and DNS, connection, TLS and response-header stages. The HTTPS idle
budget also bounds repeated ready-but-no-progress socket retries; actual
transferred bytes reset that budget.

Installer file downloads reuse one TLS connection for consecutive requests to
the same host and CA context. The batch is closed before the worker returns or
the IOP is reset. Redirects, explicit server closes and host/CA changes discard
the connection; responses must have a complete Content-Length body or complete
chunk framing including trailers before reuse. A stale reused connection gets
one fresh attempt if it fails before the file payload. Partial-body failures
stop the operation, preserving the existing staging/error behavior. Metadata
requests and updater downloads outside this scope retain their close behavior.

The ext2 writer supplies complete, zero-padded data blocks and initializes
pointer blocks separately. Each raw RPC can write up to sixteen adjacent
4 KiB file-data blocks (64 KiB). Pending data must be
written successfully before publishing the completed inode or marking the
filesystem clean. Raw I/O errors propagate through the installation failure path.

An ownership marker protects cleanup. Successful installation removes the
temporary files; a failed download or install leaves the folder for inspection.
Because formatting now happens first, download/verification failure leaves a
formatted HDD with an incomplete software installation. The UI reports this
explicitly. Network setup and CA readability are checked before the erase prompts.

The installer activates the downloaded MBR only after files/configuration
succeed, after flushing the payload and verifying its readback. APA-Jail
recovery metadata is refreshed after creating the software's partitions.
After that commit succeeds, MBR/HOSDMenu installs also enable the console's
persistent HDD boot setting through the MECHACON configuration service, using
the same set-0 boot flags as FreeMcBoot. All unrelated configuration bits are
preserved and the entire 15-byte block is read back for verification. An already
enabled console needs no write. Format-only and apps-only installs leave the
console setting alone. A configuration read/write/verification failure is
reported explicitly and retains the staged files and diagnostic log; the
installed software and MBR remain on disk.
Installation keeps the ATA filesystem mounted so archives can be read from
the same drive. The private raw service validates the on-disk APA-Jail boundary
and refuses writes into exFAT. Installation transfers use the existing HDD
driver's devctl semaphore; reads/copies/raw writes run sequentially on the EE
worker. The destructive formatter still detaches ATA before formatting. The
HDD and ATA driver sources/ABIs are unchanged. Storage is reset/reloaded after
raw writes, including errors. A failed software install reports the incomplete
installation and retains the download folder; it does not silently reformat or
report success. Cancellation or preparation failure before formatting leaves
the HDD untouched.

### Installer verification

`tests/test_hdd_installer.py` checks bounded metadata/archive parsing, layout
settings, Unix metadata, language overlays, allocation cleanup, music/swap
filesystems, and injected errors. `e2fsck`, `debugfs` and `fsck.fat` validate the
output independently. `tests/test_hdd_installer_apply.py` exercises the production
app/HOSD copy path against a host storage facade, including visibility flags
and PSBBN browser resources. `tests/test_hdd_installer_partitions.py` runs all
default and optional Linux partition requests against the actual HDD driver's
size parser, including its required `1G`/`2G` syntax, custom media/home sizes,
extent validation and injected errors. `tests/test_hdd_installer_choices.py`
checks choice defaults/cancellation, allocation and reserve bounds, optional
asset metadata and the Linux boot hotkey.
`tests/test_hdd_installer_launchers.py` runs production package discovery and
downloads against a local HTTPS facade, checking pinned URLs, recursive runtime
trees, quick size/ELF-header checks without full-file reads, short I/O, missing files, duplicate/traversal/symlink
metadata, and network/storage failures. Apply tests cover both defaults, archive
replacement, runtime modules/configuration, both RiptOPL core settings, Ember
ELF/BIOS installation and launcher resources. Legacy OPL/NHDDL packages
and installation journals remain covered.
The stage test checks internal folder creation,
CA preservation and ownership-checked cleanup. `tests/test_hdd_installer_finish.py` verifies software
and flush/readback checks precede MBR activation, with failure cleanup.
`tests/test_hdd_installer_boot.py` checks console configuration preservation,
already-enabled behavior, bounded service failures and readback verification,
and exercises the installation job's ordering and component/failure guards.
The format UI test also exercises format-before-download and failed-install
cache retention. Raw-session tests verify the ATA source remains available,
HDD/PFS serialization and exFAT write bounds; transport tests verify status
callbacks and cleanup. `tests/test_https_io_timeout.py` exercises the no-progress
socket retry deadline. Host tests never open a physical disk. PS2 hardware boot
and network/storage validation are still required.

`tests/test_https_download_alignment.py` reproduces the fileXio prefix split,
FatFs partial-sector handling and ATA DMA address rounding. It checks raw and
chunked bodies, arbitrary fragment lengths/source alignments, buffer tails,
short writes and write failures against the production download writer.


### Temporary verbose PSBBN diagnostics

APA-Jail PSBBN installs show a scrolling installation log throughout
preparation, formatting, downloading, checks and installation. It includes
elapsed time, time since the last activity, progress counts, the last raw-disk
command (including its LBA, sector count and result), and a timestamped log.
An outstanding raw command shows how long it has been waiting.
Up/Down scroll by line, Left/Right by a visible page, and Square returns
to the latest messages. The shared scrollbar tracks the visible position within
the retained log history, including during installation. A review screen stays
open at completion or failure.

Two progress bars stay visible from preparation through completion. The upper
bar is a monotonic, weighted estimate across preparation, formatting, downloading,
checks, installation and final boot/storage setup. Download progress adds bytes
across all selected files; archive extraction adds compressed bytes across
the selected system, language and optional Linux archives. Starting a new file
does not reset overall progress. Only a successful final result reaches 100%;
failures retain the last overall value, and IOP resets preserve it in EE memory.

The lower bar tracks the current file or operation independently. Extracted
files show their names and uncompressed write progress. Operations whose size
is unknown show an animated segment rather than a misleading percentage.

The log records the Launchstation build, disk layout and LBAs, Git revision,
downloaded files, partition creation, filesystem setup, archive completion,
MBR activation, recovery and errors. Byte counters and transient DNS/TLS/header
status update the live display without adding history entries or disk checkpoints.
During extraction, the installer saves diagnostics when opening or completing
an archive or switching destinations. Current file and raw I/O progress appear
in the live view. Certificate contents, credentials, request headers and response
bodies are excluded from the log.

For new APA-Jail installs, checkpoints append diagnostics to
`ata0:/tmp/INSTALLER.LOG` after the temporary folder is created. Successful
installs remove downloaded payloads and keep the log and its ownership marker. Failed installs retain
the entire temporary folder. If the drive cannot write the log, the GUI reports
the write error and keeps the latest 256 display lines in RAM. Before a log
file can be created, diagnostics are available in the GUI only.

Installer downloads use TLS validation and transfer/file-size bounds.
Archive CRC and format checks run during extraction. The final MBR and NVRAM
checks read back the results.

`tests/test_hdd_installer_log.py` checks the bounded history, timestamps,
progress/idle snapshots, raw command snapshots, file checkpoints, short writes
and error handling. `tests/test_hdd_installer_log_view.py` checks log navigation
and that the diagnostic layout stays within its panel across display heights.
`tests/test_hdd_installer_progress.py` checks cumulative archive progress with
and without Linux, individual file-write progress, and I/O errors. Log/view tests
check both bars, large byte counters, phase transitions, file resets and the
success-only completion rule.

### IOP preparation before PSBBN extraction

After successful downloads/cache checks, the worker saves its checkpoint
and log, unmounts staging if it uses `__common`, and flushes the HDD. Before queueing the local
PSBBN installation job, the UI performs one normal IOP reboot and reloads the
core/controller, HDD/PFS/ATA and raw-install services. It does not reload the
download network stack; optional UDP debug networking is suppressed during
this reset too. Both fresh and resumed installs use this path when filesystem
population is still pending. Already populated or committed checkpoints skip
the planned reboot. Preparation failures leave cached downloads intact and
stop before the installation worker runs. This is a diagnostic mitigation,
not evidence that IOP memory pressure causes the observed extraction failures.

Extraction streams each archive in one pass after the pre-install IOP reboot.
The ext2 volumes remain unclean until every archive passes validation.
ATA and RPC timeouts during software installation open the failure log in place.

`tests/test_hdd_installer_retry.py` covers preparation ordering/failures,
completed-stage skips, durable download handoff and storage-only recovery.
`tests/test_hdd_installer_streaming.py` covers destination changes and revisits.

### ATA and RPC timeouts

An ATA timeout (`-502`) or a 60-second RPC watchdog timeout stops further
installer storage calls. During PSBBN software installation, the dashboard
opens the newest in-memory log entries in place and keeps the last file and
raw disk operation visible. Outstanding DMA buffers stay alive until the
console is restarted. The D-pad and Square scroll through existing wired pad
data when it is still updating. Restart the console to resume from the saved
installation checkpoint.

The download, resume-probe and other HDD installer paths still use the
emergency IOP reset. The worker keeps outstanding buffers until reset is
acknowledged. Drivers and clients are reloaded once the worker unwinds.
Downloads also restore networking and can retry up to two times. Completed,
closed downloads are retained after checking their sizes; a partial download is
truncated and downloaded again. The pinned manifest and staging ownership marker
remain in use. The drive is never formatted again by recovery. A partially
completed partition/app setup reuses only the expected installer-owned partition
names with matching types, sizes and APA bounds. Its new PFS volumes are
reinitialized before copying their files again, including when their first PFS
format was interrupted. The staging volume is preserved.

An interrupted PSBBN filesystem population rebuilds its ext2 filesystems from
the cached archives and reapplies PFS overlays and generated settings.
Resume checkpoints cover completed installation stages. Completed
population is retained if the later MBR/boot stage needs retrying, and completed
boot setup is not repeated for a cleanup retry. RAM diagnostics survive resets
and disk logging resumes once storage is available again.

If timeouts persist, a final reset restores the controller and reports the
incomplete installation, preserving cached downloads. If the IOP cannot
queue the reset request within 15 seconds, acknowledge its boot within a further
15 seconds, or complete core/controller initialization, the GUI displays a
restart-console message naming the failed stage. RAM diagnostics include SIF
status flags and the command-buffer address before reset, after queuing, and
on boot acknowledgment or timeout. The fault path stops EE RPC reception before
queuing reset, matching the SDK's full reboot preparation, while retaining old
client/DMA storage until boot is acknowledged. It does not release buffers
that the old IOP might still reference or enter an unlimited reset loop.
IOP retries keep their checkpoints in EE memory. Starting with this version,
durable checkpoints also permit resuming after restarting Launchstation or the
console, as described below.

`tests/test_hdd_installer_recovery.py` exercises returned faults, stalled calls
and bindings, the UI/reset handshake, client reconstruction order and failed
reset handling. `tests/test_hdd_installer_retry.py` checks the retry limit and
download/app/population/boot checkpoints. The staging, launcher, app and
partition tests also cover partial-file replacement, completed-download reuse,
ownership mismatches and invalid partition geometry. Real timeout recovery and
controller reconnection still require PS2 hardware testing.

### Resuming after restarting the console

HDD Manager's Options menu shows **Resume installation...** only when the
installation log exists and the newest valid checkpoint is unfinished and
belongs to the staging owner. A completed log (including older successful
session markers), a committed checkpoint, or missing/invalid checkpoints hides
the action. Successful logs end with `Installation finished successfully.`;
failed and cancelled sessions have explicit final status lines too. It reads
the cache before showing a confirmation table with the saved layout, language,
launcher and space choices. This action cannot format the drive. Cancellation
and failed validation preserve the cache.

Two alternating `RESUME0.BIN` / `RESUME1.BIN` files live in the owned
staging folder. New APA-Jail installs use `ata0:/tmp` and pure APA installs use
`hdd0:__common:pfs:/PSBBN_DP_TEMP`. Older APA-Jail installs staged in
`hdd0:__common:pfs:/tmp` can resume there. Resume detection, saved certificates
and timeout retries use the staging folder associated with the checkpoint.
The journal files contain a versioned little-endian record of the layout, owner, pinned
repository revision, selected software, metadata and completed operations.
Records are bounded to 64 KiB and checked with CRC32. If a checkpoint write is
interrupted, the previous valid record remains available. Completed payloads
are flushed before publishing their checkpoint, and the checkpoint itself is
closed and flushed before advancing its sequence number. PFS metadata is
synced before the HDD cache flush; log appends also sync PFS before reporting
that diagnostics have been saved. Journals are removed
after successful cleanup. The journal CRC covers the checkpoint itself.

Resume verifies the staging owner, actual drive capacity and APA boundary.
APA-Jail also verifies the exFAT offset, size and volume serial. If software
setup completed, PSBBN partition types, extents and sizes must still match.
Paths in saved launcher metadata must remain inside the permitted repository
trees. Resume reuses completed downloads that match the expected file size
and fetches a fresh copy if a file is missing or has a different size.
Interrupted filesystem population starts from the beginning. Completed population and boot stages can be skipped. Normal HTTPS trust,
archive CRC/bounds and final MBR/NVRAM checks remain enabled.

The saved certificate is read before changing network stacks. Fresh installer
preparation also starts the ELF's source device before looking for its CA,
then tries the settings device as a fallback. This lets UDPFS-launched installs
read their certificate after an IOP reset, snapshot it in EE memory, and switch
to Internet networking without needing UDPFS to remain loaded.

Older installations without journal files cannot be resumed by this action.
The cache alone does not reliably describe their original choices and layout.
`tests/test_hdd_installer_resume.py` covers journal serialization, interrupted
writes, corrupted/truncated records, ownership/capacity/serial mismatches and
the actual UI's read-before-confirmation and no-format behavior. The language
and boot-path tests exercise device startup and CA snapshot ordering.


## Partition rename and HOSDMenu visibility

HDD Manager renames use the complete 32-byte APA identifier, padding shorter
names before driver lookup. A successful rename preserves the partition's
location, size, subpartitions and contents. The target's PFS mount is released;
other retained mounts stay open. A VMC pin or another active handle blocks the
rename, and the error is reported. System partitions with the `__` prefix are
protected. Existing destination names are refused rather than numbered or
truncated automatically.

When `hdd0:__system:pfs:/osdmenu/hosdmenu.elf` exists, a non-system PFS
partition's Options menu offers **Hide in HOSDMenu HDD Browser**
or **Show in HOSDMenu HDD Browser**. These append or remove the exact uppercase
`.HIDDEN` suffix documented by [HOSDMenu](https://github.com/pcm720/OSDMenu/blob/main/patcher/README.md).
Appending it requires an existing name of at most 25 characters; a longer name
must be shortened explicitly first. Hidden partitions remain visible and
manageable in Launchstation. Managed app updates recognize their hidden
launcher partition and preserve its visibility and ownership markers.

Visibility here controls HOSDMenu's HDD Browser. PSBBN DP uses separate app and
shortcut entries: its [Game Installer](https://github.com/CosmicScale/PSBBN-Definitive-Project/blob/main/scripts/Game-Installer.sh)
even creates a shortcut referring to `PP.HOSDMENU.HIDDEN`. This toggle does not
rewrite PSBBN entries or other saved paths referring to the old partition ID.


### PSBBN DP selections

The PSBBN DP installer is labeled **Experimental** in its software choice,
review and installer-log popups. Format/install choice lists use
only the cursor to indicate focus; initial defaults do not receive check marks.
The APA-Jail software menu offers **No software, format only**,
**PSBBN DP, HOSDMenu** with **EXPERIMENTAL** in its detail column, and
**HOSDMenu**.
Selecting PSBBN immediately shows the Sony Network Adapter / GameStar warning,
then asks for the default PS2 game core: **Neutrino (RiptOPL)**, listed before
**OPL (RiptOPL)**.
After the unnumbered compatibility notice, its six numbered dialogs cover
the PS2 game core, Music size, Contents size, standalone PS2 Linux, future APA
reserve and language. **HOSDMenu** offers the same first five choices and
uses the English app defaults. The format review and final erase confirmation are
unnumbered. The Linux dialog
lists **Do not install PS2 Linux**, then **1 GiB**, **2 GiB**, **4 GiB** and
**8 GiB** home sizes, subject to the driver's extent limit. These share one
dialog, so the total stays accurate with either choice.
The allocation-information popup is omitted; the final table starts with
Format, Drive Capacity and APA total space. HDD Manager maintains audio in its
own navigation loop, and language preparation queues audio recovery after an
IOP/network reset so cancelling the installer does not require leaving the
manager to restore navigation sounds.

Upstream DP's [Game Selector](https://github.com/CosmicScale/PSBBN-Definitive-Project/blob/main/scripts/helper/game-selector.py)
writes `selected.list` and remembers deselected titles in the exFAT root's
`exclude.list`. Its Game Installer removes the old `PP.*` launcher partitions,
then creates 8 MiB launcher partitions only for selected titles. The original
game/application payloads on exFAT remain available in the other launchers.
This collection-selection mechanism is different from HOSDMenu's `.HIDDEN`
suffix and is not implemented by Launchstation's Hide/Show partition action.

The File Browser header displays HDD partition paths in launcher syntax, for
example `hdd0:__common:pfs:/APPS/` or `hdd1:+APPS:pfs:/`. Device roots remain
`hdd0:/` and `hdd1:/` until a partition is entered. This is display formatting;
browsing and filesystem operations keep using their original paths.
