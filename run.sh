#!/bin/sh
set -eu

cd "$(dirname "$0")"
if ! docker info >/dev/null 2>&1; then
    echo 'Start Docker Desktop or Docker Engine and run this command again.' >&2
    exit 1
fi

image=$(cat image.id)
installed=$(docker image inspect --format '{{.Id}}' "$image" 2>/dev/null || true)
if [ "$installed" != "$image" ]; then
    docker image load --input image.tar.gz
fi
exec docker run --rm --init --pull=never --network=none "$image"
