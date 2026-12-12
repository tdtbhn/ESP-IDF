#!/usr/bin/env bash
# Wrapper to package a firmware release for this example (soundbox)
set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" &>/dev/null && pwd)
PROJECT_DIR="$SCRIPT_DIR"
BUILD_DIR=${BUILD_DIR:-"$PROJECT_DIR/build"}
OUT_DIR=${OUT_DIR:-"$PROJECT_DIR/release"}
# Set ZIP_FLAG=1 to also create a zip archive
ZIP_FLAG=${ZIP_FLAG:-}

export PROJECT_DIR BUILD_DIR OUT_DIR ZIP_FLAG

RELEASE_SH="$SCRIPT_DIR/../../tools/release/package_release.sh"
if [[ ! -f "$RELEASE_SH" ]]; then
  echo "Release script not found: $RELEASE_SH" >&2
  exit 1
fi

exec "$RELEASE_SH"
