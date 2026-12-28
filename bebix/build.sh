
#!/usr/bin/env bash

set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILES="$ROOT/bebix/profiles"
JOBS="${JOBS:-$(nproc)}"

cd "$ROOT"

for cmd in fzf scons; do
    if ! command -v "$cmd" &>/dev/null; then
        echo "Error: $cmd is not installed."
        exit 1
    fi
done

build() {
    local profile="$1"
    local -a ninja_args=()
    local -a platform_args=()
    local PATH="$PATH"

    if [[ "$profile" == "web_release" ]]; then
        platform_args+=(
            "platform=web"
            "target=template_release"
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
        if [[ ":$PATH:" != *":/usr/lib/ccache/bin:"* ]]; then
            export PATH="/usr/lib/ccache/bin:$PATH"
        fi

        echo "Compiler cache: ccache (PATH wrapper)"
    else
        echo "Compiler cache: Disabled"
    fi

    if command -v ninja &>/dev/null &&
       [[ "${USE_NINJA:-1}" == "1" ]]; then
        ninja_args+=(
            "ninja=yes"
            "ninja_auto_run=yes"
            "ninja_file=build.$profile.ninja"
        )
        echo "Build backend: Ninja"
    else
        ninja_args+=("ninja=no")
        echo "Build backend: SCons"
    fi

    echo

    scons \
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

case "$selection" in
    "All")
        build_all
        ;;
    "Release Templates - All")
        build_release_templates
        ;;
    "Editor")
        build editor
        ;;
    "Release Template - Linux")
        build linux_release
        ;;
    "Release Template - Windows")
        build windows_release
        ;;
    "Release Template - Web")
        build web_release
        ;;
    "Exit")
        exit 0
        ;;
esac

echo
echo "Bebix build completed successfully."
echo "Output directory: $ROOT/bin/"
