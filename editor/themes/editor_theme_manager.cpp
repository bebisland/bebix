/**************************************************************************/
/*  editor_theme_manager.cpp                                              */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "editor_theme_manager.h"

#include "core/error/error_macros.h"
#include "core/io/file_access.h"
#include "core/io/json.h"
#include "core/io/resource_loader.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "editor/editor_string_names.h"
#include "editor/file_system/editor_paths.h"
#include "editor/settings/editor_settings.h"
#include "editor/themes/editor_color_map.h"
#include "editor/themes/editor_fonts.h"
#include "editor/themes/editor_icons.h"
#include "editor/themes/editor_scale.h"
#include "editor/themes/editor_theme.h"
#include "editor/themes/theme_classic.h"
#include "editor/themes/theme_modern.h"
#include "scene/main/timer.h"
#include "scene/resources/style_box_flat.h"
#include "scene/resources/style_box_line.h"
#include "scene/resources/style_box_texture.h"
#include "scene/resources/texture.h"
#include "scene/scene_string_names.h"
#include "servers/display/display_server.h"

#ifdef LINUXBSD_ENABLED
#include <sys/stat.h>

struct PaletteFileStamp {
	uint64_t inode = 0;
	uint64_t size = 0;
	int64_t seconds = 0;
	int64_t nanoseconds = 0;

	bool operator==(const PaletteFileStamp &p_other) const {
		return inode == p_other.inode && size == p_other.size && seconds == p_other.seconds && nanoseconds == p_other.nanoseconds;
	}
};

static HashMap<String, PaletteFileStamp> palette_files;

static PaletteFileStamp _get_palette_file_stamp(const String &p_path) {
	struct stat info;
	if (stat(p_path.utf8().get_data(), &info) != 0) {
		return {};
	}

	PaletteFileStamp stamp;
	stamp.inode = info.st_ino;
	stamp.size = info.st_size;
	stamp.seconds = info.st_mtime;
#ifdef __linux__
	stamp.nanoseconds = info.st_mtim.tv_nsec;
#endif
	return stamp;
}

static void _watch_palette_file(const String &p_path) {
	if (p_path.is_absolute_path() && !palette_files.has(p_path)) {
		palette_files.insert(p_path, _get_palette_file_stamp(p_path));
	}
}

static String _palette_config_dir() {
	OS *os = OS::get_singleton();
	const String path = os->get_environment("XDG_CONFIG_HOME");
	return path.is_empty() ? os->get_environment("HOME").path_join(".config") : path;
}

static Dictionary _parse_matugen_palette(const String &p_json, const String &p_mode) {
	const Variant parsed = JSON::parse_string(p_json);
	if (parsed.get_type() != Variant::DICTIONARY) {
		return {};
	}
	const Dictionary root = parsed;
	const Variant colors_value = root.get("colors", Variant());
	if (colors_value.get_type() != Variant::DICTIONARY) {
		return {};
	}
	const Dictionary colors = colors_value;
	const Variant legacy_scheme = colors.get(p_mode, Variant());
	if (legacy_scheme.get_type() == Variant::DICTIONARY) {
		return legacy_scheme;
	}

	// Current Matugen groups light and dark values by color role.
	Dictionary palette;
	for (const Variant &key : colors.keys()) {
		const Variant role = colors[key];
		if (role.get_type() != Variant::DICTIONARY) {
			continue;
		}
		const Variant entry = Dictionary(role).get(p_mode, Variant());
		if (entry.get_type() == Variant::DICTIONARY) {
			palette[key] = Dictionary(entry).get("color", Variant());
		}
	}
	return palette;
}

static Dictionary _generate_matugen_palette(bool p_dark) {
	DisplayServer *display = DisplayServer::get_singleton();
	const String mode = (display->is_dark_mode_supported() ? display->is_dark_mode() : p_dark) ? "dark" : "light";
	const String source_image = EDITOR_GET("interface/theme/matugen_source_image");
	if (!source_image.is_empty()) {
		_watch_palette_file(source_image);
	} else {
		// DankMaterialShell exports the palette it actually applied, including its mode.
		String cache_dir = OS::get_singleton()->get_environment("XDG_CACHE_HOME");
		if (cache_dir.is_empty()) {
			cache_dir = OS::get_singleton()->get_environment("HOME").path_join(".cache");
		}
		const String palette_path = cache_dir.path_join("dms/dms-colors.json");
		_watch_palette_file(palette_path);
		if (FileAccess::exists(palette_path)) {
			const String json = FileAccess::get_file_as_string(palette_path);
			const Variant parsed = JSON::parse_string(json);
			if (parsed.get_type() == Variant::DICTIONARY) {
				const String saved_mode = Dictionary(parsed).get("mode", mode);
				const Dictionary palette = _parse_matugen_palette(json, saved_mode == "light" ? saved_mode : "dark");
				if (!palette.is_empty()) {
					return palette;
				}
			}
		}
	}

	List<String> args;
	args.push_back("--dry-run");
	args.push_back("--json");
	args.push_back("hex");
	args.push_back("--mode");
	args.push_back(mode);

	if (source_image.is_absolute_path() && FileAccess::exists(source_image)) {
		args.push_back("--source-color-index");
		args.push_back("0");
		args.push_back("image");
		args.push_back(source_image);
	} else {
		const Color accent = display->get_accent_color();
		if (accent.a == 0.0) {
			return {};
		}
		args.push_back("color");
		args.push_back("hex");
		args.push_back("#" + accent.to_html(false));
	}

	String output;
	int exit_code = -1;
	if (OS::get_singleton()->execute("matugen", args, &output, &exit_code) != OK || exit_code != 0) {
		return {};
	}
	return _parse_matugen_palette(output, mode);
}

// Query toolkits in a separate process so they can load their platform theme without
// initializing another GUI toolkit inside the editor process.
static Dictionary _read_toolkit_palette(const String &p_source) {
	static const char gtk_palette_script[] = R"PY(
import json
import os
import re
from pathlib import Path

config_dir = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config")
watch_files = set()

def read_colors(path, visited):
    watch_files.add(str(path))
    path = path.resolve()
    if path in visited or len(visited) >= 32:
        return {}
    visited.add(path)
    try:
        css = path.read_text()
    except (OSError, UnicodeError):
        return {}
    css = re.sub(r"/\*.*?\*/", "", css, flags=re.S)
    tokens = re.finditer(r"""@import\s+(?:url\(\s*)?["']([^"']+)["']\s*\)?\s*;|@define-color\s+([\w-]+)\s+([^;]+);""", css)
    colors = {}
    for token in tokens:
        imported, name, value = token.groups()
        if imported and "://" not in imported:
            colors.update(read_colors(path.parent / imported, visited))
        elif name:
            colors[name] = value.strip()
    return colors

css_colors = read_colors(config_dir / "gtk-4.0/gtk.css", set())
def css_color(name):
    seen = set()
    while name not in seen:
        seen.add(name)
        value = css_colors.get(name, "")
        if re.fullmatch(r"#[0-9a-fA-F]{6}", value):
            return value
        if not value.startswith("@"):
            return None
        name = value[1:]
    return None

gtk4_roles = {
    "surface": "window_bg_color",
    "surface_container": "sidebar_bg_color",
    "surface_container_low": "view_bg_color",
    "surface_container_lowest": "view_bg_color",
    "surface_container_high": "card_bg_color",
    "surface_container_highest": "popover_bg_color",
    "on_surface": "window_fg_color",
    "on_view": "view_fg_color",
    "primary": "accent_color",
    "primary_container": "accent_bg_color",
    "on_primary_container": "accent_fg_color",
}
palette = {role: color for role, name in gtk4_roles.items() if (color := css_color(name))}
if {"surface", "on_surface", "primary_container", "on_primary_container"} <= palette.keys():
    print(json.dumps({"palette": palette, "files": sorted(watch_files)}))
    raise SystemExit()

read_colors(config_dir / "gtk-3.0/gtk.css", set())
import gi
gi.require_version("Gtk", "3.0")
from gi.repository import Gtk

initialized, _ = Gtk.init_check([])
if not initialized:
    print(json.dumps({"palette": {}, "files": sorted(watch_files)}))
    raise SystemExit()

theme_name = Gtk.Settings.get_default().get_property("gtk-theme-name")
if theme_name and Path(theme_name).name == theme_name:
    data_home = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share")
    data_dirs = (os.environ.get("XDG_DATA_DIRS") or "/usr/local/share:/usr/share").split(":")
    for root in [Path.home() / ".themes", data_home / "themes", *(Path(entry) / "themes" for entry in data_dirs if entry)]:
        theme_css = root / theme_name / "gtk-3.0/gtk.css"
        read_colors(theme_css, set())

window = Gtk.Window()
context = window.get_style_context()
gtk3_roles = {
    "surface": "theme_bg_color",
    "surface_container": "theme_bg_color",
    "surface_container_low": "theme_base_color",
    "surface_container_lowest": "theme_base_color",
    "surface_container_high": "theme_bg_color",
    "surface_container_highest": "theme_unfocused_bg_color",
    "on_surface": "theme_fg_color",
    "on_view": "theme_text_color",
    "primary": "theme_selected_bg_color",
    "primary_container": "theme_selected_bg_color",
    "on_primary_container": "theme_selected_fg_color",
}
palette = {}
for role, name in gtk3_roles.items():
    found, color = context.lookup_color(name)
    if found and color.alpha > 0:
        rgb = (round(channel * 255) for channel in (color.red, color.green, color.blue))
        palette[role] = "#{:02x}{:02x}{:02x}".format(*rgb)
print(json.dumps({"palette": palette, "files": sorted(watch_files)}))
)PY";

	static const char qt_palette_script[] = R"PY(
