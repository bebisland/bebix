from pathlib import Path

import methods


def make_empty_shader(target, source, env):
    code = Path(str(source[0])).read_text(encoding="utf-8")
    with methods.generated_wrapper(str(target[0])) as header:
        header.write(f"inline constexpr const char *bebix_empty_shader = {methods.to_raw_cstring(code)};\n")
