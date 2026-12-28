#!/bin/bash
set -euo pipefail

usage() {
  echo "Uzycie: $0 [--upload --port /dev/ttyUSB0]" >&2
  exit 2
}

port=""
upload=false
while [ $# -gt 0 ]; do
  case "$1" in
    --upload) upload=true; shift ;;
    --port) [ $# -ge 2 ] || usage; port="$2"; shift 2 ;;
    *) usage ;;
  esac
done
if $upload && [ -z "$port" ]; then usage; fi
if ! command -v arduino-cli >/dev/null; then
  echo "Zainstaluj arduino-cli." >&2
  exit 1
fi

repo_path="$(cd "$(dirname "$0")/.." && pwd)"
sketch_path="$repo_path/.local/sketch/Parakopter"
build_path="$repo_path/.local/firmware"
mkdir -p "$sketch_path" "$build_path"
cp "$repo_path/src/main.cpp" "$sketch_path/Parakopter.ino"
cp "$repo_path/lib/S107Controller/S107Controller.h" "$sketch_path"

fqbn='esp32:esp32:esp32:UploadSpeed=115200,FlashFreq=40,FlashMode=dio,FlashSize=4M,PartitionScheme=default,PSRAM=disabled'
arduino-cli compile --fqbn "$fqbn" --build-path "$build_path" "$sketch_path"
if $upload; then
  arduino-cli upload --fqbn "$fqbn" --port "$port" --input-dir "$build_path" "$sketch_path"
fi
