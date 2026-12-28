#!/usr/bin/env bash

set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILES="$ROOT/bebix/profiles"
JOBS="${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.logicalcpu)}"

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
    printf '\r\033[2K%.*s' "$columns" 'Preparing build...'
}

# Keep progress below the header and save diagnostics until the build stops.
render_progress() {
    local line done total percent filled width=28 bar empty task_count=0
    local suppress_warning_block=0
    local progress_re='^\[([0-9]+)/([0-9]+)\] (.+)$'
    local scons_progress_re='^\[ *([0-9]+)%\] ?'
    local gradle_progress_re='^\[([= ]+)\] *([0-9]+)%'
    while IFS= read -r line || [[ -n "$line" ]]; do
        line="${line%$'\r'}"
        line="${line##*$'\r'}"
        line="${line//$'\033[K'/}"
        line="${line//$'\033[2K'/}"
        if (( suppress_warning_block )); then
            [[ -z "$line" ]] && suppress_warning_block=0
            continue
        fi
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
        if [[ "$line" =~ $gradle_progress_re ]]; then
            percent=${BASH_REMATCH[2]}
            filled=$((percent * width / 100))
            (( filled > width )) && filled=$width
            printf -v bar '%*s' "$filled" ''
            printf -v empty '%*s' "$((width - filled))" ''
            printf '\r\033[2KBuilding [%s%s] %3d%%' "${bar// /#}" "${empty// /-}" "$percent"
            continue
        fi
        case "$line" in
            'ninja: no work to do.'|scons:*' is up to date.') printf '\r\033[2KUp to date' ;;
            '> Task '*)
                task_count=$((task_count + 1))
                printf '\r\033[2KGradle tasks completed: %d' "$task_count"
                ;;
            'scons: Reading SConscript files ...'|'SCU: Generating build files...'*|'Using linker program: '*|'Using LTO: '*|'Building for platform '*|'Initializing ninja tool...'*|'SCons running in ninja mode.'*|'scons: done reading SConscript files.'|'scons: done building targets.'|'scons: Building targets ...'|'Generating: build.'*.ninja|'ninja will be run with command line targets:'*|'Executing: '*'/ninja '*|'Auto-detected '*|'INFO: Time elapsed: '*)
                ;;
            'WARNING: '*)
                suppress_warning_block=1
                ;;
            'w: file://'*|'Note: Some input files use or override a deprecated API.'|'Note: Recompile with -Xlint:deprecation for details.'|'[Incubating] Problems report is available at:'*)
                ;;
            *) printf '%s\n' "$line" >> "$build_diagnostics" ;;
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
            finish_progress
            printf 'Build failed (exit %s). Full log: %s\n' "$status" "$log" >&2
            return "$status"
        fi
    done
    if (( ! compact_output )); then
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
        android_release)
            platform_args+=("target=template_release" "lto=thin")
            ;;
    esac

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
        elif [[ "$profile" != android_release ]]; then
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
    local sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$default_sdk}}"
    local ndk_version
    ndk_version="$(python3 -c 'import runpy; print(runpy.run_path("platform/android/detect.py")["get_ndk_version"]())')" || return $?
    if [[ ! -d "$sdk/ndk/$ndk_version" && ! -x "$sdk/cmdline-tools/latest/bin/sdkmanager" ]]; then
        echo "Error: Android SDK at $sdk needs NDK $ndk_version or cmdline-tools/latest/bin/sdkmanager." >&2
        return 1
    fi
    (cd "$sdk" && pwd)
}

build_android() {
    local sdk
    sdk="$(android_sdk)" || return $?
    local -x ANDROID_HOME="$sdk"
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
        build android_release "android_release-$arch" "arch=$arch" "swappy=$swappy" \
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
    printf -v details 'Building Bebix: android_release-package\nParallel jobs: %s\nCompiler cache: Disabled\nBuild backend: Gradle' "$JOBS"
    run_build android_release-package "$details" bash -c 'cd platform/android/java && exec ./gradlew --console=plain generateGodotTemplates' || return $?
    if [[ ! -s bin/android_release.apk || ! -s bin/android_source.zip ]]; then
        finish_progress
        echo "Error: Gradle did not generate bin/android_release.apk and bin/android_source.zip." >&2
        return 1
    fi
}

build_release_templates() {
    if [[ "$(uname -s)" != Darwin ]]; then
        build linux_release || return $?
        build windows_release || return $?
    fi
    build web_release || return $?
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
            "Release Template - Android" \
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
    "Release Template - Android"|android|android_release)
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