import configparser
import importlib
import json
import os
from pathlib import Path

platform_theme = os.environ.get("QT_QPA_PLATFORMTHEME", "").lower().split(":")
desktops = os.environ.get("XDG_CURRENT_DESKTOP", "").lower().split(":")
plasma = "kde" in platform_theme or (not any(platform_theme) and "kde" in desktops)
if plasma:
    # KDE's platform theme reads the session palette even with Qt's offscreen backend.
    # Avoid opening a second Wayland or X11 connection just to read those colors.
    os.environ["QT_QPA_PLATFORMTHEME"] = "kde"
    os.environ["QT_QPA_PLATFORM"] = "offscreen"

watch_files = set()

def read_config(path):
    config = configparser.ConfigParser(interpolation=None, strict=False)
    try:
        config.read(path, encoding="utf-8")
    except (OSError, UnicodeError, configparser.Error):
        return configparser.ConfigParser()
    return config

def rgb_color(value):
    try:
        rgb = [int(channel) for channel in value.split(",")[:3]]
    except ValueError:
        return None
    if len(rgb) == 3 and all(0 <= channel <= 255 for channel in rgb):
        return "#{:02x}{:02x}{:02x}".format(*rgb)
    return None

colors = {}
if plasma:
    config_dir = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config")
    config = read_config(config_dir / "kdeglobals")
    # KDE applications can use an explicit scheme on top of the Qt platform palette.
    scheme_id = config.get("UiSettings", "ColorScheme", fallback="").strip()
    scheme = None
    if scheme_id:
        data_home = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local/share")
        data_dirs = (os.environ.get("XDG_DATA_DIRS") or "/usr/local/share:/usr/share").split(":")
        directories = [path / "color-schemes" for path in [data_home, *(Path(entry) for entry in data_dirs if entry)]]
        watch_files.update(str(directory) for directory in directories)
        for directory in directories:
            for path in directory.glob("*.colors"):
                if path.stem == scheme_id:
                    scheme = read_config(path)
                    watch_files.add(str(path))
                    break
            if scheme is not None:
                break
        if scheme is None:
            # Older KDE versions stored the display name instead of the file ID.
            for directory in directories:
                for path in directory.glob("*.colors"):
                    candidate = read_config(path)
                    if candidate.get("General", "Name", fallback="") == scheme_id:
                        scheme = candidate
                        watch_files.add(str(path))
                        break
                if scheme is not None:
                    break

    if scheme is not None:
        scheme_roles = {
            "surface": ("Window", "BackgroundNormal"),
            "surface_container": ("Window", "BackgroundNormal"),
            "surface_container_low": ("View", "BackgroundNormal"),
            "surface_container_lowest": ("View", "BackgroundNormal"),
            "surface_container_high": ("Button", "BackgroundNormal"),
            "surface_container_highest": ("Button", "BackgroundAlternate"),
            "on_surface": ("Window", "ForegroundNormal"),
            "on_view": ("View", "ForegroundNormal"),
            "on_button": ("Button", "ForegroundNormal"),
            "primary": ("View", "DecorationFocus"),
            "primary_container": ("Selection", "BackgroundNormal"),
            "on_primary_container": ("Selection", "ForegroundNormal"),
            "panel_base": ("View", "BackgroundNormal"),
            "tab_background": ("Header", "BackgroundNormal"),
            "tab_selected": ("Button", "BackgroundNormal"),
            "tooltip_background": ("Tooltip", "BackgroundNormal"),
            "tooltip_foreground": ("Tooltip", "ForegroundNormal"),
        }
        for role, (group, key) in scheme_roles.items():
            value = rgb_color(scheme.get("Colors:" + group, key, fallback=""))
            if value:
                colors[role] = value
    else:
        # Without an application scheme use the platform's configured focus accent.
        accent = rgb_color(config.get("General", "AccentColor", fallback=""))
        if accent:
            colors["primary"] = accent
    if scheme is not None and {"surface", "surface_container_low", "surface_container_high", "on_surface", "primary", "primary_container", "on_primary_container"} <= colors.keys():
        print(json.dumps({"palette": colors, "files": sorted(watch_files)}), flush=True)
        raise SystemExit()

config_dir = Path(os.environ.get("XDG_CONFIG_HOME") or Path.home() / ".config")
for toolkit in ("qt5ct", "qt6ct"):
    config = read_config(config_dir / toolkit / (toolkit + ".conf"))
    scheme_path = config.get("Appearance", "color_scheme_path", fallback="")
    if scheme_path:
        watch_files.add(str(Path(scheme_path).expanduser()))

for binding in ("PySide6", "PyQt6", "PySide2", "PyQt5"):
    try:
        widgets = importlib.import_module(binding + ".QtWidgets")
    except ImportError:
        continue
    break
else:
    raise SystemExit(1)

app = widgets.QApplication([])
palette = app.palette()
roles = getattr(type(palette), "ColorRole", type(palette))
named_colors = {
    "surface": "Window",
    "surface_container": "Window",
    "surface_container_low": "Base",
    "surface_container_lowest": "Base",
    "surface_container_high": "Button",
    "surface_container_highest": "Midlight",
    "on_surface": "WindowText",
    "primary": "Accent" if hasattr(roles, "Accent") else "Highlight",
    "on_view": "Text",
    "on_button": "ButtonText",
    "panel_base": "Base",
    "tab_background": "Window",
    "tab_selected": "Button",
    "tooltip_background": "ToolTipBase",
    "tooltip_foreground": "ToolTipText",
    "primary_container": "Highlight",
    "on_primary_container": "HighlightedText",
}
qt_colors = {role: palette.color(getattr(roles, name)).name() for role, name in named_colors.items()}
qt_colors.update(colors)
print(json.dumps({"palette": qt_colors, "files": sorted(watch_files)}), flush=True)
)PY";

	List<String> args;
	// Load distribution bindings so Qt can see the system platform theme plugins.
	args.push_back("-s");
	args.push_back("-c");
	// A toolkit may block during display or session bus initialization.
	const String deadline = "import signal\nsignal.signal(signal.SIGALRM, signal.SIG_DFL)\nsignal.alarm(4)\n";
	args.push_back(deadline + (p_source == "GTK" ? gtk_palette_script : qt_palette_script));
	String output;
	int exit_code = -1;
	if (OS::get_singleton()->execute("python3", args, &output, &exit_code) != OK || exit_code != 0) {
		return {};
	}
	const Variant parsed = JSON::parse_string(output);
	if (parsed.get_type() != Variant::DICTIONARY) {
		return {};
	}
	const Dictionary result = parsed;
	const Array files = result.get("files", Array());
	for (const Variant &path : files) {
		if (path.get_type() == Variant::STRING) {
			_watch_palette_file(path);
		}
	}
	return result.get("palette", Dictionary());
}
#endif

static Dictionary _get_external_palette(bool p_dark) {
#ifdef LINUXBSD_ENABLED
	palette_files.clear();
	const String source = EDITOR_GET("interface/theme/palette_source");
	if (source == "Matugen") {
		return _generate_matugen_palette(p_dark);
	}
	const String config_dir = _palette_config_dir();
	if (source == "GTK") {
		for (const char *file : { "gtk-3.0/gtk.css", "gtk-3.0/settings.ini", "gtk-4.0/gtk.css", "gtk-4.0/settings.ini" }) {
			_watch_palette_file(config_dir.path_join(file));
		}
		return _read_toolkit_palette(source);
	}
	if (source == "Qt") {
		for (const char *file : { "kdeglobals", "qt5ct/qt5ct.conf", "qt6ct/qt6ct.conf" }) {
			_watch_palette_file(config_dir.path_join(file));
		}
		return _read_toolkit_palette(source);
	}
#endif
	return {};
}

