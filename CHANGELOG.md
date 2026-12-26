# Changelog

## [1.1.2] - 2026-12-26

- Two files that would get the same name on the disk (names differing only in case, or only in characters FAT does not allow) are now an error; before, one of them was silently dropped.
- Folders with more than 65536 directory entries are refused when writing, and flagged as incompletely listed when reading (so such an image is not updated); before, the files past the limit silently disappeared.

## [1.1.1] - 2026-11-28

- Updating an image keeps the short (8.3) names of existing files; before, `~N` names could change, breaking paths in batch files.
- Adding files that don't fit stops with "disk full" as soon as the disk is full, instead of first reading all of them into memory.
- MS-DOS 1.x disks (no BPB): updating one keeps its boot sector unchanged (before, a BPB was written over part of the boot code); boot code no longer shows up as a volume label; they open with any file extension.

## [1.1.0] - 2026-11-09

- Updating an image keeps existing files in place (DOS system disks stay bootable).
- New options: `boot=<file>` (boot sector from a file or bootable image), `lfn=off` (8.3 names only).
- DOS 3.x boot code is no longer overwritten when an image is updated.
- The volume label no longer takes the first root entry, which made updated MS-DOS system disks unbootable.
- Installer: asks when 7-Zip is using the plugin, no restart prompt, removes the copy from a previous 7-Zip folder, silent mode never stops at a dialog.
- CI: format check, Node.js 24 actions.

## [1.0.0] - 2026-11-07

First release.
