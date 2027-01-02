# C++ game exports

The editor and Play load the project's generated GDExtension so that scripts can
be rebuilt without relinking the engine. A full export builds the scripts and
godot-cpp as static archives. The engine calls their initialization function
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
| Android APK or AAB | Each selected ABI's `libgodot_android.so` | Android SDK, NDK and matching Android template with those ABIs |

Leave custom desktop and Web template paths empty. Enable **Embed PCK** on
desktop to include game data in the executable too. Web extensions support
uses a separate engine side module. Independent third-party extensions keep
their own packaging requirements.

After changing C++ code, export the full game again. A data-only PCK or patch
requires a matching executable and cannot update native code.
