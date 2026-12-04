/*
XBOX_FILES.C

Win32 file API for the Linux build, over POSIX descriptors.

Xbox paths are translated below two roots. d:\ is the data root, the
directory holding the game's maps/ folder: paths.data (port_config.c), else the current
directory when it has maps/, else the game's folder when it has maps/ (on
Linux the release's root, or ~/.local/share/halo-linux when the game is
installed: install_layout.c; on Windows the executable's folder; on macOS
config.toml's, the app's folder in Application Support), else
assets/ in the current directory or two levels above the executable (the
repository root for build/linux_x86_64/halo). The macOS app looks only in
its own folder, never in the current one or by where the app is. Without
maps, the first start copies them into the game's folder
(platform_offer_game_data); a paths.data whose folder has no maps (moved, or
on a drive not connected) is passed over for the game's folder, and the
first start says so. Settings' GAME DATA asks for the same screen at the next
start, with the maps there (map_sources.c).
h:\ is the Halo Custom Edition install paths.custom_edition names, if any
(its maps folder holds the resource maps Custom Edition maps need, and more
maps).
Every other drive letter X:\ is the subdirectory X/ of the save root (z:\ holds the persistent cache and saves,
u:\ user data, t:\ title data): paths.saves, else
$XDG_DATA_HOME/halo-linux or ~/.local/share/halo-linux. Path components are
matched case-insensitively, like the Xbox's FATX volumes.
*/

#include "platform.h"
#include "posix.h"
#include "port_config.h"
#include "load_trace.h"
#include "install_layout.h"
#include "server_mode.h"
#include "steam_workshop.h"
#include "mcc_local_package.h"
#include "map_sources.h"

#ifdef HALO_MACOS
#include <SDL3/SDL.h>
#endif
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <time.h>

/* ---------- paths */

static BOOL directory_exists(const char *path)
{
	struct posix_file_information information;

	return posix_stat(path, &information) == 0;
}

/* whether directory has a maps folder, in any case (a link to one followed:
a link to a folder that is gone is none) */
static BOOL has_maps(const char *directory)
{
	char on_disk[256];
	char path[MAX_PATH];
	struct posix_file_information information;

	if (!directory_exists(directory) ||
		!posix_find_entry_case_insensitive(directory, "maps", on_disk, sizeof(on_disk)))
	{
		return FALSE;
	}
	snprintf(path, sizeof(path), "%s/%s", directory, on_disk);
	return posix_stat(path, &information) == 0 && (information.flags & _posix_file_is_directory) != 0;
}

static void trim_separators(char *path)
{
	while (strlen(path) > 1 && path[strlen(path) - 1] == '/')
		path[strlen(path) - 1] = '\0';
}

/* whether this is the macOS app (its executable in OpenH1.app), whose data
is in its own folder only, wherever the app is */
static BOOL running_in_app(const char *executable)
{
#ifdef HALO_MACOS
	return strstr(executable, ".app/Contents/MacOS/") != NULL;
#else
	(void)executable;
	return FALSE;
#endif
}

const char *platform_data_root(void)
{
	static char root[MAX_PATH];

	if (!root[0])
	{
		const char *environment = config_string("paths.data");
		/* paths.data's folder, when it has no maps (moved, deleted, or on
		a drive not connected): the game's folder is looked in instead, and
		the first start says so */
		char missing[MAX_PATH] = "";

#if !defined(HALO_ANDROID) && !defined(HALO_IOS)
		if (*environment && !has_maps(environment))
		{
			platform_log("paths.data (%s) has no maps folder: looking for the maps in the game's folder",
				environment);
			snprintf(missing, sizeof(missing), "%s", environment);
			trim_separators(missing);
			environment = "";
		}
#endif
		if (*environment)
		{
			snprintf(root, sizeof(root), "%s", environment);
		}
		else
		{
			char executable[MAX_PATH] = "";
			char game_folder[MAX_PATH] = "";
			ssize_t length = readlink("/proc/self/exe", executable, sizeof(executable) - 1);
			BOOL app;

			if (length > 0)
			{
				char *slash;

				executable[length] = '\0';
				snprintf(game_folder, sizeof(game_folder), "%s", executable);
				slash = strrchr(game_folder, '/');
				if (slash)
					*slash = '\0';
			}
			app = running_in_app(executable);
#if defined(HALO_MACOS)
			/* on macOS, the folder of config.toml: the app's in Application
			Support (port/macos/host_app.m), else the executable's */
			{
				const char *base = SDL_GetBasePath();

				if (base && *base)
				{
					snprintf(game_folder, sizeof(game_folder), "%s", base);
					trim_separators(game_folder);
				}
			}
#elif !defined(HALO_WINDOWS) && !defined(HALO_ANDROID)
			/* on Linux, the game's folder (the release's root, above its
			bin/), or ~/.local/share/halo-linux when the game is installed
			(install_layout.c) */
			snprintf(game_folder, sizeof(game_folder), "%s", install_data_folder());
#endif
			snprintf(root, sizeof(root), ".");
			/* (the current folder and the repository's assets: a build run
			from a checkout's; never the macOS app's, whose data is its
			folder's) */
			if (!app && has_maps("."))
			{
				snprintf(root, sizeof(root), ".");
			}
			else if (game_folder[0] && has_maps(game_folder))
			{
				/* in the game's folder (next to the executable on Windows),
				where the desktop ports' first start copies it
				(platform_offer_game_data) */
				snprintf(root, sizeof(root), "%s", game_folder);
			}
			else if (!app && has_maps("assets"))
			{
				snprintf(root, sizeof(root), "assets");
			}
			else if (!app && length > 0)
			{
				/* <repository>/build/linux_x86_64/halo -> <repository>/assets */
				char *slash;
				int level;

				for (level = 0; level < 3 && (slash = strrchr(executable, '/')); level++)
					*slash = '\0';
				if (level == 3 && strlen(executable) + sizeof("/assets") <= sizeof(executable))
				{
					strcat(executable, "/assets");
					if (has_maps(executable))
						snprintf(root, sizeof(root), "%s", executable);
				}
			}
#ifndef HALO_ANDROID
			/* (a dedicated server asks nobody: it says what is missing and
			stops, server_mode.c) */
			if (!has_maps(root) && game_folder[0] && !halo_server_mode() &&
				platform_offer_game_data(game_folder, missing[0] ? missing : NULL) && has_maps(game_folder))
			{
				snprintf(root, sizeof(root), "%s", game_folder);
			}
#endif
			if (!has_maps(root))
				platform_log("no maps/ folder found; set paths.data in config.toml to the folder that holds maps/");
		}
#if !defined(HALO_ANDROID) && !defined(HALO_IOS)
		/* Settings' GAME DATA asked for the maps screen at this start, to add
		the source the game lacks (map_sources.c): taken first, so that a
		screen that fails is not asked for again */
		if (has_maps(root) && !halo_server_mode() && map_sources_requested())
		{
			struct map_sources sources;

			map_sources_request(FALSE);
			map_sources_read(root, &sources);
			if (map_sources_screen_at_start(&sources, TRUE))
				platform_offer_game_data(root, NULL);
		}
#endif
		trim_separators(root);
		platform_log("data root: %s (the game's log: debug.txt there)", root);
	}
	return root;
}

