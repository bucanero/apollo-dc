#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <zlib.h>
#include <dc/spu.h>

#include "types.h"
#include "menu.h"
#include "saves.h"
#include "common.h"
#include "icons.h"
#include "utils.h"
#include "dcvmu.h"
#include "dcsave.h"
#include "vmu_dev.h"
#include "s3mplay.h"


char *strcasestr(const char *, const char *);
static const char* ext_src[MAX_USB_DEVICES+1] = {USB_PATH, HOST_PATH, "/cd/", NULL};
// _i18n() marks strings for translation where _() can't run (static data): initMenuOptions() translates them
#define _i18n(str)              (str)

static const char* sort_opt[] = {_i18n("Disabled"), _i18n("by Name"), _i18n("by Title ID"), NULL};

menu_option_t menu_options[] = {
	{ .name = _i18n("Background Music"), 
		.options = NULL, 
		.type = APP_OPTION_BOOL, 
		.value = &apollo_config.music, 
		.callback = music_callback 
	},
	{ .name = _i18n("Menu Animations"), 
		.options = NULL, 
		.type = APP_OPTION_BOOL, 
		.value = &apollo_config.doAni, 
		.callback = ani_callback 
	},
	{ .name = _i18n("Sort Saves"), 
		.options = (char**) sort_opt,
		.type = APP_OPTION_LIST,
		.value = &apollo_config.doSort, 
		.callback = sort_callback 
	},
	{ .name = _i18n("External Saves Source"),
		.options = (char**) ext_src,
		.type = APP_OPTION_LIST,
		.value = &apollo_config.storage,
		.callback = storage_callback
	},
	{ .name = _i18n("Change Online Database URL"),
		.options = NULL,
		.type = APP_OPTION_CALL,
		.value = NULL,
		.callback = db_url_callback
	},
	{ .name = _i18n("Set FTP Server URL"),
		.options = NULL,
		.type = APP_OPTION_CALL,
		.value = NULL,
		.callback = ftp_url_callback
	},
	{ .name = _i18n("Check for Updates"), 
		.options = NULL, 
		.type = APP_OPTION_CALL, 
		.value = NULL, 
		.callback = update_callback 
	},
/*
	{ .name = _i18n("Update Application Data"), 
		.options = NULL, 
		.type = APP_OPTION_CALL, 
		.value = NULL, 
		.callback = upd_appdata_callback 
	},
*/
	{ .name = _i18n("Clear Local Cache"), 
		.options = NULL, 
		.type = APP_OPTION_CALL, 
		.value = NULL, 
		.callback = clearcache_callback 
	},
	{ .name = _i18n("Debug Log"),
		.options = NULL,
		.type = APP_OPTION_BOOL,
		.value = &apollo_config.dbglog,
		.callback = log_callback 
	},
	{ .name = NULL }
};

//Sound
extern const uint8_t binary_data_haiku_s3m_start;
extern const uint8_t binary_data_haiku_s3m_size;

void music_callback(int sel)
{
	apollo_config.music = !sel;

	if(apollo_config.music)
		play_s3m((void*) &binary_data_haiku_s3m_start, (int) &binary_data_haiku_s3m_size);
	else
		spu_disable();
}

void sort_callback(int sel)
{
	apollo_config.doSort = sel;
}

void ani_callback(int sel)
{
	apollo_config.doAni = !sel;
}

void clearcache_callback(int sel)
{
	LOG("Cleaning folder '%s'...", APOLLO_LOCAL_CACHE);
	clean_directory(APOLLO_LOCAL_CACHE);

	show_message("%s\n%s", _("Local cache folder cleaned:"), APOLLO_LOCAL_CACHE);
}

/*
 * Asks for the online Saves DB URL (empty: the default, apollo-saves). The
 * cached database files and the loaded list belong to the old one: they go.
 */
