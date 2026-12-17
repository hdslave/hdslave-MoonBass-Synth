#!/bin/sh
# The SP-16 stick ZIP: the unit build as Plugins/MoonBass.clap, and the SP-16 guide, its pictures and the licences in
# PluginDocs/hdslave MoonBass-docs/. The sp16plugins packager checks the ARM ELF and the stick's layout.
#   tools/package-sp16.sh <sp16plugins checkout> build/MoonBass-sp16.clap build/MoonBass-0.2.2-sp16.2.zip
set -eu
if [ "$#" -ne 3 ]; then
    echo "Usage: $0 <sp16plugins checkout> <unit .clap> <output.zip>" >&2
    exit 2
fi
case "$3" in
    *.zip) ;;
    *) echo "Output must have a .zip extension" >&2; exit 2 ;;
esac
repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
trap 'exit 1' HUP INT TERM
mkdir -p "$stage/docs/licenses"
cp "$2" "$stage/MoonBass.clap"
cp "$repo"/docs/control-guides/sp16/README.md "$repo"/docs/control-guides/sp16/*.png "$stage/docs/"
cp "$repo/LICENSE.txt" "$repo/THIRD_PARTY.md" "$stage/docs/"
cp "$repo"/licenses/*.txt "$stage/docs/licenses/"
cp "$repo/third_party/clap/LICENSE" "$stage/docs/licenses/MIT-CLAP.txt"
sh "$1/template/package.sh" --name "hdslave MoonBass" "$stage/MoonBass.clap" "$stage/docs" "$3"
