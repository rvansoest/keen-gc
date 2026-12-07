#!/bin/sh
# Builds the three games and puts them on an SD card in the Swiss/Dolphin Depot layout:
#   ./deploy.sh /path/to/sd   ->  <sd>/apps/keen4|keen5|keen6/default.dol + opening.bnr
# The game files are NOT included: copy your own (EGAGRAPH.CKn, GAMEMAPS.CKn, AUDIO.CKn, ... plus the
# Omnispeak files from omnispeak/data/keenN/) into the same folder as default.dol.
set -e
cd "$(dirname "$0")"
./build.sh -j8
for ep in 4 5 6; do
	[ -f banners/keen$ep.bnr ] || { mkdir -p banners; python3 tools/mkbanner.py make $ep banners/keen$ep.bnr; }
done
if [ -n "$1" ]; then
	for ep in 4 5 6; do
		mkdir -p "$1/apps/keen$ep"
		cp -v keen$ep.dol "$1/apps/keen$ep/default.dol"
		cp -v banners/keen$ep.bnr "$1/apps/keen$ep/opening.bnr"
	done
	sync
else
	echo "Built keen4.dol keen5.dol keen6.dol; on the SD: apps/keenN/default.dol + opening.bnr (banners/keenN.bnr)"
fi
