#!/usr/bin/env bash

set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILES="$ROOT/bebix/profiles"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.logicalcpu)}"

cd "$ROOT"

commands=(scons)
for cmd in "${commands[@]}"; do
    if ! command -v "$cmd" &>/dev/null; then
        echo "Error: $cmd is not installed."
        exit 1
    fi
done

compact_output=0
if [[ -t 1 && "${TERM:-dumb}" != dumb && "${VERBOSE:-0}" != 1 ]]; then
    compact_output=1
fi
panel_rows=0
build_diagnostics=

finish_progress() {
    if (( panel_rows )); then
        printf '\n'
        panel_rows=0
    fi
    if [[ -n "$build_diagnostics" ]]; then
        cat "$build_diagnostics"
        rm -f -- "$build_diagnostics"
        build_diagnostics=
    fi
}

build_notice() {
    if [[ -n "$build_diagnostics" ]]; then
        printf '%s\n' "$1" >> "$build_diagnostics"
    else
        printf '%s\n' "$1"
    fi
}

show_build_panel() {
    local details="$1" line
    local columns
    columns="$(tput cols 2>/dev/null || printf '100')"
    columns=$((columns > 1 ? columns - 1 : 99))
    if (( panel_rows )); then
        printf '\r\033[%dA' "$panel_rows"
    else
        printf '\n'
    fi
    panel_rows=0
    while IFS= read -r line; do
        printf '\r\033[2K%.*s\n' "$columns" "$line"
        panel_rows=$((panel_rows + 1))
    done <<< "$details"
    printf '\r\033[2K%.*s' "$columns" 'Starting build...'
}

# Keep progress below the header and save diagnostics until the build stops.
render_progress() {
    local line done total percent filled width=28 bar empty task_count=0
    local columns marker before after status kotlin_errors=0 omit_kotlin_continuation=0
    columns="$(tput cols 2>/dev/null || printf '100')"
    columns=$((columns > 1 ? columns - 1 : 99))
    local progress_re='^\[([0-9]+)/([0-9]+)\] (.+)$'
    local scons_progress_re='^\[ *([0-9]+)%\] ?'
    while IFS= read -r line || [[ -n "$line" ]]; do
        line="${line%$'\r'}"
        line="${line##*$'\r'}"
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
            fi
            continue
        fi
        if [[ "$line" =~ $scons_progress_re ]]; then
            percent=${BASH_REMATCH[1]}
            filled=$((percent * width / 100))
            (( filled > width )) && filled=$width
            printf -v bar '%*s' "$filled" ''
            printf -v empty '%*s' "$((width - filled))" ''
            printf '\r\033[2KBuilding [%s%s] %3d%%' "${bar// /#}" "${empty// /-}" "$percent"
            continue
        fi
        case "$line" in
            'ninja: no work to do.'|scons:*' is up to date.') printf '\r\033[2KUp to date' ;;
            'scons: Reading SConscript files ...') printf '\r\033[2KConfiguring SCons' ;;
            '> Configure project '*) printf '\r\033[2K%.*s' "$columns" "Gradle [>---------------------------] ${line#> }" ;;
            '> Task '*)
                omit_kotlin_continuation=0
                task_count=$((task_count + 1))
                marker=$((task_count % width))
                printf -v before '%*s' "$marker" ''
                printf -v after '%*s' "$((width - marker - 1))" ''
                printf -v status 'Gradle [%s>%s] %d tasks | %s' "${before// /-}" "${after// /-}" "$task_count" "${line#> Task }"
                printf '\r\033[2K%.*s' "$columns" "$status"
                ;;
            'SCU: Generating build files...'*|'Using linker program: '*|'Using LTO: '*|'Building for platform '*|'Initializing ninja tool...'*|'SCons running in ninja mode.'*|'scons: done reading SConscript files.'|'scons: done building targets.'|'scons: Building targets ...'|'Generating: build.'*.ninja|'ninja will be run with command line targets:'*|'Executing: '*'/ninja '*|'Auto-detected '*|'INFO: Time elapsed: '*)
                ;;
            'WARNING: Swappy Frame Pacing not detected!'*|'Without Swappy, Godot apps on Android '*)
                ;;
            'e: file://'*)
                kotlin_errors=$((kotlin_errors + 1))
                if (( kotlin_errors <= 10 )); then
                    printf '%s\n' "$line" >> "$build_diagnostics"
                else
                    omit_kotlin_continuation=1
                    if (( kotlin_errors == 11 )); then
                        printf '%s\n' 'More Kotlin errors are available in the build log.' >> "$build_diagnostics"
                    fi
                fi
                ;;
            'w: file://'*|'Note: Some input files use or override a deprecated API.'|'Note: Recompile with -Xlint:deprecation for details.'|'[Incubating] Problems report is available at:'*)
                ;;
            'FAILURE: '*)
                omit_kotlin_continuation=0
                printf '%s\n' "$line" >> "$build_diagnostics"
                ;;
            *)
                if (( ! omit_kotlin_continuation )); then
                    printf '%s\n' "$line" >> "$build_diagnostics"
                fi
                ;;
        esac
    done
}

