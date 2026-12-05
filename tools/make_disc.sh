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
#   /APOLLO/DATA/dcsavedb.txt  VMU save file name -> Saves DB game, generated from
#                       apollo-saves DC/ (see below)
#   /APOLLO/DC/         offline Saves DB: games.txt, <game>/saves.txt, icon0.png, *.zip,
#                       from apollo-saves DC/ (same layout as the online database)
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

# A VMU save's file name doesn't say which game it belongs to (SAKURA_3.SYS,
# SW.3_DDL.001, ... are all Sakura Wars 3), but every Saves DB entry records the
# file it holds: <game>/saves.txt has "v12345.zip=(SAKURA_3.SYS) description".
# dcsavedb.txt maps each file name to its game: FILENAME<tab>GAME_ID<tab>Game name.
# A file name that several games use (ICONDATA_VMS, ...) is left out.
(cd "$SAVES/DC" && awk '
	{ sub(/\r$/, "") }
	FNR == NR { if ((i = index($0, "=")) > 1) name[substr($0, 1, i - 1)] = substr($0, i + 1); next }
	match($0, /=\([^)]+\)/) {
		game = FILENAME
		sub(/\/saves\.txt$/, "", game)
		file = substr($0, RSTART + 2, RLENGTH - 3)
		if (!(file in owner))
			owner[file] = game
		else if (owner[file] != game)
			owner[file] = ""
	}
	END {
		for (file in owner)
			if (owner[file] != "" && (owner[file] in name))
				printf "%s\t%s\t%s\n", file, owner[file], name[owner[file]]
	}
' games.txt */saves.txt) | LC_ALL=C sort > "$STAGE/APOLLO/DATA/dcsavedb.txt"
echo "Save names index: $(wc -l < "$STAGE/APOLLO/DATA/dcsavedb.txt") file names"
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
