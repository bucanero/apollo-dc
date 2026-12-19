/*
*   LAN save sharing: host and client
*
*   Host: serves this Dreamcast's saves to other Apollo apps on the LAN, in the
*   Online DB layout they already read:
*
*     /db/DC/games.txt              TITLEID=Game name
*     /db/DC/<TITLEID>/saves.txt    <n>.zip=(FILENAME) Save name (where)
*     /db/DC/<TITLEID>/<n>.zip      the save as .VMI + .VMS, made on request
*     /db/DC/<TITLEID>/icon0.png    the title's icon
*
*   The same format as the official Online DB. Titles are grouped as the Saves
*   DB and the FTP backups group them (dc_savedb_game()). The saves offered are
*   the ones on the VMUs, in the VMU images on the SD card and the PC, and the
*   .DCI / .VMI files there. Each download is exported, zipped and sent from
*   memory; vmu_card keeps one open VMU image, so one request at a time.
*
*   The host also answers LAN discovery probes (UDP port 8099) while it runs.
*   The Dreamcast has no system name: its replies carry none, and clients show
*   its IP.
*
*   Client: finds the hosts on the LAN, and points the save database menu at
*   the one the user picks (lan_db_url) until they leave it.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <unistd.h>
#include <pthread.h>
#include <mini18n.h>
#include <dbglogger.h>
#include <dbglogger_web.h>

#include "saves.h"
#include "common.h"
#include "settings.h"
#include "dcsave.h"
#include "vmu_dev.h"
#include "vmu_card.h"
#include <lan_discovery.h>
#include "lan_host.h"

// svpng() writes the PNG to memory (SVPNG_SIZE bytes)
#define SVPNG_OUTPUT uint8_t** png
#define SVPNG_PUT(u) (*(*png)++ = (uint8_t)(u))
#include "svpng.h"

#define LAN_HOST_ZIP        APOLLO_LOCAL_CACHE "lanhost.zip"

// Apollo's discovery protocol (dbglogger's lan_discovery.h), set before every
// use: UDP port 8099 (not 987: the PS4 system uses it for Remote Play discovery)
#define APOLLO_DISCOVER_PORT    8099
#define APOLLO_DISCOVER_PROBE   "APOLLO? 1 "
#define APOLLO_DISCOVER_REPLY   "APOLLO! 1 "

static void apollo_discover_setup(void)
{
	lan_disc_setup(APOLLO_DISCOVER_PORT, APOLLO_DISCOVER_PROBE, APOLLO_DISCOVER_REPLY);
}

// Where a save is read from
enum {
	SRC_VMU,        // a file on a VMU, or in a VMU image: vmucard_read()
	SRC_FILE,       // a .DCI / .VMI file: dc_save_file_read()
};

typedef struct
{
	int src;            // SRC_*
	char key[32];       // Saves DB game ID (or title ID), safe for a URL path
	char* game;         // the game's name, for games.txt
	char* name;         // save name
	char* dir_name;     // VMU file name (shown as "(FILENAME)")
	char* path;         // VMU / image path, or the .DCI / .VMI file
	char* file;         // SRC_VMU: the file on the VMU
	char* where;        // "VMU A1", "SD: VMU/<image>", "SD: <file>"
} host_save_t;

static struct
{
	host_save_t* saves;
	int count, alloc;

	pthread_mutex_t lock;

	volatile int disc_run;
	pthread_t disc_tid;
	char disc_info[LAN_DISC_INFO_LEN];
} host;

char lan_db_url[256];
int lan_connect_request;

/* --- index --------------------------------------------------------------- */

static void make_key(char* out, size_t len, const char* id)
{
	size_t i = 0;

	if (!id || !id[0])
		id = "UNKNOWN";

	for (; *id && i + 1 < len; id++)
		out[i++] = (isalnum((uint8_t)*id) || *id == '-' || *id == '_') ? *id : '_';
	out[i] = 0;
}

