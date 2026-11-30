#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"

if [[ "$(uname -s)" != Darwin ]]; then
  echo "Run this script in macOS Terminal." >&2
  exit 1
fi
if ! xcode-select -p >/dev/null 2>&1; then
  echo "Run xcode-select --install, then retry after installation." >&2
  exit 1
fi
if ! command -v brew >/dev/null 2>&1; then
  for brew_bin in /opt/homebrew/bin/brew /usr/local/bin/brew; do
    if [[ -x "$brew_bin" ]]; then
      eval "$("$brew_bin" shellenv)"
      break
    fi
  done
fi
if ! command -v brew >/dev/null 2>&1; then
  echo "Install Homebrew from https://brew.sh/ and retry." >&2
  exit 1
fi

brew install cmake ninja hidapi openssl@3 zlib libarchive
if [[ -z "${BSKJ_QT_PREFIX:-}" ]]; then
  brew install qt
fi
qt_prefix="${BSKJ_QT_PREFIX:-$(brew --prefix qt)}"
[[ "$(uname -m)" == arm64 ]] || { echo "Apple Silicon runner required" >&2; exit 1; }
build="build-mac-$(uname -m)"
cmake -S src -B "$build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DSTUDIO_BRAND=BSKJ -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0 \
  "-DCMAKE_PREFIX_PATH=$qt_prefix;$(brew --prefix hidapi);$(brew --prefix libarchive)" \
  "-DOPENSSL_ROOT_DIR=$(brew --prefix openssl@3)" \
  "-DZLIB_ROOT=$(brew --prefix zlib)" \
  "-DOTA_PUBLIC_KEY_FILE=${OTA_PUBLIC_KEY_FILE:-}"
cmake --build "$build" --parallel
ctest --test-dir "$build" --output-on-failure

mkdir -p dist
stage="$(mktemp -d "$PWD/dist/mac.XXXXXX")"
app="$stage/BSKJCharger.app"
ditto "$build/BSKJCharger.app" "$app"
bin="$app/Contents/MacOS"
ditto src/resources/firmware-catalog "$app/Contents/Resources/firmware-catalog"
cp "$build/ChargeStudioMcp" "$bin/ChargeStudioMcp"
"$qt_prefix/bin/macdeployqt" "$app" "-executable=$bin/ChargeStudioMcp" -no-codesign
codesign --force --deep --sign - "$app"
codesign --verify --deep --strict "$app"
otool -L "$bin/BSKJCharger" "$bin/ChargeStudioMcp"
"$bin/BSKJCharger" --smoke-test
ditto -c -k --sequesterRsrc --keepParent "$app" "$stage/BSKJCharger-Mac-Demo-$(uname -m).zip"
echo "Delivery ZIP: $stage/BSKJCharger-Mac-Demo-$(uname -m).zip"
if [[ -z "${CI:-}" ]]; then open "$stage"; fi