static Color _get_palette_color(const Dictionary &p_palette, const char *p_role, const Color &p_fallback) {
	const Variant value = p_palette.get(p_role, Variant());
	if (value.get_type() != Variant::STRING) {
		return p_fallback;
	}
	return Color::from_string(value, p_fallback);
}

static float _palette_contrast(const Color &p_a, const Color &p_b) {
	const float a = p_a.srgb_to_linear().get_luminance();
	const float b = p_b.srgb_to_linear().get_luminance();
	return (MAX(a, b) + 0.05f) / (MIN(a, b) + 0.05f);
}

static Color _soften_selection_background(const Color &p_selection, const Color &p_surface, const Color &p_text) {
	Color softened = p_selection.lerp(p_surface, 0.55f);
	// A very dark accent on a dark surface (or the reverse) still needs a visible selection.
	for (int i = 0; i < 8 && _palette_contrast(softened, p_surface) < 1.35f; i++) {
		softened = softened.lerp(p_text, 0.06f);
	}
	if (_palette_contrast(softened, p_text) >= 4.5f) {
		return softened;
	}

	// Move only as far as necessary toward a surface that gives the text enough contrast.
	float insufficient = 0.0f;
	float sufficient = 1.0f;
	for (int i = 0; i < 12; i++) {
		const float blend = (insufficient + sufficient) * 0.5f;
		if (_palette_contrast(softened.lerp(p_surface, blend), p_text) >= 4.5f) {
			sufficient = blend;
		} else {
			insufficient = blend;
		}
	}
	return softened.lerp(p_surface, sufficient);
}

static void _apply_external_palette(const Ref<EditorTheme> &p_theme, const Dictionary &p_palette) {
	const auto set_background = [&](const StringName &p_type, const StringName &p_item, const Color &color) {
		if (color.a == 0.0 || !p_theme->has_stylebox(p_item, p_type)) {
			return;
		}
		const Ref<StyleBox> original = p_theme->get_stylebox(p_item, p_type);
		Ref<StyleBoxFlat> box = original;
		if (box.is_valid()) {
			box = box->duplicate();
		} else {
			box.instantiate();
			for (int side = 0; side < 4; side++) {
				box->set_content_margin(Side(side), original->get_margin(Side(side)));
			}
		}
		box->set_draw_center(true);
		box->set_bg_color(color);
		p_theme->set_stylebox(p_item, p_type, box);
	};
	const auto background = [&](const StringName &p_type, const StringName &p_item, const char *p_role) {
		set_background(p_type, p_item, _get_palette_color(p_palette, p_role, Color(0, 0, 0, 0)));
	};
	const auto color = [&](const StringName &p_type, const StringName &p_item, const char *p_role) {
		const Color value = _get_palette_color(p_palette, p_role, Color(0, 0, 0, 0));
		if (value.a > 0.0) {
			p_theme->set_color(p_item, p_type, value);
		}
	};

	background("EditorStyles", "Background", "surface");
	color("Editor", "background", "surface");
	for (const char *item : { "Content", "BottomPanel", "DebuggerPanel" }) {
		background("EditorStyles", item, "surface_container");
	}
	for (const char *type : { "Panel", "PopupMenu", "PopupPanel", "TooltipPanel", "TabContainer", "TabContainerOdd", "EditorSettingsDialog", "ProjectSettingsEditor", "ProjectExportDialog" }) {
		background(type, "panel", "surface_container");
	}
	background("EditorStyles", "PanelForeground", "panel_base");
	background("EditorStyles", "BottomPanel", "panel_base");
	background("TooltipPanel", "panel", "tooltip_background");
	for (const char *type : { "TabContainer", "TabContainerOdd", "TabContainerInner", "BottomPanel", "TabBar", "TabBarInner" }) {
		background(type, "tabbar_background", "tab_background");
		background(type, "tab_selected", "tab_selected");
		color(type, "font_selected_color", "on_button");
	}
	for (const char *type : { "Button", "OptionButton", "PanelBackgroundButton" }) {
		background(type, "normal", "surface_container_high");
		background(type, "normal_mirrored", "surface_container_high");
		background(type, "hover", "surface_container_highest");
		background(type, "hover_mirrored", "surface_container_highest");
		color(type, "font_color", "on_surface");
		color(type, "font_color", "on_button");
	}
	for (const char *type : { "Label", "MenuBar", "PopupMenu", "TooltipLabel", "Editor" }) {
		color(type, "font_color", "on_surface");
	}
	color("TooltipLabel", "font_color", "tooltip_foreground");
	color("RichTextLabel", "default_color", "on_surface");
	const Color selection = _get_palette_color(p_palette, "primary_container", Color(0, 0, 0, 0));
	const Color view_surface = _get_palette_color(p_palette, "surface_container_low", _get_palette_color(p_palette, "surface", Color()));
	Color view_text = _get_palette_color(p_palette, "on_view", _get_palette_color(p_palette, "on_surface", Color()));
	if (_palette_contrast(view_surface, view_text) < 4.5f) {
		view_text = _palette_contrast(view_surface, Color(1, 1, 1)) > _palette_contrast(view_surface, Color(0, 0, 0)) ? Color(1, 1, 1) : Color(0, 0, 0);
	}
	const Color selection_surface = _soften_selection_background(selection, view_surface, view_text);
	for (const char *type : { "Tree", "ItemList" }) {
		background(type, "panel", "surface_container_low");
		color(type, "font_color", "on_surface");
		color(type, "font_color", "on_view");
		if (selection.a > 0.0) {
			for (const char *item : { "selected", "hovered_selected", "selected_focus", "hovered_selected_focus" }) {
				set_background(type, item, selection_surface);
			}
			p_theme->set_color("font_selected_color", type, view_text);
			p_theme->set_color("font_hovered_selected_color", type, view_text);
			p_theme->set_constant("selection_uses_theme_font_color", type, 1);
		}
	}
	for (const char *type : { "LineEdit", "TextEdit" }) {
		background(type, "normal", "surface_container_lowest");
		color(type, "font_color", "on_surface");
		color(type, "font_color", "on_view");
		color(type, "font_selected_color", "on_primary_container");
		color(type, "selection_color", "primary_container");
	}
	background("PopupMenu", "hover", "primary_container");
	color("PopupMenu", "font_hover_color", "on_primary_container");
}

// Keep generated assets separate from custom theme overrides. The latter may replace
// fonts and icons in the final theme and must never become the next theme's defaults.
static Ref<Theme> editor_generated_fonts;
static uint32_t editor_generated_fonts_hash = 0;
static Ref<Theme> editor_generated_icons;
static uint32_t editor_generated_icons_hash = 0;
static uint32_t editor_neutral_icons_hash = 0;

// Theme configuration.

uint32_t EditorThemeManager::ThemeConfiguration::hash() {
	uint32_t hash = hash_murmur3_one_float(EDSCALE);

	// Basic properties.

	hash = hash_murmur3_one_32(style.hash(), hash);
	hash = hash_murmur3_one_32(preset.hash(), hash);
	hash = hash_murmur3_one_32(spacing_preset.hash(), hash);

	hash = hash_murmur3_one_32(base_color.to_rgba32(), hash);
	hash = hash_murmur3_one_32(accent_color.to_rgba32(), hash);
	hash = hash_murmur3_one_float(contrast, hash);
	hash = hash_murmur3_one_float(icon_saturation, hash);

	// Extra properties.

	hash = hash_murmur3_one_32(base_spacing, hash);
	hash = hash_murmur3_one_32(extra_spacing, hash);
	hash = hash_murmur3_one_32(border_width, hash);
	hash = hash_murmur3_one_32(corner_radius, hash);

	hash = hash_murmur3_one_32((int)draw_extra_borders, hash);
	hash = hash_murmur3_one_float(relationship_line_opacity, hash);
	hash = hash_murmur3_one_32(thumb_size, hash);
	hash = hash_murmur3_one_32(class_icon_size, hash);
	hash = hash_murmur3_one_32((int)enable_touch_optimizations, hash);
	hash = hash_murmur3_one_float(gizmo_handle_scale, hash);
	hash = hash_murmur3_one_32(inspector_property_height, hash);
	hash = hash_murmur3_one_float(subresource_hue_tint, hash);

	hash = hash_murmur3_one_float(default_contrast, hash);

	// Generated properties.

	hash = hash_murmur3_one_32((int)dark_theme, hash);
	hash = hash_murmur3_one_32((int)dark_icon_and_font, hash);

	return hash;
}

