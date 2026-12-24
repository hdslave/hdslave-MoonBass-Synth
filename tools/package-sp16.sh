#!/bin/sh
# The SP-16 release ZIP, whose contents are dragged into the stick's Plugins folder: the unit build as MoonBass.clap, and
# the SP-16 guide, its pictures and the licences in MoonBass/docs/. The sp16plugins packager checks the ARM ELF.
#   tools/package-sp16.sh <sp16plugins checkout> [<unit .clap> [<output.zip>]]
# Without them: build/MoonBass-sp16.clap, into build/MoonBass-<version>-SP-16.zip.
set -eu
if [ "$#" -lt 1 ] || [ "$#" -gt 3 ]; then
    echo "Usage: $0 <sp16plugins checkout> [<unit .clap> [<output.zip>]]" >&2
    exit 2
fi
repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
version=$(sed -n 's/^SP16_VERSION := //p' "$repo/Makefile")
clap=${2:-$repo/build/MoonBass-sp16.clap}
out=${3:-$repo/build/MoonBass-$version-SP-16.zip}
if [ "$(basename -- "$out")" != "MoonBass-$version-SP-16.zip" ]; then
    echo "Name the ZIP MoonBass-$version-SP-16.zip" >&2
    exit 2
fi
guide=$repo/docs/control-guides/sp16
LC_ALL=C grep -aFq "$version" "$clap" || { echo "$clap is not version $version: build it again" >&2; exit 1; }
grep -Fq "$version" "$guide/README.md" || { echo "The SP-16 guide does not say $version" >&2; exit 1; }
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
trap 'exit 1' HUP INT TERM
mkdir -p "$stage/docs/licenses"
cp "$clap" "$stage/MoonBass.clap"
cp "$guide/README.md" "$guide"/*.png "$stage/docs/"
cp "$repo/LICENSE.txt" "$stage/docs/"
cp "$repo"/licenses/*.txt "$stage/docs/licenses/"
cp "$repo/third_party/clap/LICENSE" "$stage/docs/licenses/MIT-CLAP.txt"
# The unit's build has no Melodee page: its header's notice and licence, and that page's font, stay out.
rm "$stage/docs/licenses/MIT-melodee-screen.txt" "$stage/docs/licenses/OFL-departure-mono.txt"
awk '/^- \*\*(Melodee|Departure Mono)/ { skip = 1; next } /^- / { skip = 0 } ! skip' "$repo/THIRD_PARTY.md" \
    | sed 's| (in the SP-16 ZIP: `licenses/MIT-CLAP.txt`)||; s|third_party/clap/LICENSE|licenses/MIT-CLAP.txt|g' > "$stage/docs/THIRD_PARTY.md"
# Nothing of another device's (SPEC 2.5): not in the binary, not in the text.
if LC_ALL=C grep -aEq 'melodee\.screen|sample\.screen|pad_layout' "$stage/MoonBass.clap" \
    || LC_ALL=C grep -aiE 'mpc|melodee|akai' "$stage"/docs/*.md "$stage"/docs/*.txt; then
    echo "The SP-16 ZIP would carry another device's screen or text" >&2
    exit 1
fi
sh "$1/template/package.sh" "$stage/MoonBass.clap" "$stage/docs" "$out"