// vmu_name: the save's file name on a VMU (a .DCI / .VMI holds one too)
static void add_save(int src, const save_entry_t* item, const char* vmu_name, const char* where)
{
	char id[64], game[128];
	host_save_t* s;

	if (host.count == host.alloc)
	{
		int n = host.alloc ? host.alloc * 2 : 64;
		host_save_t* p = realloc(host.saves, n * sizeof(host_save_t));

		if (!p)
			return;
		host.saves = p;
		host.alloc = n;
	}

	// the game's folder, as the FTP backups pick it: its Saves DB game, or
	// else its title ID or its file name
	if (!dc_savedb_game(vmu_name, item->flags & SAVE_FLAG_VMU_GAME, id, sizeof(id), game, sizeof(game)))
	{
		snprintf(id, sizeof(id), "%s", (item->title_id && item->title_id[0]) ? item->title_id : vmu_name);
		snprintf(game, sizeof(game), "%s", item->name ? item->name : vmu_name);
	}

	s = &host.saves[host.count++];
	memset(s, 0, sizeof(*s));
	s->src = src;
	make_key(s->key, sizeof(s->key), id);
	s->game = strdup(game);
	s->name = strdup(item->name ? item->name : "");
	s->dir_name = strdup(vmu_name);
	s->path = strdup(item->path);
	s->file = strdup((src == SRC_VMU) ? item->dir_name : "");
	s->where = strdup(where);
}

// The saves on a VMU, or in a VMU image
static void index_vmu(const char* path, const char* where)
{
	list_t* list = ReadUserList(path);
	list_node_t* node;
	save_entry_t* item;

	if (!list)
		return;

	for (node = list_head(list); (item = list_get(node)); node = list_next(node))
		if (item->type == FILE_TYPE_VMS)
			add_save(SRC_VMU, item, item->dir_name, where);

	UnloadGameList(list);
}

// "SD: DC/VMU/<file>": the device and the path on it
static void ext_label(char* out, size_t len, const char* path)
{
	const char* dev = (strncmp(path, USB_PATH, strlen(USB_PATH)) == 0) ? "SD" : "PC";
	const char* rel = strchr(path + 1, '/');

	snprintf(out, len, "%s: %s", dev, rel ? rel + 1 : path);
}

// .DCI / .VMI files and VMU images on the SD card and the PC
static void index_ext(void)
{
	char label[128];
	list_t* list = ReadUsbList(USB_PATH);
	list_node_t* node;
	save_entry_t* item;

	if (!list)
		return;

	for (node = list_head(list); (item = list_get(node)); node = list_next(node))
	{
		if (item->type == FILE_TYPE_DCI || item->type == FILE_TYPE_VMI)
		{
			ext_label(label, sizeof(label), item->path);
			// title_id holds the file name the save has on a VMU
			add_save(SRC_FILE, item, item->title_id, label);
		}
		else if (item->type == FILE_TYPE_VMC)
		{
			ext_label(label, sizeof(label), item->path);
			index_vmu(item->path, label);
		}
	}

	UnloadGameList(list);
}

static void free_index(void)
{
	for (int i = 0; i < host.count; i++)
	{
		free(host.saves[i].game);
		free(host.saves[i].name);
		free(host.saves[i].dir_name);
		free(host.saves[i].path);
		free(host.saves[i].file);
		free(host.saves[i].where);
	}

	free(host.saves);
	host.saves = NULL;
	host.count = host.alloc = 0;
}

static void build_index(void)
{
	char paths[MAX_VMU_DEVICES][VMUDEV_PATH_LEN];
	char names[MAX_VMU_DEVICES][VMUDEV_NAME_LEN];
	char where[16];
	int n;

	free_index();

	n = vmudev_list(paths, names, MAX_VMU_DEVICES);
	for (int i = 0; i < n; i++)
	{
		// "/vmu/a1/" -> "VMU A1"
		snprintf(where, sizeof(where), "VMU %c%c", toupper((uint8_t) paths[i][5]), paths[i][6]);
		index_vmu(paths[i], where);
	}

	index_ext();
	LOG("[LAN host] %d DC saves", host.count);
}

