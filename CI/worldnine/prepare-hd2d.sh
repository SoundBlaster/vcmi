#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/../.."
renderer=client/lib/hd2d
base=83cf420c4d8010a26a351cf393006b01301e4ea5
# Tree of the local WorldNine renderer commit f54d886.
expected=d7671992a020b3c4513274a77d626872cdb038b2
url=$(git config -f .gitmodules --get submodule.client/lib/hd2d.url)

shopt -s nullglob dotglob
contents=("$renderer"/*)
if [[ -L "$renderer" || -f "$renderer" || ${#contents[@]} -gt 0 ]]; then
	echo "Expected an empty $renderer in a checkout without recursive submodules" >&2
	exit 1
fi

git init -q "$renderer"
git -C "$renderer" config core.autocrlf false
git -C "$renderer" fetch --no-tags --depth=1 "$url" "$base"
git -C "$renderer" checkout --detach "$base"
git -C "$renderer" apply --index --binary ../../../CI/worldnine/hd2d.patch
if [[ "$(git -C "$renderer" write-tree)" != "$expected" ]]; then
	echo "WorldNine renderer tree mismatch" >&2
	exit 1
fi

for header in "$renderer"/khronos/{GLES3/gl32,KHR/khrplatform}.h; do
	sed -n '/^\/\*$/,/^\*\/$/p; /^\*\/$/q' "$header"
done > "$renderer/Khronos.txt"
