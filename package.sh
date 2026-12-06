#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"
case "${1:-}" in
    arm64|amd64) arch="$1" ;;
    *) echo "Usage: $0 arm64|amd64" >&2; exit 2 ;;
esac

name="thermometer-qemu-1.1.0-$arch"
tag="thermometer-qemu:1.1.0-$arch"
out="$PWD/dist"
mkdir -p "$out"
if [ -e "$out/$name.zip" ]; then
    echo "$out/$name.zip already exists." >&2
    exit 1
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/$name"

docker buildx build --platform "linux/$arch" --load -t "$tag" .
docker image inspect --format '{{.Id}}' "$tag" > "$work/$name/image.id"
docker image save "$tag" | gzip -c > "$work/$name/image.tar.gz"
cp README.md THIRD-PARTY.md run.sh run.cmd "$work/$name/"
docker run --rm --pull=never --network=none --platform "linux/$arch" --entrypoint cat     "$tag" /lib/apk/db/installed > "$work/$name/host-installed-packages.txt"
docker run --rm --pull=never --network=none --platform "linux/$arch" --entrypoint cat     "$tag" /demo/vm/guest-installed-packages.txt > "$work/$name/guest-installed-packages.txt"
docker run --rm --init --pull=never --network=none --platform "linux/$arch" "$tag"     | tee "$work/$name/VERIFICATION.txt"
(cd "$work" && zip -q -0 -r "$work/$name.zip" "$name")
mv "$work/$name.zip" "$out/"
printf 'Created %s\n' "$out/$name.zip"