run_build() {
    local profile="$1"
    local details="$2"
    shift 2
    local log="$ROOT/bin/build-logs/$profile.log"
    local -a statuses
    mkdir -p "$(dirname -- "$log")" || return $?
    printf '%s\n\n' "$details" > "$log" || return $?
    # Plain output for CI, redirected output, or explicit verbose mode.
    if (( ! compact_output )); then
        printf '\n%s\n\n' "$details"
        "$@" 2>&1 | tee -a "$log"
        statuses=("${PIPESTATUS[@]}")
    else
        if [[ -z "$build_diagnostics" ]]; then
            build_diagnostics="$(mktemp "${TMPDIR:-/tmp}/bebix-build-diagnostics.XXXXXX")" || return $?
            trap finish_progress EXIT
        fi
        show_build_panel "$details"$'\n'
        NINJA_STATUS='[%f/%t] ' PYTHONUNBUFFERED=1 "$@" 2>&1 | tee -a "$log" | render_progress
        statuses=("${PIPESTATUS[@]}")
    fi
    local status
    for status in "${statuses[@]}"; do
        if (( status != 0 )); then
            if (( compact_output )); then
                printf '\r\033[2KBuild failed'
            fi
            finish_progress
            printf 'Build failed (exit %s). Full log: %s\n' "$status" "$log" >&2
            return "$status"
        fi
    done
    if (( compact_output )); then
        printf '\r\033[2KBuilding [############################] 100%% Complete'
    else
        echo "Build log: $log"
    fi
}

