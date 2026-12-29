"""Functions used to generate source files during build time"""

import methods


def make_main_scene_template(target, source, env):
    with open(str(source[0]), "r", encoding="utf-8", newline="\n") as file:
        content = file.read()

    with methods.generated_wrapper(str(target[0])) as file:
        file.write(f"inline constexpr const char *main_scene_template = {methods.to_raw_cstring(content)};\n")