uint32_t EditorThemeManager::ThemeConfiguration::hash_fonts() {
	uint32_t hash = hash_murmur3_one_float(EDSCALE);
	for (const char *setting : {
				 "interface/editor/fonts/font_antialiasing",
				 "interface/editor/fonts/font_hinting",
				 "interface/editor/fonts/font_subpixel_positioning",
				 "interface/editor/fonts/font_disable_embedded_bitmaps",
				 "interface/editor/fonts/font_allow_msdf",
				 "interface/editor/fonts/main_font_size",
				 "interface/editor/fonts/main_font_custom_opentype_features",
				 "interface/editor/fonts/code_font_contextual_ligatures",
				 "interface/editor/fonts/code_font_custom_opentype_features",
				 "interface/editor/fonts/code_font_custom_variations",
				 "interface/editor/fonts/code_font_size",
				 "text_editor/help/help_font_size",
				 "text_editor/help/help_title_font_size",
				 "text_editor/help/help_source_font_size",
				 "run/output/font_size",
		 }) {
		const Variant value = EDITOR_GET(setting);
		hash = hash_murmur3_one_32(value.hash(), hash);
	}
	for (const char *setting : { "interface/editor/fonts/main_font", "interface/editor/fonts/main_font_bold", "interface/editor/fonts/code_font" }) {
		const String path = EDITOR_GET(setting);
		hash = hash_murmur3_one_32(path.hash(), hash);
		if (!path.is_empty() && FileAccess::exists(path)) {
			hash = hash_murmur3_one_64(FileAccess::get_modified_time(path), hash);
		}
	}
	return hash;
}

uint32_t EditorThemeManager::ThemeConfiguration::hash_icons(bool p_include_accent) {
	uint32_t hash = hash_murmur3_one_float(EDSCALE);

	if (p_include_accent) {
		hash = hash_murmur3_one_32(accent_color.to_rgba32(), hash);
	}
	hash = hash_murmur3_one_32(style.hash(), hash);
	hash = hash_murmur3_one_float(icon_saturation, hash);
	hash = hash_murmur3_one_32(thumb_size, hash);
	hash = hash_murmur3_one_float(gizmo_handle_scale, hash);
	hash = hash_murmur3_one_32((int)dark_theme, hash);
	hash = hash_murmur3_one_32((int)dark_icon_and_font, hash);

	return hash;
}

// Benchmarks.

int EditorThemeManager::benchmark_run = 0;

String EditorThemeManager::get_benchmark_key() {
	if (benchmark_run == 0) {
		return "EditorTheme (Startup)";
	}

	return vformat("EditorTheme (Run %d)", benchmark_run);
}

// Generation helper methods.

Ref<StyleBoxTexture> EditorThemeManager::make_stylebox(Ref<Texture2D> p_texture, float p_left, float p_top, float p_right, float p_bottom, float p_margin_left, float p_margin_top, float p_margin_right, float p_margin_bottom, bool p_draw_center) {
	Ref<StyleBoxTexture> style(memnew(StyleBoxTexture));
	style->set_texture(p_texture);
	style->set_texture_margin_individual(p_left * EDSCALE, p_top * EDSCALE, p_right * EDSCALE, p_bottom * EDSCALE);
	style->set_content_margin_individual((p_left + p_margin_left) * EDSCALE, (p_top + p_margin_top) * EDSCALE, (p_right + p_margin_right) * EDSCALE, (p_bottom + p_margin_bottom) * EDSCALE);
	style->set_draw_center(p_draw_center);
	return style;
}

Ref<StyleBoxEmpty> EditorThemeManager::make_empty_stylebox(float p_margin_left, float p_margin_top, float p_margin_right, float p_margin_bottom) {
	Ref<StyleBoxEmpty> style(memnew(StyleBoxEmpty));
	style->set_content_margin_individual(p_margin_left * EDSCALE, p_margin_top * EDSCALE, p_margin_right * EDSCALE, p_margin_bottom * EDSCALE);
	return style;
}

Ref<StyleBoxFlat> EditorThemeManager::make_flat_stylebox(Color p_color, float p_margin_left, float p_margin_top, float p_margin_right, float p_margin_bottom, int p_corner_width) {
	Ref<StyleBoxFlat> style(memnew(StyleBoxFlat));
	style->set_bg_color(p_color);
	// Adjust level of detail based on the corners' effective sizes.
	style->set_corner_detail(Math::ceil(0.8 * p_corner_width * EDSCALE));
	style->set_corner_radius_all(p_corner_width * EDSCALE);
	style->set_content_margin_individual(p_margin_left * EDSCALE, p_margin_top * EDSCALE, p_margin_right * EDSCALE, p_margin_bottom * EDSCALE);
	return style;
}

Ref<StyleBoxLine> EditorThemeManager::make_line_stylebox(Color p_color, int p_thickness, float p_grow_begin, float p_grow_end, bool p_vertical) {
	Ref<StyleBoxLine> style(memnew(StyleBoxLine));
	style->set_color(p_color);
	style->set_grow_begin(p_grow_begin);
	style->set_grow_end(p_grow_end);
	style->set_thickness(p_thickness);
	style->set_vertical(p_vertical);
	return style;
}

// Theme generation and population routines.

Ref<EditorTheme> EditorThemeManager::_create_base_theme(const Ref<EditorTheme> &p_old_theme) {
	OS::get_singleton()->benchmark_begin_measure(get_benchmark_key(), "Create Base Theme");

	Ref<EditorTheme> theme = memnew(EditorTheme);
	ThemeConfiguration config = _create_theme_config();
	const Dictionary external_palette = _get_external_palette(config.dark_theme);
	if (!external_palette.is_empty()) {
		config.base_color = _get_palette_color(external_palette, "surface", config.base_color);
		config.accent_color = _get_palette_color(external_palette, "primary", config.accent_color);
		config.dark_theme = config.base_color.get_luminance() < 0.5;
		if (int(EDITOR_GET("interface/theme/icon_and_font_color")) == AUTO_COLOR) {
			config.dark_icon_and_font = config.dark_theme;
		}
	}
	theme->set_generated_hash(config.hash());
	theme->set_generated_fonts_hash(config.hash_fonts());
	theme->set_generated_icons_hash(config.hash_icons());

	print_verbose(vformat("EditorTheme: Generating new theme for the config '%d'.", theme->get_generated_hash()));

	bool is_default_style = config.style == "Modern";
	if (is_default_style) {
		ThemeModern::populate_shared_styles(theme, config);
	} else {
		ThemeClassic::populate_shared_styles(theme, config);
	}

	OS::get_singleton()->benchmark_begin_measure(get_benchmark_key(), "Register Icons");
	editor_configure_icons(config.dark_icon_and_font);
	const uint32_t neutral_icons_hash = config.hash_icons(false);
	if (editor_generated_icons.is_null() || editor_generated_icons_hash != theme->get_generated_icons_hash()) {
		const Ref<Theme> previous_icons = editor_neutral_icons_hash == neutral_icons_hash ? editor_generated_icons : Ref<Theme>();
		editor_generated_icons.instantiate();
		for (const StringName &color : { SNAME("accent_color"), SNAME("error_color"), SNAME("success_color"), SNAME("warning_color") }) {
			editor_generated_icons->set_color(color, EditorStringName(Editor), theme->get_color(color, EditorStringName(Editor)));
		}
		editor_register_icons(editor_generated_icons, config.dark_icon_and_font, config.icon_saturation, config.thumb_size, config.gizmo_handle_scale, previous_icons);
		editor_generated_icons_hash = theme->get_generated_icons_hash();
		editor_neutral_icons_hash = neutral_icons_hash;
	}
	editor_copy_icons(theme, editor_generated_icons);
	OS::get_singleton()->benchmark_end_measure(get_benchmark_key(), "Register Icons");

	OS::get_singleton()->benchmark_begin_measure(get_benchmark_key(), "Register Fonts");
	if (editor_generated_fonts.is_null() || editor_generated_fonts_hash != theme->get_generated_fonts_hash()) {
		editor_generated_fonts.instantiate();
		editor_register_fonts(editor_generated_fonts);
		editor_generated_fonts_hash = theme->get_generated_fonts_hash();
	}
	theme->merge_with(editor_generated_fonts);
	OS::get_singleton()->benchmark_end_measure(get_benchmark_key(), "Register Fonts");

	print_verbose("EditorTheme: Generating new styles.");

	if (is_default_style) {
		ThemeModern::populate_standard_styles(theme, config);
		ThemeModern::populate_editor_styles(theme, config);
	} else {
		ThemeClassic::populate_standard_styles(theme, config);
		ThemeClassic::populate_editor_styles(theme, config);
	}

	if (!external_palette.is_empty()) {
		_apply_external_palette(theme, external_palette);
	}

	_populate_text_editor_styles(theme, config);
	_populate_visual_shader_styles(theme, config);

	OS::get_singleton()->benchmark_end_measure(get_benchmark_key(), "Create Base Theme");
	return theme;
}