build() {
    local profile="$1"
    local build_name="${2:-$profile}"
    local -a ninja_args=()
    local -a platform_args=("${@:3}")
    local native_scons=0
    local PATH="$PATH"
    local EM_COMPILER_WRAPPER="${EM_COMPILER_WRAPPER:-}"

    case "$profile" in
        android)
            platform_args+=("target=template_release" "lto=thin")
            ;;
    esac

    if [[ "$profile" == "linux_x86_64" ]] && command -v ld.lld &>/dev/null; then
        mkdir -p bin/thinlto-cache/linux
        platform_args+=(
            "linker=lld"
            "lto=thin"
            "linkflags=-Wl,--thinlto-cache-dir=bin/thinlto-cache/linux"
        )
    fi

    if [[ "$profile" == "web" ]]; then
        local -x EM_CACHE="${EM_CACHE:-$ROOT/bin/emscripten-cache}"
        mkdir -p "$EM_CACHE" bin/thinlto-cache/web

        platform_args+=(
            "platform=web"
            "target=template_release"
            "lto=thin"
            "linkflags=-Wl,--thinlto-cache-dir=bin/thinlto-cache/web"
        )
    fi

    if [[ "$profile" == "win_x86_64" ]]; then
        local llvm_mingw="${LLVM_MINGW_ROOT:-/opt/llvm-mingw}"

        if [[ ! -x "$llvm_mingw/bin/x86_64-w64-mingw32-clang++" ]]; then
            finish_progress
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

    fi

    if [[ ! -f "$PROFILES/$profile.py" ]]; then
        echo "Error: Profile not found: $profile"
        exit 1
    fi

    local cache_dir=Disabled
    if command -v ccache &>/dev/null; then
        local ccache_bin
        ccache_bin="$(command -v ccache)"

        if (( native_scons )); then
            platform_args+=("c_compiler_launcher=$ccache_bin" "cpp_compiler_launcher=$ccache_bin")
            local CCACHE
            unset CCACHE
        elif [[ "$profile" != android ]]; then
            local wrapper_dir="$ROOT/bin/ccache-wrappers"
            mkdir -p "$wrapper_dir"

            local compiler
            local -a compilers=(clang clang++)
            if [[ "$profile" == "win_x86_64" ]]; then
                compilers+=(x86_64-w64-mingw32-clang x86_64-w64-mingw32-clang++)
            fi
            for compiler in "${compilers[@]}"; do
                if [[ ! "$wrapper_dir/$compiler" -ef "$ccache_bin" ]]; then
                    ln -sf "$ccache_bin" "$wrapper_dir/$compiler"
                fi
            done

            if [[ "$profile" == "web" ]]; then
                export EM_COMPILER_WRAPPER="$ccache_bin"
            fi
            export PATH="$wrapper_dir:$PATH"
        fi
        # Let ccache resolve its directories and settings from the user's environment.
        local -a cache_env_vars=(HOME XDG_CONFIG_HOME XDG_CACHE_HOME EM_COMPILER_WRAPPER)
        local name
        while IFS= read -r name; do
            cache_env_vars+=("$name")
        done < <(compgen -e CCACHE_)
        platform_args+=("import_env_vars=$(IFS=,; printf '%s' "${cache_env_vars[*]}")")

        cache_dir="$("$ccache_bin" --get-config cache_dir)" || return $?
    fi

    local -a builder=(scons)
    local backend=SCons
    if (( ! native_scons )) && command -v ninja &>/dev/null &&
       [[ "${USE_NINJA:-1}" == "1" ]]; then
        builder=(python3 bebix/ninja_build.py "$build_name" "$JOBS")
        ninja_args+=(
            "ninja=yes"
            "ninja_auto_run=no"
            "bebix_ninja=yes"
            "ninja_file=build.$build_name.ninja"
        )
        backend=Ninja
    else
        ninja_args+=("ninja=no")
    fi

    local details
    printf -v details 'Building Bebix: %s\nParallel jobs: %s\nCompiler cache: %s\nBuild backend: %s' \
        "$build_name" "$JOBS" "$cache_dir" "$backend"
    run_build "$build_name" "$details" "${builder[@]}" \
        profile="$PROFILES/$profile.py" \
        "${platform_args[@]}" \
        "${ninja_args[@]}" \
        -j"$JOBS" || return $?

    if (( ! compact_output )) && command -v ccache &>/dev/null; then
        echo
        ccache -s || true
    fi
}

