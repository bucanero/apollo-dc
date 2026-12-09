#!/bin/sh
#
# make_disc.sh - build a self-booting Apollo Save Tool disc image (.cdi)
#
# Usage: make_disc.sh <APOLLO-DC.elf> <apollo-saves dir> <apollo-patches dir> <output.cdi>
#
# Disc layout:
#   /1ST_READ.BIN       the app (mkdcdisc converts and scrambles the ELF)
#   /APOLLO/DATA/       dctitleid.txt + DC *.savepatch, from apollo-patches
#   /APOLLO/DATA/python/  the Python modules that [python:] codes import, from apollo-patches
#   /APOLLO/DATA/lang_*.po  translations, picked by the BIOS language, from data/langs/
#   /APOLLO/DC/         offline Saves DB: games.txt, <game>/saves.txt, icon0.png, *.zip,
#                       from apollo-saves DC/ (same layout as the online database)
#
# The VMU save file name -> Saves DB game index is built into the app instead
# (apollo-patches' dcsavedb.txt; see CMakeLists.txt), so it works without the disc.
#
# Needs mkdcdisc (https://gitlab.com/simulant/mkdcdisc) in PATH, or MKDCDISC set.

set -e

if [ $# -ne 4 ]; then
	echo "Usage: $0 <APOLLO-DC.elf> <apollo-saves dir> <apollo-patches dir> <output.cdi>" >&2
	exit 1
fi

ELF=$1
SAVES=$2
PATCHES=$3
OUT=$4
MKDCDISC=${MKDCDISC:-mkdcdisc}

for f in "$ELF" "$SAVES/DC/games.txt" "$PATCHES/dctitleid.txt"; do
	[ -e "$f" ] || { echo "Missing: $f" >&2; exit 1; }
done

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT

mkdir -p "$STAGE/APOLLO/DATA"
cp "$PATCHES/dctitleid.txt" "$PATCHES"/DC/*.savepatch "$STAGE/APOLLO/DATA/"
[ -d "$PATCHES/python" ] && cp -R "$PATCHES/python" "$STAGE/APOLLO/DATA/python"
LANGS="$(dirname "$0")/../data/langs"
for f in "$LANGS"/lang_*.po; do
	if [ -e "$f" ]; then cp "$f" "$STAGE/APOLLO/DATA/"; fi
done
cp -R "$SAVES/DC" "$STAGE/APOLLO/DC"

# web pages for the GitHub site, not needed on the disc
find "$STAGE/APOLLO/DC" -name README.md -delete

echo "Disc contents: $(find "$STAGE" -type f | wc -l) files, $(du -sh "$STAGE" | cut -f1)"

"$MKDCDISC" --no-banner \
	--allow-overwrite \
	--disable-data-track-padding \
	-e "$ELF" \
	-D "$STAGE" \
	-n "Apollo Save Tool" \
	-a "Bucanero" \
	-o "$OUT"

echo "Created $OUT"