/* creates every missing directory along path */
static void make_directories(const char *path)
{
	char partial[MAX_PATH];
	unsigned long index;

	snprintf(partial, sizeof(partial), "%s", path);
	for (index = 1; partial[index]; index++)
	{
		if (partial[index] == '/')
		{
			partial[index] = '\0';
			if (!directory_exists(partial))
				posix_make_directory(partial);
			partial[index] = '/';
		}
	}
	if (!directory_exists(partial))
		posix_make_directory(partial);
}

const char *platform_save_root(void)
{
	static char root[MAX_PATH];

	if (!root[0])
	{
		const char *environment = config_string("paths.saves");
		const char *data_home = getenv("XDG_DATA_HOME");
		const char *home = getenv("HOME");

		if (*environment)
			snprintf(root, sizeof(root), "%s", environment);
#ifdef HALO_WINDOWS
		/* the Windows builds (port/windows) keep saves in the roaming
		application data folder */
		else if (getenv("APPDATA") && *getenv("APPDATA"))
			snprintf(root, sizeof(root), "%s/halo", getenv("APPDATA"));
#endif
		else if (data_home && *data_home)
			snprintf(root, sizeof(root), "%s/halo-linux", data_home);
		else if (home && *home)
			snprintf(root, sizeof(root), "%s/.local/share/halo-linux", home);
		else
			snprintf(root, sizeof(root), "%s", platform_data_root());
		trim_separators(root);
		make_directories(root);
		platform_log("save root: %s", root);
	}
	return root;
}

const char *platform_custom_edition_root(void)
{
	static char root[MAX_PATH];
	static int found;

	if (!found)
	{
		char maps[MAX_PATH + 8];
		struct posix_file_information information;

		found = 1;
		snprintf(root, sizeof(root), "%s", config_string("paths.custom_edition"));
		trim_separators(root);
		snprintf(maps, sizeof(maps), "%s/maps", root);
		if (root[0] && posix_stat(maps, &information) != 0)
		{
			platform_log("Halo Custom Edition: %s has no maps folder; not using it", root);
			root[0] = 0;
		}
		if (root[0])
			platform_log("Halo Custom Edition: using the install at %s", root);
	}
	return root;
}

/* whether the first length characters of a and b match, ignoring case
(the Windows build has no strings.h); a shorter string matches only up to
its end, which must come at the same place in both */
static BOOL names_match(const char *a, const char *b, unsigned long length)
{
	unsigned long index;

	for (index = 0; index < length; index++)
	{
		if (tolower((unsigned char)a[index]) != tolower((unsigned char)b[index]))
			return FALSE;
		if (!a[index])
			return TRUE;
	}
	return TRUE;
}

/* the mcc_maps folder on the host: paths.mcc_maps when it is set, else the
data root's (its own spelling of the name, mcc_maps if it has none) */
static void mcc_maps_folder(char *folder, unsigned long size)
{
	const char *setting = config_string("paths.mcc_maps");
	char local_name[256];

	if (setting[0])
		snprintf(folder, size, "%s", setting);
	else if (posix_find_entry_case_insensitive(platform_data_root(), "mcc_maps", local_name, sizeof(local_name)))
		snprintf(folder, size, "%s/%s", platform_data_root(), local_name);
	else
		snprintf(folder, size, "%s/mcc_maps", platform_data_root());
	trim_separators(folder);
	/* (the MCC code's checks against links start at this folder, whatever
	its name: posix_mcc_share.c) */
	if (setting[0])
		posix_mcc_share_trust_folder(folder);
}

/* mcc_maps\<Workshop item id>\... where the mcc_maps folder has no such package folder: the item's maps folder in
the player's Steam library (steam_workshop.h). The rest of the path after the id in rest */
static int translate_workshop(const char *cursor, char *resolved, unsigned long size, const char **rest)
{
	char id[STEAM_WORKSHOP_ID_SIZE], package[1024], maps_folder[1024], local_name[256];
	unsigned long length = 0;

	while (*cursor == '\\' || *cursor == '/')
		cursor++;
	mcc_maps_folder(maps_folder, sizeof(maps_folder));
	/* MCC-owned local layout resolution is independent of Steam discovery. */
	if (mcc_local_package_path(cursor, maps_folder, resolved, size))
	{
		*rest = cursor + strlen(cursor);
		return 1;
	}
	if (!names_match(cursor, "mcc_maps", 8) || (cursor[8] != '\\' && cursor[8] != '/'))
		return 0;
	cursor += 9;
	/* MCC-owned resource discovery also serves the virtual fopen path. */
	if (steam_workshop_resource_path(cursor, maps_folder, resolved, size))
	{
		*rest = cursor + strlen(cursor);
		return 1;
	}
	while (cursor[length] >= '0' && cursor[length] <= '9' && length + 1 < sizeof(id))
	{
		id[length] = cursor[length];
		length++;
	}
	id[length] = 0;
	if (!length || (cursor[length] && cursor[length] != '\\' && cursor[length] != '/'))
		return 0;
	/* a package folder of that name in the mcc_maps folder wins */
	if (posix_find_entry_case_insensitive(maps_folder, id, local_name, sizeof(local_name)))
		return 0;
	if (!steam_workshop_package_folder(id, package, sizeof(package)) ||
		strlen(package) >= size)
		return 0;
	snprintf(resolved, size, "%s", package);
	trim_separators(resolved);
	*rest = cursor + length;
	return 1;
}

/* the MCC paths: a Workshop item's (translate_workshop), else, with
paths.mcc_maps set, the mcc_maps folder kept there. The rest of the path
after them in rest */
static int translate_mcc_maps(const char *cursor, char *resolved, unsigned long size, const char **rest)
{
	const char *setting = config_string("paths.mcc_maps");

	while (*cursor == '\\' || *cursor == '/')
		cursor++;
	if (translate_workshop(cursor, resolved, size, rest))
		return 1;
	if (!setting[0])
		return 0;
	if (names_match(cursor, "mcc_maps", 8) && (!cursor[8] || cursor[8] == '\\' || cursor[8] == '/'))
	{
		mcc_maps_folder(resolved, size);
		*rest = cursor + 8;
		return 1;
	}
	/* (the downloads' staging folder beside it, as beside the data root's:
	a package is moved into mcc_maps whole, which one disk alone can do) */
	if (names_match(cursor, "mcc_staging", 11) && (!cursor[11] || cursor[11] == '\\' || cursor[11] == '/'))
	{
		char *separator;

		mcc_maps_folder(resolved, size);
		separator = strrchr(resolved, '/');
		if (strrchr(resolved, '\\') > separator)
			separator = strrchr(resolved, '\\');
		if (separator && separator != resolved)
			*separator = 0;
		else if (separator)
			separator[1] = 0;
		else
			snprintf(resolved, size, ".");
		*rest = cursor;
		return 1;
	}
	return 0;
}

