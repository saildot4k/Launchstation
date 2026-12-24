# Third-Party Credits and License Inventory

> Reviewed against the repository source and documentation as of 2026-10-11. This is an attribution/provenance inventory, **not** a replacement for individual licenses or a claim that every dependency is packaged into the release.

## Lineage and contributors

- **[wLaunchELF_R3Z](https://github.com/saildot4k/wLaunchELF_R3Z)** — direct upstream foundation, maintained by R3Z3N / Saildot4K. Earlier wLaunchELF, uLaunchELF and LaunchELF contributors retain attribution.
- **[johnson-cooper](https://github.com/johnson-cooper)** — created this fork and handed its maintenance to NathanNeurotic / Ripto.
- **[NathanNeurotic / Ripto](https://github.com/NathanNeurotic)** — current maintainer.
- **[techwritescode](https://github.com/techwritescode)** — development collaboration; **TnA** — insight and support; **oMrRexD** — remote/FTP PC-side ecosystem reference and collaboration; **zackcage6 and FitthFox** — dashboard and file browser testing and UX feedback.
- **[ps2dev community](https://github.com/ps2dev)** — historical driver, graphics and filesystem foundations. Additional contributors retain credit through original source comments, Git history, and upstream notices.

## APA system partition compatibility

The supplied patch for [AKuHAK/pfsshell](https://github.com/AKuHAK/pfsshell) and pcm720's explanation informed the system password repair feature. The [PS2 Developer Wiki partition table](https://www.psdevwiki.com/ps2/Hard_Drive#Partitions) provides the expected on-disk values used by the driver tests.

## PSX remote control

- **pcm720** shared the NHDDL remote implementation in [695efaf](https://github.com/pcm720/nhddl/commit/695efaf1532722f037c657e8e5005254092b0e31) and [39389aa](https://github.com/pcm720/nhddl/commit/39389aa3d42a385eef3ffa92eaa0390f8f45a339). These changes informed the receiver setup and button mappings.
- **ps2dev** supplies the PS2SDK EE remote library and [RMMANX driver source](../iop/rmmanx/VENDORED.md), distributed under the [Academic Free License 2.0](../iop/rmmanx/PS2SDK_LICENSE.txt).

## PSX HDD formatting

- **psxrepart** by pcm720, [Academic Free License 3.0](licenses/psxrepart-LICENSE.txt). Launchstation adapts the supplied source snapshot's PSX mode switch, DVRP capacity query, partitioning sequence and XMB restore flag in `src/init.c` and `src/hdd_format_psx.c`. The dashboard adds its own size picker, confirmations and checks before changing the disk.

## Build SDK

Launchstation is built and validated with the **PS2BUILD SDK by [TechWritesCode](https://github.com/techwritescode)**. It provides our EE/IOP toolchains, SDK packages and `ps2.yaml` build workflow, locally and in CI. Start with the [official PS2BUILD installation and guide](https://ps2.techwritescode.dev/guide/getting-started).

Upstream PS2SDK, ps2dev and ps2homebrew references below identify component authorship and licenses. Our supported development environment is TechWritesCode's PS2BUILD SDK.

## Checked-in source, vendored modules and build dependencies

| Project or contributor | Evidence in this repository | Upstream / license information | Role |
| --- | --- | --- | --- |
| [PS2CF](https://github.com/mihhru/PS2CF) / [mihhru](https://github.com/mihhru) | `iop/pccf/`, `tests/test_pccf*`; pinned origin in `iop/pccf/VENDORED.md` | Original component notices retained; PS2SDK-derived hardware code AFL-2.0, bundled `iop/pccf/PS2SDK_LICENSE.txt` | Isolated early-PS2 CF driver foundation; application/runtime integration pending |
| Upstream PS2SDK / ps2dev | `iop/vmcman/`, `iop/ps2hdd_osd/` and EE/IOP build inputs | [ps2dev/ps2sdk](https://github.com/ps2dev/ps2sdk); inspect the specific upstream license and local source headers | Vendored source ancestry and component interfaces; built with PS2BUILD |
| PS2SDK socket RPC client/server — ps2dev / contributors | `ee_libs/tcpips/`, `iop/ps2ips_rpc/`; pinned origin and local changes in their `VENDORED.md` files | [ps2dev/ps2sdk](https://github.com/ps2dev/ps2sdk/tree/329e2bb43287e16af16c4dde1c614e2662c24468); bundled Academic Free License 2.0 | Source-built EE/IOP socket pair for clock sync and Internet clients, with receive metadata bounds and retry fixes |
| Neutrino SMAP driver — Rick Gaiser / contributors | `iop/udpfs_smap/`, `tests/test_udpfs_smap_fifo_tail.py`, `tests/test_udpfs_smap_startup.py`; pinned origin in [ORIGIN.md](../iop/udpfs_smap/ORIGIN.md) | Neutrino `iop/smap` at `06188cce7cd07d2a158cb4b2646c5719fc16a565`; [bundled AFL-3.0](../iop/udpfs_smap/LICENSE) | Source-built UDPFS NIC module with receive-tail and startup corrections |
| MMCEMAN / MMCEDRV | `iop/mmceman/`, `iop/__precompiled/mmceman.irx` | [ps2-mmce/mmceman](https://github.com/ps2-mmce/mmceman) (MIT in upstream repo); upstream acknowledges Wisi and Maximus32 | MMCE filesystem, protocol and GameID foundations |
| RiptOPL USB driver | `iop/usbd-ra/` | [NathanNeurotic/Open-PS2-Loader](https://github.com/NathanNeurotic/Open-PS2-Loader); source review needed for inherited notices | Updated usbd-ra imported in USB stability work |
| PS2FTPD | `iop/oldlibs/ps2ftpd/` | [ps2homebrew/ps2ftpd](https://github.com/ps2homebrew/ps2ftpd), Jesper Svennevid; [bundled AFL 2.0](../iop/oldlibs/ps2ftpd/LICENSE) | Legacy local FTP source |
| FatFs — ChaN | `src/hdd_format_upcase.c` | [Upstream Unicode module](https://github.com/abbrev/fatfs/blob/master/source/ffunicode.c); permissive 2025 notice retained in source | Standalone Unicode upper-case function/tables used to generate the exFAT up-case table; no code-page conversion tables |
| libcdvd (historical) | Former Makefile CD/DVD profile | A. Lee and Nicholas Van Veen | Earlier revisions included the legacy library and its license. Current builds use the PS2SDK CD/DVD library. |
| DS34 USB/Bluetooth | `iop/ds34usb/`, `iop/ds34bt/`, `src/pad_ds34.c` | inherited from [wLaunchELF_R3Z](https://github.com/saildot4k/wLaunchELF_R3Z); thanks to Alex Parrado and upstream authors | Optional -DS controller build |
| audsrv | `packages/world/audsrv/` | [ps2dev/ps2sdk](https://github.com/ps2dev/ps2sdk); documented in [packages/README.md](../packages/README.md) as LGPL-2.0 | Legacy/local audio package and build input |
| libogg / libvorbis | `packages/world/ogg/` and `packages/world/vorbis/` | [Xiph.org](https://xiph.org/), BSD-style licenses per [packages/README.md](../packages/README.md) | Retained codec libraries; CI can use SDK copies |
| Mbed TLS | `scripts/build_https_tls.sh`; linked native HTTPS in `src/https_client.c` | [Mbed TLS](https://github.com/Mbed-TLS/mbedtls), Apache-2.0 | External TLS source for the built-in updater |
| Roboto | `docs/licenses/Roboto-COPYRIGHT.txt` | [Roboto](https://fonts.google.com/specimen/Roboto); [bundled notice](licenses/Roboto-COPYRIGHT.txt) | Font/copyright attribution |
| Emotion Engine Regular/Bold — Neale Davidson / Pixel Sagas | `src/dash_font_emotion_engine.c`, `src/dash_font_emotion_engine_bold.c` | [Pixel Sagas](https://www.pixelsagas.com/); [original license](licenses/Emotion-Engine-LICENSE.txt); [source/checksums](font-generation.md) | Embedded bitmap atlases; original TTF files are not redistributed. The included license permits software embedding and limits commercial use. |
| Material Design Icons rocket-launch — Pictogrammers / MDI contributors | `res/icons/rocket-launch.svg`, `src/dash_icons.c` | [Original icon](https://pictogrammers.com/library/mdi/icon/rocket-launch/); [bundled Apache-2.0 notice](licenses/Material-Design-Icons-LICENSE.txt) | Vendored vector asset, flattened into contours for the shared theme-tinted icon atlas; original SVG retained, with its SHA-256 recorded beside the derived contours. |
| Recycle icon — orvipixel / Flaticon | `src/dash_icons.c`, Check for updates | [Original icon](https://www.flaticon.com/free-icon/recycle_7480121); Flaticon License, attribution required | Package with circular arrows adapted into the shared theme-tinted icon atlas. |
| Box icon — Pixel perfect / Flaticon | `src/dash_icons.c`, Create archive | [Original icon](https://www.flaticon.com/free-icon/box_726546); Flaticon License, attribution required | Closed package adapted into the shared theme-tinted icon atlas. |
| Box open icon — Flaticon | `src/dash_icons.c`, Extract archive and Install app from PSU | [Original icon](https://www.flaticon.com/free-icon/box-open_12028823); Flaticon License, attribution required | Open package with four flaps adapted into the shared theme-tinted icon atlas. |
| Support icon — Magnific / Flaticon | `src/dash_icons.c`, Tools tab | [Original icon](https://www.flaticon.com/free-icon/support_807303); Flaticon License, attribution required | Crossed wrench and screwdriver adapted into the shared theme-tinted icon atlas. |
| Finish icon — Smashicons / Flaticon | `src/dash_icons.c`, HDD Manager boot flag | [Original icon](https://www.flaticon.com/free-icon/finish_2164609); Flaticon License, attribution required | Adapted into the theme-tinted icon atlas with a checkmark cutout for the enabled state. |
| Disc icon — Flaticon | CDVD Ripper | [Original icon](https://www.flaticon.com/free-icon/disc_8263330); Flaticon License | Resampled as alpha coverage for the shared theme-tinted icon atlas. |
| Pie Chart Partition — Freepik on Flaticon | `src/dash_icon_partition_backup.inc`, Backup and Restore partition | [Original icon](https://www.flaticon.com/free-icon/pie-chart-partition_16201) | Adapted with up and down arrows for the theme-tinted icon atlas. |
| Reset password icon — Flaticon | `src/dash_icon_repair_apa_passwords.inc`, Repair APA passwords | [Original icon](https://www.flaticon.com/free-icon/reset-password_6726852) | Resampled for the shared theme-tinted icon atlas. |
| Syringe icon — Flaticon | `src/dash_icon_inject_apa_header.inc`, Inject APA header | [Original icon](https://www.flaticon.com/free-icon/syringe_9583035) | Resampled for the shared theme-tinted icon atlas. |
| PS1 and PS2 covers — CosmicScale | `res/hdd/game-mini-ps1.png`, `res/hdd/game-mini-ps2.png` | [PSBBN Definitive Project artwork](https://github.com/CosmicScale/PSBBN-Definitive-Project/tree/main/icons/art) | Bundled generic covers for game mini partitions |
| libpng / libjpeg | `src/dash_png.c`, `src/dash_jpeg.c` | [libpng](http://www.libpng.org/pub/png/libpng.html), [Independent JPEG Group](https://www.ijg.org/) and active SDK/port terms | Image decoding sources and interfaces; inspect exact linked versions |

**License risk:** There is **no root `LICENSE` file in this repository snapshot**. Do not infer uniform relicensing of inherited code or a single license that overrides component terms. In particular, the checked-in `libcdvd` license includes non-commercial-use language. Preserve upstream copyright/license headers in source and release documentation. Confirm which legacy subdirectories are actually embedded/shipped per build variant before declaring a complete binary distribution notice set.

## Independently installed applications and services

These are mentioned or launched through an integration; that does **not** imply their binaries or licenses are included:

| Project | Why LAUNCHSTATION references it |
| --- | --- |
| [Neutrino](https://github.com/rickgaiser/neutrino) — Rick Gaiser / contributors | External PS2 ISO loader, quick-boot/backing-store backend |
| [POPStarter](https://www.psx-place.com/threads/popstarter.19139/) — krHACKen | External PS1 VCD launcher |
| [Ember](https://github.com/Gageformer/Ember) — Gageformer | External PS1 core; its beta license limits redistribution/commercial use. See upstream LICENSE-BETA.txt |
| [PS2Link](https://github.com/ps2dev/ps2link), [PS2Client](https://github.com/ps2dev/ps2client) | Network debugger and PC-side transfer/launch ecosystem |
| [UDPFSD](https://github.com/pcm720/udpfsd) — pcm720 | PC-side network filesystem server |
| [OSDMenu](https://github.com/pcm720/OSDMenu) — pcm720 | KELF launcher and HDD-OSD/PSX references |
| [KELFTool](https://github.com/xfwcfw/kelftool) — xfwcfw | External PS2/PSX KELF handling tool |
| [HDD-OSD Icon Generator](https://github.com/CosmicScale/HDD-OSD-Icon-Generator) — CosmicScale | External HDD partition art generator |
| [PixelFX RetroGem](https://www.pixelfx.co/hdmi-retro-gem) | External video hardware and Game ID compatibility |
| [SD2Cloud/MMCE ecosystem](https://github.com/ps2-mmce) | Comparison/integration context; **no SD2Cloud source was incorporated** |
| oMrRexD / R3Z PC command environment | Reference for compatible remote command/transfer behavior |

## Maintenance checklist

1. Keep the user's documentation in `docs-site/content/`, mirrored to relevant `docs/wiki/` guides where useful. Do not patch generated `gh-pages` HTML.
2. For each new external reference, add its proper name and canonical source to the website credits and this inventory; specify **vendored code**, **compiled dependency**, **external executable**, **external service** or **reference only**.
3. For new vendored source, record upstream repository, base revision, component path, license and any local modifications.
4. Check linked binary/package provenance independently. Do not assert a license for the whole tree based on a single checked-in notice.
5. Build the docs site and run CI before publishing. Retain the hardware-versus-CI distinction in user-facing release notes.

## Further graphics and bootloader references

- [gsKit/dmaKit](https://github.com/ps2dev/gsKit): dashboard GS rendering libraries, upstream credit to Chris "Neovanglist" Gilbert and others; upstream AFL-2.0. Actual linked SDK package terms must be preserved.
- [libpng](http://www.libpng.org/pub/png/libpng.html) and [Independent JPEG Group / libjpeg](https://www.ijg.org/): image decoding and library interfaces used by src/dash_png.c and src/dash_jpeg.c. Preserve the notices applicable to linked versions.
- [PS2BBL](https://github.com/israpps/PlayStation2-Basic-BootLoader) by El_isra and [PS2BBLE](https://github.com/saildot4k/PlayStation2-Basic-BootLoader-Extended) by R3Z3N: separate bootloader projects referenced within PS2 homebrew history, not the Launchstation exploit installer.
- LoadBOOTer: named memory-card exploit installer option in src/main_exploit_installer.c. Exact historical source and authorship still require verification; do not attribute it to PS2BBL without evidence.
- ESR, FreeMcBoot and PSBBN: compatibility targets, boot environments or platform software. References do not establish redistribution of their binaries.

## Save-format support (2026-11-08)

- [Apollo Save Tool PS2](https://github.com/bucanero/apollo-ps2), by bucanero and contributors: the local `thirdparty/apollo-ps2-main` snapshot was used as a format reference for `src/save_archive.c` (PSU, CBS, MAX, XPS/SPS, PS1/PS2 PSV, MCS, PSX and raw card wrappers). The bounded decoders and PSU/MCS/PSX/PSV writers validate the complete archive before filesystem writes; Apollo's UI and card globals are not compiled into Launchstation. PSX export follows `source/ps1card.c`'s Action Replay `setArHeader` / `saveSingleSave` layout: 54 header bytes followed by the unchanged save payload. The supplied snapshot has no Git revision metadata. Its source credits root670/CheatDevicePS2 and PMStanley/PSV-Exporter for format layouts.
- `src/save_lzari.c` and `include/save_lzari.h`: vendored from that Apollo snapshot's `source/lzari.c` and `include/lzari.h`. Haruhiko Okumura (1989), with memory-buffer adaptation by Luigi Auriemma and encoding restoration by Wesley Castro. The source's permission to use, distribute and modify freely is retained. Local changes bound the advertised output size, constrain arithmetic-stream end padding, reject overlong matches, use unsigned length decoding and keep codec state private.
- [mymc](https://github.com/ps2dev/mymc), `ps2save.py`: reference for CodeBreaker's initial RC4 permutation, also documented in Apollo. No PolarSSL/ARC4 dependency was added.
- dots_tb's Vita MCR2VMP / PS3 PSV resigner, documented in Apollo's `source/psv_resign.c`: reference for the PSP VMP and PS1/PS2 PSV signature layouts and public legacy key derivation. `src/save_sign.c` independently implements streaming HMAC-SHA1 and AES-128 for these file-format checksums, shared by `iop/vmcman/src/vmp_sign.c` and the EE PSV exporter, without a crypto-library dependency. Direct mounts retain the wrapper and regenerate its signature after changes.
- Ross Ridge's public-domain [mymc ECC equations](https://github.com/ps2dev/mymc/blob/master/ps2mc_ecc.py) and [PS2 memory-card filesystem reference](https://github.com/PCSX2/pcsx2/blob/master/pcsx2/Reference/PS2-MemoryCardFileSystem.htm): reference only, used for independent host verification of PS2 ECC writes. The target retains PS2SDK's `McDataChecksum` implementation.

Physical-card follow-up: compared the native `mcGetInfo` / `mcGetDir` path with
[wLaunchELF_R3Z save-archives-support](https://github.com/saildot4k/wLaunchELF_R3Z/blob/82d7a99b55a77d7a2970d40685d187bbd9f4840b/src/filer.c),
commit `82d7a99b55a77d7a2970d40685d187bbd9f4840b` (reference only). Launchstation
retains its own memory-card/storage handoff handling and applies PS1 menu rules
using the media type of the current listing.