android_sdk() {
    local default_sdk="$HOME/Android/Sdk"
    local sdk ndk_version compile_sdk
    local -a sdk_paths=("${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" "$default_sdk")
    compile_sdk="$(sed -nE 's/^[[:space:]]*compileSdk[[:space:]]*:[[:space:]]*([0-9]+),.*/\1/p' platform/android/java/app/config.gradle)" || return $?
    ndk_version="$(python3 -c 'import runpy; print(runpy.run_path("platform/android/detect.py")["get_ndk_version"]())')" || return $?

    # Tools on PATH can point to SDK installations outside the default location.
    while IFS= read -r sdk; do
        sdk_paths+=("$sdk")
    done < <(python3 - <<'PYTHON'
from pathlib import Path
from shutil import which

for tool in ("adb", "sdkmanager"):
    executable = which(tool)
    if not executable:
        continue
    for directory in Path(executable).resolve().parents:
        if directory.name in ("platform-tools", "cmdline-tools", "tools"):
            print(directory.parent)
            break
PYTHON
    )

    for sdk in "${sdk_paths[@]}"; do
        [[ -n "$sdk" && -r "$sdk/platforms/android-$compile_sdk/android.jar" ]] || continue
        if [[ -d "$sdk/ndk/$ndk_version" || -x "$sdk/cmdline-tools/latest/bin/sdkmanager" ]]; then
            (cd "$sdk" && pwd -P)
            return $?
        fi
    done
    printf 'Error: Android SDK with platforms;android-%s and NDK %s (or sdkmanager) not found. Check ANDROID_HOME, ANDROID_SDK_ROOT, or PATH.\n' \
        "$compile_sdk" "$ndk_version" >&2
    return 1
}

build_android() {
    local sdk
    sdk="$(android_sdk)" || return $?
    local -x ANDROID_HOME="$sdk"
    local -x ANDROID_SDK_ROOT="$sdk"
    local arch abi
    local swappy=yes
    for abi in arm64-v8a armeabi-v7a x86 x86_64; do
        if [[ ! -f "thirdparty/swappy-frame-pacing/$abi/libswappy_static.a" ]]; then
            swappy=no
        fi
    done

    for arch in arm64 arm32 x86_64 x86_32; do
        local cache="bin/thinlto-cache/android/$arch"
        local ndk_root="$sdk/ndk/$(python3 -c 'import runpy; print(runpy.run_path("platform/android/detect.py")["get_ndk_version"]())')"
        if command -v ccache &>/dev/null; then
            local host_tag=linux-x86_64
            local toolchain_bin="$ndk_root/toolchains/llvm/prebuilt/$host_tag/bin"
            local wrapper_bin="$ROOT/bin/android-ccache-wrappers/$arch"
            mkdir -p "$wrapper_bin"
            for compiler in clang clang++; do
                ln -sf "$(command -v ccache)" "$wrapper_bin/$compiler"
            done
            for tool in "$toolchain_bin"/*; do
                if [[ ! -e "$wrapper_bin/${tool##*/}" ]]; then
                    ln -sf "$tool" "$wrapper_bin/${tool##*/}"
                fi
            done
            export PATH="$toolchain_bin:$PATH"
            # Keep the NDK layout visible while routing clang through ccache.
            local ndk_overlay="$ROOT/bin/android-ccache-wrappers/ndk-$arch"
            mkdir -p "$ndk_overlay"
            for ndk_item in "$ndk_root"/*; do
                if [[ "${ndk_item##*/}" != toolchains ]]; then
                    ln -sfn "$ndk_item" "$ndk_overlay/${ndk_item##*/}"
                fi
            done
            mkdir -p "$ndk_overlay/toolchains/llvm/prebuilt/$host_tag"
            for toolchain_item in "$ndk_root/toolchains/llvm/prebuilt/$host_tag"/*; do
                if [[ "${toolchain_item##*/}" != bin ]]; then
                    ln -sfn "$toolchain_item" "$ndk_overlay/toolchains/llvm/prebuilt/$host_tag/${toolchain_item##*/}"
                fi
            done
            ln -sfn "$wrapper_bin" "$ndk_overlay/toolchains/llvm/prebuilt/$host_tag/bin"
            ln -sfn "$sdk" "$ndk_overlay/sdk"
            ndk_root="$ndk_overlay"
        fi
        mkdir -p "$cache" || return $?
        build android "android-$arch" "arch=$arch" "swappy=$swappy" \
            "android_ndk_root=$ndk_root" "linkflags=-Wl,--thinlto-cache-dir=$cache" || return $?
    done
    build_android_package
}