/* the data root's files and folders kept elsewhere when the settings say
(paths.logs, paths.custom_maps, paths.mcc_maps): a read-only data root, a
dedicated server's maps mounted so. The rest of the path after them in rest */
static int translate_elsewhere(const char *cursor, char *resolved, unsigned long size, const char **rest)
{
	static const char *const logs[] = { "debug.txt", "bans.txt", "cheaters.txt" };
	const char *logs_folder = config_string("paths.logs");
	const char *custom_maps = config_string("paths.custom_maps");
	unsigned long index;

	while (*cursor == '\\' || *cursor == '/')
		cursor++;
	if (translate_mcc_maps(cursor, resolved, size, rest))
		return 1;
	for (index = 0; logs_folder[0] && index < sizeof(logs) / sizeof(logs[0]); index++)
	{
		if (names_match(cursor, logs[index], strlen(logs[index]) + 1))
		{
			make_directories(logs_folder);
			snprintf(resolved, size, "%s", logs_folder);
			trim_separators(resolved);
			*rest = cursor;
			return 1;
		}
	}
	if (custom_maps[0] && names_match(cursor, "custom_maps", 11) && (!cursor[11] || cursor[11] == '\\' ||
		cursor[11] == '/'))
	{
		snprintf(resolved, size, "%s", custom_maps);
		trim_separators(resolved);
		*rest = cursor + 11;
		return 1;
	}
	return 0;
}

void platform_translate_path(const char *xbox_path, char *host_path, unsigned long host_path_size)
{
	char resolved[1024];
	const char *cursor = xbox_path;
	unsigned long length;

	snprintf(resolved, sizeof(resolved), "%s", platform_data_root());
	if (((cursor[0] >= 'a' && cursor[0] <= 'z') || (cursor[0] >= 'A' && cursor[0] <= 'Z')) && cursor[1] == ':')
	{
		char drive = (char)(cursor[0] | 0x20);

		if (drive == 'h' && platform_custom_edition_root()[0])
		{
			snprintf(resolved, sizeof(resolved), "%s", platform_custom_edition_root());
		}
		else if (drive == 'd' && translate_elsewhere(cursor + 2, resolved, sizeof(resolved), &cursor))
		{
			cursor -= 2;
		}
		else if (drive != 'd')
		{
			struct posix_file_information information;

			snprintf(resolved, sizeof(resolved), "%s/%c", platform_save_root(), drive);
			/* every Xbox drive always exists; create its directory on first use */
			if (posix_stat(resolved, &information) != 0)
				posix_make_directory(resolved);
		}
		cursor += 2;
	}
	else
	{
		/* (a path without a drive, as the package resources are named) */
		translate_mcc_maps(cursor, resolved, sizeof(resolved), &cursor);
	}

	while (*cursor)
	{
		char component[256];
		char on_disk[256];
		unsigned long component_length = 0;

		while (*cursor == '\\' || *cursor == '/')
			cursor++;
		while (*cursor && *cursor != '\\' && *cursor != '/' && component_length + 1 < sizeof(component))
			component[component_length++] = *cursor++;
		component[component_length] = '\0';
		/* . and .. (and Windows' spellings of them, with trailing dots and
		spaces) are skipped: FATX names are never only dots, and .. would
		leave the root */
		if (!component_length || strspn(component, ". ") == component_length)
			continue;

		if (posix_find_entry_case_insensitive(resolved, component, on_disk, sizeof(on_disk)))
		{
			/* prefer an exact match when several spellings exist */
			char exact[1100];
			struct posix_file_information information;

			snprintf(exact, sizeof(exact), "%s/%s", resolved, component);
			if (posix_stat(exact, &information) == 0)
				snprintf(on_disk, sizeof(on_disk), "%s", component);
		}
		else
		{
			snprintf(on_disk, sizeof(on_disk), "%s", component);
		}
		length = strlen(resolved);
		snprintf(resolved + length, sizeof(resolved) - length, "/%s", on_disk);
	}
	snprintf(host_path, host_path_size, "%s", resolved);
}

/* ---------- the maps folder's maps */

enum
{
	/* a cache file's header: 'head' and its version */
	MAP_HEADER_SIGNATURE = 0x68656164,
	/* (Halo PC's: retail's, and Custom Edition's) */
	HALO_PC_MAP_VERSION = 7,
	CUSTOM_EDITION_MAP_VERSION = 609,
};

/* a map file's cache version, by its header; 0 if it is not a cache file */
static long map_file_version(const char *path)
{
	unsigned char header[8];
	FILE *file = fopen(path, "rb");
	long version = 0;

	if (!file)
		return 0;
	if (fread(header, 1, sizeof(header), file) == sizeof(header) &&
		(header[0] | header[1] << 8 | header[2] << 16 | (unsigned long)header[3] << 24) == MAP_HEADER_SIGNATURE)
	{
		version = (long)(header[4] | header[5] << 8 | header[6] << 16 | (unsigned long)header[7] << 24);
	}
	fclose(file);
	return version;
}

static BOOL map_version_is_pc(long version)
{
	return version == HALO_PC_MAP_VERSION || version == CUSTOM_EDITION_MAP_VERSION;
}

static BOOL name_ends_with(const char *name, const char *ending)
{
	size_t length = strlen(name);
	size_t ending_length = strlen(ending);
	size_t index;

	if (length < ending_length)
		return FALSE;
	for (index = 0; index < ending_length; index++)
	{
		if (tolower((unsigned char)name[length - ending_length + index]) != tolower((unsigned char)ending[index]))
			return FALSE;
	}
	return TRUE;
}

/* the Halo PC maps in the maps folder, which play only from custom_maps:
how many, and the first PLATFORM_MAPS_FOLDER_NAMED's names */
static long pc_maps_in_maps(char *names, unsigned long names_size)
{
	char folder[1024];
	char name[256];
	long count = 0;
	void *directory;

	platform_translate_path("d:\\maps", folder, sizeof(folder));
	directory = posix_directory_open(folder);
	if (!directory)
		return 0;
	while (posix_directory_next(directory, name, sizeof(name)))
	{
		char path[1300];

		if (!name_ends_with(name, ".map"))
			continue;
		snprintf(path, sizeof(path), "%s/%s", folder, name);
		if (!map_version_is_pc(map_file_version(path)))
			continue;
		if (count < PLATFORM_MAPS_FOLDER_NAMED)
		{
			size_t length = strlen(names);

			snprintf(names + length, names_size - length, "%s%s", length ? ", " : "", name);
		}
		count++;
	}
	posix_directory_close(directory);
	return count;
}

void platform_maps_folder_check(struct platform_maps_folder *maps)
{
	const char *root = platform_data_root();
	char path[1024];

	memset(maps, 0, sizeof(*maps));
	/* the data root as the player finds it (whole: Windows' is the
	executable's folder's, or paths.data's) */
#ifndef HALO_WINDOWS
	if (root[0] != '/' && getcwd(maps->root, sizeof(maps->root)))
	{
		size_t length = strlen(maps->root);

		if (strcmp(root, "."))
			snprintf(maps->root + length, sizeof(maps->root) - length, "/%s", root);
	}
	else
#endif
	{
		snprintf(maps->root, sizeof(maps->root), "%s", root);
	}
	platform_translate_path("d:\\maps\\ui.map", path, sizeof(path));
	maps->ui_version = map_file_version(path);
	maps->state = map_version_is_pc(maps->ui_version) ? _maps_folder_halo_pc :
		!maps->ui_version ? _maps_folder_no_ui : _maps_folder_xbox;
	maps->stray_pc_maps = pc_maps_in_maps(maps->stray_names, sizeof(maps->stray_names));
}

/* ---------- file handles */

struct platform_file
{
	int descriptor;
	char path[1024];
};

static void file_destroy(struct platform_handle *handle)
{
	struct platform_file *file = handle->data;

	close(file->descriptor);
	free(file);
}

