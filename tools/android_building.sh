#!/bin/bash
# Keep the updater executable for incremental/repeated packaging.
set -euo pipefail
if [ "$#" -ne 3 ] || [[ ! "$3" =~ ^[A-Za-z0-9_.-]+$ ]]; then
    echo "Usage: $0 SOURCE_DIR OUTPUT_DIR DEVICE_OR_ABI" >&2
    exit 2
fi
AROMA_LOCAL_PATH=$(cd "$1" && pwd)
mkdir -p "$2"
AROMA_OUT_PATH=$(cd "$2" && pwd)
AROMA_BINARY="$AROMA_OUT_PATH/aroma_filemanager"
AROMA_ZIP_FILE="$AROMA_OUT_PATH/aromafm_$3.zip"
if [ ! -x "$AROMA_BINARY" ]; then
    echo "0"
    exit 1
fi
STAGING=$(mktemp -d "$AROMA_OUT_PATH/.aromafm-zip.XXXXXX")
trap 'rm -rf "$STAGING"' EXIT
cp -R "$AROMA_LOCAL_PATH/assets/assets" "$STAGING/assets"
mkdir -p "$STAGING/META-INF/com/google/android"
cp "$AROMA_BINARY" "$STAGING/META-INF/com/google/android/update-binary"
chmod 755 "$STAGING/META-INF/com/google/android/update-binary"
# Some recoveries require this entry before accepting a legacy updater ZIP.
printf '# AROMA runs via update-binary; no partitions are flashed.\n' > "$STAGING/META-INF/com/google/android/updater-script"
(cd "$STAGING" && zip -r9q "$STAGING/package.zip" assets META-INF)
mv -f "$STAGING/package.zip" "$AROMA_ZIP_FILE"
echo 1
