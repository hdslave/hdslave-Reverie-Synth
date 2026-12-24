#!/bin/sh
set -eu

if [ "$#" -ne 3 ]; then
    echo "Usage: $0 <sp16plugins checkout> <built SP-16 CLAP> <output ZIP>" >&2
    exit 2
fi
case "$(basename -- "$3")" in
    Reverie-*-SP-16.zip) ;;
    *) echo "Name the ZIP Reverie-<version>-SP-16.zip" >&2; exit 2 ;;
esac

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
trap 'exit 1' HUP INT TERM
mkdir -p "$stage/docs/licenses" "$stage/docs/control-guides"

# The guide for this device alone: the repository README also covers the other editions and how to build them.
sed -e 's@](\.\./LICENSE\.txt)@](licenses/LICENSE-hdslave-plugin.txt)@g' "$repo/docs/sp16-guide.md" > "$stage/docs/README.md"
cp -R "$repo/docs/control-guides/sp16" "$stage/docs/control-guides/"
sed -e 's@\[Back to the project README\](\.\./\.\./\.\./README\.md)@[Back to the guide](../../README.md)@' \
    "$repo/docs/control-guides/sp16/README.md" > "$stage/docs/control-guides/sp16/README.md"

cp "$2" "$stage/Reverie.clap"
# licenses/MIT-melodee-screen.txt covers a header that the SP-16 build does not compile.
for license in GCC-runtime-exception GPL-3.0 MIT-freesp16-sdk MIT-sp16plugins OFL-barlow; do
    cp "$repo/licenses/$license.txt" "$stage/docs/licenses/"
done
cp "$repo/LICENSE.txt" "$stage/docs/licenses/LICENSE-hdslave-plugin.txt"
cp "$repo/third_party/clap/LICENSE" "$stage/docs/licenses/MIT-CLAP.txt"

cat > "$stage/docs/INSTALL.txt" <<'EOF'
hdslave Reverie for the SP-16

1. Unzip this file on your computer.
2. On the USB stick you start DriftOS from, open the Plugins folder. If the
   stick has none, make it at the root of the stick.
3. Drag these two into the Plugins folder:
     Reverie.clap
     Reverie   (a folder: this file, the guide and the licenses are in it)
   If the computer asks, replace the older copies of these two.
4. Eject the stick before you pull it out.

In DriftOS, choose Track Type > Plugin > Select Plugin > hdslave Reverie, then
Open UI. README.md is the guide.

Older releases kept the guide in PluginDocs/hdslave Reverie-docs on the
stick. You can delete that folder.
EOF

sh "$1/template/package.sh" "$stage/Reverie.clap" "$stage/docs" "$3"