static struct platform_file *file_from_handle(HANDLE handle)
{
	struct platform_handle *record = platform_handle_get(handle, _platform_handle_file);

	return record ? record->data : NULL;
}

HANDLE WINAPI CreateFileA(LPCSTR file_name, DWORD desired_access, DWORD share_mode,
	LPSECURITY_ATTRIBUTES security_attributes, DWORD creation_disposition,
	DWORD flags_and_attributes, HANDLE template_file)
{
	struct platform_file *file;
	struct platform_handle *handle;
	struct posix_file_information information;
	char path[1024];
	int flags = 0;
	int existed;
	int descriptor;

	(void)share_mode;
	(void)security_attributes;
	(void)flags_and_attributes;
	(void)template_file;

	platform_translate_path(file_name, path, sizeof(path));
	existed = posix_stat(path, &information) == 0;

	if ((desired_access & GENERIC_READ) && (desired_access & GENERIC_WRITE))
		flags = O_RDWR;
	else if (desired_access & GENERIC_WRITE)
		flags = O_WRONLY;
	else
		flags = O_RDONLY;

	switch (creation_disposition)
	{
	case CREATE_NEW:
		flags |= O_CREAT | O_EXCL;
		break;
	case CREATE_ALWAYS:
		flags |= O_CREAT | O_TRUNC;
		break;
	case OPEN_EXISTING:
		break;
	case OPEN_ALWAYS:
		flags |= O_CREAT;
		break;
	case TRUNCATE_EXISTING:
		flags |= O_TRUNC;
		break;
	default:
		SetLastError(ERROR_INVALID_PARAMETER);
		return INVALID_HANDLE_VALUE;
	}
	if ((flags & O_TRUNC) && (flags & O_ACCMODE) == O_RDONLY)
		flags = (flags & ~O_ACCMODE) | O_RDWR;

	if (existed && (information.flags & _posix_file_is_directory))
	{
		SetLastError(ERROR_ACCESS_DENIED);
		return INVALID_HANDLE_VALUE;
	}

	descriptor = open(path, flags | O_CLOEXEC, 0644);
	if (descriptor < 0)
	{
		platform_set_last_error_from_errno(errno);
		if (errno == ENOENT && !existed && (flags & O_CREAT))
			SetLastError(ERROR_PATH_NOT_FOUND);
		return INVALID_HANDLE_VALUE;
	}

	file = calloc(1, sizeof(*file));
	handle = file ? platform_handle_new(_platform_handle_file, file, file_destroy) : NULL;
	if (!handle)
	{
		close(descriptor);
		free(file);
		SetLastError(ERROR_NOT_ENOUGH_MEMORY);
		return INVALID_HANDLE_VALUE;
	}
	file->descriptor = descriptor;
	snprintf(file->path, sizeof(file->path), "%s", path);

	/* Win32 reports whether an OPEN_ALWAYS/CREATE_ALWAYS target existed */
	SetLastError((existed && (creation_disposition == OPEN_ALWAYS || creation_disposition == CREATE_ALWAYS)) ?
		ERROR_ALREADY_EXISTS : ERROR_SUCCESS);
	return handle;
}

#define READ_BOUNCE_SIZE 0x40000UL

/* The bounce buffer (read_at), kept: one allocated for each read is a block
of its own pages, mapped and unmapped each time, which cost more than the
reads of a map's textures as it loads. A second reader at the same time
allocates one of its own. */
static pthread_mutex_t bounce_lock = PTHREAD_MUTEX_INITIALIZER;
static char *bounce_kept;
static BOOL bounce_kept_taken;

static char *bounce_take(size_t size)
{
	char *buffer = NULL;

	pthread_mutex_lock(&bounce_lock);
	if (!bounce_kept_taken)
	{
		if (!bounce_kept)
			bounce_kept = malloc(READ_BOUNCE_SIZE);
		if (bounce_kept)
		{
			bounce_kept_taken = TRUE;
			buffer = bounce_kept;
		}
	}
	pthread_mutex_unlock(&bounce_lock);
	return buffer ? buffer : malloc(size);
}

static void bounce_give(char *buffer)
{
	if (!buffer)
		return;
	if (buffer != bounce_kept)
	{
		free(buffer);
		return;
	}
	pthread_mutex_lock(&bounce_lock);
	bounce_kept_taken = FALSE;
	pthread_mutex_unlock(&bounce_lock);
}

/* The per-request record separates time in the kernel from bounce copies.
Only debug.load_trace reads these clocks. The caller's errno is preserved. */
static double load_io_now(void)
{
	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return -1.0;
	return (double)now.tv_sec + (double)now.tv_nsec * 1e-9;
}

static ssize_t read_some(struct platform_file *file, void *buffer, size_t count, BOOL positioned,
	unsigned long long offset, double *syscall_seconds)
{
	double started = syscall_seconds ? load_io_now() : 0.0;
	ssize_t result = positioned ?
		pread(file->descriptor, buffer, count, (off_t)offset) :
		read(file->descriptor, buffer, count);
	int saved_errno = errno;

	if (syscall_seconds)
	{
		double ended = load_io_now();

		if (started >= 0.0 && ended >= started && *syscall_seconds >= 0.0)
			*syscall_seconds += ended - started;
		else
			*syscall_seconds = -1.0;
	}
	errno = saved_errno;
	return result;
}

static BOOL read_at(struct platform_file *file, LPVOID buffer, DWORD count, LPDWORD bytes_read,
	BOOL positioned, unsigned long long offset)
{
	DWORD total = 0;
	BOOL tracing = halo_load_trace_enabled();
	double started = tracing ? load_io_now() : 0.0;
	double syscall_seconds = 0.0;
	/* The renderer write-protects guest memory it caches (memory_watch.c),
	and the kernel fails a read() into a protected page instead of
	faulting. Guest memory is therefore filled through a bounce buffer: the
	copy faults like any other write, at the moment the data really lands,
	so a texture uploaded while the read is in flight is refreshed. */
	BOOL bounce = platform_is_contiguous(buffer) ||
		platform_is_contiguous((char *)buffer + (count ? count - 1 : 0));
	char *staging = bounce ? bounce_take(count < READ_BOUNCE_SIZE ? count : READ_BOUNCE_SIZE) : NULL;

	if (bounce && !staging)
	{
		SetLastError(ERROR_NOT_ENOUGH_MEMORY);
		return FALSE;
	}
	while (total < count)
	{
		size_t wanted = count - total;
		ssize_t result;

		if (bounce && wanted > READ_BOUNCE_SIZE)
			wanted = READ_BOUNCE_SIZE;
		result = read_some(file, bounce ? staging : (char *)buffer + total, wanted, positioned, offset + total,
			tracing ? &syscall_seconds : NULL);
		if (result < 0)
		{
			if (errno == EINTR)
				continue;
			platform_set_last_error_from_errno(errno);
			if (bytes_read)
				*bytes_read = total;
			bounce_give(staging);
			return FALSE;
		}
		if (result == 0)
			break;
		if (bounce)
		{
			/* (where pages are watched by their hashes, host_watch_hash.h, so
			that a page long unchanged is checked again in the next frame) */
			memory_watch_prepare_write((char *)buffer + total, (unsigned long)result);
			memcpy((char *)buffer + total, staging, (size_t)result);
		}
		total += (DWORD)result;
	}
	bounce_give(staging);
	if (tracing)
	{
		double ended = load_io_now();
		if (started >= 0.0 && ended >= started && syscall_seconds >= 0.0)
			load_trace_log("LOAD_IO op=read wall=%.6f elapsed=%.6f syscall=%.6f requested=%lu actual=%lu offset=%llu bounce=%d path=%s",
				ended, ended - started, syscall_seconds, (unsigned long)count, (unsigned long)total,
				offset, bounce, file->path);
		else
			load_trace_log("LOAD_IO clock unavailable");
	}
	if (bytes_read)
		*bytes_read = total;
	return TRUE;
}