/* --- exports ------------------------------------------------------------- */

// The save's directory entry and data (the caller frees `data`)
static int read_save(const host_save_t* s, uint8_t raw[VMUDEV_DIRENT_SIZE], uint8_t** data, size_t* len)
{
	if (s->src == SRC_FILE)
		return dc_save_file_read(s->path, raw, data, len);

	return vmucard_read(s->path, s->file, raw, data, len);
}

// The save as a zipped .VMI + .VMS (as in the Saves DB), in a malloc'd buffer
static uint8_t* export_save(const host_save_t* s, size_t* size)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE], vmi[VMI_SIZE];
	char resource[VMI_RESOURCE_LEN + 1], vmi_path[64], vms_path[64];
	uint8_t *data, *out = NULL;
	vmu_dirent_t ent;
	vms_header_t vms;
	size_t len;
	int n, ok;

	pthread_mutex_lock(&host.lock);
	ok = read_save(s, raw, &data, &len);
	pthread_mutex_unlock(&host.lock);

	if (!ok)
	{
		LOG("[LAN host] error reading DC save '%s'", s->dir_name);
		return NULL;
	}

	vmu_dirent_decode(raw, &ent);

	// the .VMS base name: 8 characters from the file name
	for (n = 0; ent.filename[n] && n < VMI_RESOURCE_LEN; n++)
		resource[n] = (isalnum((uint8_t)ent.filename[n]) || ent.filename[n] == '_' || ent.filename[n] == '-') ? ent.filename[n] : '_';
	resource[n] = 0;
	if (!n)
		strcpy(resource, "VMUSAVE");

	vmi_encode(&ent, resource, (vms_parse(data, len, vms_header_offset(&ent), &vms) == 0) ? vms.desc_dc : "",
		"Apollo Save Tool (DC)", (uint32_t) len, vmi);

	snprintf(vmi_path, sizeof(vmi_path), APOLLO_LOCAL_CACHE "%s.VMI", resource);
	snprintf(vms_path, sizeof(vms_path), APOLLO_LOCAL_CACHE "%s.VMS", resource);

	// the RAM disk is shared with the menu: one export at a time
	pthread_mutex_lock(&host.lock);
	unlink(LAN_HOST_ZIP);
	ok = write_buffer(vms_path, data, len) == SUCCESS && write_buffer(vmi_path, vmi, VMI_SIZE) == SUCCESS &&
		zip_files((const char*[]) { vmi_path, vms_path, NULL }, LAN_HOST_ZIP) &&
		read_buffer(LAN_HOST_ZIP, &out, size) == SUCCESS;

	unlink(vmi_path);
	unlink(vms_path);
	unlink(LAN_HOST_ZIP);
	pthread_mutex_unlock(&host.lock);

	free(data);
	if (!ok)
	{
		LOG("[LAN host] error zipping DC save '%s'", s->dir_name);
		free(out);
		return NULL;
	}

	return out;
}

// A save's 32x32 icon as a malloc'd PNG, or NULL
static uint8_t* export_icon(const host_save_t* s, size_t* size)
{
	uint8_t *icon, *png, *p;

	pthread_mutex_lock(&host.lock);
	if (s->src == SRC_FILE)
		icon = get_dc_file_icon(s->path);
	else
	{
		save_entry_t e;

		memset(&e, 0, sizeof(e));
		e.path = s->path;
		e.dir_name = s->file;
		icon = get_vmu_save_icon(&e);
	}
	pthread_mutex_unlock(&host.lock);

	if (!icon)
		return NULL;

	*size = SVPNG_SIZE(32, 32);
	if ((p = png = malloc(*size)) != NULL)
		svpng(&p, 32, 32, icon, 1);

	free(icon);
	return png;
}

/* --- web ----------------------------------------------------------------- */