EditorThemeManager::ThemeConfiguration EditorThemeManager::_create_theme_config() {
	ThemeConfiguration config;

	// Basic properties.

	config.style = EDITOR_GET("interface/theme/style");
	config.preset = EDITOR_GET("interface/theme/color_preset");
	config.spacing_preset = EDITOR_GET("interface/theme/spacing_preset");

	config.base_color = EDITOR_GET("interface/theme/base_color");
	config.accent_color = EDITOR_GET("interface/theme/accent_color");
	config.contrast = EDITOR_GET("interface/theme/contrast");
	config.icon_saturation = EDITOR_GET("interface/theme/icon_saturation");
	config.corner_radius = EDITOR_GET("interface/theme/corner_radius");

	// Extra properties.

	config.base_spacing = EDITOR_GET("interface/theme/base_spacing");
	config.extra_spacing = EDITOR_GET("interface/theme/additional_spacing");
	// Ensure borders are visible when using an editor scale below 100%.
	config.border_width = CLAMP((int)EDITOR_GET("interface/theme/border_size"), 0, 2) * MAX(1, EDSCALE);

	config.draw_extra_borders = EDITOR_GET("interface/theme/draw_extra_borders");
	config.draw_relationship_lines = EDITOR_GET("interface/theme/draw_relationship_lines");
	config.relationship_line_opacity = EDITOR_GET("interface/theme/relationship_line_opacity");
	config.thumb_size = EDITOR_GET("filesystem/file_dialog/thumbnail_size");
	config.class_icon_size = 16 * EDSCALE;
	config.enable_touch_optimizations = EDITOR_GET("interface/touchscreen/enable_touch_optimizations");
	config.gizmo_handle_scale = EDITOR_GET("interface/touchscreen/scale_gizmo_handles");
	config.subresource_hue_tint = EDITOR_GET("docks/property_editor/subresource_hue_tint");
	config.dragging_hover_wait_msec = (float)EDITOR_GET("interface/editor/timers/dragging_hover_wait_seconds") * 1000;
	config.max_sticky_tree_items = EDITOR_GET("interface/editor/appearance/max_sticky_tree_items");

	// Handle theme style.
	if (config.preset != "Custom") {
		if (config.style == "Classic") {
			config.draw_relationship_lines = RELATIONSHIP_ALL;
			config.corner_radius = 3;
		} else { // Default
			config.draw_relationship_lines = config.default_relationship_lines;
			config.corner_radius = config.default_corner_radius;
		}

		EditorSettings::get_singleton()->set_initial_value("interface/theme/draw_relationship_lines", config.draw_relationship_lines);
		EditorSettings::get_singleton()->set_initial_value("interface/theme/corner_radius", config.corner_radius);

		// Enforce values in case they were adjusted or overridden.
		EditorSettings::get_singleton()->set_manually("interface/theme/draw_relationship_lines", config.draw_relationship_lines);
		EditorSettings::get_singleton()->set_manually("interface/theme/corner_radius", config.corner_radius);
	}

	// Handle color preset.
	{
		const bool follow_system_theme = EDITOR_GET("interface/theme/follow_system_theme");
		const bool use_system_accent_color = EDITOR_GET("interface/theme/use_system_accent_color");
		DisplayServer *display_server = DisplayServer::get_singleton();
		Color system_base_color = display_server->get_base_color();
		Color system_accent_color = display_server->get_accent_color();

		if (follow_system_theme) {
			String dark_theme = "Default";
			String light_theme = "Light";

			config.preset = light_theme; // Assume light theme if we can't detect system theme attributes.

			if (system_base_color == Color(0, 0, 0, 0)) {
				if (display_server->is_dark_mode_supported() && display_server->is_dark_mode()) {
					config.preset = dark_theme;
				}
			} else {
				if (system_base_color.get_luminance() < 0.5) {
					config.preset = dark_theme;
				}
			}
		}

		if (config.preset != "Custom") {
			Color preset_accent_color;
			Color preset_base_color;
			float preset_contrast = config.default_contrast;
			bool preset_draw_extra_borders = false;
			float preset_icon_saturation = config.default_icon_saturation;

			// A negative contrast rate looks better for light themes, since it better follows the natural order of UI "elevation".
			const float light_contrast = -0.06;

			// Please use alphabetical order if you're adding a new color preset here.
			if (config.preset == "Black (OLED)") {
				preset_accent_color = Color(0.45, 0.75, 1.0);
				preset_base_color = Color(0, 0, 0);
				// The contrast rate value is irrelevant on a fully black theme.
				preset_contrast = 0.0;
				preset_draw_extra_borders = true;
			} else if (config.preset == "Breeze Dark") {
				preset_accent_color = Color(0.239, 0.682, 0.914);
				preset_base_color = Color(0.1255, 0.1373, 0.149);
			} else if (config.preset == "Godot 2") {
				preset_accent_color = Color(0.53, 0.67, 0.89);
				preset_base_color = Color(0.24, 0.23, 0.27);
				preset_icon_saturation = 1;
			} else if (config.preset == "Godot 3") {
				preset_accent_color = Color(0.44, 0.73, 0.98);
				preset_base_color = Color(0.21, 0.24, 0.29);
				preset_icon_saturation = 1;
			} else if (config.preset == "Gray") {
				preset_accent_color = Color(0.44, 0.73, 0.98);
				preset_base_color = Color(0.24, 0.24, 0.24);
			} else if (config.preset == "Light") {
				preset_accent_color = Color(0.18, 0.50, 1.00);
				preset_base_color = Color(0.9, 0.9, 0.9);
				preset_contrast = light_contrast;
				preset_icon_saturation = 1;
			} else if (config.preset == "Solarized (Dark)") {
				preset_accent_color = Color(0.15, 0.55, 0.82);
				preset_base_color = Color(0.03, 0.21, 0.26);
				preset_contrast = 0.23;
			} else if (config.preset == "Solarized (Light)") {
				preset_accent_color = Color(0.15, 0.55, 0.82);
				preset_base_color = Color(0.89, 0.86, 0.79);
				preset_contrast = light_contrast;
			} else { // Default
				preset_accent_color = Color(0.337, 0.62, 1.0);
				preset_base_color = Color(0.161, 0.161, 0.161);
			}

			config.accent_color = preset_accent_color;
			config.base_color = preset_base_color;
			config.contrast = preset_contrast;
			config.draw_extra_borders = preset_draw_extra_borders;
			config.icon_saturation = preset_icon_saturation;

			EditorSettings::get_singleton()->set_initial_value("interface/theme/accent_color", config.accent_color);
			EditorSettings::get_singleton()->set_initial_value("interface/theme/base_color", config.base_color);
			EditorSettings::get_singleton()->set_initial_value("interface/theme/contrast", config.contrast);
			EditorSettings::get_singleton()->set_initial_value("interface/theme/draw_extra_borders", config.draw_extra_borders);
			EditorSettings::get_singleton()->set_initial_value("interface/theme/icon_saturation", config.icon_saturation);
		}

		if (use_system_accent_color && system_accent_color != Color(0, 0, 0, 0)) {
			config.accent_color = system_accent_color;
			config.preset = "Custom";
		}

		// Enforce values in case they were adjusted or overridden.
		EditorSettings::get_singleton()->set_manually("interface/theme/color_preset", config.preset);
		EditorSettings::get_singleton()->set_manually("interface/theme/accent_color", config.accent_color);
		EditorSettings::get_singleton()->set_manually("interface/theme/base_color", config.base_color);
		EditorSettings::get_singleton()->set_manually("interface/theme/contrast", config.contrast);
		EditorSettings::get_singleton()->set_manually("interface/theme/draw_extra_borders", config.draw_extra_borders);
		EditorSettings::get_singleton()->set_manually("interface/theme/icon_saturation", config.icon_saturation);
	}

	// Handle theme spacing preset.
	{
		if (config.spacing_preset != "Custom") {
			int preset_base_spacing = 0;
			int preset_extra_spacing = 0;
			Size2 preset_dialogs_buttons_min_size;

			if (config.spacing_preset == "Compact") {
				preset_base_spacing = 2;
				preset_extra_spacing = 2;
				preset_dialogs_buttons_min_size = Size2(90, 26);
			} else if (config.spacing_preset == "Spacious") {
				preset_base_spacing = 6;
				preset_extra_spacing = 2;
				preset_dialogs_buttons_min_size = Size2(112, 36);
			} else { // Default
				preset_base_spacing = 4;
				preset_extra_spacing = 0;
				preset_dialogs_buttons_min_size = Size2(105, 34);
			}

			config.base_spacing = preset_base_spacing;
			config.extra_spacing = preset_extra_spacing;
			config.dialogs_buttons_min_size = preset_dialogs_buttons_min_size;

			EditorSettings::get_singleton()->set_initial_value("interface/theme/base_spacing", config.base_spacing);
			EditorSettings::get_singleton()->set_initial_value("interface/theme/additional_spacing", config.extra_spacing);
		}

		// Enforce values in case they were adjusted or overridden.
		EditorSettings::get_singleton()->set_manually("interface/theme/spacing_preset", config.spacing_preset);
		EditorSettings::get_singleton()->set_manually("interface/theme/base_spacing", config.base_spacing);
		EditorSettings::get_singleton()->set_manually("interface/theme/additional_spacing", config.extra_spacing);
	}

	// Generated properties.

	config.dark_theme = is_dark_theme();
	config.dark_icon_and_font = is_dark_icon_and_font();

	config.base_margin = config.base_spacing;
	config.increased_margin = config.base_spacing + config.extra_spacing * 0.75;
	config.separation_margin = (config.base_spacing + config.extra_spacing / 2) * EDSCALE;
	config.popup_margin = config.base_margin * 2.4 * EDSCALE;
	// Make sure content doesn't stick to window decorations; this can be fixed in future with layout changes.
	config.window_border_margin = MAX(1, config.base_margin * EDSCALE);
	config.top_bar_separation = MAX(1, config.base_margin * EDSCALE);

	// Force the v_separation to be even so that the spacing on top and bottom is even.
	// If the vsep is odd and cannot be split into 2 even groups (of pixels), then it will be lopsided.
	// We add 2 to the vsep to give it some extra spacing which looks a bit more modern (see Windows, for example).
	const int separation_base = config.increased_margin + 6;
	config.forced_even_separation = separation_base + (separation_base % 2);

	return config;
}