void db_url_callback(int sel)
{
	extern save_list_t online_saves;
	char tmp[sizeof(apollo_config.save_db)], url[sizeof(apollo_config.save_db)];

	snprintf(tmp, sizeof(tmp), "%s", apollo_config.save_db);
	if (!osk_dialog_get_text(_("Enter the Online Database URL"), tmp, sizeof(tmp)))
		return;

	if (!tmp[0])
		snprintf(tmp, sizeof(tmp), "%s", ONLINE_URL);

	else if (tmp[strlen(tmp) - 1] != '/')
	{
		if (strlen(tmp) >= sizeof(tmp) - 1)
		{
			show_message(_("Error! The URL is too long"));
			return;
		}
		strcat(tmp, "/");
	}

	if (strcmp(tmp, apollo_config.save_db) != 0)
	{
		strcpy(apollo_config.save_db, tmp);

		LOG("Saves DB URL: %s, cleaning '%s'...", apollo_config.save_db, APOLLO_LOCAL_CACHE);
		clean_directory(APOLLO_LOCAL_CACHE);

		if (online_saves.list)
		{
			UnloadGameList(online_saves.list);
			online_saves.list = NULL;
			menu_old_sel[MENU_ONLINE_DB] = 0;
		}
	}

	show_message("%s\n%s", _("Online database URL changed to:"), url_to_display(apollo_config.save_db, url, sizeof(url)));
}

/*
 * Asks for the FTP server URL (empty: no FTP backups), then tests it: the
 * server's apollo.txt lists the users that keep backups there, like on the
 * other Apollo platforms.
 */
void ftp_url_callback(int sel)
{
	char tmp[sizeof(apollo_config.ftp_url)];
	char *data;
	int ret;

	strncpy(tmp, apollo_config.ftp_url[0] ? apollo_config.ftp_url : "ftp://user:pass@192.168.0.10:21/folder/", sizeof(tmp));
	tmp[sizeof(tmp) - 1] = 0;
	if (!osk_dialog_get_text(_("Enter the FTP server URL"), tmp, sizeof(tmp)))
		return;

	// leave room for the '/' and the user folder (save_list_t.path)
	if (strlen(tmp) > sizeof(tmp) - sizeof(FTP_USER_FOLDER) - 1)
	{
		show_message(_("Error! The URL is too long"));
		return;
	}

	if (!tmp[0])
	{
		apollo_config.ftp_url[0] = 0;
		show_message(_("FTP server URL cleared"));
		return;
	}

	if (tmp[strlen(tmp) - 1] != '/')
		strcat(tmp, "/");

	if (!network_up())
	{
		show_message("%s\n\n%s", _("Error! No network connection"), _("A Broadband Adapter or LAN Adapter is needed"));
		return;
	}

	strcpy(apollo_config.ftp_url, tmp);

	// test the connection: read the users list, and add this one if needed
	ftp_init();
	init_loading_screen("Testing connection...");
	ret = ftp_download(apollo_config.ftp_url, "apollo.txt", APOLLO_LOCAL_CACHE "users.ftp", 0);
	data = ret ? readTextFile(APOLLO_LOCAL_CACHE "users.ftp", NULL) : NULL;

	if (!data || strstr(data, FTP_USER_ID) == NULL)
	{
		LOG("Updating users index...");
		FILE* fp = fopen(APOLLO_LOCAL_CACHE "users.ftp", "w");
		if (fp)
		{
			fprintf(fp, "; Apollo Save Tool (DC) v" APOLLO_VERSION "\r\n" FTP_USER_ID "\r\n");
			fclose(fp);
		}

		ret = ftp_append(APOLLO_LOCAL_CACHE "users.ftp", apollo_config.ftp_url, "apollo.txt");
	}
	free(data);
	unlink(APOLLO_LOCAL_CACHE "users.ftp");
	stop_loading_screen();
	ftp_end();

	if (ret)
		show_message("%s\n%s", _("FTP server URL changed to:"), apollo_config.ftp_url);
	else
		show_message("%s\n%s\n\n%s", _("Error! Couldn't connect to FTP server"), apollo_config.ftp_url, _("Check debug logs for more information"));
}

