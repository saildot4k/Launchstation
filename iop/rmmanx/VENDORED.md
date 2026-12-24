# PSX remote receiver

Launchstation builds the DVRP variant of [PS2SDK's remote driver](https://github.com/ps2dev/ps2sdk/tree/329e2bb43287e16af16c4dde1c614e2662c24468/iop/input/rmman).
The upstream revision is `329e2bb43287e16af16c4dde1c614e2662c24468`.
The [upstream Makefile](https://github.com/ps2dev/ps2sdk/blob/329e2bb43287e16af16c4dde1c614e2662c24468/iop/input/rmmanx/Makefile) selects this variant with
`BUILDING_RMMAN2` and `BUILDING_RMMANX`. The PS2BUILD project uses the same
defines to access the built-in receiver through `dvr_misc:`. The SDK supplies
the EE `rm` library and common headers.

- `rmman.c`, `imports.lst`, `exports.tab` and `irx_imports.h` come from `iop/input/rmman/src/`.
- `rmman.h` comes from `iop/input/rmman/include/`.
- [PS2SDK_LICENSE.txt](PS2SDK_LICENSE.txt) contains the upstream Academic Free License 2.0.

Local changes reserve the entire 128-byte DMA source, release a held key
after a failed receiver read, handle event and thread startup failures,
unregister exports on startup failure and delete the polling thread by its
thread ID during shutdown. Trailing whitespace has been removed.