void _load_text_editor_theme() {
	EditorSettings *settings = EditorSettings::get_singleton();
	const String theme_name = settings->get_setting("text_editor/theme/color_theme");

	ERR_FAIL_COND(EditorSettings::is_default_text_editor_theme(theme_name.get_file().to_lower()));

	const String theme_path = EditorPaths::get_singleton()->get_text_editor_themes_dir().path_join(theme_name + ".tet");

	Ref<ConfigFile> cf;
	cf.instantiate();
	Error err = cf->load(theme_path);
	ERR_FAIL_COND_MSG(err != OK, vformat("Failed to load text editor theme file '%s': %s", theme_name, error_names[err]));

	const PackedStringArray keys = cf->get_section_keys("color_theme");

	for (const String &key : keys) {
		const String setting_key = "text_editor/theme/highlighting/" + key;
		// Don't load if it's not an actual setting, or if it isn't a color setting.
		if (!settings->has_setting(setting_key) || !key.contains("color")) {
			continue;
		}
		const String val = cf->get_value("color_theme", key);
		// Make sure it is actually a color.
		if (val.is_valid_html_color()) {
			const Color color_value = Color::html(val);
			// Change manually to prevent settings_changed spam.
			settings->set_initial_value(setting_key, color_value);
			settings->set_manually(setting_key, color_value);
		}
	}
	// If it doesn't load a setting just use what is currently loaded.
}

