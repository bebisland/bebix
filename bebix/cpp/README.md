# Bebix game exports

The editor and Play load the project's generated GDExtension so that scripts can
be rebuilt without relinking the engine. A full export builds the engine
from source. For C++ games it also builds scripts and godot-cpp as static archives. The engine calls their initialization function
directly at startup. No game library is extracted from the PCK.

Export from a Linux source checkout with the editor in `bin/`. Install the
engine build dependencies, CMake, SCons and the target toolchain. Ninja and
ccache are optional. The first export compiles a dedicated engine template.
Later exports reuse engine objects in the checkout and project files under
`.godot/cpp/static/`.

| Target | Game code location | Requirements |
| --- | --- | --- |
| Windows x86_64 | EXE | LLVM-MinGW in `/opt/llvm-mingw` or `LLVM_MINGW_ROOT` |
| Linux x86_64 | Executable | Clang and the Linux template dependencies |
| Web | Engine Wasm module | Emscripten with `emcmake` on PATH |
| Android APK or AAB | Each selected ABI's `libgodot_android.so` | Android SDK, NDK and Java 17 |

Run `./build` to build the editor. Project exports from the editor use release
mode and embed the encrypted PCK in the desktop executable. Android packaging
uses local Gradle artifacts generated on demand. Web keeps its PCK separate.
Web extensions support adds an engine side module. Independent third-party
extensions retain their own packaging requirements.

Bebix generates a random 256-bit key for each new preset and reuses it for
updates. Keep a private backup of `.godot/export_credentials.cfg` for compatible
patches across machines. The existing `GODOT_SCRIPT_ENCRYPTION_KEY` environment
variable overrides the saved key. A missing key is generated on preset load.
The runtime contains the key, so never put service credentials in game assets.

Ninja manifests live in `.ninja/manifests/`. ccache is used when installed.
The engine checkout caches generated key sources and linked binaries under
`bin/`. Treat those build artifacts as private.

After changing C++ code, export the full game again. A data-only PCK or patch
requires a matching executable and cannot update native code.