static BOOL write_at(struct platform_file *file, LPCVOID buffer, DWORD count, LPDWORD bytes_written,
	BOOL positioned, unsigned long long offset)
{
	DWORD total = 0;
	BOOL tracing = halo_load_trace_enabled();
	double started = tracing ? load_io_now() : 0.0;

	while (total < count)
	{
		ssize_t result = positioned ?
			pwrite(file->descriptor, (const char *)buffer + total, count - total, (off_t)(offset + total)) :
			write(file->descriptor, (const char *)buffer + total, count - total);

		if (result < 0)
		{
			if (errno == EINTR)
				continue;
			platform_set_last_error_from_errno(errno);
			if (bytes_written)
				*bytes_written = total;
			return FALSE;
		}
		/* (nothing written of what is left, and no error: tried again it
		would loop for good, so it fails as a write error, with what was
		written) */
		if (result == 0)
		{
			platform_set_last_error_from_errno(EIO);
			if (bytes_written)
				*bytes_written = total;
			return FALSE;
		}
		total += (DWORD)result;
	}
	if (tracing)
	{
		double ended = load_io_now();
		if (started >= 0.0 && ended >= started)
			load_trace_log("LOAD_IO op=write wall=%.6f elapsed=%.6f requested=%lu actual=%lu offset=%llu path=%s",
				ended, ended - started, (unsigned long)count, (unsigned long)total, offset, file->path);
		else
			load_trace_log("LOAD_IO clock unavailable");
	}
	if (bytes_written)
		*bytes_written = total;
	return TRUE;
}

static unsigned long long overlapped_offset(LPOVERLAPPED overlapped)
{
	return ((unsigned long long)overlapped->OffsetHigh << 32) | overlapped->Offset;
}

BOOL WINAPI ReadFile(HANDLE handle, LPVOID buffer, DWORD count, LPDWORD bytes_read, LPOVERLAPPED overlapped)
{
	struct platform_file *file = file_from_handle(handle);
	BOOL result;
	DWORD done = 0;

	if (!file)
		return FALSE;
	result = read_at(file, buffer, count, &done, overlapped != NULL, overlapped ? overlapped_offset(overlapped) : 0);
	if (bytes_read)
		*bytes_read = done;
	if (overlapped)
	{
		overlapped->Internal = result ? 0 : GetLastError();
		overlapped->InternalHigh = done;
		if (overlapped->hEvent)
			SetEvent(overlapped->hEvent);
	}
	return result;
}

BOOL WINAPI WriteFile(HANDLE handle, LPCVOID buffer, DWORD count, LPDWORD bytes_written, LPOVERLAPPED overlapped)
{
	struct platform_file *file = file_from_handle(handle);
	BOOL result;
	DWORD done = 0;

	if (!file)
		return FALSE;
	result = write_at(file, buffer, count, &done, overlapped != NULL, overlapped ? overlapped_offset(overlapped) : 0);
	if (bytes_written)
		*bytes_written = done;
	if (overlapped)
	{
		overlapped->Internal = result ? 0 : GetLastError();
		overlapped->InternalHigh = done;
		if (overlapped->hEvent)
			SetEvent(overlapped->hEvent);
	}
	return result;
}

/* ReadFileEx/WriteFileEx complete immediately; as on Win32, the completion
routine runs during the issuing thread's next alertable wait. */

static void file_completion_apc(void *routine, void *overlapped, void *unused)
{
	LPOVERLAPPED request = overlapped;

	(void)unused;
	((LPOVERLAPPED_COMPLETION_ROUTINE)routine)((DWORD)request->Internal, (DWORD)request->InternalHigh, request);
}

