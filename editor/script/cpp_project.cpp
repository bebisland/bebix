/**************************************************************************/
/*  cpp_project.cpp                                                       */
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

#include "cpp_project.h"

#include "core/config/project_settings.h"
#include "core/extension/gdextension_manager.h"
#include "core/io/file_access.h"
#include "core/io/json.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "editor/docks/scene_tree_dock.h"
#include "editor/editor_data.h"
#include "editor/editor_node.h"
#include "editor/export/editor_export_platform.h"
#include "editor/export/editor_export_preset.h"
#include "editor/file_system/editor_file_system.h"
#include "editor/scene/scene_tree_editor.h"
#include "editor/settings/editor_settings.h"

namespace CppProject {

static ProcessID creator = 0;
static HashMap<String, String> sources;

static constexpr const char *MANIFEST = "res://.godot/cpp/game.cpp.json";

static String helper_path() {
	return OS::get_singleton()->get_executable_path().get_base_dir().get_base_dir().path_join("bebix/cpp/build.py");
}

static void detach_removed(const HashMap<String, String> &p_previous) {
	// Runtime-only godot-cpp classes are native nodes with an editor placeholder.
	// Keep the node identity (including selections, undo references and inactive tabs).
	Vector<ObjectID> placeholders;
	ObjectDB::debug_objects([](Object *p_object, void *p_data) {
		if (p_object->is_extension_placeholder()) {
			static_cast<Vector<ObjectID> *>(p_data)->push_back(p_object->get_instance_id());
		}
	},
			&placeholders);
	bool changed = false;
	for (ObjectID id : placeholders) {
		Object *object = ObjectDB::get_instance(id);
		if (!object || !object->is_extension_placeholder() || !p_previous.has(object->get_class()) || sources.has(object->get_class())) {
			continue;
		}
		ObjectGDExtension *extension = ClassDB::get_placeholder_extension(object->get_class_name());
		if (extension->untrack_instance) {
			extension->untrack_instance(extension->tracking_userdata, object);
		}
		object->clear_internal_extension();
		object->notify_property_list_changed();
		changed = true;
	}
	if (changed && SceneTreeDock::get_singleton()) {
		SceneTreeDock::get_singleton()->get_tree_editor()->update_tree();
	}
}

static bool sync_sources() {
	if (creator || !FileAccess::exists(MANIFEST)) {
		return true;
	}
	Variant data = JSON::parse_string(FileAccess::get_file_as_string(MANIFEST));
	ERR_FAIL_COND_V(data.get_type() != Variant::DICTIONARY, false);
	Dictionary entries = data;
	const bool legacy = !FileAccess::exists("res://.godot/cpp/bases.json");
	bool prepare = legacy;
	for (const KeyValue<Variant, Variant> &entry : entries) {
		const String path = String("res://").path_join(entry.value);
		if (!FileAccess::exists(path) || (path.has_extension("cpp") && !FileAccess::exists(path.get_basename() + ".h"))) {
			prepare = true;
			break;
		}
	}
	if (prepare) {
		const String root = ProjectSettings::get_singleton()->globalize_path("res://");
		String log;
		int status = -1;
		List<String> args = { helper_path(), root, "--prepare" };
		GDExtensionManager *manager = GDExtensionManager::get_singleton();
		if (legacy && manager->is_extension_loaded(EXTENSION)) {
			// Older manifests did not store the native base. The last build may
			// still know it even if the header was deleted outside the editor.
			List<StringName> classes;
			ClassDB::get_extension_class_list(manager->get_extension(EXTENSION), &classes);
			Dictionary bases;
			for (const StringName &name : classes) {
				bases[name] = ClassDB::get_parent_class(name);
			}
			args.push_back("--legacy-bases");
			args.push_back(JSON::stringify(bases));
		}
		const Error err = OS::get_singleton()->execute("python3", args, &log, &status, true);
		ERR_FAIL_COND_V_MSG(err != OK || status != 0, false, "Could not synchronize C++ scripts: " + log);
		EditorData &editor = EditorNode::get_editor_data();
		for (const String &path : log.split("\n", false)) {
			if (path.begins_with("res://")) {
				const int idx = editor.get_edited_scene_from_path(path);
				if (idx >= 0) {
					editor.set_scene_modified_time(idx, FileAccess::get_modified_time(path));
				}
			}
		}
		data = JSON::parse_string(FileAccess::get_file_as_string(MANIFEST));
		ERR_FAIL_COND_V(data.get_type() != Variant::DICTIONARY, false);
		entries = data;
	}
	HashMap<String, String> previous = std::move(sources);
	sources.clear();
	for (const KeyValue<Variant, Variant> &entry : entries) {
		const String path = entry.value;
		if (path.is_relative_path() && (path.has_extension("cpp") || path.has_extension("hpp")) && !path.split("/").has("..")) {
			sources.insert(entry.key, String("res://").path_join(path));
		}
	}
	for (const KeyValue<String, String> &entry : previous) {
		if (!sources.has(entry.key)) {
			detach_removed(previous);
			break;
		}
	}
	if (sources.is_empty() && (prepare || !previous.is_empty())) {
		GDExtensionManager *manager = GDExtensionManager::get_singleton();
		if (manager->is_extension_loaded(EXTENSION)) {
			manager->unload_extension(EXTENSION);
		}
	}
	return true;
}

static void refresh_sources() {
	sync_sources();
}

static void migrate_project() {
	const String previous = "res://game.gdextension";
	if (FileAccess::exists(MANIFEST) || !FileAccess::exists("res://game.cpp.json") || !FileAccess::exists(previous)) {
		return;
	}
	const String root = ProjectSettings::get_singleton()->globalize_path("res://");
	String log;
	int status = -1;
	const Error err = OS::get_singleton()->execute("python3", { helper_path(), root, "--prepare" }, &log, &status, true);
	ERR_FAIL_COND_MSG(err != OK || status != 0, "Could not migrate C++ project: " + log);
	GDExtensionManager *manager = GDExtensionManager::get_singleton();
	if (!FileAccess::exists(previous) && manager->is_extension_loaded(previous)) {
		manager->unload_extension(previous);
	}
}

String source_path(const StringName &p_class) {
	if (sources.is_empty()) {
		return {};
	}
	const String *path = sources.getptr(p_class);
	return path ? *path : String();
}

static String script_path(const String &p_path) {
	return p_path.has_extension("h") ? p_path.get_basename() + ".cpp" : p_path;
}

String class_name(const String &p_path) {
	const String path = script_path(p_path);
	for (const KeyValue<String, String> &entry : sources) {
		if (entry.value == path) {
			return entry.key;
		}
	}
	return p_path.get_file().get_basename().to_pascal_case() + "Script";
}

bool is_source(const String &p_path) {
	return (p_path.has_extension("cpp") || p_path.has_extension("h") || p_path.has_extension("hpp")) && source_path(class_name(p_path)) == script_path(p_path);
}

void ensure_source_uids() {
	// Quick Open indexes resources by UID. Plain text files normally have none.
	EditorFileSystem *fs = EditorFileSystem::get_singleton();
	Vector<String> paths;
	for (const KeyValue<String, String> &entry : sources) {
		paths.push_back(entry.value);
		if (entry.value.has_extension("cpp")) {
			paths.push_back(entry.value.get_basename() + ".h");
		}
	}
	for (const String &path : paths) {
		if (fs->get_file_uid(path) != ResourceUID::INVALID_ID || !FileAccess::exists(path)) {
			continue;
		}
		if (!FileAccess::exists(path + ".uid")) {
			Ref<FileAccess> file = FileAccess::open(path + ".uid", FileAccess::WRITE);
			if (file.is_null()) {
				continue;
			}
			ResourceUID *uids = ResourceUID::get_singleton();
			file->store_line(uids->id_to_text(uids->create_id_for_path(path)));
		}
		fs->update_file(path);
	}
}

void initialize() {
#ifdef LINUXBSD_ENABLED
	GLOBAL_DEF_BASIC(PropertyInfo(Variant::INT, "cpp/build/backend", PROPERTY_HINT_ENUM, "Auto,Ninja,Make"), 0);
	GLOBAL_DEF_BASIC(PropertyInfo(Variant::INT, "cpp/build/compiler", PROPERTY_HINT_ENUM, "System,Clang,GCC"), 0);
	GLOBAL_DEF_BASIC(PropertyInfo(Variant::INT, "cpp/build/linker", PROPERTY_HINT_ENUM, "System,LLD,mold"), 0);
	GLOBAL_DEF_BASIC(PropertyInfo(Variant::INT, "cpp/build/optimization", PROPERTY_HINT_ENUM, "-O0,-O1,-O2,-O3,-Os"), 0);
	GLOBAL_DEF_BASIC(PropertyInfo(Variant::INT, "cpp/build/parallel_jobs", PROPERTY_HINT_RANGE, "1,256,1"), 6);
	GLOBAL_DEF_BASIC("cpp/build/use_ccache", false);
	GLOBAL_DEF_BASIC("cpp/build/verbose", false);
	migrate_project();
	refresh_sources();
	EditorFileSystem::get_singleton()->connect("filesystem_changed", callable_mp_static(refresh_sources));
	EditorNode::add_build_callback(build);
#endif
}

bool enabled() {
	return !sources.is_empty();
}

static List<String> build_arguments(const String &p_target) {
	String helper = helper_path();
	const char *backends[] = { "auto", "ninja", "make" };
	const char *compilers[] = { "c++", "clang++", "g++" };
	const char *linkers[] = { "", "lld", "mold" };
	const char *optimization[] = { "0", "1", "2", "3", "s" };
	List<String> args = { helper, ProjectSettings::get_singleton()->globalize_path("res://"), "--target", p_target,
		"--backend", backends[CLAMP(int(GLOBAL_GET("cpp/build/backend")), 0, 2)],
		"--compiler", compilers[CLAMP(int(GLOBAL_GET("cpp/build/compiler")), 0, 2)],
		"--linker", linkers[CLAMP(int(GLOBAL_GET("cpp/build/linker")), 0, 2)],
		"--optimize", optimization[CLAMP(int(GLOBAL_GET("cpp/build/optimization")), 0, 4)],
		"--jobs", itos(CLAMP(int(GLOBAL_GET("cpp/build/parallel_jobs")), 1, 256)) };
	if (bool(GLOBAL_GET("cpp/build/use_ccache"))) {
		args.push_back("--ccache");
	}
	if (p_target.begins_with("android.")) {
		args.push_back("--sdk");
		args.push_back(EDITOR_GET("export/android/android_sdk_path"));
	}
	return args;
}

static String run(const String &p_target) {
	if (creator) {
		ERR_FAIL_V_MSG("Build in progress.", "Wait for C++ class creation to finish before building the game.");
	}
	const List<String> args = build_arguments(p_target);
	String log;
	int status = -1;
	Error err = OS::get_singleton()->execute("python3", args, &log, &status, true);
	if (err != OK || status != 0) {
		ERR_PRINT("godot-cpp build failed for " + p_target + "\n" + log);
		return "godot-cpp build failed.\n" + log.right(700);
	}
	if (bool(GLOBAL_GET("cpp/build/verbose"))) {
		print_line(log);
	}
	return {};
}

bool build() {
	return sync_sources() && (!enabled() || run("linux.x86_64").is_empty());
}

bool build_export(const Ref<EditorExportPreset> &p_preset) {
	const Ref<EditorExportPlatform> platform = p_preset->get_platform();
	const String os = platform->get_os_name();
	List<String> features;
	platform->get_preset_features(p_preset, &features);
	if (os == "Web" && features.find("web_extensions")) {
		return run(features.find("threads") ? "web.threads.wasm32" : "web.nothreads.wasm32").is_empty();
	}
	if (os == "Android") {
		bool built = false;
		for (const String &arch : { String("arm64"), String("arm32"), String("x86_64"), String("x86_32") }) {
			if (features.find(arch)) {
				if (!run("android." + arch).is_empty()) {
					return false;
				}
				built = true;
			}
		}
		return built;
	}
	if ((os == "Windows" || os == "Linux") && features.find("x86_64")) {
		return run(os.to_lower() + ".x86_64").is_empty();
	}
	ERR_FAIL_V_MSG(false, "Unsupported godot-cpp export target. Web requires Extensions Support.");
}

static String log_path() {
	return ProjectSettings::get_singleton()->get_project_data_path().path_join("cpp-create.log");
}

String start_create(const String &p_path, const String &p_base) {
	if (creator) {
		return "A C++ class is still being built.";
	}
	refresh_sources();
	const String name = class_name(p_path);
	if (!name.is_valid_ascii_identifier() || (ClassDB::class_exists(name) && !ClassDB::is_class_runtime(name) && source_path(name) != p_path)) {
		return "Choose a unique C++ class name using ASCII letters, digits and underscores.";
	}
	List<String> args = build_arguments("linux.x86_64");
	args.push_back("--editor-log");
	args.push_back(ProjectSettings::get_singleton()->globalize_path(log_path()));
	args.push_back("--create");
	args.push_back(p_path.trim_prefix("res://"));
	args.push_back(name);
	args.push_back(p_base);
	if (OS::get_singleton()->create_process("python3", args, &creator) != OK) {
		creator = 0;
		return "Could not start the C++ build.";
	}
	return {};
}

bool is_creating() {
	return creator && OS::get_singleton()->is_process_running(creator);
}

String finish_create(const String &p_path, const String &p_base) {
	const int status = OS::get_singleton()->get_process_exit_code(creator);
	creator = 0;
	refresh_sources();
	const String name = class_name(p_path);
	if (p_path.has_extension("hpp")) {
		EditorFileSystem::get_singleton()->update_file(p_path);
	} else {
		EditorFileSystem::get_singleton()->update_files({ p_path, p_path.get_basename() + ".h" });
	}
	if (status != 0 || bool(GLOBAL_GET("cpp/build/verbose"))) {
		const String log = FileAccess::get_file_as_string(log_path());
		if (status != 0) {
			ERR_PRINT("godot-cpp build failed.\n" + log);
			return "C++ build failed. See the Output panel for details.\n" + log.right(600);
		}
		print_line(log);
	}
	GDExtensionManager *manager = GDExtensionManager::get_singleton();
	const String path = EXTENSION;
	bool loaded;
	if (manager->is_extension_loaded(path)) {
		loaded = ClassDB::class_exists(name) && !manager->get_extension(path)->has_library_changed();
		if (!loaded) {
			loaded = manager->reload_extension(path) == GDExtensionManager::LOAD_STATUS_OK;
		}
	} else {
		// Persist the extension list for the game process as well as loading it here.
		HashSet<String> extensions;
		const String list = GDExtension::get_extension_list_config_file();
		if (FileAccess::exists(list)) {
			for (const String &entry : FileAccess::get_file_as_string(list).split("\n", false)) {
				extensions.insert(entry.strip_edges());
			}
		}
		extensions.insert(path);
		manager->ensure_extensions_loaded(extensions);
		loaded = manager->is_extension_loaded(path);
	}

	if (!loaded || !ClassDB::class_exists(name)) {
		return "The GDExtension was built. Restart the editor to load " + name + ".";
	}
	if (!ClassDB::is_parent_class(name, p_base)) {
		return name + " does not extend " + p_base + ". Choose a compatible C++ class.";
	}
	return {};
}

} // namespace CppProject
