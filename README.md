# FAT12 floppy image plugin for 7-Zip

[![CI](https://github.com/jaka/fat12-7zip-plugin/actions/workflows/ci.yml/badge.svg)](https://github.com/jaka/fat12-7zip-plugin/actions/workflows/ci.yml)

A 7-Zip format plugin (`fat12.dll`) that **lists, extracts, tests, creates and
updates** FAT12 floppy disk images. 7-Zip's built-in `FAT` handler can only read
them.

- Sizes 160K to 2.88M, including DMF, plus non-standard sizes
- Long file names (VFAT), Unicode names, volume label, timestamps, attributes
- Updating keeps the image's size, label, serial number and boot sector
- Damaged images don't crash it; bad files are reported as data errors

Requires Windows 2000 or later (x86) or XP x64 or later (x64), and a 7-Zip of
the same bitness as the DLL. Built against the 7-Zip 26.00 plugin interface.

## Install

Run `fat12-7zip-plugin-<version>-setup.exe` from
[Releases](https://github.com/jaka/fat12-7zip-plugin/releases). It finds 7-Zip
and copies the matching DLL into its `Formats` folder (silent: `/S`).

By hand: copy `fat12-x64.dll` or `fat12-x86.dll` (matching 7-Zip's bitness)
to `C:\Program Files\7-Zip\Formats\fat12.dll`. `7z i` should then list
`f12  ima img vfd flp f12` with `C` in the flags.

## Usage

**GUI:** *Add to archive…* with format **f12** asks for the floppy size, or
put options in the **Parameters** box (`size=720k label=GAMES`). Compression
settings have no effect. To change an open image, drag files in or copy from
the other panel (F5); Del, F2 and F7 work as usual. The *Add* toolbar button
doesn't work inside archives.

**Command line:**

```bat
7z a -tf12 -msize=1.44m -mlabel=MYDISK disk.ima C:\stuff\*
7z l disk.ima
7z x disk.ima -oout
7z a disk.ima more.txt            :: add, keeps size and label
7z d disk.ima old.txt
7z rn disk.ima a.txt b.txt
7z a -msize=2.88m disk.ima x.txt  :: rebuild at a different size
```

| Option | Values |
|---|---|
| `size` | `1.44m`, `1.2m`, `720k`, `360k`, `2.88`, `dmf`, `ask`, … (default 1.44 MB on the command line) |
| `label` | up to 11 ASCII characters; `-mlabel=` removes it |
| `boot` | full path to a boot sector file or bootable floppy image |
| `lfn` | `off` for uppercase 8.3 names only; default `on` |

**`.img` files** open with 7-Zip's built-in read-only handler. Use `-tf12` on
the command line, or rename to `.ima` / `.vfd` / `.flp` / `.f12` for the GUI.

**Bootable DOS disks:** add the system files first, in order. Existing files
keep their place, so `IO.SYS` stays in the first cluster.

```bat
7z a -tf12 -msize=1.44m -mboot=C:\dos\boot.img disk.ima IO.SYS
7z a disk.ima MSDOS.SYS
7z a disk.ima COMMAND.COM AUTOEXEC.BAT
```

## Notes

- Updating rewrites the image with files stored contiguously. Existing files
  keep their order and short names; new files go after them.
- A damaged image is never updated. Delete the damaged file first, or extract
  what you can into a new image.
- DOS 1.x disks (no BPB) are supported; their boot sector is kept unless resized.
- Times use the current Windows time zone, with FAT's 2-second precision.

## Building

```sh
make                      # MinGW-w64 cross-compile -> dist/x86, dist/x64 (XP/2000 compatible)
make installer            # needs NSIS 3
```

On Windows: `build_msvc.bat`, or `cmake -B build -A x64 && cmake --build build --config Release`.
MSVC needs the `v141_xp` toolset for XP and can't target Windows 2000.

To release, set the version in `src/version.h` and push a matching tag
(`git tag v1.0.0 && git push origin v1.0.0`). CI publishes the release if
all tests pass.

## Tests (Linux)

The plugin also builds as a Linux `.so`. The suite runs real 7-Zip end-to-end
and checks the output with `fsck.fat`:

```sh
tests/build_and_test_linux.sh /path/to/7zip-src/CPP   # needs g++, dosfstools, 7zip
make fuzz                                             # FUZZ_RUNS=, FUZZ_SEED=
build/fuzz_fat12 crash.img                            # replay one input
```

Add fixed fuzz crashes to `tests/fuzz_regress/`. After an intended change to
short-name generation, run `build/unit_fat12 tests --update-golden` and
review the diff.

## License

Copyright (C) 2026 jaka. GNU GPL version 2 or later; see [LICENSE](LICENSE).

`src/7z_iface.h` restates the 7-Zip plugin interface (LGPL 2.1 or later).