BOOL WINAPI ReadFileEx(HANDLE handle, LPVOID buffer, DWORD count, LPOVERLAPPED overlapped,
	LPOVERLAPPED_COMPLETION_ROUTINE completion_routine)
{
	struct platform_file *file = file_from_handle(handle);
	DWORD done = 0;
	BOOL result;

	if (!file || !overlapped)
	{
		if (file)
			SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	result = read_at(file, buffer, count, &done, TRUE, overlapped_offset(overlapped));
	overlapped->Internal = result ? ERROR_SUCCESS : GetLastError();
	if (result && done == 0 && count > 0)
		overlapped->Internal = ERROR_HANDLE_EOF;
	overlapped->InternalHigh = done;
	platform_queue_apc(file_completion_apc, (void *)completion_routine, overlapped, NULL);
	SetLastError(ERROR_SUCCESS);
	return TRUE;
}

BOOL WINAPI WriteFileEx(HANDLE handle, LPCVOID buffer, DWORD count, LPOVERLAPPED overlapped,
	LPOVERLAPPED_COMPLETION_ROUTINE completion_routine)
{
	struct platform_file *file = file_from_handle(handle);
	DWORD done = 0;
	BOOL result;

	if (!file || !overlapped)
	{
		if (file)
			SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	result = write_at(file, buffer, count, &done, TRUE, overlapped_offset(overlapped));
	overlapped->Internal = result ? ERROR_SUCCESS : GetLastError();
	overlapped->InternalHigh = done;
	platform_queue_apc(file_completion_apc, (void *)completion_routine, overlapped, NULL);
	SetLastError(ERROR_SUCCESS);
	return TRUE;
}

DWORD WINAPI SetFilePointer(HANDLE handle, LONG distance, PLONG distance_high, DWORD method)
{
	struct platform_file *file = file_from_handle(handle);
	unsigned long low, high;
	int whence;

	if (!file)
		return INVALID_SET_FILE_POINTER;
	switch (method)
	{
	case FILE_BEGIN: whence = SEEK_SET; break;
	case FILE_CURRENT: whence = SEEK_CUR; break;
	case FILE_END: whence = SEEK_END; break;
	default:
		SetLastError(ERROR_INVALID_PARAMETER);
		return INVALID_SET_FILE_POINTER;
	}
	if (posix_seek(file->descriptor, distance,
		distance_high ? *distance_high : (distance < 0 ? -1 : 0), whence, &low, &high) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return INVALID_SET_FILE_POINTER;
	}
	if (distance_high)
		*distance_high = (LONG)high;
	SetLastError(ERROR_SUCCESS);
	return (DWORD)low;
}

DWORD WINAPI GetFileSize(HANDLE handle, LPDWORD size_high)
{
	struct platform_file *file = file_from_handle(handle);
	struct posix_file_information information;

	if (!file)
		return INVALID_FILE_SIZE;
	if (posix_fstat(file->descriptor, &information) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return INVALID_FILE_SIZE;
	}
	if (size_high)
		*size_high = information.size_high;
	SetLastError(ERROR_SUCCESS);
	return information.size_low;
}

BOOL WINAPI SetEndOfFile(HANDLE handle)
{
	struct platform_file *file = file_from_handle(handle);
	unsigned long low, high;

	if (!file)
		return FALSE;
	if (posix_seek(file->descriptor, 0, 0, SEEK_CUR, &low, &high) != 0 ||
		posix_truncate(file->descriptor, low, high) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	return TRUE;
}

/* what was written to the file is on the disk (fsync) */
BOOL WINAPI FlushFileBuffers(HANDLE handle)
{
	struct platform_file *file = file_from_handle(handle);

	if (!file)
		return FALSE;
	if (fsync(file->descriptor) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	return TRUE;
}

BOOL WINAPI GetFileTime(HANDLE handle, LPFILETIME creation_time, LPFILETIME last_access_time, LPFILETIME last_write_time)
{
	struct platform_file *file = file_from_handle(handle);
	struct posix_file_information information;

	if (!file)
		return FALSE;
	if (posix_fstat(file->descriptor, &information) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	if (creation_time)
		platform_unix_time_to_filetime(information.creation_seconds, information.creation_nanoseconds, creation_time);
	if (last_access_time)
		platform_unix_time_to_filetime(information.access_seconds, information.access_nanoseconds, last_access_time);
	if (last_write_time)
		platform_unix_time_to_filetime(information.modification_seconds, information.modification_nanoseconds, last_write_time);
	return TRUE;
}

BOOL WINAPI SetFileTime(HANDLE handle, CONST FILETIME *creation_time, CONST FILETIME *last_access_time,
	CONST FILETIME *last_write_time)
{
	struct platform_file *file = file_from_handle(handle);
	unsigned long access_seconds = 0, access_nanoseconds = 0;
	unsigned long write_seconds = 0, write_nanoseconds = 0;

	(void)creation_time;
	if (!file)
		return FALSE;
	if (last_access_time)
		platform_filetime_to_unix_time(last_access_time, &access_seconds, &access_nanoseconds);
	if (last_write_time)
		platform_filetime_to_unix_time(last_write_time, &write_seconds, &write_nanoseconds);
	if (posix_set_file_times(file->path, access_seconds, access_nanoseconds, write_seconds, write_nanoseconds) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	return TRUE;
}

/* ---------- operations on paths */

static void fill_attribute_data(const struct posix_file_information *information, WIN32_FILE_ATTRIBUTE_DATA *data)
{
	data->dwFileAttributes = 0;
	if (information->flags & _posix_file_is_directory)
		data->dwFileAttributes |= FILE_ATTRIBUTE_DIRECTORY;
	if (information->flags & _posix_file_is_read_only)
		data->dwFileAttributes |= FILE_ATTRIBUTE_READONLY;
	if (!data->dwFileAttributes)
		data->dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
	platform_unix_time_to_filetime(information->creation_seconds, information->creation_nanoseconds, &data->ftCreationTime);
	platform_unix_time_to_filetime(information->access_seconds, information->access_nanoseconds, &data->ftLastAccessTime);
	platform_unix_time_to_filetime(information->modification_seconds, information->modification_nanoseconds, &data->ftLastWriteTime);
	data->nFileSizeHigh = information->size_high;
	data->nFileSizeLow = information->size_low;
}

DWORD WINAPI GetFileAttributesA(LPCSTR file_name)
{
	struct posix_file_information information;
	WIN32_FILE_ATTRIBUTE_DATA data;
	char path[1024];

	platform_translate_path(file_name, path, sizeof(path));
	if (posix_stat(path, &information) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return (DWORD)-1;
	}
	fill_attribute_data(&information, &data);
	return data.dwFileAttributes;
}

BOOL WINAPI GetFileAttributesExA(LPCSTR file_name, GET_FILEEX_INFO_LEVELS level, LPVOID file_information)
{
	struct posix_file_information information;
	char path[1024];

	if (level != GetFileExInfoStandard)
	{
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	platform_translate_path(file_name, path, sizeof(path));
	if (posix_stat(path, &information) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	fill_attribute_data(&information, file_information);
	return TRUE;
}

BOOL WINAPI SetFileAttributesA(LPCSTR file_name, DWORD attributes)
{
	char path[1024];
	struct posix_file_information information;

	platform_translate_path(file_name, path, sizeof(path));
	if (posix_stat(path, &information) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	/* only the read-only bit has a POSIX equivalent */
	if (posix_set_read_only(path, (attributes & FILE_ATTRIBUTE_READONLY) != 0) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	return TRUE;
}

BOOL WINAPI DeleteFileA(LPCSTR file_name)
{
	char path[1024];

	platform_translate_path(file_name, path, sizeof(path));
	if (unlink(path) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	return TRUE;
}

BOOL WINAPI MoveFileA(LPCSTR existing_file_name, LPCSTR new_file_name)
{
	char from[1024], to[1024];
	struct posix_file_information information;

	platform_translate_path(existing_file_name, from, sizeof(from));
	platform_translate_path(new_file_name, to, sizeof(to));
	if (posix_stat(to, &information) == 0)
	{
		SetLastError(ERROR_ALREADY_EXISTS);
		return FALSE;
	}
	if (rename(from, to) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	return TRUE;
}

/* halo_linux_source_fixups.h's: the file at from put in to's place at once,
replacing it (rename(2) replaces; the Windows host's renameat is MoveFileEx's
replace) */
int platform_replace_file(const char *from, const char *to)
{
	char from_path[1024], to_path[1024];

	platform_translate_path(from, from_path, sizeof(from_path));
	platform_translate_path(to, to_path, sizeof(to_path));
	if (rename(from_path, to_path) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	return TRUE;
}

BOOL WINAPI CopyFileA(LPCSTR existing_file_name, LPCSTR new_file_name, BOOL fail_if_exists)
{
	char from[1024], to[1024];
	char buffer[65536];
	int source, destination;
	BOOL success = TRUE;

	platform_translate_path(existing_file_name, from, sizeof(from));
	platform_translate_path(new_file_name, to, sizeof(to));
	source = open(from, O_RDONLY | O_CLOEXEC);
	if (source < 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	destination = open(to, O_WRONLY | O_CREAT | O_CLOEXEC | (fail_if_exists ? O_EXCL : O_TRUNC), 0644);
	if (destination < 0)
	{
		platform_set_last_error_from_errno(errno);
		close(source);
		return FALSE;
	}
	for (;;)
	{
		ssize_t count = read(source, buffer, sizeof(buffer));

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
		{
			if (count < 0)
			{
				platform_set_last_error_from_errno(errno);
				success = FALSE;
			}
			break;
		}
		if (write(destination, buffer, (size_t)count) != count)
		{
			platform_set_last_error_from_errno(errno);
			success = FALSE;
			break;
		}
	}
	close(source);
	close(destination);
	return success;
}

BOOL WINAPI CreateDirectoryA(LPCSTR path_name, LPSECURITY_ATTRIBUTES security_attributes)
{
	char path[1024];

	(void)security_attributes;
	platform_translate_path(path_name, path, sizeof(path));
	if (posix_make_directory(path) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	return TRUE;
}

BOOL WINAPI RemoveDirectoryA(LPCSTR path_name)
{
	char path[1024];

	platform_translate_path(path_name, path, sizeof(path));
	if (rmdir(path) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	return TRUE;
}

BOOL WINAPI GetDiskFreeSpaceExA(LPCSTR directory_name, PULARGE_INTEGER free_bytes_available,
	PULARGE_INTEGER total_bytes, PULARGE_INTEGER total_free_bytes)
{
	char path[1024];
	unsigned long free_low, free_high, total_low, total_high;

	platform_translate_path(directory_name ? directory_name : "d:\\", path, sizeof(path));
	if (posix_disk_space(path, &free_low, &free_high, &total_low, &total_high) != 0)
	{
		platform_set_last_error_from_errno(errno);
		return FALSE;
	}
	if (free_bytes_available)
	{
		free_bytes_available->LowPart = free_low;
		free_bytes_available->HighPart = free_high;
	}
	if (total_free_bytes)
	{
		total_free_bytes->LowPart = free_low;
		total_free_bytes->HighPart = free_high;
	}
	if (total_bytes)
	{
		total_bytes->LowPart = total_low;
		total_bytes->HighPart = total_high;
	}
	return TRUE;
}

/* ---------- directory enumeration */

struct platform_find
{
	void *directory;
	char directory_path[1024];
	char pattern[MAX_PATH];
};

static void find_destroy(struct platform_handle *handle)
{
	struct platform_find *find = handle->data;

	posix_directory_close(find->directory);
	free(find);
}

/* Win32 wildcard match: '*' any run, '?' one character, case-insensitive;
"*.*" also matches names without a dot */
static BOOL wildcard_match(const char *pattern, const char *name)
{
	if (!strcmp(pattern, "*.*") || !strcmp(pattern, "*"))
		return TRUE;
	while (*pattern)
	{
		if (*pattern == '*')
		{
			while (*pattern == '*')
				pattern++;
			if (!*pattern)
				return TRUE;
			for (; *name; name++)
			{
				if (wildcard_match(pattern, name))
					return TRUE;
			}
			return FALSE;
		}
		if (!*name)
			return FALSE;
		if (*pattern != '?' && tolower((unsigned char)*pattern) != tolower((unsigned char)*name))
			return FALSE;
		pattern++;
		name++;
	}
	return *name == '\0';
}

static BOOL find_next_entry(struct platform_find *find, LPWIN32_FIND_DATAA data)
{
	char name[MAX_PATH];

	while (posix_directory_next(find->directory, name, sizeof(name)))
	{
		char full_path[1400];
		struct posix_file_information information;
		WIN32_FILE_ATTRIBUTE_DATA attributes;

		if (!wildcard_match(find->pattern, name))
			continue;
		snprintf(full_path, sizeof(full_path), "%s/%s", find->directory_path, name);
		if (posix_stat(full_path, &information) != 0)
			continue;
		fill_attribute_data(&information, &attributes);
		memset(data, 0, sizeof(*data));
		data->dwFileAttributes = attributes.dwFileAttributes;
		data->ftCreationTime = attributes.ftCreationTime;
		data->ftLastAccessTime = attributes.ftLastAccessTime;
		data->ftLastWriteTime = attributes.ftLastWriteTime;
		data->nFileSizeHigh = attributes.nFileSizeHigh;
		data->nFileSizeLow = attributes.nFileSizeLow;
		snprintf(data->cFileName, sizeof(data->cFileName), "%s", name);
		return TRUE;
	}
	SetLastError(ERROR_NO_MORE_FILES);
	return FALSE;
}

HANDLE WINAPI FindFirstFileA(LPCSTR file_name, LPWIN32_FIND_DATAA data)
{
	struct platform_find *find = calloc(1, sizeof(*find));
	struct platform_handle *handle;
	char xbox_directory[MAX_PATH];
	const char *separator = strrchr(file_name, '\\');

	if (!find)
	{
		SetLastError(ERROR_NOT_ENOUGH_MEMORY);
		return INVALID_HANDLE_VALUE;
	}
	if (!separator)
		separator = strrchr(file_name, '/');
	if (separator)
	{
		snprintf(xbox_directory, sizeof(xbox_directory), "%.*s", (int)(separator - file_name), file_name);
		snprintf(find->pattern, sizeof(find->pattern), "%s", separator + 1);
	}
	else
	{
		xbox_directory[0] = '\0';
		snprintf(find->pattern, sizeof(find->pattern), "%s", file_name);
	}
	platform_translate_path(xbox_directory, find->directory_path, sizeof(find->directory_path));
	find->directory = posix_directory_open(find->directory_path);
	if (!find->directory)
	{
		platform_set_last_error_from_errno(errno);
		free(find);
		return INVALID_HANDLE_VALUE;
	}
	handle = platform_handle_new(_platform_handle_find, find, find_destroy);
	if (!handle)
	{
		posix_directory_close(find->directory);
		free(find);
		SetLastError(ERROR_NOT_ENOUGH_MEMORY);
		return INVALID_HANDLE_VALUE;
	}
	if (!find_next_entry(find, data))
	{
		CloseHandle(handle);
		SetLastError(ERROR_FILE_NOT_FOUND);
		return INVALID_HANDLE_VALUE;
	}
	return handle;
}

BOOL WINAPI FindNextFileA(HANDLE find_file, LPWIN32_FIND_DATAA data)
{
	struct platform_handle *handle = platform_handle_get(find_file, _platform_handle_find);

	if (!handle)
		return FALSE;
	return find_next_entry(handle->data, data);
}

/* FindClose is an XDK macro for CloseHandle */

/* ---------- the cache slots' sources

Each cache slot (z:\cacheNNN.map, cache_files_windows.c) holds a map copied
from the maps folder, and the game finds a slot by the name in its header.
The Xbox's disc never changed under it; a maps folder can (a modded map,
another region's, a corrected file), so the slot's copy remembers the size
and modification time of the file it came from, in z:\cacheNNN.source, and
a slot whose map file is not that one any more is not used. It remembers
too when its map was last played (0: never; copied by the menus' pictures'
pass, or ahead), so that the cache gives up the least useful map first for
room (cache_files_windows.c's cached_map_files_least_useful), from one run
to the next.

The file is the slot's mark of a whole copy, too: it is written only once
the copy has ended with every byte written and the slot's file is on the
disk (cache_files_precache_map_end), itself put on the disk, and it names
the map the slot's header names, with its checksum and length. A slot
without it, or whose header is not the map it names, is no map: a copy
that failed, was ended, or whose pages a crash or a power cut lost (a
header written last can reach the disk before the pages before it) is
copied again, never played. The files of the versions before (1, 2) were
written after a copy that failed as after one that worked, and before the
slot was on the disk: their slots are copied again, once.

The slots are one copy of the game's: another running at once (a second
start, one left running, a server beside a client) would give up, empty and
copy over the slots the first plays from, under it. The first holds
z:\cache.lock and keeps the cache; another takes the first z:\cache-N\
whose lock no copy holds, for a few slots of its own: the Xbox's six cache
files' room, copied only as it loads a map, never ahead
(cache_files_windows.c, port/linux/game/map_cache_prefill.c). The next copy
started beside another takes the same folder again, as it left it. */

/* (cache_files_windows.c's NUMBER_OF_CACHED_MAP_FILES) */
#define MAXIMUM_CACHE_SLOT_SOURCES HALO_PORT_CACHED_MAP_FILES
/* (the folders z:\, z:\cache-2\ .. a copy of the game takes for its slots) */
#define MAXIMUM_CACHE_SLOT_FOLDERS 8
#define CACHE_SLOT_SOURCE_VERSION 3

struct cache_slot_source
{
	BOOL known;
	posix_ulong size_low, size_high, seconds, nanoseconds;
	unsigned long played;
	/* the copy's: its header's name, checksum and length */
	char name[32];
	unsigned long checksum, file_length;
};

static struct cache_slot_source cache_slot_sources[MAXIMUM_CACHE_SLOT_SOURCES];

static int cache_slot_folder_number;

const char *cache_slot_folder(void)
{
	static char folder[32];
	int number;

	if (folder[0])
		return folder;
	for (number = 1; number <= MAXIMUM_CACHE_SLOT_FOLDERS; number++)
	{
		char lock_path[48], path[1024];
		int descriptor;

		if (number == 1)
			snprintf(folder, sizeof(folder), "z:\\");
		else
		{
			snprintf(folder, sizeof(folder), "z:\\cache-%d", number);
			CreateDirectoryA(folder, NULL);
			strcat(folder, "\\");
		}
		snprintf(lock_path, sizeof(lock_path), "%scache.lock", folder);
		platform_translate_path(lock_path, path, sizeof(path));
		descriptor = path[0] ? open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644) : -1;
		/* (held until the game ends; a system without locks, any folder:
		the system call itself, which every host has, not the C library's) */
		if (descriptor >= 0 && (syscall(SYS_flock, descriptor, LOCK_EX | LOCK_NB) == 0 || errno == ENOSYS))
		{
			cache_slot_folder_number = number;
			if (number > 1)
				platform_log("map cache: another copy of the game holds the cache; this one's is in %s", folder);
			return folder;
		}
		if (descriptor >= 0)
			close(descriptor);
	}
	snprintf(folder, sizeof(folder), "z:\\");
	platform_log("map cache: every cache folder is another copy of the game's; sharing z:\\");
	return folder;
}

int cache_slot_folder_keeps_cache(void)
{
	cache_slot_folder();
	return cache_slot_folder_number <= 1;
}

static void cache_slot_source_path(short slot, char *path, unsigned long size)
{
	char xbox_path[64];

	snprintf(xbox_path, sizeof(xbox_path), "%scache%03d.source", cache_slot_folder(), slot);
	platform_translate_path(xbox_path, path, size);
}

static BOOL cache_slot_source_stat(const char *map_path, struct cache_slot_source *source)
{
	struct posix_file_information information;
	char path[1024];

	memset(source, 0, sizeof(*source));
	platform_translate_path(map_path, path, sizeof(path));
	if (!path[0] || posix_stat(path, &information) != 0)
		return FALSE;
	source->known = TRUE;
	source->size_low = information.size_low;
	source->size_high = information.size_high;
	source->seconds = information.modification_seconds;
	source->nanoseconds = information.modification_nanoseconds;
	return TRUE;
}

void cache_slot_source_load(short slot)
{
	struct cache_slot_source *source;
	unsigned long size_low, size_high, seconds, nanoseconds, played, checksum, file_length;
	int version = 0;
	char path[1024], name[32];
	FILE *file;

	if (slot < 0 || slot >= MAXIMUM_CACHE_SLOT_SOURCES)
		return;
	source = &cache_slot_sources[slot];
	memset(source, 0, sizeof(*source));
	cache_slot_source_path(slot, path, sizeof(path));
	file = fopen(path, "rb");
	if (!file)
		return;
	if (fscanf(file, "openh1-cache-source %d %lu %lu %lu %lu %lu %lu %lu %31s", &version, &size_low, &size_high,
			&seconds, &nanoseconds, &played, &checksum, &file_length, name) == 9 &&
		version == CACHE_SLOT_SOURCE_VERSION)
	{
		source->known = TRUE;
		source->size_low = size_low;
		source->size_high = size_high;
		source->seconds = seconds;
		source->nanoseconds = nanoseconds;
		source->played = played;
		source->checksum = checksum;
		source->file_length = file_length;
		snprintf(source->name, sizeof(source->name), "%s", name);
	}
	fclose(file);
}

/* (the slot's source known) its file written and on the disk: FALSE if it
was not */
static BOOL cache_slot_source_write(short slot)
{
	const struct cache_slot_source *source = &cache_slot_sources[slot];
	char path[1024];
	BOOL written;
	FILE *file;

	cache_slot_source_path(slot, path, sizeof(path));
	file = fopen(path, "wb");
	if (!file)
		return FALSE;
	written = fprintf(file, "openh1-cache-source %d %lu %lu %lu %lu %lu %lu %lu %s\n", CACHE_SLOT_SOURCE_VERSION,
		(unsigned long)source->size_low, (unsigned long)source->size_high, (unsigned long)source->seconds,
		(unsigned long)source->nanoseconds, source->played, source->checksum, source->file_length,
		source->name) >= 0;
	if (fflush(file) != 0 || fsync(fileno(file)) != 0)
		written = FALSE;
	if (fclose(file) != 0)
		written = FALSE;
	if (!written)
		remove(path);
	return written;
}

void cache_slot_source_forget(short slot)
{
	char path[1024];

	if (slot < 0 || slot >= MAXIMUM_CACHE_SLOT_SOURCES)
		return;
	memset(&cache_slot_sources[slot], 0, sizeof(cache_slot_sources[slot]));
	cache_slot_source_path(slot, path, sizeof(path));
	remove(path);
}

void cache_slot_source_record(short slot, const char *map_path, const char *name, unsigned long checksum,
	unsigned long file_length)
{
	struct cache_slot_source *source;

	if (slot < 0 || slot >= MAXIMUM_CACHE_SLOT_SOURCES)
		return;
	cache_slot_source_forget(slot);
	source = &cache_slot_sources[slot];
	if (!name[0] || strlen(name) >= sizeof(source->name) || !cache_slot_source_stat(map_path, source))
		return;
	snprintf(source->name, sizeof(source->name), "%s", name);
	source->checksum = checksum;
	source->file_length = file_length;
	if (!cache_slot_source_write(slot))
		source->known = FALSE;
}

void cache_slot_source_played(short slot)
{
	if (slot < 0 || slot >= MAXIMUM_CACHE_SLOT_SOURCES || !cache_slot_sources[slot].known)
		return;
	cache_slot_sources[slot].played = (unsigned long)time(NULL);
	if (!cache_slot_source_write(slot))
		cache_slot_sources[slot].known = FALSE;
}

unsigned long cache_slot_source_played_time(short slot)
{
	return slot >= 0 && slot < MAXIMUM_CACHE_SLOT_SOURCES ? cache_slot_sources[slot].played : 0;
}

int cache_slot_source_matches(short slot, const char *map_path, const char *name, unsigned long checksum,
	unsigned long file_length)
{
	struct cache_slot_source now;
	const struct cache_slot_source *source;

	if (slot < 0 || slot >= MAXIMUM_CACHE_SLOT_SOURCES)
		return FALSE;
	source = &cache_slot_sources[slot];
	return source->known && names_match(source->name, name, sizeof(source->name)) && source->checksum == checksum &&
		source->file_length == file_length &&
		cache_slot_source_stat(map_path, &now) && now.size_low == source->size_low &&
		now.size_high == source->size_high && now.seconds == source->seconds &&
		now.nanoseconds == source->nanoseconds;
}
