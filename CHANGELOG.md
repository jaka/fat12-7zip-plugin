# Changelog

## [Unreleased]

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

[1.1.0]: https://github.com/jaka/fat12-7zip-plugin/compare/v1.0.0...v1.1.0
[1.0.0]: https://github.com/jaka/fat12-7zip-plugin/releases/tag/v1.0.0
