#!/bin/sh
# Downloads the graphics library into vendor/ and checks it is the expected file.
set -eu
cd "$(dirname "$0")/.."
url=https://github.com/gfx-rs/wgpu-native/releases/download/v29.0.1.1/wgpu-linux-x86_64-release.zip
sum=95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a
zip=$(mktemp)
trap 'rm -f "$zip"' EXIT
curl -fsSL -o "$zip" "$url"
echo "$sum  $zip" | sha256sum -c - >/dev/null
rm -rf vendor && mkdir vendor
unzip -q "$zip" 'include/*' lib/libwgpu_native.a -d vendor
echo "Ready. Now run: blood build pocketlux.main -o pocketlux"