void EditorThemeManager::_populate_text_editor_styles(const Ref<EditorTheme> &p_theme, ThemeConfiguration &p_config) {
	const String text_editor_color_theme = EDITOR_GET("text_editor/theme/color_theme");
	const bool is_default_theme = text_editor_color_theme == "Default";
	const bool is_godot2_theme = text_editor_color_theme == "Godot 2";
	const bool is_custom_theme = text_editor_color_theme == "Custom";
	if (is_default_theme || is_godot2_theme || is_custom_theme) {
		HashMap<StringName, Color> colors;
		if (is_default_theme || is_custom_theme) {
			// Adaptive colors for comments and elements with lower relevance.
			const Color dim_color = Color(p_config.font_color, 0.5);
			const float mono_value = p_config.mono_color.r;
			const Color alpha1 = Color(mono_value, mono_value, mono_value, 0.07);
			const Color alpha2 = Color(mono_value, mono_value, mono_value, 0.14);
			const Color alpha3 = Color(mono_value, mono_value, mono_value, 0.27);

			// Syntax highlight token colors.
			colors["text_editor/theme/highlighting/symbol_color"] = p_config.dark_icon_and_font ? Color(0.67, 0.79, 1) : Color(0, 0, 0.61);
			colors["text_editor/theme/highlighting/keyword_color"] = p_config.dark_icon_and_font ? Color(1.0, 0.44, 0.52) : Color(0.9, 0.135, 0.51);
			colors["text_editor/theme/highlighting/control_flow_keyword_color"] = p_config.dark_icon_and_font ? Color(1.0, 0.55, 0.8) : Color(0.743, 0.12, 0.8);
			colors["text_editor/theme/highlighting/base_type_color"] = p_config.dark_icon_and_font ? Color(0.26, 1.0, 0.76) : Color(0, 0.6, 0.2);
			colors["text_editor/theme/highlighting/engine_type_color"] = p_config.dark_icon_and_font ? Color(0.56, 1, 0.86) : Color(0.11, 0.55, 0.4);
			colors["text_editor/theme/highlighting/user_type_color"] = p_config.dark_icon_and_font ? Color(0.78, 1, 0.93) : Color(0.18, 0.45, 0.4);
			colors["text_editor/theme/highlighting/comment_color"] = p_config.dark_icon_and_font ? dim_color : Color(0.08, 0.08, 0.08, 0.5);
			colors["text_editor/theme/highlighting/doc_comment_color"] = p_config.dark_icon_and_font ? Color(0.6, 0.7, 0.8, 0.8) : Color(0.15, 0.15, 0.4, 0.7);
			colors["text_editor/theme/highlighting/string_color"] = p_config.dark_icon_and_font ? Color(1, 0.93, 0.63) : Color(0.6, 0.42, 0);
			colors["text_editor/theme/highlighting/string_placeholder_color"] = p_config.dark_icon_and_font ? Color(1, 0.75, 0.4) : Color(0.93, 0.6, 0.33);

			// Use the brightest background color on a light theme (which generally uses a negative contrast rate).
			colors["text_editor/theme/highlighting/background_color"] = p_config.base_color.lerp(Color(0, 0, 0), p_config.contrast * (p_config.dark_icon_and_font ? 1.2 : 1.8)).clamp();
			colors["text_editor/theme/highlighting/completion_background_color"] = p_config.base_color.lerp(Color(0, 0, 0), p_config.contrast * 0.3).clamp();
			colors["text_editor/theme/highlighting/completion_selected_color"] = alpha1;
			colors["text_editor/theme/highlighting/completion_existing_color"] = alpha2;
			// Same opacity as the scroll grabber editor icon.
			colors["text_editor/theme/highlighting/completion_scroll_color"] = Color(mono_value, mono_value, mono_value, 0.29);
			colors["text_editor/theme/highlighting/completion_scroll_hovered_color"] = Color(mono_value, mono_value, mono_value, 0.4);
			colors["text_editor/theme/highlighting/completion_font_color"] = p_config.font_color;
			colors["text_editor/theme/highlighting/text_color"] = p_config.font_color;
			colors["text_editor/theme/highlighting/line_number_color"] = dim_color;
			colors["text_editor/theme/highlighting/safe_line_number_color"] = p_config.dark_icon_and_font ? (dim_color * Color(1, 1.2, 1, 1.5)) : Color(0, 0.4, 0, 0.75);
			colors["text_editor/theme/highlighting/caret_color"] = p_config.mono_color;
			colors["text_editor/theme/highlighting/caret_background_color"] = p_config.mono_color.inverted();
			colors["text_editor/theme/highlighting/text_selected_color"] = Color(0, 0, 0, 0);
			colors["text_editor/theme/highlighting/selection_color"] = p_config.selection_color;
			colors["text_editor/theme/highlighting/brace_mismatch_color"] = p_config.dark_icon_and_font ? p_config.error_color : Color(1, 0.08, 0, 1);
			colors["text_editor/theme/highlighting/current_line_color"] = alpha1;
			// Contrast is positive in dark themes and negative in light themes. Lerping with a negative weight
			// gives us lighter lines than base_color in dark themes and darker lines in light themes.
			colors["text_editor/theme/highlighting/line_length_guideline_color"] = p_config.base_color.lerp(Color(0, 0, 0), p_config.contrast * -1.25).clamp();
			colors["text_editor/theme/highlighting/word_highlighted_color"] = alpha1;
			colors["text_editor/theme/highlighting/number_color"] = p_config.dark_icon_and_font ? Color(0.63, 1, 0.88) : Color(0, 0.55, 0.28, 1);
			colors["text_editor/theme/highlighting/function_color"] = p_config.dark_icon_and_font ? Color(0.34, 0.7, 1.0) : Color(0, 0.225, 0.9, 1);
			colors["text_editor/theme/highlighting/member_variable_color"] = p_config.dark_icon_and_font ? Color(0.34, 0.7, 1.0).lerp(p_config.mono_color, 0.6) : Color(0, 0.4, 0.68, 1);
			colors["text_editor/theme/highlighting/mark_color"] = Color(p_config.error_color.r, p_config.error_color.g, p_config.error_color.b, 0.3);
			colors["text_editor/theme/highlighting/warning_color"] = Color(p_config.warning_color.r, p_config.warning_color.g, p_config.warning_color.b, 0.15);
			colors["text_editor/theme/highlighting/bookmark_color"] = Color(0.08, 0.49, 0.98);
			colors["text_editor/theme/highlighting/breakpoint_color"] = p_config.dark_icon_and_font ? p_config.error_color : Color(1, 0.27, 0.2, 1);
			colors["text_editor/theme/highlighting/executing_line_color"] = Color(0.98, 0.89, 0.27);
			colors["text_editor/theme/highlighting/code_folding_color"] = alpha3;
			colors["text_editor/theme/highlighting/folded_code_region_color"] = Color(0.68, 0.46, 0.77, 0.2);
			colors["text_editor/theme/highlighting/search_result_color"] = alpha1;
			colors["text_editor/theme/highlighting/search_result_border_color"] = p_config.dark_icon_and_font ? Color(0.41, 0.61, 0.91, 0.38) : Color(0, 0.4, 1, 0.38);
			colors["text_editor/theme/highlighting/warning_underline_color"] = Color(0.89, 0.7, 0.2);
			colors["text_editor/theme/highlighting/error_underline_color"] = Color(1.0, 0.0, 0.0);

			if (p_config.dark_icon_and_font) {
				colors["text_editor/theme/highlighting/gdscript/function_definition_color"] = Color(0.4, 0.9, 1.0);
				colors["text_editor/theme/highlighting/gdscript/global_function_color"] = Color(0.64, 0.64, 0.96);
				colors["text_editor/theme/highlighting/gdscript/node_path_color"] = Color(0.72, 0.77, 0.49);
				colors["text_editor/theme/highlighting/gdscript/node_reference_color"] = Color(0.39, 0.76, 0.35);
				colors["text_editor/theme/highlighting/gdscript/annotation_color"] = Color(1.0, 0.7, 0.45);
				colors["text_editor/theme/highlighting/gdscript/string_name_color"] = Color(1.0, 0.76, 0.65);
				colors["text_editor/theme/highlighting/comment_markers/critical_color"] = Color(0.77, 0.35, 0.35);
				colors["text_editor/theme/highlighting/comment_markers/warning_color"] = Color(0.72, 0.61, 0.48);
				colors["text_editor/theme/highlighting/comment_markers/notice_color"] = Color(0.56, 0.67, 0.51);
			} else {
				colors["text_editor/theme/highlighting/gdscript/function_definition_color"] = Color(0, 0.6, 0.6);
				colors["text_editor/theme/highlighting/gdscript/global_function_color"] = Color(0.36, 0.18, 0.72);
				colors["text_editor/theme/highlighting/gdscript/node_path_color"] = Color(0.18, 0.55, 0);
				colors["text_editor/theme/highlighting/gdscript/node_reference_color"] = Color(0.0, 0.5, 0);
				colors["text_editor/theme/highlighting/gdscript/annotation_color"] = Color(0.8, 0.37, 0);
				colors["text_editor/theme/highlighting/gdscript/string_name_color"] = Color(0.8, 0.56, 0.45);
				colors["text_editor/theme/highlighting/comment_markers/critical_color"] = Color(0.8, 0.14, 0.14);
				colors["text_editor/theme/highlighting/comment_markers/warning_color"] = Color(0.75, 0.39, 0.03);
				colors["text_editor/theme/highlighting/comment_markers/notice_color"] = Color(0.24, 0.54, 0.09);
			}
		} else if (is_godot2_theme) {
			colors = EditorSettings::get_godot2_text_editor_theme();
		}
		EditorSettings *settings = EditorSettings::get_singleton();
		for (const KeyValue<StringName, Color> &setting : colors) {
			settings->set_initial_value(setting.key, setting.value);
			if (is_default_theme || is_godot2_theme) {
				settings->set_manually(setting.key, setting.value);
			}
		}
	} else {
		// Custom user theme.
		_load_text_editor_theme();
	}

	// Now theme is loaded, apply it to CodeEdit.
	p_theme->set_font(SceneStringName(font), "CodeEdit", p_theme->get_font(SNAME("source"), EditorStringName(EditorFonts)));
	p_theme->set_font_size(SceneStringName(font_size), "CodeEdit", p_theme->get_font_size(SNAME("source_size"), EditorStringName(EditorFonts)));

	/* clang-format off */
	p_theme->set_icon("tab",                  "CodeEdit", p_theme->get_icon(SNAME("GuiTab"), EditorStringName(EditorIcons)));
	p_theme->set_icon("space",                "CodeEdit", p_theme->get_icon(SNAME("GuiSpace"), EditorStringName(EditorIcons)));
	p_theme->set_icon("folded",               "CodeEdit", p_theme->get_icon(SNAME("CodeFoldedRightArrow"), EditorStringName(EditorIcons)));
	p_theme->set_icon("can_fold",             "CodeEdit", p_theme->get_icon(SNAME("CodeFoldDownArrow"), EditorStringName(EditorIcons)));
	p_theme->set_icon("folded_code_region",   "CodeEdit", p_theme->get_icon(SNAME("CodeRegionFoldedRightArrow"), EditorStringName(EditorIcons)));
	p_theme->set_icon("can_fold_code_region", "CodeEdit", p_theme->get_icon(SNAME("CodeRegionFoldDownArrow"), EditorStringName(EditorIcons)));
	p_theme->set_icon("executing_line",       "CodeEdit", p_theme->get_icon(SNAME("TextEditorPlay"), EditorStringName(EditorIcons)));
	p_theme->set_icon("breakpoint",           "CodeEdit", p_theme->get_icon(SNAME("Breakpoint"), EditorStringName(EditorIcons)));
	/* clang-format on */

	p_theme->set_constant("line_spacing", "CodeEdit", EDITOR_GET("text_editor/appearance/whitespace/line_spacing"));

	const Color background_color = EDITOR_GET("text_editor/theme/highlighting/background_color");
	Ref<StyleBoxFlat> code_edit_stylebox = make_flat_stylebox(background_color, 0, p_config.widget_margin.y, p_config.widget_margin.x, p_config.widget_margin.y, p_config.corner_radius);
	p_theme->set_stylebox(CoreStringName(normal), "CodeEdit", code_edit_stylebox);
	p_theme->set_stylebox("read_only", "CodeEdit", code_edit_stylebox);
	p_theme->set_stylebox("focus", "CodeEdit", memnew(StyleBoxEmpty));

	/* clang-format off */
	p_theme->set_color("completion_background_color",     "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/completion_background_color"));
	p_theme->set_color("completion_selected_color",       "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/completion_selected_color"));
	p_theme->set_color("completion_existing_color",       "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/completion_existing_color"));
	p_theme->set_color("completion_scroll_color",         "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/completion_scroll_color"));
	p_theme->set_color("completion_scroll_hovered_color", "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/completion_scroll_hovered_color"));
	p_theme->set_color(SceneStringName(font_color),                      "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/text_color"));
	p_theme->set_color("line_number_color",               "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/line_number_color"));
	p_theme->set_color("caret_color",                     "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/caret_color"));
	p_theme->set_color("font_selected_color",             "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/text_selected_color"));
	p_theme->set_color("selection_color",                 "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/selection_color"));
	p_theme->set_color("brace_mismatch_color",            "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/brace_mismatch_color"));
	p_theme->set_color("current_line_color",              "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/current_line_color"));
	p_theme->set_color("line_length_guideline_color",     "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/line_length_guideline_color"));
	p_theme->set_color("word_highlighted_color",          "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/word_highlighted_color"));
	p_theme->set_color("bookmark_color",                  "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/bookmark_color"));
	p_theme->set_color("breakpoint_color",                "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/breakpoint_color"));
	p_theme->set_color("executing_line_color",            "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/executing_line_color"));
	p_theme->set_color("code_folding_color",              "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/code_folding_color"));
	p_theme->set_color("folded_code_region_color",        "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/folded_code_region_color"));
	p_theme->set_color("search_result_color",             "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/search_result_color"));
	p_theme->set_color("search_result_border_color",      "CodeEdit", EDITOR_GET("text_editor/theme/highlighting/search_result_border_color"));
	/* clang-format on */
}

