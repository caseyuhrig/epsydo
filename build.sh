#!/usr/bin/env bash
# Builds epsydo.exe with Visual Studio from WSL2.
# Sources are staged to a native Windows build directory because MSVC cannot build directly on WSL paths.
# Uses standard environment variables:
#   VCPKG_ROOT            Path to vcpkg (auto-read from Windows user environment if unset in WSL)
#   FILAMENT_ROOT         Optional existing Filament Windows SDK (downloaded automatically if unset)
#   CMAKE                 Path to Windows cmake.exe (defaults to cmake.exe on PATH)
#   EPSYDO_BUILD_DIR      Optional Windows staging directory (defaults to %LOCALAPPDATA%\epsydo-build)
# Usage:
#   ./build.sh                Build epsydo.exe (fast incremental build)
#   ./build.sh --test         Build and run the data-safety tests instead
#   ./build.sh --reconfigure  Force CMake + vcpkg reconfigure before building
set -euo pipefail

RUN_TESTS=0
FORCE_CONFIGURE=0
for arg in "$@"; do
    case "$arg" in
        --test) RUN_TESTS=1 ;;
        --reconfigure) FORCE_CONFIGURE=1 ;;
        *) echo "Usage: $0 [--test] [--reconfigure]" >&2; exit 2 ;;
    esac
done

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

# MSBuild ignores CMake OBJECT_DEPENDS on .rc files; bump staged epsydo.rc mtime when any .ico is newer.
if [[ -n "$(find "$STAGE/source/assets" -type f -name '*.ico' -newer "$STAGE/source/assets/epsydo.rc" 2>/dev/null)" ]]; then
    touch "$STAGE/source/assets/epsydo.rc"
fi

# MSBuild's CL.read.1.tlog can omit staged project headers under source/src/, so header edits
# (e.g. struct layout changes) could otherwise leave stale .obj files behind.
# Compute exact transitive local #include dependencies and invalidate ONLY the affected .obj files.
if command -v python3 >/dev/null 2>&1; then
    python3 - "$STAGE" "$RUN_TESTS" <<'PY'
import os, re, sys

stage = sys.argv[1]
run_tests = sys.argv[2] == "1"
src_root = os.path.join(stage, "source", "src")
tests_root = os.path.join(stage, "source", "tests")
include_re = re.compile(r'^\s*#\s*include\s+"([^"]+)"')

# Map file path -> mtime and direct local includes
direct_includes = {}
mtimes = {}
cpp_by_stem = {}

def resolve_include(from_file, inc):
    cand = os.path.normpath(os.path.join(os.path.dirname(from_file), inc))
    if os.path.isfile(cand):
        return cand
    cand2 = os.path.normpath(os.path.join(src_root, inc))
    if os.path.isfile(cand2):
        return cand2
    return None

for root_dir in (src_root, tests_root):
    if not os.path.isdir(root_dir):
        continue
    for dp, _, fns in os.walk(root_dir):
        for fn in fns:
            ext = os.path.splitext(fn)[1].lower()
            if ext not in (".h", ".hpp", ".cpp", ".c", ".cc", ".inl"):
                continue
            p = os.path.normpath(os.path.join(dp, fn))
            try:
                mtimes[p] = os.path.getmtime(p)
            except OSError:
                continue
            incs = []
            try:
                with open(p, "r", encoding="utf-8", errors="ignore") as f:
                    for line in f:
                        m = include_re.match(line)
                        if m:
                            r = resolve_include(p, m.group(1))
                            if r is not None:
                                incs.append(r)
            except OSError:
                pass
            direct_includes[p] = incs
            if ext in (".cpp", ".c", ".cc"):
                stem = os.path.splitext(fn)[0].lower()
                cpp_by_stem.setdefault(stem, []).append(p)

max_dep_cache = {}
def max_dep_mtime(path, visiting=None):
    if path in max_dep_cache:
        return max_dep_cache[path]
    if visiting is None:
        visiting = set()
    if path in visiting:
        return mtimes.get(path, 0.0)
    visiting.add(path)
    best = mtimes.get(path, 0.0)
    for inc in direct_includes.get(path, ()):
        t = max_dep_mtime(inc, visiting)
        if t > best:
            best = t
    visiting.remove(path)
    max_dep_cache[path] = best
    return best