static int text_reply(web_response_t* out, char* buf, size_t len, const char* type)
{
	if (!buf)
		buf = strdup("");
	if (!buf)
		return 0;

	out->data = buf;
	out->size = len;
	strncpy(out->type, type, sizeof(out->type) - 1);
	return 1;
}

// "/db/" page: what's shared, for a web browser
static int index_page(web_response_t* out)
{
	char* buf = NULL;
	size_t len = 0;

	web_printf(&buf, &len, "<html><head><meta charset=\"UTF-8\"><title>Apollo LAN host</title></head>"
		"<body style=\"font-family: sans-serif\"><h1>Apollo Save Tool - Dreamcast</h1>"
		"<p>Set another Apollo app's Online DB URL to this page's address to browse these saves.</p><ul>"
		"<li><a href=\"/db/DC/games.txt\">DC</a>: %d saves</li></ul></body></html>", host.count);

	return text_reply(out, buf, len, ".html");
}

static int games_txt(web_response_t* out)
{
	char* buf = NULL;
	size_t len = 0;

	for (int i = 0; i < host.count; i++)
	{
		int seen = 0;

		// one line per title
		for (int j = 0; j < i && !seen; j++)
			seen = (strcmp(host.saves[j].key, host.saves[i].key) == 0);

		if (!seen)
			web_printf(&buf, &len, "%s=%s\r\n", host.saves[i].key, host.saves[i].game);
	}

	return text_reply(out, buf, len, ".txt");
}

static int saves_txt(const char* key, web_response_t* out)
{
	char* buf = NULL;
	size_t len = 0;

	for (int i = 0; i < host.count; i++)
	{
		const host_save_t* s = &host.saves[i];

		if (strcmp(s->key, key) == 0)
			web_printf(&buf, &len, "%d.zip=(%s) %s (%s)\r\n", i, s->dir_name, s->name, s->where);
	}

	return buf ? text_reply(out, buf, len, ".txt") : 0;
}

static int lan_host_handler(web_request_t* req, web_response_t* out, void* usr_data)
{
	const char *res = req->resource, *p, *q;
	char key[32], file[32];

	(void) usr_data;

	if (strcmp(res, "/") == 0 || strcmp(res, "/db") == 0 || strcmp(res, "/db/") == 0)
		return index_page(out);

	// /db/DC/...
	if (strncmp(res, "/db/DC/", 7) != 0)
		return 0;

	p = res + 7;
	if (strcmp(p, "games.txt") == 0)
		return games_txt(out);

	// <TITLEID>/<file>
	if ((q = strchr(p, '/')) == NULL || (size_t)(q - p) >= sizeof(key) || strchr(q + 1, '/'))
		return 0;

	snprintf(key, sizeof(key), "%.*s", (int)(q - p), p);
	snprintf(file, sizeof(file), "%s", q + 1);

	if (strcmp(file, "saves.txt") == 0)
		return saves_txt(key, out);

	// the title's icon, from its first save that has one
	if (strcasecmp(file, "icon0.png") == 0)
	{
		for (int i = 0; i < host.count; i++)
		{
			size_t size;
			uint8_t* png;

			if (strcmp(host.saves[i].key, key) != 0)
				continue;

			if ((png = export_icon(&host.saves[i], &size)) != NULL)
				return text_reply(out, (char*) png, size, ".png");
		}

		return 0;
	}

	// <n>.zip
	{
		char* end;
		long n = strtol(file, &end, 10);
		size_t size;
		uint8_t* data;

		if (end == file || strcmp(end, ".zip") != 0 || n < 0 || n >= host.count ||
			strcmp(host.saves[n].key, key) != 0)
			return 0;

		LOG("[LAN host] sending DC save '%s'", host.saves[n].dir_name);
		if ((data = export_save(&host.saves[n], &size)) == NULL)
			return 0;

		return text_reply(out, (char*) data, size, ".zip");
	}
}

/* --- discovery ----------------------------------------------------------- */