void EditorThemeManager::_populate_visual_shader_styles(const Ref<EditorTheme> &p_theme, ThemeConfiguration &p_config) {
	EditorSettings *ed_settings = EditorSettings::get_singleton();
	String visual_shader_color_theme = ed_settings->get("editors/visual_editors/color_theme");
	if (visual_shader_color_theme == "Default") {
		// Connection type colors
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/scalar_color", Color(0.55, 0.55, 0.55), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/vector2_color", Color(0.44, 0.43, 0.64), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/vector3_color", Color(0.337, 0.314, 0.71), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/vector4_color", Color(0.7, 0.65, 0.147), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/boolean_color", Color(0.243, 0.612, 0.349), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/transform_color", Color(0.71, 0.357, 0.64), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/sampler_color", Color(0.659, 0.4, 0.137), true);

		// Node category colors (used for the node headers)
		ed_settings->set_initial_value("editors/visual_editors/category_colors/output_color", Color(0.26, 0.10, 0.15), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/color_color", Color(0.5, 0.5, 0.1), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/conditional_color", Color(0.208, 0.522, 0.298), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/input_color", Color(0.502, 0.2, 0.204), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/scalar_color", Color(0.1, 0.5, 0.6), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/textures_color", Color(0.5, 0.3, 0.1), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/transform_color", Color(0.5, 0.3, 0.5), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/utility_color", Color(0.2, 0.2, 0.2), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/vector_color", Color(0.2, 0.2, 0.5), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/special_color", Color(0.098, 0.361, 0.294), true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/particle_color", Color(0.12, 0.358, 0.8), true);

	} else if (visual_shader_color_theme == "Legacy") {
		// Connection type colors
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/scalar_color", Color(0.38, 0.85, 0.96), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/vector2_color", Color(0.74, 0.57, 0.95), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/vector3_color", Color(0.84, 0.49, 0.93), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/vector4_color", Color(1.0, 0.125, 0.95), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/boolean_color", Color(0.55, 0.65, 0.94), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/transform_color", Color(0.96, 0.66, 0.43), true);
		ed_settings->set_initial_value("editors/visual_editors/connection_colors/sampler_color", Color(1.0, 1.0, 0.0), true);

		// Node category colors (used for the node headers)
		Ref<StyleBoxFlat> gn_panel_style = p_theme->get_stylebox(SceneStringName(panel), "GraphNode");
		Color gn_bg_color = gn_panel_style->get_bg_color();
		ed_settings->set_initial_value("editors/visual_editors/category_colors/output_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/color_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/conditional_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/input_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/scalar_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/textures_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/transform_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/utility_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/vector_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/special_color", gn_bg_color, true);
		ed_settings->set_initial_value("editors/visual_editors/category_colors/particle_color", gn_bg_color, true);
	}
}

void EditorThemeManager::_reset_dirty_flag() {
	outdated_cache_dirty = true;
}

// Public interface for theme generation.

Ref<EditorTheme> EditorThemeManager::generate_theme(const Ref<EditorTheme> &p_old_theme) {
	OS::get_singleton()->benchmark_begin_measure(get_benchmark_key(), "Generate Theme");

	Ref<EditorTheme> theme = _create_base_theme(p_old_theme);

	OS::get_singleton()->benchmark_begin_measure(get_benchmark_key(), "Merge Custom Theme");

	const String custom_theme_path = EDITOR_GET("interface/theme/custom_theme");
	if (!custom_theme_path.is_empty()) {
		Ref<Theme> custom_theme = ResourceLoader::load(custom_theme_path);
		if (custom_theme.is_valid()) {
			theme->merge_with(custom_theme);
		}
	}

	OS::get_singleton()->benchmark_end_measure(get_benchmark_key(), "Merge Custom Theme");

	OS::get_singleton()->benchmark_end_measure(get_benchmark_key(), "Generate Theme");
	benchmark_run++;

	return theme;
}

bool EditorThemeManager::is_generated_theme_outdated() {
	// This list includes settings used by files in the editor/themes folder.
	// Note that the editor scale is purposefully omitted because it cannot be changed
	// without a restart, so there is no point regenerating the theme.

	if (outdated_cache_dirty) {
		// TODO: We can use this information more intelligently to do partial theme updates and speed things up.
		outdated_cache = EditorSettings::get_singleton()->check_changed_settings_in_group("interface/theme") ||
				EditorSettings::get_singleton()->check_changed_settings_in_group("interface/editor/fonts") ||
				EditorSettings::get_singleton()->check_changed_settings_in_group("interface/editor/appearance/max_sticky_tree_items") ||
				EditorSettings::get_singleton()->check_changed_settings_in_group("interface/touchscreen/enable_touch_optimizations") ||
				EditorSettings::get_singleton()->check_changed_settings_in_group("editors/visual_editors") ||
				EditorSettings::get_singleton()->check_changed_settings_in_group("text_editor/theme") ||
				EditorSettings::get_singleton()->check_changed_settings_in_group("text_editor/help/help") ||
				EditorSettings::get_singleton()->check_changed_settings_in_group("docks/property_editor/subresource_hue_tint") ||
				EditorSettings::get_singleton()->check_changed_settings_in_group("filesystem/file_dialog/thumbnail_size") ||
				EditorSettings::get_singleton()->check_changed_settings_in_group("run/output/font_size");

		// The outdated flag is relevant at the moment of changing editor settings.
		callable_mp_static(&EditorThemeManager::_reset_dirty_flag).call_deferred();
		outdated_cache_dirty = false;
	}

	return outdated_cache;
}

void EditorThemeManager::watch_palette_changes(Node *p_root) {
#ifdef LINUXBSD_ENABLED
	Timer *timer = memnew(Timer);
	timer->set_wait_time(1.0);
	timer->set_autostart(true);
	timer->set_ignore_time_scale(true);
	timer->set_process_mode(Node::PROCESS_MODE_ALWAYS);
	timer->connect("timeout", callable_mp_static(&EditorThemeManager::_poll_palette_files).bind(p_root));
	p_root->add_child(timer);
#endif
}

void EditorThemeManager::_poll_palette_files(Node *p_root) {
#ifdef LINUXBSD_ENABLED
	bool changed = false;
	for (KeyValue<String, PaletteFileStamp> &file : palette_files) {
		const PaletteFileStamp stamp = _get_palette_file_stamp(file.key);
		if (!(stamp == file.value)) {
			file.value = stamp;
			changed = true;
		}
	}
	if (changed) {
		set_theme_outdated();
		p_root->propagate_notification(EditorSettings::NOTIFICATION_EDITOR_SETTINGS_CHANGED);
	}
#endif
}

void EditorThemeManager::set_theme_outdated() {
	callable_mp_static(&EditorThemeManager::_reset_dirty_flag).call_deferred();
	outdated_cache_dirty = false;
	outdated_cache = true;
}

bool EditorThemeManager::is_dark_theme() {
	Color base_color = EDITOR_GET("interface/theme/base_color");
	return base_color.get_luminance() < 0.5;
}

bool EditorThemeManager::is_dark_icon_and_font() {
	int icon_font_color_setting = EDITOR_GET("interface/theme/icon_and_font_color");
	if (icon_font_color_setting == ColorMode::AUTO_COLOR) {
		return is_dark_theme();
	}

	return icon_font_color_setting == ColorMode::LIGHT_COLOR;
}

void EditorThemeManager::initialize() {
	EditorColorMap::create();
	EditorTheme::initialize();
}

void EditorThemeManager::finalize() {
	editor_generated_icons.unref();
	editor_generated_fonts.unref();
	EditorColorMap::finish();
	EditorTheme::finalize();
}