java_17_home() {
    local java_home java_version

    for java_home in "${JAVA_HOME:-}" /usr/lib/jvm/* /opt/java/openjdk; do
        [[ -x "$java_home/bin/java" ]] || continue
        java_version="$("$java_home/bin/java" -version 2>&1 | head -n 1)"
        if [[ "$java_version" == *'version "17.'* || "$java_version" == *'openjdk 17 '* ]]; then
            printf '%s\n' "$java_home"
            return 0
        fi
    done

    java_version="$(java -version 2>&1 | head -n 1)"
    if [[ "$java_version" == *'version "17.'* || "$java_version" == *'openjdk 17 '* ]]; then
        command -v java | xargs readlink -f | xargs dirname | xargs dirname
        return 0
    fi
    return 1
}

build_android_package() {
    local java_home
    if ! java_home="$(java_17_home)"; then
        finish_progress
        echo "Error: Android template packaging requires Java 17. Install it or set JAVA_HOME to its JDK directory." >&2
        return 1
    fi
    local -x JAVA_HOME="$java_home"
    local -x PATH="$JAVA_HOME/bin:$PATH"
    local details
    printf -v details 'Building Bebix: android-package\nParallel jobs: %s\nCompiler cache: Disabled\nBuild backend: Gradle' "$JOBS"
    # A reused Gradle daemon can retain an Android bootclasspath from a previous SDK.
    run_build android-package "$details" bash -c 'cd platform/android/java && exec ./gradlew --no-daemon --console=plain generateGodotTemplates' || return $?
    if [[ ! -s bin/android_release.apk || ! -s bin/android_source.zip ]]; then
        finish_progress
        echo "Error: Gradle did not generate bin/android_release.apk and bin/android_source.zip." >&2
        return 1
    fi
}

build_release_templates() {
    build linux_x86_64 || return $?
    build win_x86_64 || return $?
    build web || return $?
    local android_status
    if android_status="$(android_sdk 2>&1)"; then
        build_android || return $?
    else
        build_notice "Skipping Android templates: ${android_status#Error: }"
    fi
}

build_all() {
    build editor || return $?
    build_release_templates
}

# --- Build configuration (TUI) ---

CONFIG_FILE="$ROOT/bebix/build.config"

cfg_linux=1
cfg_windows=1
cfg_web=1
cfg_android=1

load_config() {
    [[ -f "$CONFIG_FILE" ]] || return 0
    local key value
    while IFS='=' read -r key value; do
        [[ "$key" =~ ^[[:space:]]*# ]] && continue
        key="${key//[[:space:]]/}"
        value="${value//[[:space:]]/}"
        case "$key" in
            linux)   cfg_linux="$value" ;;
            windows) cfg_windows="$value" ;;
            web)     cfg_web="$value" ;;
            android) cfg_android="$value" ;;
        esac
    done < "$CONFIG_FILE"
}

save_config() {
    {
        printf 'linux=%s\n'   "$cfg_linux"
        printf 'windows=%s\n' "$cfg_windows"
        printf 'web=%s\n'     "$cfg_web"
        printf 'android=%s\n' "$cfg_android"
    } > "$CONFIG_FILE"
}

tui_build_one() {
    case "$1" in
        linux)
            build linux_x86_64
            ;;
        windows)
            build win_x86_64
            ;;
        web)
            build web
            ;;
        android)
            local android_status
            if android_status="$(android_sdk 2>&1)"; then
                build_android
            else
                build_notice "Skipping Android templates: ${android_status#Error: }"
            fi
            ;;
    esac
}

tui_build_selected() {
    if (( cfg_linux )); then
        tui_build_one linux || return $?
    fi
    if (( cfg_windows )); then
        tui_build_one windows || return $?
    fi
    if (( cfg_web )); then
        tui_build_one web || return $?
    fi
    if (( cfg_android )); then
        tui_build_one android || return $?
    fi
    build editor || return $?
}

tui_input() {
    local key
    local rest=''
    IFS= read -rsn1 key || return 1
    if [[ "$key" == $'\e' ]]; then
        IFS= read -rsn2 -t 0.05 rest 2>/dev/null
        key+="$rest"
    fi
    printf '%s' "$key"
}

tui_draw() {
    local i label state mark
    printf '\033[H'
    printf '\033[1;33mbebis\033[0m\033[1m build\033[0m\033[K\n'
    printf '\033[K\n'
    printf '\033[1mrelease support\033[0m\033[K\n'
    for i in 0 1 2 3; do
        case $i in
            0) label="linux"   ;;
            1) label="windows" ;;
            2) label="web"     ;;
            3) label="android" ;;
        esac
        case $i in
            0) state=$cfg_linux ;;
            1) state=$cfg_windows ;;
            2) state=$cfg_web ;;
            3) state=$cfg_android ;;
        esac
        mark="$([[ $state == 1 ]] && echo x || echo ' ')"
        if (( tui_index == i )); then
            printf '  \033[1;33m[%s] %s\033[0m\033[K\n' "$mark" "$label"
        else
            printf '  [%s] %s\033[K\n' "$mark" "$label"
        fi
    done
    printf '\033[K\n'
    if (( tui_index == 4 )); then
        printf '  \033[1;33mbuild\033[0m\033[K\n'
    else
        printf '  \033[1mbuild\033[0m\033[K\n'
    fi
    printf '\033[K\n'
    printf '\033[2m  j/k or arrows: move   space: toggle   enter: build   q: quit\033[0m\033[K\n'
}

run_tui() {
    load_config
    tui_index=0
    tui_built=0
    tui_confirmed=0
    local key
    stty -icanon -echo min 1 time 0 2>/dev/null || true
    trap 'stty sane 2>/dev/null || true; printf "\033[?25h"' EXIT
    printf '\033[?25l\033[H\033[2J'
    while true; do
        tui_draw
        key="$(tui_input)" || break
        case "$key" in
            $'\e[A'|k|$'\eOB') tui_index=$(( (tui_index + 4) % 5 )) ;;
            $'\e[B'|j|$'\eOA') tui_index=$(( (tui_index + 1) % 5 )) ;;
            ' ')
                if (( tui_index == 4 )); then
                    tui_confirmed=1
                    break
                fi
                case $tui_index in
                    0) cfg_linux=$((1 - cfg_linux)) ;;
                    1) cfg_windows=$((1 - cfg_windows)) ;;
                    2) cfg_web=$((1 - cfg_web)) ;;
                    3) cfg_android=$((1 - cfg_android)) ;;
                esac
                save_config
                ;;
            ''|$'\r'|$'\n')
                tui_confirmed=1
                break
                ;;
            q|$'\e')
                break
                ;;
        esac
    done
    stty sane 2>/dev/null || true
    printf '\033[?25h\033[H\033[2J'
    if (( tui_confirmed )); then
        tui_built=1
        if tui_build_selected; then
            return 0
        else
            return $?
        fi
    fi
    return 0
}

if (( $# == 0 )) && [[ -t 0 && -t 1 ]]; then
    tui_status=0
    run_tui || tui_status=$?
    if (( tui_built )); then
        if (( tui_status == 0 )); then
            finish_progress
            echo
            echo "Bebix build completed successfully."
            echo "Output directory: $ROOT/bin/"
        fi
    fi
    exit "$tui_status"
fi

if (( $# )); then
    selection="$1"
else
    build_all
    finish_progress
    echo
    echo "Bebix build completed successfully."
    echo "Output directory: $ROOT/bin/"
    exit 0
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
    "Release Template - Linux"|linux|linux_x86_64)
        build linux_x86_64
        ;;
    "Release Template - Windows"|windows|win_x86_64)
        build win_x86_64
        ;;
    "Release Template - Web"|web)
        build web
        ;;
    "Release Template - Android"|android)
        build_android
        ;;
    "Exit")
        exit 0
        ;;
    *)
        echo "Usage: $0 [all|editor|templates|linux|windows|web|android]" >&2
        exit 1
        ;;
esac

finish_progress
echo
echo "Bebix build completed successfully."
echo "Output directory: $ROOT/bin/"
