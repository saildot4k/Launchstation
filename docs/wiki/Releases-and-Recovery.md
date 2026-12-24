# Rolling release installation, native updates and recovery

## Download and select the right package

[Rolling latest](https://github.com/saildot4k/Launchstation/releases/tag/latest) contains four installable packages: `APP_LAUNCHSTATION.zip`, `APP_LAUNCHSTATION.psu`, `APP_LAUNCHSTATION-DS.zip`, `APP_LAUNCHSTATION-DS.psu`. The DS variant includes the inherited DS34 controller drivers; use standard packages for ordinary PS2 controllers.

A standard install folder has `LAUNCHSTATION.ELF`, `title.cfg`, `BGM.ADP`, `icon.sys`, `list.icn`, `copy.icn`, `del.icn` and `APPINFO.PBT`. The DS package has `LAUNCHSTATION-DS.ELF` and its own APP folder; its SAS script references that variant. APPINFO.PBT versions use the seven-character commit plus the UTC commit timestamp. Keep customized configuration when upgrading; automatic updates refresh bundled assets. Release PSUs store the SAS date (`2098-12-31 18:00:27`) on the folder and every file for both variants. APPINFO.PBT version text retains the release commit timestamp.

If an older updater rejects the full package, install the matching ZIP or PSU manually once. A two-file update offered through the native updater can also upgrade these clients while keeping their installed music, icons and APPINFO.PBT.

## Native updater

Choose **Tools > System > Check for updates**, directly below **About
Launchstation**, in a build with native HTTPS support.

Update checks, commit ancestry comparisons and package downloads use `saildot4k/Launchstation` on GitHub. Builds compiled with the previous NathanNeurotic endpoint need one manual installation of the corrected matching ZIP/PSU package before they can use this update source. Preserve existing settings when installing it.

Both ELFs embed the HTTPS root certificates. A custom `LAUNCHSTATION-CA.PEM` beside the running ELF replaces the embedded bundle. The old filename is ignored. If you see a certificate error, check the console clock and try moving any custom bundle out of the app folder before restarting.

The updater requires the matching ELF and `title.cfg` in the app folder. A PSU may also include any combination of `BGM.ADP`, `icon.sys`, `list.icn`, `copy.icn`, `del.icn` and `APPINFO.PBT`. Files in the package replace installed copies, including custom music. Omitted files and settings stay untouched. Duplicate names, unknown files and invalid directory records stop the update. APPINFO.PBT follows the actual installed ELF and folder names. Download/copy progress uses byte counts; installation progress counts completed files. Updates leave the local CA override untouched. A native check refuses stale or divergent releases and verifies the matching PSU SHA-256 digest. The updater reserves 100 KB of extra space, finishes staging before replacing files and creates no backups. Restart to execute the installed build.

An installed commit matching the published release reports **Launchstation is up
to date**. **Could not verify update order** indicates missing build identity or
a failed ancestry check, rather than a successful no-update result. Earlier
PS2BUILD releases omitted `githash.h` and identified their commit as `local`, so
they could not establish update order even when current. Install a matching
package from a corrected build and restart once; an ELF without its own commit
ID cannot safely update itself. Corrected builds report **Update check needs
build information** when this metadata is missing. Check the commit displayed
in Build information when diagnosing an affected install.

If `.UPDATE` or `.PACKAGE` remains from an interrupted attempt, the updater refuses to overwrite it. Preserve the original ELF and settings, inspect the incomplete staging files and resolve the conflict manually; do not delete them blindly. Old updater versions that expect the retired package format may need one manual new-package install.

## Hardware regression recovery

The [2026-10-08 preserved USB-tested baseline](https://github.com/NathanNeurotic/Launchstation/releases/tag/usb-second-drive-2026-10-08-58d4514) remains available separately from the moving `latest` tag. A passing Actions build is not a guarantee of console acceptance; retain a known-good binary if you need rollback.

The site is generated from `docs-site/`; a documentation-only merge can update the rolling release's commit/build metadata without changing runtime source.

## Verification and support

Record release tag, full commit SHA, package SHA-256, PS2 console model, device topology (especially multiple USB drives), controller type and the first observed failure stage. Avoid risky hot-unplugging or overwriting your last good app/settings backup.
