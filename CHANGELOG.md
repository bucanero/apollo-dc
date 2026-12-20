# Changelog

All notable changes to the `apollo-dc` project will be documented in this file. This project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]()

---

## [v2.5.0](https://github.com/bucanero/apollo-dc/releases/tag/v2.5.0) - 2026-12-25

### Added

* LAN Save Sharing (Network Tools): copy saves between Apollo apps on the same network (PS2, PS3, PS4, PSP, Vita and Dreamcast)
  - "LAN Save Sharing: Start host mode" shares the saves on this Dreamcast's VMUs, and in the VMU images on the SD card and PC, with the other Apollo apps, and shows the host's IP address
  - "LAN Save Sharing: Connect to a host" finds the hosts on the network, and lists the host's Dreamcast saves to download, like the Online Database
  - Needs a Broadband Adapter or LAN Adapter
* Apollo Patch Engine v3.0.2
  - Python: `int.from_bytes()` and `int.to_bytes()` support the `'big'` byte order, and `from_bytes()` reads values larger than 64 bits
  - Fix MicroPython slices with very large bounds, `int.to_bytes()` with length `0`, and `zlib` running out of memory on large data
  - Files that fail to write (e.g. a full drive) are reported as an error, instead of a success

### Misc

* Add missing translation strings (LAN Save Sharing)

---

## [v2.0.0](https://github.com/bucanero/apollo-dc/releases/tag/v2.0.0) - 2026-12-12

### Added

* Localization: the app follows the Dreamcast's system (BIOS) language
  - English, Japanese, German, French, Spanish, and Italian
  - Translations are gettext `.po` files (`/cd/APOLLO/DATA/lang_<code>.po` on the disc), with `docs/translate.po` as the template
* On-screen keyboard, for typing URLs and other text with the controller
  - Lowercase, uppercase, and symbols layouts; L / R move the cursor, X deletes, Y adds a space, Start is done
* User Tools > Network Tools: "URL link Downloader (http, https, ftp, ftps)" downloads a file to the root of the SD card or PC
* Local web server, with a Broadband Adapter or LAN Adapter (uses dbglogger's new web server)
  - VMU saves: "Start local Web Server" in Bulk Save Management lists the VMU's saves with their icons, and downloads each one as `.DCI` or `.VMS` + `.VMI` from a web browser
  - Upload `.DCI` files, or `.VMI` + `.VMS` pairs, from the browser to the VMU (optionally replacing saves already on it)
  - Network Tools: "Local Web Server (full system access)" browses and downloads files from `/cd`, `/sd`, `/pc`, `/ram`, ...
* FTP server backups, with a Broadband Adapter or LAN Adapter (same layout as the other Apollo platforms and the online Saves DB)
  - Settings: "Set FTP Server URL" (e.g. `ftp://user:pass@192.168.0.10/folder/`) checks the connection
  - VMU saves: "Upload save backup to FTP", and "Upload selected Saves to FTP" in Bulk Save Management, upload each save as a `.VMI` + `.VMS` zip
  - A game's saves are kept together, under the disc ID (product number) of the Saves DB game they belong to (e.g. `SAKURA_1.SYS` and `SAKURA_1.007` in `HDR-0089`)
  - FTP menu (main menu): lists the backups on the server, and imports them to a VMU like Saves DB saves
* Settings: "Change Online Database URL" sets a custom online Saves DB (empty: no online Saves DB)
* Save details show the disc ID (product number) and game of VMU saves the Saves DB knows
* The Saves DB file name index (VMU save name -> disc ID and game) is built into the app, so the ELF works without the disc too
  - VMU mini-games are found by their file type, as the Saves DB's VMU Mini Games

### Changed

* Saves DB games are listed by disc ID (product number, e.g. `MK-51064`, `T-1214M`), with regional releases kept apart
* Save patches are named by disc ID (e.g. `T-1212N.savepatch`), and found from a save's VMU file name with `dctitleid.txt`
* Settings use 3 VMU blocks (for the FTP server URL): settings saved by v1.0.0 are reset to the defaults once
* Text is drawn from a single font atlas texture, one draw call per font, for faster screen updates

---

## [v1.0.0](https://github.com/bucanero/apollo-dc/releases/tag/v1.0.0) - 2026-11-28

First Dreamcast release of Apollo Save Tool, based on [apollo-ps2](https://github.com/bucanero/apollo-ps2).

### Added

* VMU save management: scan the VMUs plugged into the controllers, pick one, and list its saves with their titles and icons
  - Save details: descriptions, creator, file type, size, date, icon count, VMS CRC check, copy protection
  - Japanese save titles, drawn with the Dreamcast BIOS font
  - VMU save icons, shown at 64x64
* Save tools: hex editor, delete, apply cheat codes and save patches (the VMS CRC is kept valid)
  - Save patch engine updated to apollo-lib v3, with MicroPython script support
* Lock / unlock saves: toggle a save's copy-protection flag, applied with "Apply Changes"
* VMZip compressed saves, compatible with original [VMZip](https://github.com/bucanero/vmzip) (`VMZIPDAT.NNN` files)
  - Compress a save (bzip2) to the same or another VMU, and decompress it back
  - The original save's date and time are kept, and restored on decompression
  - Details show the original file, size, and compression ratio
  - Mini-games are not compressed
* Copy saves between VMUs, export saves to `.DCI` and `.VMI`/`.VMS`, import `.DCI`/`.VMI` saves
* Bulk management: copy or export selected/all saves
* Full VMU dumps: raw 128 KB `.BIN` images, as a complete memory card backup
* VMU images (`.BIN`, `.VMU`, `.DCM`) on SD card or PC: open them like a VMU, and import saves into them
* Saves DB: the [Apollo saves database](https://github.com/bucanero/apollo-saves), ready to import into a VMU
  - Online Saves DB with a Broadband Adapter (HTTPS), with the offline copy on the disc as fallback
* Background music (S3M player)
* Settings stored on a VMU (`APOLLOCONFIG`)
* Startup splash shown while the app loads, and pixel art on the VMU screens
* Self-booting `.cdi` disc image with the app, the save patches, and the Saves DB
* SD card adapter (`/sd/`) and dcload (`/pc/`) storage
