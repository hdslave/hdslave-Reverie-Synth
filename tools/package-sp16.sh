#!/bin/sh
set -eu

if [ "$#" -ne 3 ]; then
    echo "Usage: $0 <sp16plugins checkout> <built SP-16 CLAP> <output ZIP>" >&2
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
mkdir -p "$stage/docs/licenses" "$stage/docs/docs"
mkdir -p "$stage/docs/docs/control-guides"
cp -R "$repo/docs/control-guides/sp16" "$stage/docs/docs/control-guides/"
# Keep user documentation local. Source links in the software map open the release branch.
source_url=https://github.com/hdslave/hdslave-Reverie-Synth/blob/sp16-screen
sed -e "s@](\.\./@]($source_url/@g" \
    -e "s@]($source_url/README\.md@](../README.md@g" \
    "$repo/docs/sp16-software-map.md" > "$stage/docs/docs/sp16-software-map.md"
cp "$repo/docs/reverie-pages.gif" "$stage/docs/docs/"

cp "$2" "$stage/Reverie.clap"
sed 's@](LICENSE.txt)@](licenses/LICENSE-hdslave-plugin.txt)@g' "$repo/README.md" > "$stage/docs/README.md"
cp "$repo"/licenses/*.txt "$stage/docs/licenses/"
cp "$repo/LICENSE.txt" "$stage/docs/licenses/LICENSE-hdslave-plugin.txt"
cp "$repo/third_party/clap/LICENSE" "$stage/docs/licenses/MIT-CLAP.txt"

cat > "$stage/docs/INSTALL.txt" <<'EOF'
Unzip this archive at the root of the USB stick you use to start the SP-16 app.
The shared plug-in file is Plugins/Reverie.clap.
EOF

sh "$1/template/package.sh" --name "hdslave Reverie" "$stage/Reverie.clap" "$stage/docs" "$3"