void upd_appdata_callback(int sel)
{
	int i;

	if (!http_download(ONLINE_PATCH_URL, "apollo-dc-update.zip", APOLLO_LOCAL_CACHE "appdata.zip", 1))
	{
		show_message(_("Error! Can't download data update pack!"));
		return;
	}

	if ((i = extract_zip(APOLLO_LOCAL_CACHE "appdata.zip", APOLLO_DATA_PATH)) > 0)
		show_message(_("Successfully updated %d data files!"), i);
	else
		show_message(_("Error! Can't extract data update pack!"));

	unlink_secure(APOLLO_LOCAL_CACHE "appdata.zip");
}

// "x.y.z" (an optional leading 'v') as one number, for comparing versions
static int parse_version(const char* ver)
{
	int major = 0, minor = 0, patch = 0;

	if (*ver == 'v' || *ver == 'V')
		ver++;

	if (sscanf(ver, "%d.%d.%d", &major, &minor, &patch) < 2)
		return -1;

	return (major * 10000 + minor * 100 + patch);
}

// The value of a JSON string field ("key": "value"), copied into `out`
static int json_get_string(const char* json, const char* key, char* out, size_t size)
{
	char pattern[64];
	const char *start, *end;

	snprintf(pattern, sizeof(pattern), "\"%s\"", key);
	if ((start = strstr(json, pattern)) == NULL)
		return 0;

	start += strlen(pattern);
	while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n' || *start == ':')
		start++;

	if (*start++ != '"' || (end = strchr(start, '"')) == NULL || (size_t)(end - start) >= size)
		return 0;

	memcpy(out, start, end - start);
	out[end - start] = 0;
	return 1;
}

// Ask GitHub for the latest apollo-dc release. Only a newer version is reported,
// unless `verbose` (the user asked for the check): then every outcome is.
void check_app_version(int verbose)
{
	char *buffer, latest[32];
	int ret, local_ver, latest_ver;

	if (!network_up())
	{
		if (verbose)
			show_message("%s\n\n%s\n%s", _("Error! No network connection"), _("A Broadband Adapter or LAN Adapter is needed"), _("to check for updates"));
		return;
	}

	LOG("checking latest Apollo version at %s", APOLLO_UPDATE_URL);

	init_loading_screen("Checking for updates...");
	ret = http_download(APOLLO_UPDATE_URL, NULL, APOLLO_LOCAL_CACHE "ver.check", 0);
	stop_loading_screen();

	if (!ret)
	{
		LOG("http request to %s failed", APOLLO_UPDATE_URL);
		if (verbose)
			show_message(_("Error! Couldn't check for updates"));
		return;
	}

	buffer = readTextFile(APOLLO_LOCAL_CACHE "ver.check", NULL);
	unlink_secure(APOLLO_LOCAL_CACHE "ver.check");
	if (!buffer)
		return;

	ret = json_get_string(buffer, "tag_name", latest, sizeof(latest));
	free(buffer);

	local_ver = parse_version(APOLLO_VERSION);
	latest_ver = ret ? parse_version(latest) : -1;
	if (latest_ver < 0)
	{
		LOG("no release version found");
		if (verbose)
			show_message(_("Error! Couldn't check for updates"));
		return;
	}

	LOG("latest version is %s (running v%s)", latest, APOLLO_VERSION);

	if (latest_ver > local_ver)
	{
		char line1[96], line2[96];

		// translated lines with a value each: built first, then shown together
		snprintf(line1, sizeof(line1), _("New version available: %s"), latest);
		snprintf(line2, sizeof(line2), _("(you have v%s)"), APOLLO_VERSION);
		show_message("%s\n%s\n\n%s\n%s", line1, line2, _("Download it from:"), APOLLO_RELEASES_URL);
	}
	else if (verbose)
		show_message(_("You have the latest version (v%s)"), APOLLO_VERSION);
}

// "Check for Updates": run the check now and report the result
void update_callback(int sel)
{
	check_app_version(1);
}

