#!/usr/bin/env bash

set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILES="$ROOT/bebix/profiles"
JOBS="${JOBS:-$(nproc)}"

cd "$ROOT"

commands=(scons)
if (( $# == 0 )); then
    commands+=(fzf)
fi
for cmd in "${commands[@]}"; do
    if ! command -v "$cmd" &>/dev/null; then
        echo "Error: $cmd is not installed."
        exit 1
    fi
done

# Render Ninja's completed-edge count without hiding compiler diagnostics.
render_progress() {
    local line done total percent filled width=28 bar empty active=0
    local progress_re='^\[([0-9]+)/([0-9]+)\] (Compiling|Archiving|Linking|Defer to SCons to build|Generating|Building|Copying|Installing|Running)( |$)'
    while IFS= read -r line || [[ -n "$line" ]]; do
        line="${line%$'\r'}"
        line="${line//$'\033[K'/}"
        line="${line//$'\033[2K'/}"
        [[ -z "$line" ]] && continue
        if [[ "$line" =~ $progress_re ]]; then
            done=${BASH_REMATCH[1]}
            total=${BASH_REMATCH[2]}
            if (( total > 0 )); then
                percent=$((done * 100 / total))
                filled=$((done * width / total))
                (( filled > width )) && filled=$width
                printf -v bar '%*s' "$filled" ''
                printf -v empty '%*s' "$((width - filled))" ''
                printf '\r\033[2KBuilding [%s%s] %3d%% (%d/%d)' "${bar// /#}" "${empty// /-}" "$percent" "$done" "$total"
                active=1
            fi
            continue
        fi
        case "$line" in
            'scons: Reading SConscript files ...'|'SCU: Generating build files...'*|'Using linker program: '*|'Building for platform '*|'Using LTO: '*|'Initializing ninja tool...'*|'SCons running in ninja mode.'*|'scons: done reading SConscript files.'|'scons: Building targets ...'|'Generating: build.'*.ninja|'ninja will be run with command line targets:'*|'Executing: '*'/ninja '*|'scons: done building targets.')
                continue ;;
        esac
        if (( active )); then
            printf '\r\033[2K'
            active=0
        fi
        printf '%s\n' "$line"
    done
    if (( active )); then printf '\n'; fi
    return 0
}

run_build() {
    local profile="$1"
    shift
    local log="$ROOT/bin/build-logs/$profile.log"
    local -a statuses
    mkdir -p "$(dirname -- "$log")" || return $?
    # Plain output for CI, redirected output, or explicit verbose mode.
    if [[ ! -t 1 || "${VERBOSE:-0}" == 1 || "${USE_NINJA:-1}" != 1 ]] || ! command -v ninja &>/dev/null; then
        "$@" 2>&1 | tee "$log"
        statuses=("${PIPESTATUS[@]}")
    else
        echo 'Preparing build...'
        NINJA_STATUS='[%f/%t] ' PYTHONUNBUFFERED=1 "$@" 2>&1 | tee "$log" | stdbuf -o0 tr '\r' '\n' | render_progress
        statuses=("${PIPESTATUS[@]}")
    fi
    local status
    for status in "${statuses[@]}"; do
        if (( status != 0 )); then
            printf 'Build failed (exit %s). Full log: %s\n' "$status" "$log" >&2
            return "$status"
        fi
    done
    echo "Build log: $log"
}

build() {
    local profile="$1"
    local -a ninja_args=()
    local -a platform_args=()
    local PATH="$PATH"
    local EM_COMPILER_WRAPPER="${EM_COMPILER_WRAPPER:-}"
    local CCACHE_DIR="${CCACHE_DIR:-$ROOT/bin/ccache}"
    local CCACHE_TEMPDIR

    if [[ "$profile" == "linux_release" ]] && command -v ld.lld &>/dev/null; then
        mkdir -p bin/thinlto-cache/linux
        platform_args+=(
            "linker=lld"
            "lto=thin"
            "linkflags=-Wl,--thinlto-cache-dir=bin/thinlto-cache/linux"
        )
    fi

    if [[ "$profile" == "web_release" ]]; then
        local -x EM_CACHE="${EM_CACHE:-$ROOT/bin/emscripten-cache}"
        mkdir -p "$EM_CACHE" bin/thinlto-cache/web

        platform_args+=(
            "platform=web"
            "target=template_release"
            "lto=thin"
            "linkflags=-Wl,--thinlto-cache-dir=bin/thinlto-cache/web"
        )
    fi

    if [[ "$profile" == "windows_release" ]]; then
        local llvm_mingw="${LLVM_MINGW_ROOT:-/opt/llvm-mingw}"

        if [[ ! -x "$llvm_mingw/bin/x86_64-w64-mingw32-clang++" ]]; then
            echo "Error: LLVM-MinGW is not installed."
            echo "Expected location: $llvm_mingw"
            return 1
        fi

        export PATH="$llvm_mingw/bin:$PATH"

        mkdir -p bin/thinlto-cache/windows

        platform_args+=(
            "lto=thin"
            "linkflags=-Wl,--thinlto-cache-dir=bin/thinlto-cache/windows"
        )

        echo "Toolchain: LLVM-MinGW"
    fi

    if [[ ! -f "$PROFILES/$profile.py" ]]; then
        echo "Error: Profile not found: $profile"
        exit 1
    fi

    echo
    echo "Building Bebix: $profile"
    echo "Parallel jobs: $JOBS"

    if command -v ccache &>/dev/null; then
        local ccache_bin
        ccache_bin="$(command -v ccache)"

        mkdir -p "$CCACHE_DIR" "$ROOT/bin/ccache-tmp"
        export CCACHE_DIR
        export CCACHE_TEMPDIR="$ROOT/bin/ccache-tmp"

        local wrapper_dir="$ROOT/bin/ccache-wrappers"
        mkdir -p "$wrapper_dir"

        local compiler
        local -a compilers=(clang clang++)
        if [[ "$profile" == "windows_release" ]]; then
            compilers+=(x86_64-w64-mingw32-clang x86_64-w64-mingw32-clang++)
        fi
        for compiler in "${compilers[@]}"; do
            if [[ ! "$wrapper_dir/$compiler" -ef "$ccache_bin" ]]; then
                ln -sf "$ccache_bin" "$wrapper_dir/$compiler"
            fi
        done

        if [[ "$profile" == "web_release" ]]; then
            export EM_COMPILER_WRAPPER="$ccache_bin"
        fi
        platform_args+=("import_env_vars=CCACHE_DIR,CCACHE_TEMPDIR,EM_COMPILER_WRAPPER")

        export PATH="$wrapper_dir:$PATH"
        echo "Compiler cache: $CCACHE_DIR"
    else
        echo "Compiler cache: Disabled"
    fi

    local -a builder=(scons)
    if command -v ninja &>/dev/null &&
       [[ "${USE_NINJA:-1}" == "1" ]]; then
        builder=(python3 bebix/ninja_build.py "$profile" "$JOBS")
        ninja_args+=(
            "ninja=yes"
            "ninja_auto_run=no"
            "bebix_ninja=yes"
            "ninja_file=build.$profile.ninja"
        )
        echo "Build backend: Ninja"
    else
        ninja_args+=("ninja=no")
        echo "Build backend: SCons"
    fi

    echo

    run_build "$profile" "${builder[@]}" \
        profile="$PROFILES/$profile.py" \
        "${platform_args[@]}" \
        "${ninja_args[@]}" \
        -j"$JOBS" || return $?

    if command -v ccache &>/dev/null; then
        echo
        ccache -s || true
    fi
}

build_release_templates() {
    build linux_release || return $?
    build windows_release || return $?
    build web_release || return $?
}

build_all() {
    build editor || return $?
    build_release_templates
}

if (( $# )); then
    selection="$1"
else
    selection="$(
        printf '%s\n' \
            "All" \
            "Editor" \
            "Release Template - Linux" \
            "Release Template - Windows" \
            "Release Template - Web" \
            "Release Templates - All" \
            "Exit" |
        fzf \
            --height=~20 \
            --layout=reverse \
            --border=rounded \
            --border-label=" Bebix Build System " \
            --prompt="Build > " \
            --pointer=">" \
            --no-multi \
            --info=hidden
    )" || exit 0
fi

case "$selection" in
    "All"|all)
        build_all
        ;;
    "Release Templates - All"|templates)
        build_release_templates
        ;;
    "Editor"|editor)
        build editor
        ;;
    "Release Template - Linux"|linux|linux_release)
        build linux_release
        ;;
    "Release Template - Windows"|windows|windows_release)
        build windows_release
        ;;
    "Release Template - Web"|web|web_release)
        build web_release
        ;;
    "Exit")
        exit 0
        ;;
    *)
        echo "Usage: $0 [all|editor|templates|linux|windows|web]" >&2
        exit 1
        ;;
esac

echo
echo "Bebix build completed successfully."
echo "Output directory: $ROOT/bin/"
