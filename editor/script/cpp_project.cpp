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

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/extension/gdextension_manager.h"
#include "core/io/file_access.h"
#include "core/io/json.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/os/os.h"
#include "editor/docks/filesystem_dock.h"
#include "editor/editor_data.h"
#include "editor/editor_node.h"
#include "editor/file_system/editor_file_system.h"
#include "editor/settings/editor_settings.h"

#ifdef __linux__
#include <sys/inotify.h>
#include <unistd.h>
#endif

namespace CppProject {

static ProcessID creator = 0;
static HashMap<String, String> sources;

static constexpr const char *MANIFEST = "res://.godot/cpp/game.cpp.json";

static String helper_path() {
	return OS::get_singleton()->get_executable_path().get_base_dir().get_base_dir().path_join("bebix/cpp/build.py");
}

static void refresh_placeholders(const HashMap<String, String> &p_previous) {
	// Runtime-only godot-cpp classes are native nodes with an editor placeholder.
	// Keep the node identity (including selections, undo references and inactive tabs).
	Vector<ObjectID> placeholders;
	ObjectDB::debug_objects([](Object *p_object, void *p_data) {
		if (p_object->is_extension_placeholder()) {
			static_cast<Vector<ObjectID> *>(p_data)->push_back(p_object->get_instance_id());
		}
	},
			&placeholders);
	for (ObjectID id : placeholders) {
		Object *object = ObjectDB::get_instance(id);
		if (!object || !object->is_extension_placeholder() || !p_previous.has(object->get_class())) {
			continue;
		}
		const String *path = sources.getptr(object->get_class());
		if (path && *path == p_previous[object->get_class()]) {
			continue;
		}
		if (!path) {
			ObjectGDExtension *extension = ClassDB::get_placeholder_extension(object->get_class_name());
			if (extension->untrack_instance) {
				extension->untrack_instance(extension->tracking_userdata, object);
			}
			object->clear_internal_extension();
		}
		// Changing a native placeholder in place bypasses Node's script setter.
		// Invalidate this row and its ancestors, including on source moves.
		if (Object::cast_to<Node>(object)) {
			object->emit_signal(SNAME("editor_state_changed"));
		}
		object->notify_property_list_changed();
	}
}

static void acknowledge_scenes(const String &log) {
	EditorData &editor = EditorNode::get_editor_data();
	for (const String &path : log.split("\n", false)) {
		if (path.begins_with("res://")) {
			const int idx = editor.get_edited_scene_from_path(path);
			if (idx >= 0) {
				editor.set_scene_modified_time(idx, FileAccess::get_modified_time(path));
			}
		}
	}
}

static bool sync_sources(bool p_startup = false) {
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
		if (!FileAccess::exists(path)) {
			prepare = true;
			break;
		}
	}
	if (prepare && p_startup) {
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
		acknowledge_scenes(log);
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
		if (!sources.has(entry.key) || sources[entry.key] != entry.value) {
			refresh_placeholders(previous);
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
	if (p_path.has_extension("h") || p_path.has_extension("hpp")) {
		const String cpp = p_path.get_basename() + ".cpp";
		for (const KeyValue<String, String> &entry : sources) {
			if (entry.value == cpp) {
				return cpp;
			}
		}
	}
	return p_path;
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
			for (const String &ext : { String(".h"), String(".hpp") }) {
				paths.push_back(entry.value.get_basename() + ext);
			}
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

// Keep the compiler in a separate process. Only publication of a completed
// build and GDExtension reloads run on the editor thread.
static ProcessID automatic = 0;
static String creating_path;
static Callable resume_play;
static bool resuming = false;
static bool failed = false;
static bool exporting = false;
static uint64_t rebuild_at = 0;
static HashMap<String, uint64_t> tracked;
static HashSet<String> changed;
static HashSet<String> compiling;
static HashSet<String> errors;
static bool scan_requested = true;
static List<String> queued_create;
static bool launch_failed = false;
static bool publish_extension();
static String log_path();
static List<String> build_arguments(const String &p_target);

static bool cpp_file(const String &p_path) {
	return p_path.has_extension("cpp") || p_path.has_extension("hpp") || p_path.has_extension("h");
}

#ifdef __linux__
struct ProjectWatch {
	int fd = -1;
	HashMap<int, String> directories;
	~ProjectWatch() {
		if (fd >= 0) {
			close(fd);
		}
	}
};
static ProjectWatch watch;
#endif

static void collect_files(EditorFileSystemDirectory *p_dir, HashMap<String, uint64_t> &r_files) {
#ifdef __linux__
	if (watch.fd >= 0) {
		const String path = p_dir->get_path();
		int wd = inotify_add_watch(watch.fd, ProjectSettings::get_singleton()->globalize_path(path).utf8().get_data(), IN_CLOSE_WRITE | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO);
		if (wd >= 0) {
			watch.directories.insert(wd, path);
		}
	}
#endif
	for (int i = 0; i < p_dir->get_file_count(); i++) {
		if (cpp_file(p_dir->get_file(i))) {
			r_files.insert(p_dir->get_file_path(i), p_dir->get_file_modified_time(i));
		}
	}
	for (int i = 0; i < p_dir->get_subdir_count(); i++) {
		collect_files(p_dir->get_subdir(i), r_files);
	}
}

static void schedule(const String &p_path) {
	if (p_path == creating_path || (!creating_path.is_empty() && p_path == creating_path.get_basename() + ".h")) {
		return;
	}
	changed.insert(p_path);
	rebuild_at = OS::get_singleton()->get_ticks_msec() + 300;
}

static void filesystem_changed() {
	EditorFileSystem *fs = EditorFileSystem::get_singleton();
	if (fs->is_scanning() || !fs->get_filesystem()) {
		scan_requested = true;
		return;
	}
	HashMap<String, uint64_t> files;
	collect_files(fs->get_filesystem(), files);
	for (const KeyValue<String, uint64_t> &entry : files) {
		if (!tracked.has(entry.key) || tracked[entry.key] != entry.value) {
			schedule(entry.key);
		}
	}
	for (const KeyValue<String, uint64_t> &entry : tracked) {
		if (!files.has(entry.key)) {
			schedule(entry.key);
		}
	}
	tracked = std::move(files);
	scan_requested = false;
}

static void poll_changes() {
#ifdef __linux__
	if (watch.fd < 0) {
		return;
	}
	alignas(inotify_event) char buffer[16384];
	ssize_t bytes;
	bool rescan = false;
	while ((bytes = read(watch.fd, buffer, sizeof(buffer))) > 0) {
		for (ssize_t offset = 0; offset < bytes;) {
			const inotify_event *event = reinterpret_cast<const inotify_event *>(buffer + offset);
			offset += sizeof(inotify_event) + event->len;
			if (event->mask & IN_IGNORED) {
				watch.directories.erase(event->wd);
			} else if (event->mask & IN_Q_OVERFLOW) {
				rescan = true;
			} else if (event->len && event->name[0] != '.' && watch.directories.has(event->wd)) {
				const String file = String::utf8(event->name);
				if (event->mask & IN_ISDIR) {
					rescan = true;
				} else if (cpp_file(file)) {
					schedule(watch.directories[event->wd].path_join(file));
					rescan = true;
				}
			}
		}
	}
	if (rescan) {
		scan_requested = true;
		EditorFileSystem::get_singleton()->scan_changes();
	}
#endif
}

static void update_icons() {
	FileSystemDock *dock = FileSystemDock::get_singleton();
	if (dock && dock->is_inside_tree()) {
		dock->update_all();
	}
}

Status status(const String &p_path) {
	if (!cpp_file(p_path)) {
		return Status::IDLE;
	}
	if (p_path == creating_path || compiling.has(p_path) || changed.has(p_path)) {
		return Status::BUILDING;
	}
	return errors.has(p_path) ? Status::FAILED : Status::IDLE;
}

void process() {
#ifdef LINUXBSD_ENABLED
	if (Engine::get_singleton()->is_recovery_mode_hint()) {
		return;
	}
	EditorFileSystem *fs = EditorFileSystem::get_singleton();
	if (!fs || fs->doing_first_scan() || !EditorNode::get_singleton()->is_editor_ready()) {
		return;
	}
	if (scan_requested && !fs->is_scanning()) {
		filesystem_changed();
	}
	poll_changes();
	OS *os = OS::get_singleton();
	if (creator || exporting) {
		return;
	}
	if (automatic) {
		if (os->is_process_running(automatic)) {
			return;
		}
		const int result = os->get_process_exit_code(automatic);
		automatic = 0;
		const String log = FileAccess::get_file_as_string(log_path());
		acknowledge_scenes(log);
		failed = !sync_sources() || result != 0 || (enabled() && !publish_extension());
		errors.clear();
		if (failed && !rebuild_at) {
			for (const KeyValue<String, uint64_t> &file : tracked) {
				if (log.contains(file.key.trim_prefix("res://") + ":")) {
					errors.insert(file.key);
				}
			}
			if (errors.is_empty()) {
				errors = compiling;
			}
			ERR_PRINT("C++ build failed.\n" + log.right(4096));
		} else if (bool(GLOBAL_GET("cpp/build/verbose"))) {
			print_line(log);
		}
		compiling.clear();
		update_icons();
	}
	if (!queued_create.is_empty()) {
		launch_failed = os->create_process("python3", queued_create, &creator) != OK;
		queued_create.clear();
		return;
	}
	if (rebuild_at) {
		if (os->get_ticks_msec() < rebuild_at || fs->is_scanning()) {
			return;
		}
		rebuild_at = 0;
		compiling = std::move(changed);
		changed.clear();
		List<String> args = build_arguments("linux.x86_64");
		args.push_back("--sync");
		args.push_back("--editor-log");
		args.push_back(ProjectSettings::get_singleton()->globalize_path(log_path()));
		if (os->create_process("python3", args, &automatic) != OK) {
			automatic = 0;
			failed = true;
			errors = compiling;
			compiling.clear();
			ERR_PRINT("Could not start the C++ build.");
		}
		update_icons();
		return;
	}
	if (resume_play.is_valid()) {
		Callable resume = resume_play;
		resume_play = Callable();
		if (!failed) {
			resuming = true;
			resume.call();
			resuming = false;
		}
	}
#endif
}

bool defer_play(const Callable &p_resume) {
#ifdef LINUXBSD_ENABLED
	if (resuming || Engine::get_singleton()->is_recovery_mode_hint()) {
		return false;
	}
	poll_changes();
	if (!creator && !automatic && !rebuild_at && !enabled()) {
		return false;
	}
	resume_play = p_resume;
	if (!automatic && !creator && !rebuild_at) {
		rebuild_at = OS::get_singleton()->get_ticks_msec() + 1;
		for (const KeyValue<String, String> &entry : sources) {
			changed.insert(entry.value);
		}
	}
	return true;
#else
	return false;
#endif
}

void cancel_play() {
	resume_play = Callable();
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
	if (Engine::get_singleton()->is_recovery_mode_hint()) {
		return;
	}
	migrate_project();
	sync_sources(true);
#ifdef __linux__
	watch.fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
#endif
	EditorFileSystem::get_singleton()->connect("filesystem_changed", callable_mp_static(filesystem_changed));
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

bool prepare_export() {
#ifdef LINUXBSD_ENABLED
	ERR_FAIL_COND_V_MSG(creator || automatic || exporting || !queued_create.is_empty(), false, "Wait for the active C++ build to finish before exporting.");
	// Command-line exports can start before the editor's first background build.
	if (scan_requested) {
		filesystem_changed();
	}
	if (!tracked.is_empty() || enabled()) {
		const String root = ProjectSettings::get_singleton()->globalize_path("res://");
		String log;
		int status = -1;
		const Error err = OS::get_singleton()->execute("python3", { helper_path(), root, "--prepare" }, &log, &status, true);
		ERR_FAIL_COND_V_MSG(err != OK || status != 0, false, "Could not discover C++ scripts: " + log);
		acknowledge_scenes(log);
		return sync_sources();
	}
#endif
	return true;
}

String android_link_script() {
	return helper_path().get_base_dir().path_join("static_android.gradle");
}

String build_export(const Vector<uint8_t> &p_key, const String &p_target, bool p_debug, bool p_dlink) {
	ERR_FAIL_COND_V_MSG(p_key.size() != 32, String(), "Expected a 256-bit export key.");
	Error key_error = OK;
	Ref<FileAccess> key = FileAccess::create_temp(FileAccess::WRITE, "bebix_export", "", false, &key_error);
	ERR_FAIL_COND_V(key.is_null(), String());
	const String key_path = key->get_path_absolute();
	ERR_FAIL_COND_V(FileAccess::set_unix_permissions(key_path, FileAccess::UNIX_READ_OWNER | FileAccess::UNIX_WRITE_OWNER) != OK, String());
	ERR_FAIL_COND_V(!key->store_buffer(p_key.ptr(), p_key.size()), String());
	key->flush();
	List<String> args = build_arguments(p_target);
	args.push_back("--key-file");
	args.push_back(key_path);
	args.push_back("--static");
	if (p_debug) {
		args.push_back("--debug");
	}
	if (p_dlink) {
		args.push_back("--dlink");
	}
	String log;
	int status = -1;
	if (EditorNode::is_cmdline_mode() || !Thread::is_main_thread()) {
		if (OS::get_singleton()->execute("python3", args, &log, &status, true) != OK) {
			status = -1;
		}
	} else {
		exporting = true;
		status = EditorNode::get_singleton()->execute_and_show_output("Building game for " + p_target, "python3", args, true, false, &log);
		exporting = false;
	}
	ERR_FAIL_COND_V_MSG(status != 0, String(), "Game export failed for " + p_target + "\n" + log);
	if (bool(GLOBAL_GET("cpp/build/verbose"))) {
		print_line(log);
	}

	String folder = ProjectSettings::get_singleton()->get_project_data_path().path_join("cpp/static").path_join(p_debug ? "debug" : "release").path_join(p_target);
	if (p_dlink) {
		folder = folder.path_join("dlink");
	}
	String file = "game";
	if (p_target.begins_with("windows.")) {
		file = "game.exe";
	} else if (p_target.begins_with("web.")) {
		file = "game.zip";
	} else if (p_target.begins_with("android.")) {
		file = "libgodot_android.so";
	}
	const String path = ProjectSettings::get_singleton()->globalize_path(folder.path_join(file));
	ERR_FAIL_COND_V_MSG(!FileAccess::exists(path), String(), "Missing linked template: " + path);
	return path;
}

static String log_path() {
	return ProjectSettings::get_singleton()->get_project_data_path().path_join("cpp-create.log");
}

String start_create(const String &p_path, const String &p_base) {
	if (creator || exporting || !queued_create.is_empty()) {
		return "A C++ class is already being created.";
	}
	if (!automatic) {
		refresh_sources();
	}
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
	launch_failed = false;
	if (automatic) {
		queued_create = args;
	} else if (OS::get_singleton()->create_process("python3", args, &creator) != OK) {
		creator = 0;
		return "Could not start the C++ build.";
	}
	creating_path = p_path;
	return {};
}

bool is_creating() {
	return !queued_create.is_empty() || (creator && OS::get_singleton()->is_process_running(creator));
}

String finish_create(const String &p_path, const String &p_base) {
	if (launch_failed) {
		creating_path = String();
		return "Could not start the C++ build.";
	}
	const int status = OS::get_singleton()->get_process_exit_code(creator);
	creator = 0;
	failed = status != 0;
	errors.clear();
	if (failed) {
		errors.insert(p_path);
	}
	refresh_sources();
	const String name = class_name(p_path);
	Vector<String> files = { p_path };
	if (p_path.has_extension("cpp")) {
		for (const String &ext : { String(".h"), String(".hpp") }) {
			const String header = p_path.get_basename() + ext;
			if (FileAccess::exists(header)) {
				files.push_back(header);
			}
		}
	}
	EditorFileSystem::get_singleton()->update_files(files);
	creating_path = String();
	update_icons();
	if (status != 0 || bool(GLOBAL_GET("cpp/build/verbose"))) {
		const String log = FileAccess::get_file_as_string(log_path());
		if (status != 0) {
			ERR_PRINT("godot-cpp build failed.\n" + log);
			return "C++ build failed. See the Output panel for details.\n" + log.right(600);
		}
		print_line(log);
	}
	if (!publish_extension() || !ClassDB::class_exists(name)) {
		return "The GDExtension was built. Restart the editor to load " + name + ".";
	}
	if (!ClassDB::is_parent_class(name, p_base)) {
		return name + " does not extend " + p_base + ". Choose a compatible C++ class.";
	}
	return {};
}

static bool publish_extension() {
	GDExtensionManager *manager = GDExtensionManager::get_singleton();
	const String path = EXTENSION;
	bool loaded;
	if (manager->is_extension_loaded(path)) {
		loaded = !manager->get_extension(path)->has_library_changed();
		for (const KeyValue<String, String> &entry : sources) {
			if (!ClassDB::class_exists(entry.key)) {
				loaded = false;
				break;
			}
		}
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

	return loaded;
}

} // namespace CppProject