void storage_callback(int sel)
{
	extern save_list_t usb_saves;
	extern save_list_t user_backup;

	apollo_config.storage = sel;

	// External Saves and User Tools keep their lists: drop them, so the new source is read next time
	if (usb_saves.list)
	{
		UnloadGameList(usb_saves.list);
		usb_saves.list = NULL;
		menu_old_sel[MENU_EXT_SAVES] = 0;
	}

	if (user_backup.list)
	{
		UnloadGameList(user_backup.list);
		user_backup.list = NULL;
		menu_old_sel[MENU_USER_BACKUP] = 0;
	}
}

#define APOLLO_LOG_FILE		USB_PATH "apollo.log"

// Debug log to the SD card, if the setting is on: a fresh log every launch.
// Without an SD card, logging stays on the serial console (TTY).
void start_debug_log(void)
{
	if (apollo_config.dbglog && dbglogger_init_mode(FILE_LOGGER, APOLLO_LOG_FILE, 1) != FILE_LOGGER)
		dbglogger_init_mode(TTY_LOGGER, NULL, 0);
}

void log_callback(int sel)
{
	apollo_config.dbglog = !sel;

	if (!apollo_config.dbglog)
	{
		show_message(_("Debug Logging Disabled"));
		return;
	}

	if (dbglogger_init_mode(FILE_LOGGER, APOLLO_LOG_FILE, 1) != FILE_LOGGER)
	{
		apollo_config.dbglog = 0;
		dbglogger_init_mode(TTY_LOGGER, NULL, 0);
		show_message("%s\n%s\n\n%s", _("Error! Couldn't create the log file:"), APOLLO_LOG_FILE, _("Use a FAT formatted card in an SD card adapter"));
		return;
	}

	show_message("%s\n\n%s", _("Debug Logging Enabled!"), APOLLO_LOG_FILE);
}

/*
 * Settings are kept on a VMU as APOLLOCONFIG, a 2-block data file:
 *   0x000  VMS header (descriptions, 1 icon, CRC, palette)
 *   0x080  32x32 icon
 *   0x280  app_config_t
 * At launch every VMU is searched; the settings are written back to the VMU they
 * came from, or to the first VMU found.
 */
#define SETTINGS_FILE           "APOLLOCONFIG"
#define SETTINGS_BLOCKS         3
#define SETTINGS_DATA_OFF       (VMS_HEADER_SIZE + VMS_ICON_SIZE)

_Static_assert(SETTINGS_DATA_OFF + sizeof(app_config_t) <= SETTINGS_BLOCKS * VMU_BLOCK_SIZE, "settings don't fit in 3 blocks");

static char settings_vmu[VMUDEV_PATH_LEN];      // VMU the settings were read from / written to
static int settings_crc = -1;                   // VMS CRC of the file on that VMU, to skip writes when nothing changed

static void put_text(uint8_t* dst, const char* src, size_t len)
{
	memset(dst, ' ', len);
	memcpy(dst, src, strnlen(src, len));
}

static void build_settings_file(const app_config_t* config, uint8_t* buf)
{
	memset(buf, 0, SETTINGS_BLOCKS * VMU_BLOCK_SIZE);

	put_text(buf + 0x00, "APOLLO SETTINGS", 16);
	put_text(buf + 0x10, "Apollo Save Tool Settings", 32);
	memcpy(buf + 0x30, "APOLLO", 6);
	append_le_uint16(buf + 0x40, 1);                            // icons
	append_le_uint32(buf + 0x48, sizeof(app_config_t));         // payload
	for (int i = 0; i < 16; i++)
		append_le_uint16(buf + 0x60 + i * 2, apollo_vmu_icon_pal[i]);

	memcpy(buf + VMS_HEADER_SIZE, apollo_vmu_icon_bmp, VMS_ICON_SIZE);
	memcpy(buf + SETTINGS_DATA_OFF, config, sizeof(app_config_t));

	vms_update_crc(buf, SETTINGS_BLOCKS * VMU_BLOCK_SIZE, 0);
}

