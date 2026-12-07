#!/bin/sh
# Build gcsh.dol in the libogc2 container (needs docker or podman). Usage: ./build.sh [make-args]
set -e
cd "$(dirname "$0")"
IMAGE=${IMAGE:-ghcr.io/extremscorner/libogc2:latest}
if command -v docker >/dev/null 2>&1; then RT=docker; VOL="$PWD:/src"
elif command -v podman >/dev/null 2>&1; then RT=podman; VOL="$PWD:/src:Z"
else echo "Install docker or podman (the toolchain runs in the $IMAGE image)." >&2; exit 1; fi
run() { $RT run --rm -v "$VOL" -w /src "$IMAGE" make "$@"; }
case " $* " in
*" EP="*) run "$@" ;;
*) for ep in 4 5 6; do run EP=$ep "$@"; done ;;
esac