static void* discovery_thread(void* arg)
{
	int fd = lan_disc_responder_open();

	(void) arg;
	if (fd < 0)
	{
		LOG("[LAN host] discovery: can't bind UDP port %d", lan_disc_port());
		return NULL;
	}

	LOG("[LAN host] discovery: answering on UDP port %d", lan_disc_port());
	while (host.disc_run)
		if (lan_disc_responder_poll(fd, host.disc_info, 250) > 0)
			LOG("[LAN host] discovery: answered a probe");

	lan_disc_responder_close(fd);
	return NULL;
}

// What discovery replies say about this host. name= goes last (it may have
// spaces), and only when there is one.
static void make_disc_info(const char* sys_name)
{
	size_t n = snprintf(host.disc_info, sizeof(host.disc_info), "plat=DC port=%d db=/db/ app=" APOLLO_VERSION " offers=%s",
		LAN_HOST_PORT, host.count ? "DC" : "-");

	if (sys_name && sys_name[0] && n < sizeof(host.disc_info))
		snprintf(host.disc_info + n, sizeof(host.disc_info) - n, " name=%s", sys_name);
}

/* --- host start / stop --------------------------------------------------- */

int lan_host_start(const char* sys_name)
{
	build_index();

	pthread_mutex_init(&host.lock, NULL);

	if (!web_server_start(LAN_HOST_PORT, lan_host_handler, NULL))
	{
		pthread_mutex_destroy(&host.lock);
		free_index();
		return 0;
	}

	make_disc_info(sys_name);
	apollo_discover_setup();
	host.disc_run = 1;
	if (pthread_create(&host.disc_tid, NULL, discovery_thread, NULL) != 0)
	{
		LOG("[LAN host] discovery thread not started: manual IP only");
		host.disc_run = 0;
	}

	return 1;
}

void lan_host_stop(void)
{
	if (host.disc_run)
	{
		host.disc_run = 0;
		pthread_join(host.disc_tid, NULL);
	}

	web_server_stop();
	pthread_mutex_destroy(&host.lock);
	free_index();
}

int lan_host_count(void)
{
	return host.count;
}

/* --- client -------------------------------------------------------------- */

int lan_find_hosts(const char* sys_name, lan_disc_host_t* hosts, int max_hosts)
{
	char ip[16] = "", mask[16] = "", info[LAN_DISC_INFO_LEN];
	size_t n;

	if (!network_up() || !network_get_ip(ip, sizeof(ip)))
		return -1;
	network_get_netmask(mask, sizeof(mask));

	n = snprintf(info, sizeof(info), "plat=DC app=" APOLLO_VERSION " wants=DC");
	if (sys_name && sys_name[0] && n < sizeof(info))
		snprintf(info + n, sizeof(info) - n, " name=%s", sys_name);

	LOG("[LAN client] searching from %s/%s", ip, mask);
	apollo_discover_setup();
	return lan_disc_search(info, ip, mask[0] ? mask : NULL, 3000, 1000, hosts, max_hosts);
}

int lan_host_url(const lan_disc_host_t* h, char* url, size_t len)
{
	char port[8] = "8080", db[64] = "/db/";

	lan_disc_get_field(h->info, "port", port, sizeof(port));
	lan_disc_get_field(h->info, "db", db, sizeof(db));

	return snprintf(url, len, "http://%s:%s%s%s", h->ip, port, (db[0] == '/') ? "" : "/", db) < (int) len;
}

int lan_local_ip(char* ip, size_t len)
{
	return network_get_ip(ip, len);
}

int lan_host_url_ip(const char* ip, char* url, size_t len)
{
	unsigned int a, b, c, d;
	char extra;

	// four numbers, nothing after them but spaces
	if (sscanf(ip, "%u.%u.%u.%u %c", &a, &b, &c, &d, &extra) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
		return 0;

	return snprintf(url, len, "http://%u.%u.%u.%u:%d/db/", a, b, c, d, LAN_HOST_PORT) < (int) len;
}
