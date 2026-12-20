#!/usr/bin/env bash
# Builds epsydo.exe with Visual Studio from WSL2.
# Sources are staged to a native Windows build directory because MSVC cannot build directly on WSL paths.
# Uses standard environment variables:
#   VCPKG_ROOT            Path to vcpkg (auto-read from Windows user environment if unset in WSL)
#   FILAMENT_ROOT         Optional existing Filament Windows SDK (downloaded automatically if unset)
#   CMAKE                 Path to Windows cmake.exe (defaults to cmake.exe on PATH)
#   EPSYDO_BUILD_DIR      Optional Windows staging directory (defaults to %LOCALAPPDATA%\epsydo-build)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
CMAKE="${CMAKE:-$(command -v cmake.exe || true)}"
if [[ -z "$CMAKE" ]]; then
    echo "Error: cmake.exe not found on PATH. Install Windows CMake or set CMAKE=/path/to/cmake.exe." >&2
    exit 1
fi

read_win_reg_env() {
    local key="$1"
    local name="$2"
    /mnt/c/Windows/System32/reg.exe query "$key" /v "$name" 2>/dev/null < /dev/null \
        | tr -d '\r' \
        | awk -v n="$name" '$1 == n { $1=""; $2=""; sub(/^ +/, ""); print; exit }' || true
}

read_win_env() {
    local name="$1"
    local val
    val="$(read_win_reg_env 'HKCU\Environment' "$name")"
    if [[ -n "$val" ]]; then
        echo "$val"
        return
    fi
    val="$(read_win_reg_env 'HKLM\SYSTEM\CurrentControlSet\Control\Session Manager\Environment' "$name")"
    if [[ -n "$val" ]]; then
        echo "$val"
        return
    fi
    val="$(/mnt/c/Windows/System32/cmd.exe /c "echo %${name}%" 2>/dev/null < /dev/null | tr -d '\r' | tail -n 1 || true)"
    if [[ "$val" == "%${name}%" ]]; then
        echo ""
    else
        echo "$val"
    fi
}

VCPKG_ROOT_WIN="${VCPKG_ROOT:-$(read_win_env VCPKG_ROOT)}"
if [[ -z "$VCPKG_ROOT_WIN" ]]; then
    echo "Error: VCPKG_ROOT is not set in WSL or Windows environment." >&2
    exit 1
fi
VCPKG_ROOT_WIN="${VCPKG_ROOT_WIN//\\//}"

STAGE_WIN="${EPSYDO_BUILD_DIR:-}"
if [[ -z "$STAGE_WIN" ]]; then
    LOCALAPPDATA_WIN="$(read_win_env LOCALAPPDATA)"
    if [[ -z "$LOCALAPPDATA_WIN" ]]; then
        echo "Error: Could not resolve Windows LOCALAPPDATA; set EPSYDO_BUILD_DIR explicitly." >&2
        exit 1
    fi
    STAGE_WIN="${LOCALAPPDATA_WIN//\\//}/epsydo-build"
fi
STAGE="$(wslpath "$STAGE_WIN")"

if [[ -z "${VCPKG_DEFAULT_BINARY_CACHE:-}" ]]; then
    export VCPKG_DEFAULT_BINARY_CACHE="$VCPKG_ROOT_WIN/archives"
fi
export WSLENV="${WSLENV:+$WSLENV:}VCPKG_DEFAULT_BINARY_CACHE"

mkdir -p "$STAGE/source"
rsync -rt --delete \
    --exclude .git \
    --exclude build \
    --exclude build.sh \
    --exclude epsydo.exe \
    --exclude epsydo.pdb \
    --exclude epsydo.log \
    --exclude epsydo_stderr.log \
    "$HERE/" "$STAGE/source/"

# MSBuild ignores CMake OBJECT_DEPENDS on .rc files; bump staged epsydo.rc mtime when epsydo.ico is newer.
if [[ "$STAGE/source/assets/epsydo.ico" -nt "$STAGE/source/assets/epsydo.rc" ]]; then
    touch "$STAGE/source/assets/epsydo.rc"
fi

CONFIGURE_ARGS=(
    -S "$STAGE_WIN/source"
    -B "$STAGE_WIN/build"
    -A x64
    "-DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT_WIN/scripts/buildsystems/vcpkg.cmake"
    -DVCPKG_TARGET_TRIPLET=x64-windows-static
)
if [[ -n "${CMAKE_GENERATOR:-}" ]]; then
    CONFIGURE_ARGS+=(-G "$CMAKE_GENERATOR")
fi
if [[ -n "${CMAKE_GENERATOR_INSTANCE:-}" ]]; then
    CONFIGURE_ARGS+=("-DCMAKE_GENERATOR_INSTANCE=$CMAKE_GENERATOR_INSTANCE")
fi
if [[ -n "${FILAMENT_ROOT:-}" ]]; then
    CONFIGURE_ARGS+=("-DFILAMENT_ROOT=${FILAMENT_ROOT//\\//}")
fi

# Redirect stdin from /dev/null so Windows cmake.exe/vcpkg.exe do not block on WSL2 interop.
"$CMAKE" "${CONFIGURE_ARGS[@]}" < /dev/null
"$CMAKE" --build "$STAGE_WIN/build" --config Release < /dev/null

# Write to a temp file and atomically rename so epsydo.exe gets a fresh Linux inode (9P QID);
# otherwise Windows' WSL2 p9rdr.sys can keep executing a stale cached PE image section!
cp "$STAGE/build/Release/epsydo.exe" "$HERE/epsydo.exe.tmp"
mv -f "$HERE/epsydo.exe.tmp" "$HERE/epsydo.exe"
if [[ -f "$STAGE/build/Release/epsydo.pdb" ]]; then
    cp "$STAGE/build/Release/epsydo.pdb" "$HERE/epsydo.pdb.tmp"
    mv -f "$HERE/epsydo.pdb.tmp" "$HERE/epsydo.pdb"
fi
echo "Built: $HERE/epsydo.exe"
