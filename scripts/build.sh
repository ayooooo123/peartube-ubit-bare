#!/usr/bin/env sh
# Cross-compile and stage prebuilds/<target>/peartube-ubit-bare.bare.
#
# Usage:
#   sh scripts/build.sh <darwin-arm64|ios-arm64|ios-arm64-simulator|linux-x64|linux-arm64|android-arm64>
set -eu

usage='usage: sh scripts/build.sh <darwin-arm64|ios-arm64|ios-arm64-simulator|linux-x64|linux-arm64|android-arm64>'
target=${1:?$usage}
repo=$(cd "$(dirname "$0")/.." && pwd)
name='peartube-ubit-bare.bare'

host_os=$(uname -s)
host_arch=$(uname -m)

env_name() { printf '%s' "$1" | tr '-' '_'; }
var_name() { printf '%s' "$1" | tr 'a-z-' 'A-Z_'; }

case "$target" in
  darwin-arm64)
    [ "$host_os" = "Darwin" ] || { echo "error: $target requires macOS" >&2; exit 1; }
    triple=aarch64-apple-darwin
    c_compiler=$(xcrun --find clang 2>/dev/null || command -v clang)
    cxx_compiler=$(xcrun --find clang++ 2>/dev/null || command -v clang++)
    export MACOSX_DEPLOYMENT_TARGET=13.0
    set -- -DCMAKE_SYSTEM_NAME=Darwin -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 "-DCMAKE_C_COMPILER=$c_compiler" "-DCMAKE_CXX_COMPILER=$cxx_compiler"
    ;;

  ios-arm64)
    [ "$host_os" = "Darwin" ] || { echo "error: $target requires macOS" >&2; exit 1; }
    triple=aarch64-apple-ios
    sdk_path=$(xcrun --sdk iphoneos --show-sdk-path)
    c_compiler=$(xcrun --sdk iphoneos --find clang)
    cxx_compiler=$(xcrun --sdk iphoneos --find clang++)
    export IPHONEOS_DEPLOYMENT_TARGET=17.0
    set -- -DCMAKE_SYSTEM_NAME=iOS "-DCMAKE_OSX_SYSROOT=$sdk_path" -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 "-DCMAKE_C_COMPILER=$c_compiler" "-DCMAKE_CXX_COMPILER=$cxx_compiler"
    ;;

  ios-arm64-simulator)
    [ "$host_os" = "Darwin" ] || { echo "error: $target requires macOS" >&2; exit 1; }
    triple=aarch64-apple-ios-sim
    sdk_path=$(xcrun --sdk iphonesimulator --show-sdk-path)
    c_compiler=$(xcrun --sdk iphonesimulator --find clang)
    cxx_compiler=$(xcrun --sdk iphonesimulator --find clang++)
    export IPHONEOS_DEPLOYMENT_TARGET=17.0
    set -- -DCMAKE_SYSTEM_NAME=iOS "-DCMAKE_OSX_SYSROOT=$sdk_path" -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 "-DCMAKE_C_COMPILER=$c_compiler" "-DCMAKE_CXX_COMPILER=$cxx_compiler"
    ;;

  linux-x64)
    triple=x86_64-unknown-linux-gnu
    c_compiler=$(command -v gcc || command -v cc)
    cxx_compiler=$(command -v g++ || command -v c++)
    set -- -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=x86_64 "-DCMAKE_C_COMPILER=$c_compiler" "-DCMAKE_CXX_COMPILER=$cxx_compiler"
    ;;

  linux-arm64)
    triple=aarch64-unknown-linux-gnu
    c_compiler=$(command -v gcc || command -v cc)
    cxx_compiler=$(command -v g++ || command -v c++)
    set -- -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 "-DCMAKE_C_COMPILER=$c_compiler" "-DCMAKE_CXX_COMPILER=$cxx_compiler"
    ;;

  android-arm64)
    triple=aarch64-linux-android
    api=${ANDROID_API:-29}
    ndk=${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}
    if [ -z "$ndk" ]; then
      case "$host_os" in
        Darwin) default_sdk="$HOME/Library/Android/sdk" ;;
        *)      default_sdk="$HOME/Android/Sdk" ;;
      esac
      sdk=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$default_sdk}}
      if [ -d "$sdk/ndk" ]; then
        ndk=$(ls -d "$sdk"/ndk/* 2>/dev/null | sort -V | tail -n 1 || true)
      fi
    fi
    if [ -z "$ndk" ] || [ ! -f "$ndk/build/cmake/android.toolchain.cmake" ]; then
      echo "error: Android NDK not found; set ANDROID_NDK_HOME" >&2
      exit 1
    fi
    ndk_prebuilt=$(ls -d "$ndk"/toolchains/llvm/prebuilt/* 2>/dev/null | head -n 1 || true)
    c_compiler="$ndk_prebuilt/bin/aarch64-linux-android${api}-clang"
    cxx_compiler="${c_compiler}++"
    [ -x "$c_compiler" ] || { echo "error: NDK clang not found at $c_compiler" >&2; exit 1; }

    t_env=$(env_name "$triple")
    export "CARGO_TARGET_$(var_name "$triple")_LINKER=$c_compiler"
    export "CC_$t_env=$c_compiler"
    export "CXX_$t_env=$cxx_compiler"
    export "AR_$t_env=$ndk_prebuilt/bin/llvm-ar"

    set -- \
      "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake" \
      -DANDROID_ABI=arm64-v8a \
      "-DANDROID_PLATFORM=android-$api" \
      -DANDROID_STL=c++_shared \
      -DANDROID_ALLOW_UNDEFINED_SYMBOLS=ON \
      -DANDROID_ALLOW_UNDEFINED_VERSION_SCRIPT_SYMBOLS=ON \
      "-DCMAKE_C_COMPILER=$c_compiler" \
      "-DCMAKE_CXX_COMPILER=$cxx_compiler"
    ;;

  *)
    echo "$usage" >&2
    exit 1
    ;;
esac

cmake_prefix=${CMAKE_PREFIX_OVERRIDE:-"$repo/node_modules"}
if [ ! -d "$cmake_prefix/cmake-bare" ]; then
  npm --prefix "$repo" ci --ignore-scripts --no-audit --no-fund
fi

if command -v rustup >/dev/null 2>&1; then
  if ! rustup target list --installed | grep -qx "$triple"; then
    rustup target add "$triple"
  fi
fi

cargo_bin=${CARGO:-$(command -v cargo || echo "$HOME/.cargo/bin/cargo")}
cargo_dir=${CARGO_TARGET_DIR_OVERRIDE:-"$repo/build-$target/cargo"}
cmake_dir=${CMAKE_BUILD_DIR_OVERRIDE:-"$repo/build-$target/cmake"}

# Strip build-machine paths from panic/debug strings in published prebuilds.
us=$(printf '\037')
cargo_home=${CARGO_HOME:-$HOME/.cargo}
remap="--remap-path-prefix=$repo=."
remap="$remap${us}--remap-path-prefix=$cargo_home/registry=~/.cargo/registry"
remap="$remap${us}--remap-path-prefix=$cargo_home/git=~/.cargo/git"
remap="$remap${us}--remap-path-prefix=$HOME=~"
if [ "$target" = "android-arm64" ]; then
  export CARGO_ENCODED_RUSTFLAGS="-Clink-arg=-Wl,-z,max-page-size=16384${us}$remap"
else
  export CARGO_ENCODED_RUSTFLAGS="$remap"
fi

echo "==> [1/2] cargo build --release --target $triple ($target)"
CARGO_TARGET_DIR="$cargo_dir" "$cargo_bin" build --release \
  --manifest-path "$repo/Cargo.toml" \
  --target "$triple"

static_lib="$cargo_dir/$triple/release/libpeartube_ubit_bare_ffi.a"

echo "==> [2/2] cmake configure & build ($target)"
mkdir -p "$cmake_dir/_bare"
[ -f "$cmake_dir/_bare/package.json" ] || printf '{}\n' > "$cmake_dir/_bare/package.json"
PATH="$cmake_prefix/.bin:$PATH" cmake -S "$repo" -B "$cmake_dir" \
  -DCMAKE_BUILD_TYPE=Release \
  "-DCMAKE_PREFIX_PATH=$cmake_prefix" \
  "-DRUST_TARGET=$triple" \
  "-DRUST_TARGET_DIR=$cargo_dir" \
  "-DRUST_STATIC_LIB=$static_lib" \
  -DSKIP_CARGO_BUILD=ON \
  "$@"

cmake --build "$cmake_dir" --config Release

staged="$repo/prebuilds/$target/$name"
[ -f "$staged" ] || { echo "error: expected staged prebuild at $staged" >&2; exit 1; }

if [ "$target" = "darwin-arm64" ]; then
  strip -x "$staged"
  codesign --force --sign - "$staged"
fi

if strings "$staged" | grep -Eq '/(Users|home)/'; then
  echo "error: $staged contains a build-machine path" >&2
  exit 1
fi

echo "==> Staged $staged ($(wc -c < "$staged" | tr -d ' ') bytes)"
if command -v file >/dev/null 2>&1; then
  file "$staged"
fi
