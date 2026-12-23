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
Unzip this archive at the root of the USB stick you use to start the SP-16 app.
The shared plug-in file is Plugins/Reverie.clap.
EOF

sh "$1/template/package.sh" --name "hdslave Reverie" "$stage/Reverie.clap" "$stage/docs" "$3"
