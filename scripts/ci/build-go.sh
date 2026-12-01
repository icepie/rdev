#!/usr/bin/env bash
# Build one rdev Go binary with the repository's size-optimized release flags.
#
#   build-go.sh <package> <output> [extra ldflags]
#
# RDEV_LDFLAGS is the shared linker flag set (CI sets -s -w -buildid= -X main.version=…);
# extra flags such as -checklinkname=0 are appended for the platforms that need them.
# GOOS/GOARCH/CGO_ENABLED/CC/GOROOT and PATH are inherited, so the go-win7 and Android
# toolchains keep working unchanged.
#
# UPX is intentionally not used: size reduction relies on compiler/linker flags
# (-trimpath, -buildvcs=false, -gcflags="all=-l", -ldflags="-s -w -buildid=") so
# binaries keep valid OS signatures, PT_INTERP on Android, and clean AV reputation.
set -euo pipefail

package=${1:?usage: build-go.sh <package> <output> [extra ldflags]}
output=${2:?usage: build-go.sh <package> <output> [extra ldflags]}
extra=${3:-}

: "${RDEV_LDFLAGS:=-s -w -buildid=}"
: "${RDEV_GCFLAGS:=all=-l}"
go_bin=${GO:-go}

mkdir -p "$(dirname "$output")"
rm -f "$output"

# shellcheck disable=SC2086 # the ldflags string is intentionally word-split
"$go_bin" build -trimpath -buildvcs=false -gcflags="$RDEV_GCFLAGS" -ldflags "$RDEV_LDFLAGS $extra" -o "$output" "$package"

ls -l "$output"