int save_app_settings(app_config_t* config)
{
	char paths[MAX_VMU_DEVICES][VMUDEV_PATH_LEN];
	char names[MAX_VMU_DEVICES][VMUDEV_NAME_LEN];
	uint8_t buf[SETTINGS_BLOCKS * VMU_BLOCK_SIZE];
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	vmu_dirent_t ent;

	// the CRC covers header, icon and settings: a new icon or app version also gets written
	build_settings_file(config, buf);
	if (settings_vmu[0] && vmudev_present(settings_vmu) && read_le_uint16(buf + VMS_CRC_OFFSET) == settings_crc)
	{
		LOG("Settings unchanged, not saving");
		return 1;
	}

	// the VMU it was loaded from, if still there; else the first VMU plugged in
	if (!settings_vmu[0] || !vmudev_present(settings_vmu))
	{
		if (vmudev_list(paths, names, MAX_VMU_DEVICES) < 1)
		{
			LOG("No VMU found, settings not saved");
			show_message("%s\n%s", _("No VMU found!"), _("Settings couldn't be saved"));
			return 0;
		}
		strcpy(settings_vmu, paths[0]);
	}

	LOG("Saving Settings to %s%s...", settings_vmu, SETTINGS_FILE);

	memset(&ent, 0, sizeof(ent));
	ent.filetype = VMU_FILE_DATA;
	ent.copyprotect = VMU_COPY_OK;
	strcpy(ent.filename, SETTINGS_FILE);
	ent.filesize = SETTINGS_BLOCKS;
	vmu_timestamp_now(&ent.timestamp);
	vmu_dirent_encode(&ent, raw);

	if (!vmudev_write_file(settings_vmu, raw, buf, sizeof(buf)))
	{
		LOG("Error saving settings!");
		show_message("%s\n%s%s\n%s", _("Error! Settings couldn't be saved to:"), settings_vmu, SETTINGS_FILE, _("(not enough free blocks?)"));
		return 0;
	}

	settings_crc = read_le_uint16(buf + VMS_CRC_OFFSET);
	return 1;
}

static int read_settings_file(const char* path, app_config_t* config)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	uint8_t* data;
	size_t len;
	vmu_dirent_t ent;
	vms_header_t vms;
	const app_config_t* file_cfg;
	int ok = 0;

	if (!vmudev_find(path, SETTINGS_FILE, raw) || !vmudev_read_file(path, SETTINGS_FILE, raw, &data, &len))
		return 0;

	vmu_dirent_decode(raw, &ent);
	file_cfg = (const app_config_t*) (data + SETTINGS_DATA_OFF);

	if (len < SETTINGS_DATA_OFF + sizeof(app_config_t) || vms_parse(data, len, 0, &vms) < 0 ||
		vms.payload != sizeof(app_config_t) || vms_calc_crc(&vms) != vms.crc)
		LOG("Invalid settings file on %s", path);

	else if (strncmp(file_cfg->app_name, config->app_name, sizeof(config->app_name)) != 0)
		LOG("Settings file on %s isn't Apollo's", path);

	else
	{
		uint32_t user_id = config->user_id;

		memcpy(config, file_cfg, sizeof(app_config_t));
		config->user_id = user_id;
		config->ftp_url[sizeof(config->ftp_url) - 1] = 0;
		// the running version, not the one that saved the file
		strncpy(config->app_ver, APOLLO_VERSION, sizeof(config->app_ver));
		settings_crc = vms.crc;
		ok = 1;
	}

	free(data);
	return ok;
}

int load_app_settings(app_config_t* config)
{
	char paths[MAX_VMU_DEVICES][VMUDEV_PATH_LEN];
	char names[MAX_VMU_DEVICES][VMUDEV_NAME_LEN];
	int count;

	LOG("Apollo Save Tool v%s - Patch Engine v%s", APOLLO_VERSION, APOLLO_LIB_VERSION);
	LOG("Loading Settings...");
	settings_vmu[0] = 0;
	count = vmudev_list(paths, names, MAX_VMU_DEVICES);

	for (int i = 0; i < count; i++)
	{
		if (!read_settings_file(paths[i], config))
			continue;

		strcpy(settings_vmu, paths[i]);
		LOG("Settings loaded from %s%s", settings_vmu, SETTINGS_FILE);
		return 1;
	}

	// nothing found: keep the defaults, and create the file the first time Settings is left
	LOG("Settings not found, using defaults");
	return 0;
}