targets = ["epsydo_tests"] if run_tests else ["epsydo"]
for target in targets:
    obj_dir = os.path.join(stage, "build", f"{target}.dir", "Release")
    if not os.path.isdir(obj_dir):
        continue
    removed = []
    for dp, _, fns in os.walk(obj_dir):
        for fn in fns:
            if not fn.lower().endswith(".obj"):
                continue
            stem = os.path.splitext(fn)[0].lower()
            cpps = cpp_by_stem.get(stem)
            if not cpps:
                continue
            obj_path = os.path.join(dp, fn)
            try:
                obj_mtime = os.path.getmtime(obj_path)
            except OSError:
                continue
            newest = max(max_dep_mtime(c) for c in cpps)
            if newest >= obj_mtime:
                try:
                    os.remove(obj_path)
                    removed.append(fn)
                except OSError:
                    pass
    if removed:
        sample = ", ".join(sorted(removed)[:5])
        suffix = f" (+{len(removed) - 5} more)" if len(removed) > 5 else ""
        print(f"Invalidated {len(removed)} stale {target} .obj file(s): {sample}{suffix}")
PY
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

# Skip redundant CMake + vcpkg configure when CMakeCache.txt is up-to-date.
STAMP_FILE="$STAGE/build/.configure_stamp"
CONFIG_SIG="${CONFIGURE_ARGS[*]}"
NEED_CONFIGURE="$FORCE_CONFIGURE"
if [[ ! -f "$STAGE/build/CMakeCache.txt" || ! -f "$STAMP_FILE" ]]; then
    NEED_CONFIGURE=1
elif [[ "$(cat "$STAMP_FILE" 2>/dev/null || true)" != "$CONFIG_SIG" ]]; then
    NEED_CONFIGURE=1
elif [[ "$STAGE/source/CMakeLists.txt" -nt "$STAMP_FILE" ]]; then
    NEED_CONFIGURE=1
elif [[ -f "$STAGE/source/vcpkg.json" && "$STAGE/source/vcpkg.json" -nt "$STAMP_FILE" ]]; then
    NEED_CONFIGURE=1
fi

if [[ "$NEED_CONFIGURE" == 1 ]]; then
    # Redirect stdin from /dev/null so Windows cmake.exe/vcpkg.exe do not block on WSL2 interop.
    "$CMAKE" "${CONFIGURE_ARGS[@]}" < /dev/null
    printf '%s' "$CONFIG_SIG" > "$STAMP_FILE"
fi

if [[ "$RUN_TESTS" == 1 ]]; then
    "$CMAKE" --build "$STAGE_WIN/build" --config Release --target epsydo_tests --parallel -- /m /nologo /v:minimal < /dev/null
    # WSL paths have no Recycle Bin, which makes them a safe place to test that case.
    NO_BIN_DIR="$(mktemp -d)"
    TEST_TMP="$(mktemp -d "$STAGE/test-tmp.XXXXXX")"
    trap 'rm -rf "$NO_BIN_DIR" "$TEST_TMP"' EXIT
    export EPSYDO_TEST_NO_BIN_DIR="$(wslpath -w "$NO_BIN_DIR")"
    export TMP="$(wslpath -w "$TEST_TMP")"
    export WSLENV="$WSLENV:EPSYDO_TEST_NO_BIN_DIR:TMP"
    "$STAGE/build/Release/epsydo_tests.exe" < /dev/null
    exit
fi

"$CMAKE" --build "$STAGE_WIN/build" --config Release --target epsydo --parallel -- /m /nologo /v:minimal < /dev/null

# Write to a temp file and atomically rename so epsydo.exe gets a fresh Linux inode (9P QID);
# otherwise Windows' WSL2 p9rdr.sys can keep executing a stale cached PE image section!
cp "$STAGE/build/Release/epsydo.exe" "$HERE/epsydo.exe.tmp"
mv -f "$HERE/epsydo.exe.tmp" "$HERE/epsydo.exe"
if [[ -f "$STAGE/build/Release/epsydo.pdb" ]]; then
    cp "$STAGE/build/Release/epsydo.pdb" "$HERE/epsydo.pdb.tmp"
    mv -f "$HERE/epsydo.pdb.tmp" "$HERE/epsydo.pdb"
fi
echo "Built: $HERE/epsydo.exe"
