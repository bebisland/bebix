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

Run `./build` to build the editor. The editor exports release builds with
encrypted file contents and pack directories. Desktop builds embed the pack
in the executable. Android uses a sparse pack inside the APK or AAB. Web
embeds its pack in a Wasm custom section and loads it in the browser's memory.
Web still needs its HTML, JavaScript and supporting files. Independent
third-party extensions retain their own packaging requirements.

Each full export generates a fresh random 256-bit key shared by all ABIs of
that build. Source builds ignore earlier preset keys and environment overrides.
The editor does not save the new key in export credentials. Distribute a full
build for every update. Standalone packs and delta patches cannot be reused
across builds.

Exports use compressed GDScript tokens and binary scenes and resources.
Native game sources and debug symbols are excluded from the pack. The runtime
must contain the key to read its data. Treat binaries and build caches as
sensitive, and keep service secrets and privileged logic on a server.

Ninja manifests live in `.ninja/manifests/`. ccache is used when installed.
