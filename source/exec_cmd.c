#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <time.h>

#include "saves.h"
#include "menu.h"
#include "common.h"
#include "utils.h"
#include "dcvmu.h"
#include "dcsave.h"
#include "vmu_dev.h"
#include "vmu_card.h"
#include "vmzip.h"
#include "web.h"
#include "lan_host.h"

#include <ctype.h>
#include <stdarg.h>
#include <pthread.h>
#include <zlib.h>
#include <fat/fs_fat.h>

// svpng() writes the PNG to memory (SVPNG_SIZE bytes)
#define SVPNG_OUTPUT uint8_t** png
#define SVPNG_PUT(u) (*(*png)++ = (uint8_t)(u))
#include "svpng.h"

static char host_buf[256];

static void sync_storage(const char* path);

static int _set_dest_path(char* path, int dest, const char* folder)
{
	switch (dest)
	{
	case STORAGE_MASS:
		sprintf(path, "%s%s", USB_PATH, folder);
		break;

	case STORAGE_HOST:
		sprintf(path, "%s%s", HOST_PATH, folder);
		break;

	default:
		path[0] = 0;
		return 0;
	}

	return 1;
}

// create the export folder; an unmounted SD card gets its own message
static int check_export_dir(const char* path)
{
	if (mkdirs(path) == SUCCESS)
		return 1;

	if (strncmp(path, USB_PATH, strlen(USB_PATH)) == 0 && dir_exists(USB_PATH) != SUCCESS)
		show_message("%s\n\n%s", _("Error! No SD card found"), _("Use a FAT formatted card in an SD card adapter"));
	else
		show_message("%s\n%s", _("Error! Export folder is not available:"), path);

	return 0;
}

static void downloadSave(const save_entry_t* entry, const char* file, int dst)
{
	char path[256], zip[256];

	_set_dest_path(path, dst, (entry->flags & SAVE_FLAG_DC) ? DC_SAVES_PATH : PS1_SAVES_PATH_USB);

	if (!check_export_dir(path))
		return;

	// local Saves DB (disc, SD, PC): unzip straight from it
	if (entry->path[0] == '/')
	{
		snprintf(zip, sizeof(zip), "%s%s", entry->path, file);
		if (extract_zip(zip, path))
			show_message("%s\n%s", _("Save game successfully extracted to:"), path);
		else
			show_message("%s\n%s", _("Error extracting save game:"), zip);

		sync_storage(path);
		return;
	}

	if (!http_download(entry->path, file, APOLLO_LOCAL_CACHE "tmpsave.zip", 1))
	{
		show_message("%s\n%s%s", _("Error downloading save game from:"), entry->path, file);
		return;
	}

	if (extract_zip(APOLLO_LOCAL_CACHE "tmpsave.zip", path))
		show_message("%s\n%s", _("Save game successfully downloaded to:"), path);
	else
		show_message(_("Error extracting save game!"));

	unlink_secure(APOLLO_LOCAL_CACHE "tmpsave.zip");
}

static void extractArchive(const char* file_path)
{
	int ret = 0;
	char exp_path[256];

	strncpy(exp_path, file_path, sizeof(exp_path)-1);
	*strrchr(exp_path, '.') = 0;

	switch (strrchr(file_path, '.')[1])
	{
	case 'z':
	case 'Z':
		/* ZIP */
		strcat(exp_path, "/");
		ret = extract_zip(file_path, exp_path);
		break;

	case 'r':
	case 'R':
		/* RAR */
//		ret = extract_rar(file_path, exp_path);
		break;

	case '7':
		/* 7-Zip */
//		ret = extract_7zip(file_path, exp_path);
		break;

	default:
		break;
	}

	if (ret)
		show_message("%s\n%s", _("All files extracted to:"), exp_path);
	else
		show_message(_("Error: %s couldn't be extracted"), file_path);
}

// ---------------------------------------------------------------------------
// Web server
// ---------------------------------------------------------------------------
// vmu_card keeps one open VMU image: one request at a time reads saves
static pthread_mutex_t web_lock;

// A 32x32 R,G,B,A icon as a PNG file in memory; frees `icon`
static uint8_t* icon_to_png(uint8_t* icon, size_t* out_len)
{
	uint8_t *out, *p;

	*out_len = SVPNG_SIZE(32, 32);
	if ((p = out = malloc(*out_len)) != NULL)
		svpng(&p, 32, 32, icon, 1);

	free(icon);
	return out;
}

// The .VMS / .VMI base name of the save at `idx`: 8 characters from its file
// name, with a number when an earlier save in the list already took it
static void web_vmu_resource(list_t* list, int idx, char* out)
{
	char (*names)[VMI_RESOURCE_LEN + 1];
	list_node_t* node;
	save_entry_t* item;
	int j = 0;

	strcpy(out, "VMUSAVE");
	if ((names = calloc(idx + 1, sizeof(*names))) == NULL)
		return;

	for (node = list_head(list); j <= idx && (item = list_get(node)); node = list_next(node), j++)
	{
		char* res = names[j];
		int n;

		if (item->type != FILE_TYPE_VMS)
			continue;

		for (n = 0; item->dir_name[n] && n < VMI_RESOURCE_LEN; n++)
			res[n] = (isalnum((uint8_t)item->dir_name[n]) || item->dir_name[n] == '_' || item->dir_name[n] == '-') ? item->dir_name[n] : '_';
		res[n] = 0;

		for (int k = 1, dup = 1; dup && k < 100; k++)
		{
			dup = 0;
			for (int i = 0; i < j && !dup; i++)
				dup = (strcmp(names[i], res) == 0);

			if (dup)
				snprintf(res + (n > 6 ? 6 : n), 3, "%02d", k);
		}
	}

	if (names[idx][0])
		strcpy(out, names[idx]);

	free(names);
}

static int web_vmu_index(const web_vmu_t* web, web_response_t* res)
{
	char *buf = NULL, *esc, *name;
	char fname[32], resource[VMI_RESOURCE_LEN + 1];
	list_node_t* node;
	save_entry_t* item;
	size_t len = 0;
	int i = 0;

	esc = web_html_escape(web->bulk->title_id ? web->bulk->title_id : web->bulk->path);
	web_printf(&buf, &len, WEB_PAGE_HEAD "<h2>%s</h2>" WEB_UPLOAD_FORM
		"<table><thead><tr><th>Icon</th><th>Name</th><th>File</th><th>Download</th></tr></thead><tbody>",
		esc ? esc : "");
	free(esc);

	for (node = list_head(web->list); buf && (item = list_get(node)); node = list_next(node), i++)
	{
		if (item->type != FILE_TYPE_VMS)
			continue;

		vmu_safe_name(item->dir_name, fname, sizeof(fname));
		web_vmu_resource(web->list, i, resource);
		name = web_html_escape(item->name);
		esc = web_html_escape(item->dir_name);

		// icons load only when asked for: one request per save is a lot for the server
		web_printf(&buf, &len, "<tr><td><button type=\"button\" id=\"btn%d\" onclick=\"show(%d)\">Show Icon</button><img id=\"img%d\" alt=\"\"></td>"
			"<td>%s</td><td>%s</td>"
			"<td><a href=\"/dci/%d/%s.DCI\" download>.DCI</a><a href=\"/vms/%d/%s.VMS\" download>.VMS</a><a href=\"/vmi/%d/%s.VMI\" download>.VMI</a></td></tr>",
			i, i, i, name ? name : "", esc ? esc : "", i, fname, i, resource, i, resource);

		free(name);
		free(esc);
	}

	if (!buf || !web_printf(&buf, &len, "</tbody></table>" WEB_PAGE_TAIL))
	{
		free(buf);
		return 0;
	}

	snprintf(res->type, sizeof(res->type), ".html");
	res->data = buf;
	res->size = len;

	return 1;
}

static int has_ext(const char* name, const char* ext)
{
	size_t nl = strlen(name), el = strlen(ext);

	return (nl > el && strcasecmp(name + nl - el, ext) == 0);
}

// POST /upload: .DCI / .VMI + .VMS files, imported to the VMU once all are in
static int web_vmu_upload(web_vmu_t* web, web_request_t* req, web_response_t* res)
{
	char saved[WEB_UPLOAD_FILES][64], path[256], fname[64], val[8];
	char *buf = NULL, *esc;
	size_t len = 0;
	web_part_t part;
	int ret = 0, count = 0, overwrite = 0;

	esc = web_html_escape(web->bulk->title_id ? web->bulk->title_id : web->bulk->path);
	web_printf(&buf, &len, WEB_PAGE_HEAD "<h2>Upload to %s</h2><ul>", esc ? esc : "");
	free(esc);

	if (req->content_length > WEB_UPLOAD_MAX)
	{
		web_printf(&buf, &len, "<li>Error: the upload is larger than %d KB</li>", WEB_UPLOAD_MAX / 1024);
		goto done;
	}

	// the files go to the RAM disk first: a .VMI needs its .VMS, which may come after it
	while ((ret = web_multipart_next(req, &part)) == 1)
	{
		if (strcmp(part.name, "overwrite") == 0)
		{
			int n = web_multipart_read(req, val, sizeof(val) - 1);

			val[n > 0 ? n : 0] = 0;
			overwrite = (strcmp(val, "1") == 0);
			continue;
		}

		if (!part.filename[0])
			continue;

		vmu_safe_name(part.filename, fname, sizeof(fname));
		esc = web_html_escape(fname);

		if (!has_ext(fname, ".DCI") && !has_ext(fname, ".VMI") && !has_ext(fname, ".VMS"))
			web_printf(&buf, &len, "<li>%s: not a .DCI, .VMI or .VMS file</li>", esc);
		else if (count == WEB_UPLOAD_FILES)
			web_printf(&buf, &len, "<li>%s: skipped, more than %d files</li>", esc, WEB_UPLOAD_FILES);
		else
		{
			snprintf(path, sizeof(path), WEB_UPLOAD_PATH "%s", fname);
			if (web_multipart_save(req, path))
				snprintf(saved[count++], sizeof(saved[0]), "%s", fname);
			else
				web_printf(&buf, &len, "<li>%s: upload failed</li>", esc);
		}
		free(esc);
	}

	if (ret < 0)
		web_printf(&buf, &len, "<li>Error: the upload was cut short, or isn't a file upload form</li>");

	pthread_mutex_lock(&web_lock);
	for (int i = 0; i < count; i++)
	{
		if (has_ext(saved[i], ".VMS"))
			continue;

		snprintf(path, sizeof(path), WEB_UPLOAD_PATH "%s", saved[i]);
		esc = web_html_escape(saved[i]);

		switch (_import_dc_save(path, web->bulk->path, overwrite))
		{
		case 1:
			web_printf(&buf, &len, "<li>%s: imported</li>", esc);
			web->imported++;
			break;

		case -1:
			web_printf(&buf, &len, "<li>%s: skipped, the save is already on the VMU</li>", esc);
			break;

		default:
			web_printf(&buf, &len, "<li>%s: import failed (not a valid save, its .VMS is missing, or not enough free blocks)</li>", esc);
			break;
		}
		free(esc);
	}
	pthread_mutex_unlock(&web_lock);

	for (int i = 0; i < count; i++)
	{
		snprintf(path, sizeof(path), WEB_UPLOAD_PATH "%s", saved[i]);
		remove(path);
	}

done:
	if (!buf || !web_printf(&buf, &len, "</ul><p>The Dreamcast shows new saves after the web server is stopped.</p>"
		"<p><a href=\"/\">Back to the save list</a></p></body></html>"))
	{
		free(buf);
		return 0;
	}

	snprintf(res->type, sizeof(res->type), ".html");
	res->data = buf;
	res->size = len;
	return 1;
}

// http://dc-ip:8080/                     save list
// http://dc-ip:8080/dci/<n>/<name>.DCI   save <n> as .DCI
// http://dc-ip:8080/vms/<n>/<name>.VMS   save <n> as .VMS (with the .VMI below)
// http://dc-ip:8080/vmi/<n>/<name>.VMI
// http://dc-ip:8080/icon/<n>/icon0.png   save <n>'s icon
// POST http://dc-ip:8080/upload          .DCI / .VMI + .VMS files to import
static int webVmuHandler(web_request_t* req, web_response_t* res, void* usr_data)
{
	web_vmu_t* web = usr_data;
	save_entry_t* item;
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	uint8_t *data, *out = NULL;
	vmu_dirent_t ent;
	vms_header_t vms;
	char kind[5];
	size_t len, olen = 0;
	int id, ok;

	if (req->method == WEB_METHOD_POST)
		return (strcmp(req->resource, "/upload") == 0) ? web_vmu_upload(web, req, res) : 0;

	if (strcmp(req->resource, "/") == 0 || strcmp(req->resource, "/index.html") == 0)
		return web_vmu_index(web, res);

	if (sscanf(req->resource, "/%4[a-z]/%d/", kind, &id) != 2 || id < 0 ||
		(item = list_get_item(web->list, id)) == NULL || item->type != FILE_TYPE_VMS ||
		(strcmp(kind, "dci") && strcmp(kind, "vms") && strcmp(kind, "vmi") && strcmp(kind, "icon")))
		return 0;

	if (strcmp(kind, "icon") == 0)
	{
		uint8_t* icon;

		pthread_mutex_lock(&web_lock);
		icon = get_vmu_save_icon(item);
		pthread_mutex_unlock(&web_lock);

		if (!icon || (out = icon_to_png(icon, &olen)) == NULL)
			return 0;

		snprintf(res->type, sizeof(res->type), ".png");
		res->data = (char*) out;
		res->size = olen;
		return 1;
	}

	pthread_mutex_lock(&web_lock);
	ok = vmucard_read(item->path, item->dir_name, raw, &data, &len);
	pthread_mutex_unlock(&web_lock);

	if (!ok)
		return 0;

	vmu_dirent_decode(raw, &ent);

	if (strcmp(kind, "dci") == 0)
	{
		if (dci_encode(&ent, data, len, &out, &olen) != 0)
			out = NULL;
	}
	else if (strcmp(kind, "vms") == 0)
	{
		// the response takes the file's data
		out = data;
		olen = len;
		data = NULL;
	}
	else if (strcmp(kind, "vmi") == 0)
	{
		char resource[VMI_RESOURCE_LEN + 1];

		web_vmu_resource(web->list, id, resource);
		if ((out = malloc(VMI_SIZE)) != NULL)
		{
			vmi_encode(&ent, resource, (vms_parse(data, len, vms_header_offset(&ent), &vms) == 0) ? vms.desc_dc : "",
				"Apollo Save Tool (DC)", (uint32_t) len, out);
			olen = VMI_SIZE;
		}
	}

	free(data);
	if (!out)
		return 0;

	snprintf(res->type, sizeof(res->type), ".%s", kind);
	res->data = (char*) out;
	res->size = olen;
	return 1;
}

static void enableWebServer(web_handler_t handler, void* data, int port)
{
	char ip[16] = "";

	if (!network_up())
	{
		show_message("%s\n\n%s", _("Error! No network connection"), _("A Broadband Adapter or LAN Adapter is needed"));
		return;
	}

	network_get_ip(ip, sizeof(ip));
	LOG("Starting local web server %s:%d ...", ip, port);

	if (web_server_start(port, handler, data))
	{
		show_message("%s\nhttp://%s:%d/\n\n%s", _("Web Server on:"), ip, port, _("Press OK to stop the Server."));
		web_server_stop();
	}
	else show_message(_("Error starting Web Server!"));
}

static void* dc_host_callback(int id, uint32_t* size)
{
	memset(host_buf, 0, sizeof(host_buf));

	switch (id)
	{
	case APOLLO_HOST_TEMP_PATH:
		return APOLLO_LOCAL_CACHE;

	case APOLLO_HOST_DATA_PATH:
		// Python codes import their modules from <data path>python/
		return APOLLO_DATA_PATH;

	case APOLLO_HOST_LAN_ADDR:
		if (1)//(sceWlanGetEtherAddr(host_buf) < 0)
			LOG("Error getting LAN Ethernet Address");

		if (size) *size = 6;
		return host_buf;
	}

	if (size) *size = 1;
	return host_buf;
}

static void hostSavesLAN(void)
{
	char ip[16] = "", sys_name[64];
	int ok;

	if (!network_up())
	{
		show_message("%s\n\n%s", _("Error! No network connection"), _("A Broadband Adapter or LAN Adapter is needed"));
		return;
	}
	network_get_ip(ip, sizeof(ip));

	// the Dreamcast has no system name: empty, unless the host callback gets one
	snprintf(sys_name, sizeof(sys_name), "%s", (char*) dc_host_callback(APOLLO_HOST_SYS_NAME, NULL));

	init_loading_screen("Reading saves...");
	ok = lan_host_start(sys_name);
	stop_loading_screen();

	if (!ok)
	{
		show_message(_("Error starting Web Server!"));
		return;
	}

	LOG("LAN host on http://%s:8080/db/", ip);
	show_message("%s\n%s %s\n\nDC: %d\n\n%s\n%s",
		_("Sharing saves on the LAN."), _("Host IP:"), ip, lan_host_count(),
		_("Other Apollo apps can find this system with \"Find saves on LAN\"."), _("Press OK to stop the Server."));

	init_loading_screen("Stopping server...");
	lan_host_stop();
	stop_loading_screen();
}

// Asks for the IP of a host that discovery didn't find, prefilled with this
// system's subnet ("192.168.1."). The port and path are always the standard
// ones (see lan_host_url_ip). Returns 1 with the IP, as a.b.c.d, in `ip`.
static int ask_host_ip(char* ip, size_t len)
{
	char text[32] = "", url[64];
	unsigned int a, b, c, d;
	char* dot;

	if (lan_local_ip(text, sizeof(text)) && (dot = strrchr(text, '.')) != NULL)
		dot[1] = 0;
	else
		text[0] = 0;

	if (!osk_dialog_get_text(_("Enter the host's IP address"), text, sizeof(text)))
		return 0;

	if (!lan_host_url_ip(text, url, sizeof(url)) || sscanf(text, "%u.%u.%u.%u", &a, &b, &c, &d) != 4)
	{
		show_message("%s\n%s", _("Error! Invalid IP address:"), text);
		return 0;
	}

	snprintf(ip, len, "%u.%u.%u.%u", a, b, c, d);
	return 1;
}

#define LAN_MAX_HOSTS   8

// A host that says what it offers, and DC isn't in it, has nothing for this app
static int host_offers_dc(const lan_disc_host_t* h)
{
	char offers[64];

	if (!lan_disc_get_field(h->info, "offers", offers, sizeof(offers)))
		return 1;

	for (char* p = strtok(offers, ","); p; p = strtok(NULL, ","))
		if (strcmp(p, "DC") == 0)
			return 1;

	return 0;
}

// Finds the Apollo hosts on the LAN that have Dreamcast saves, and lets the
// user pick one. The menu then opens the save database on that host (see
// lan_connect_request).
static void connectLAN(void)
{
	lan_disc_host_t hosts[LAN_MAX_HOSTS];
	char labels[LAN_MAX_HOSTS][96];
	const char* opts[LAN_MAX_HOSTS + 2];
	char sys_name[64], url[256], ip[16];
	int n, count = 0, sel, ok;

	if (!network_up())
	{
		show_message("%s\n\n%s", _("Error! No network connection"), _("A Broadband Adapter or LAN Adapter is needed"));
		return;
	}

	snprintf(sys_name, sizeof(sys_name), "%s", (char*) dc_host_callback(APOLLO_HOST_SYS_NAME, NULL));

	init_loading_screen("Searching for hosts...");
	n = lan_find_hosts(sys_name, hosts, LAN_MAX_HOSTS);
	stop_loading_screen();

	if (n < 0)
	{
		show_message("%s\n\n%s", _("Error! No network connection"), _("A Broadband Adapter or LAN Adapter is needed"));
		return;
	}

	for (int i = 0; i < n; i++)
	{
		char name[48] = "", plat[8] = "?";

		LOG("[LAN client] %s: %s", hosts[i].ip, hosts[i].info);
		if (!host_offers_dc(&hosts[i]))
			continue;

		// keep the hosts listed in the same order as their labels
		hosts[count] = hosts[i];
		lan_disc_get_field(hosts[count].info, "name", name, sizeof(name));
		lan_disc_get_field(hosts[count].info, "plat", plat, sizeof(plat));

		if (name[0])
			snprintf(labels[count], sizeof(labels[count]), "%s - %.28s (%s)", hosts[count].ip, name, plat);
		else
			snprintf(labels[count], sizeof(labels[count]), "%s (%s)", hosts[count].ip, plat);
		opts[count] = labels[count];
		count++;
	}
	opts[count] = _("Enter host IP manually");
	opts[count + 1] = NULL;

	// none found: discovery may be blocked on this network (AP or client
	// isolation), while the host can still be reached at its IP
	if (count == 0)
		sel = show_dialog(DIALOG_TYPE_YESNO, "%s\n%s\n\n%s", _("No Apollo hosts with Dreamcast saves found on the LAN."),
			_("Start \"Share saves on LAN\" on the other system, and try again."), _("Enter the host's IP address?")) ? 0 : -1;
	else
		sel = show_multi_dialog(opts, _("Select a host"));

	if (sel < 0)
		return;

	// the last option: a host's IP, typed in
	if (sel == count)
	{
		if (!ask_host_ip(ip, sizeof(ip)) || !lan_host_url_ip(ip, url, sizeof(url)))
			return;
	}
	else
	{
		snprintf(ip, sizeof(ip), "%s", hosts[sel].ip);
		if (!lan_host_url(&hosts[sel], url, sizeof(url)))
			return;
	}

	if (strlen(url) >= sizeof(lan_db_url))
		return;

	// a system that answers discovery may still not serve saves (another
	// program on the port, a firewall): check before leaving this menu
	// No separate TCP check here (the PS3 needs one): KOS sockets honour curl's
	// connect timeout, and Flycast aborts when a connection is closed before
	// its own connection to the host is done
	init_loading_screen("Connecting...");
	ok = http_download(url, "", APOLLO_LOCAL_CACHE "lanhost.html", 0);
	stop_loading_screen();
	unlink(APOLLO_LOCAL_CACHE "lanhost.html");

	if (!ok)
	{
		show_message("%s\n%s", _("Error! The host isn't answering:"), url);
		return;
	}

	LOG("[LAN client] connecting to %s", url);
	strcpy(lan_db_url, url);
	lan_connect_request = 1;
}

static int list_has_name(list_t* list, const char* fname)
{
	list_node_t *node;

	for (node = list_head(list); node; node = list_next(node))
		if (strcmp(list_get(node), fname) == 0)
			return 1;

	return 0;
}

// VMU saves can't be patched in place: copy the file to RAM (once), patch that copy
static int vmu_patch_copy(const save_entry_t* entry, const char* filename, list_t* copied, char* tmpfile, size_t size)
{
	uint8_t* data;
	size_t len;
	int ok;

	snprintf(tmpfile, size, SAVEDB_TMP_PATH "%s", filename);
	if (list_has_name(copied, filename))
		return 1;

	if (!vmu_file_read(entry->path, filename, &data, &len))
		return 0;

	ok = (write_buffer(tmpfile, data, len) == SUCCESS);
	free(data);

	if (ok)
		list_append(copied, strdup(filename));

	return ok;
}

static int apply_cheat_patches(const save_entry_t* entry)
{
	int ret = 1;
	char tmpfile[256];
	char* filename;
	code_entry_t* code;
	list_node_t* node;
	list_t* vmu_files = list_alloc();

	init_loading_screen("Applying changes...");

	for (node = list_head(entry->codes); (code = list_get(node)); node = list_next(node))
	{
		if (!code->activated || (code->flags & APOLLO_CODE_FLAG_DISABLED) ||
			(code->type != PATCH_GAMEGENIE && code->type != PATCH_BSD && code->type != PATCH_PYTHON))
			continue;

		LOG("Active code: [%s]", code->name);

		if (strrchr(code->file, '\\'))
			filename = strrchr(code->file, '\\')+1;
		else
			filename = code->file;

		// a wildcard target ("MVLVS??2_SYS"): the VMU save that was opened, when it matches;
		// otherwise the file picked in the code's options
		if (strpbrk(filename, "*?"))
		{
			if (entry->type == FILE_TYPE_VMS && wildcard_match_icase(entry->dir_name, filename))
				filename = entry->dir_name;
			else if (code->options)
			{
				option_value_t* optval = list_get_item(code->options[0].opts, code->options[0].sel);
				filename = optval->name;
			}
		}

		if (strstr(code->file, "~extracted\\"))
			snprintf(tmpfile, sizeof(tmpfile), "%s[%s]%s", APOLLO_LOCAL_CACHE, entry->title_id, filename);

		else if (entry->type == FILE_TYPE_VMS)
		{
			if (!vmu_patch_copy(entry, filename, vmu_files, tmpfile, sizeof(tmpfile)))
			{
				LOG("Error: can't read '%s' from %s", filename, entry->path);
				ret = 0;
				continue;
			}
		}
		else
			snprintf(tmpfile, sizeof(tmpfile), "%s%s", entry->path, filename);

		if (!apollo_apply_code(tmpfile, code, &dc_host_callback))
		{
			LOG("Error: failed to apply (%s)", code->name);
			ret = 0;
		}

		code->activated = 0;
	}

	// write the patched copies back to the VMU (vmu_file_write keeps a valid VMS CRC valid)
	for (node = list_head(vmu_files); (filename = list_get(node)); node = list_next(node))
	{
		uint8_t* data = NULL;
		size_t len;

		snprintf(tmpfile, sizeof(tmpfile), SAVEDB_TMP_PATH "%s", filename);
		LOG("Writing '%s' back to %s...", filename, entry->path);

		if (read_buffer(tmpfile, &data, &len) != 0 || !vmu_file_write(entry->path, filename, data, len))
		{
			LOG("Error: failed to write back (%s)", filename);
			ret = 0;
		}

		if (data)
			free(data);
		unlink(tmpfile);
		free(filename);
	}

	list_free(vmu_files);
	apollo_free_var_list();
	stop_loading_screen();

	return ret;
}

// Copy protection on/off (PATCH_SFO codes). The code then offers the opposite.
static int apply_save_patches(save_entry_t* entry)
{
	code_entry_t* code;
	list_node_t* node;
	int ret = 1, protect;

	for (node = list_head(entry->codes); (code = list_get(node)); node = list_next(node))
	{
		if (!code->activated || code->type != PATCH_SFO)
			continue;

		code->activated = 0;
		if (code->codes[0] != SFO_UNLOCK_COPY)
			continue;

		protect = !(entry->flags & SAVE_FLAG_LOCKED);
		if (!vmucard_set_copyprotect(entry->path, entry->dir_name, protect))
		{
			ret = 0;
			continue;
		}

		if (protect)
			entry->flags |= SAVE_FLAG_LOCKED;
		else
			entry->flags &= ~SAVE_FLAG_LOCKED;

		free(code->name);
		asprintf(&code->name, "%c %s", CHAR_TAG_LOCKED, protect ? _("Remove copy protection (unlock save)") : _("Add copy protection (lock save)"));
	}

	return ret;
}

static void resignSave(save_entry_t* entry)
{
    LOG("Resigning save '%s'...", entry->name);

    if (!apply_save_patches(entry))
    {
        show_message(_("Error! Couldn't change the save's copy protection"));
        return;
    }

    LOG("Applying cheats to '%s'...", entry->name);
    if (!apply_cheat_patches(entry))
        show_message(_("Error! Cheat codes couldn't be applied"));
    else
        show_message(_("Save %s successfully modified!"), entry->title_id);
}

/*
 * Dreamcast VMU saves
 */

// FAT writes are cached by KOS: flush them so the card is safe to pull out
static void sync_storage(const char* path)
{
	if (strncmp(path, "/sd/", 4) == 0)
		fs_fat_sync("/sd");
}

static int vmu_target_has(const char* vmu_path, const char* name)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE];

	return vmucard_find(vmu_path, name, raw);
}

// 1 copied, 0 failed, -1 skipped (already on the target and not overwriting)
static int _copy_vmu_save(const char* src, const char* name, const char* dst, int overwrite)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	uint8_t* data;
	size_t len;
	int ret;

	if (!overwrite && vmu_target_has(dst, name))
		return -1;

	if (!vmucard_read(src, name, raw, &data, &len))
		return 0;

	ret = vmucard_write(dst, raw, data, len);
	free(data);

	return ret;
}

static void copyVmuSave(const save_entry_t* save, const char* dst)
{
	if (vmu_target_has(dst, save->dir_name) &&
		!show_dialog(DIALOG_TYPE_YESNO, "%s\n%s%s\n\n%s", _("The save already exists:"), dst, save->dir_name, _("Overwrite it?")))
		return;

	init_loading_screen("Copying save game...");
	int ret = _copy_vmu_save(save->path, save->dir_name, dst, 1);
	stop_loading_screen();

	if (ret > 0)
		show_message("%s\n%s%s", _("Save successfully copied to:"), dst, save->dir_name);
	else
		show_message("%s\n%s\n%s", _("Error! Couldn't copy save to:"), dst, _("(not enough free blocks?)"));
}

// VMU names can hold characters a FAT file name can't
static void vmu_safe_name(const char* name, char* out, size_t size)
{
	size_t i;

	for (i = 0; name[i] && i < size - 1; i++)
		out[i] = (isalnum((uint8_t)name[i]) || strchr("_-.", name[i])) ? name[i] : '_';
	out[i] = 0;
}

// An 8-character resource name, from the VMU file name, that no .VMS in `out_dir` uses yet
static void get_resource_name(const char* out_dir, const char* filename, char* resource)
{
	char path[256];
	int n;

	for (n = 0; filename[n] && n < VMI_RESOURCE_LEN; n++)
		resource[n] = (isalnum((uint8_t)filename[n]) || filename[n] == '_' || filename[n] == '-') ? filename[n] : '_';
	resource[n] = 0;

	if (!n)
		strcpy(resource, "VMUSAVE");

	for (int i = 1; i < 100; i++)
	{
		snprintf(path, sizeof(path), "%s%s.VMS", out_dir, resource);
		if (file_exists(path) != SUCCESS)
			return;

		snprintf(resource + (n > 6 ? 6 : n), 3, "%02d", i);
	}
}

// base (if set, 32 bytes) gets the exported file name without its extension
static int _export_vmu_save(const char* vmu_path, const char* name, int type, const char* out_dir, char* base)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	uint8_t *data, *out;
	char path[256], fname[32];
	vmu_dirent_t ent;
	size_t len, olen;
	int ret = 0;

	if (!vmucard_read(vmu_path, name, raw, &data, &len))
		return 0;

	vmu_dirent_decode(raw, &ent);

	if (type == FILE_TYPE_VMI)
	{
		vms_header_t vms;
		uint8_t vmi[VMI_SIZE];
		char resource[VMI_RESOURCE_LEN + 1];

		get_resource_name(out_dir, ent.filename, resource);
		vmi_encode(&ent, resource, (vms_parse(data, len, vms_header_offset(&ent), &vms) == 0) ? vms.desc_dc : "",
			"Apollo Save Tool (DC)", (uint32_t) len, vmi);

		snprintf(path, sizeof(path), "%s%s.VMS", out_dir, resource);
		if (write_buffer(path, data, len) == SUCCESS)
		{
			snprintf(path, sizeof(path), "%s%s.VMI", out_dir, resource);
			ret = (write_buffer(path, vmi, VMI_SIZE) == SUCCESS);
		}

		if (base)
			snprintf(base, 32, "%s", resource);
	}
	else if (dci_encode(&ent, data, len, &out, &olen) == 0)
	{
		vmu_safe_name(ent.filename, fname, sizeof(fname));
		snprintf(path, sizeof(path), "%s%s.DCI", out_dir, fname);
		ret = (write_buffer(path, out, olen) == SUCCESS);
		free(out);

		if (base)
			snprintf(base, 32, "%s", fname);
	}

	LOG("Export '%s' -> %s: %s", name, out_dir, ret ? "OK" : "failed");
	free(data);
	return ret;
}

static void exportVmuSave(const save_entry_t* save, int type, int dev)
{
	char out_dir[256];

	_set_dest_path(out_dir, dev, DC_SAVES_PATH);
	if (!check_export_dir(out_dir))
		return;

	init_loading_screen("Exporting save game...");
	int ret = _export_vmu_save(save->path, save->dir_name, type, out_dir, NULL);
	sync_storage(out_dir);
	stop_loading_screen();

	if (ret)
		show_message("%s\n%s", _("Save successfully exported to:"), out_dir);
	else
		show_message("%s\n%s", _("Error! Couldn't export save:"), save->dir_name);
}

static void exportAllVmuSaves(const save_entry_t* save, int dev, int all)
{
	char out_dir[256];
	int done = 0, err_count = 0;
	list_node_t *node;
	save_entry_t *item;
	uint64_t progress = 0;
	list_t *list = ((void**)save->dir_name)[0];

	_set_dest_path(out_dir, dev, DC_SAVES_PATH);
	if (!check_export_dir(out_dir))
		return;

	init_progress_bar("Exporting saves...");

	for (node = list_head(list); (item = list_get(node)); node = list_next(node))
	{
		update_progress_bar(progress++, list_count(list), item->name);
		if (item->type != FILE_TYPE_VMS || (!all && !(item->flags & SAVE_FLAG_SELECTED)))
			continue;

		(_export_vmu_save(item->path, item->dir_name, FILE_TYPE_DCI, out_dir, NULL) ? done++ : err_count++);
	}

	sync_storage(out_dir);
	end_progress_bar();

	show_message("%d/%d %s\n%s", done, done + err_count, _("Saves exported to:"), out_dir);
}

// .DCI / .VMI file -> VMU or VMU image. 1 imported, 0 failed, -1 skipped (already there, not overwriting)
static int _import_dc_save(const char* file, const char* vmu_path, int overwrite)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	uint8_t* data;
	size_t len;
	vmu_dirent_t ent;
	int ret;

	if (!dc_save_file_read(file, raw, &data, &len))
		return 0;

	vmu_dirent_decode(raw, &ent);
	if (!overwrite && vmu_target_has(vmu_path, ent.filename))
	{
		free(data);
		return -1;
	}

	ret = vmucard_write(vmu_path, raw, data, len);
	free(data);

	return ret;
}

static int importVmuSave(const char* file, const char* vmu_path)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	uint8_t* data;
	size_t len;
	vmu_dirent_t ent;
	int ret;

	if (!dc_save_file_read(file, raw, &data, &len))
	{
		show_message("%s\n%s", _("Error! Not a valid Dreamcast save:"), file);
		return 0;
	}

	vmu_dirent_decode(raw, &ent);
	free(data);

	if (vmu_target_has(vmu_path, ent.filename) &&
		!show_dialog(DIALOG_TYPE_YESNO, "%s\n%s%s\n\n%s", _("The save already exists:"), vmu_path, ent.filename, _("Overwrite it?")))
		return 0;

	init_loading_screen("Importing save game...");
	ret = _import_dc_save(file, vmu_path, 1);
	stop_loading_screen();

	if (ret > 0)
		show_message("%s\n%s%s", _("Save successfully imported to:"), vmu_path, ent.filename);
	else
		show_message("%s\n%s\n%s", _("Error! Couldn't import save to:"), vmu_path, _("(not enough free blocks?)"));

	return (ret > 0);
}

// Bulk copy to a VMU: saves on a VMU / VMU image are copied, .DCI / .VMI files
// (External Saves) imported. Saves already on the target are skipped, not overwritten.
static void copyAllSaves(const save_entry_t* save, const char* dst, int all)
{
	int done = 0, err_count = 0, skipped = 0, r;
	list_node_t *node;
	save_entry_t *item;
	uint64_t progress = 0;
	list_t *list = ((void**)save->dir_name)[0];

	init_progress_bar("Copying saves...");

	for (node = list_head(list); (item = list_get(node)); node = list_next(node))
	{
		update_progress_bar(progress++, list_count(list), item->name);
		if (!all && !(item->flags & SAVE_FLAG_SELECTED))
			continue;

		if (item->type == FILE_TYPE_VMS)
			r = _copy_vmu_save(item->path, item->dir_name, dst, 0);
		else if (item->type == FILE_TYPE_DCI || item->type == FILE_TYPE_VMI)
			r = _import_dc_save(item->path, dst, 0);
		else
			continue;

		switch (r)
		{
		case 1:  done++; break;
		case 0:  err_count++; break;
		default: skipped++; break;
		}
	}

	end_progress_bar();

	if (skipped)
		show_message("%d/%d %s\n%s\n%d %s", done, done + err_count + skipped, _("Saves copied to:"), dst, skipped, _("skipped: already on the target VMU"));
	else
		show_message("%d/%d %s\n%s", done, done + err_count, _("Saves copied to:"), dst);
}

static void dump_progress(int done, int total)
{
	update_progress_bar(done, total, "Reading VMU blocks...");
}

// Raw 128 KB image of the whole VMU, every block below the filesystem: a full backup
static void dumpVmuImage(const save_entry_t* save, int dev)
{
	char out_dir[256], path[256];
	const char* id = save->path + strlen(VMU_PATH);     // "a1/"
	vmu_card_t* card;
	uint8_t* image;
	struct tm t;
	time_t now = time(NULL);
	int ok, fmt;

	_set_dest_path(out_dir, dev, DC_VMU_PATH);
	if (!check_export_dir(out_dir))
		return;

	if ((image = malloc(VMUDEV_IMAGE_SIZE)) == NULL || (card = malloc(sizeof(vmu_card_t))) == NULL)
	{
		free(image);
		show_message(_("Error! Not enough memory to dump the VMU"));
		return;
	}

	init_progress_bar("Dumping VMU image...");
	ok = vmudev_dump(save->path, image, &dump_progress);
	end_progress_bar();

	if (!ok)
	{
		show_message("%s %c%c\n%s", _("Error! Couldn't read VMU"), toupper(id[0]), id[1], _("(was it removed?)"));
		goto end;
	}

	// sanity check: the root block should describe a formatted card
	fmt = vmu_load(card, image, VMUDEV_IMAGE_SIZE);
	if (fmt != VMU_OK)
		LOG("Warning: VMU image root block check failed (%s)", vmu_strerror(fmt));

	localtime_r(&now, &t);
	snprintf(path, sizeof(path), "%sVMU_%c%c_%04d%02d%02d_%02d%02d%02d.BIN", out_dir, toupper(id[0]), id[1],
		t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);

	init_loading_screen("Saving VMU image...");
	ok = (write_buffer(path, image, VMUDEV_IMAGE_SIZE) == SUCCESS);
	sync_storage(path);
	stop_loading_screen();

	if (!ok)
		show_message("%s\n%s", _("Error! Couldn't write the VMU image:"), path);
	else if (fmt != VMU_OK)
		show_message("%s\n%s", _("VMU image saved, but the card doesn't look formatted:"), path);
	else
		show_message("%s\n%s", _("VMU image successfully saved to:"), path);

end:
	free(card);
	free(image);
}

// ---------------------------------------------------------------------------
// FTP server backups
// ---------------------------------------------------------------------------
// Laid out like the online Saves DB, so the FTP menu reads it the same way:
//   <ftp_url>FTP_USER_FOLDER DC/games.txt               TITLEID=Game name
//   <ftp_url>FTP_USER_FOLDER DC/<TITLEID>/saves.txt     file.zip=(FILENAME) date save name
//   <ftp_url>FTP_USER_FOLDER DC/<TITLEID>/checksum.sfv  file.zip CRC32
//   <ftp_url>FTP_USER_FOLDER DC/<TITLEID>/icon0.png
//   <ftp_url>FTP_USER_FOLDER DC/<TITLEID>/<FILENAME>_<date>.zip   the save as .VMI + .VMS
// A backup is restored like a Saves DB save (importDbSave).
#define FTP_TMP_GAMES	APOLLO_LOCAL_CACHE "games.ftp"
#define FTP_TMP_SAVES	APOLLO_LOCAL_CACHE "saves.ftp"
#define FTP_TMP_SFV		APOLLO_LOCAL_CACHE "sfv.ftp"
#define FTP_TMP_ICON	APOLLO_LOCAL_CACHE "icon.ftp"

// The saves that can be uploaded: the ones on a VMU or in a VMU image
int ftp_can_upload(const save_entry_t* save)
{
	return (save->type == FILE_TYPE_VMS);
}

static uint32_t _file_crc32(const char* path)
{
	uint8_t* data;
	size_t size;
	uint32_t crc;

	if (read_buffer(path, &data, &size) != SUCCESS)
		return 0;

	crc = crc32(0L, data, size);
	free(data);
	return crc;
}

static int _write_text(const char* path, const char* text)
{
	FILE* fp = fopen(path, "w");

	if (!fp)
		return 0;

	fputs(text, fp);
	return (fclose(fp) == 0);
}

// Only file-name friendly characters (the title ID is a folder on the server)
static void _ftp_safe_name(char* str)
{
	for (; *str; str++)
		if (!isalnum((uint8_t) *str) && *str != '-' && *str != '_' && *str != '.')
			*str = '_';
}

static int _upload_save_ftp(const save_entry_t* save)
{
	char base[320], remote[400], title_id[64], game[128], name[32], res[32], vmi[256], vms[256], zip[256], line[640];
	const char* zip_name;
	char* games;
	struct tm t;
	int ret;

	init_loading_screen("Preparing upload...");

	// the game's folder: its Saves DB game (so one game's saves stay together, as
	// in the Saves DB), or else its title ID or its file name
	if (!dc_savedb_game(save->dir_name, save->flags & SAVE_FLAG_VMU_GAME, title_id, sizeof(title_id), game, sizeof(game)))
	{
		snprintf(title_id, sizeof(title_id), "%s", (save->title_id && save->title_id[0]) ? save->title_id : save->dir_name);
		snprintf(game, sizeof(game), "%s", save->name);
	}
	_ftp_safe_name(title_id);

	snprintf(base, sizeof(base), "%s" FTP_USER_FOLDER "DC/", apollo_config.ftp_url);
	snprintf(remote, sizeof(remote), "%s%s/", base, title_id);
	// the games index: a new game also needs its icon and its line
	if (!ftp_download(base, "games.txt", FTP_TMP_GAMES, 0))
		_write_text(FTP_TMP_GAMES, "");

	// the .VMI + .VMS pair _export_vmu_save() writes (as in the Saves DB), zipped
	// as <FILENAME>_<date>.zip
	vmu_safe_name(save->dir_name, name, sizeof(name));

	gmtime_r(&(time_t){time(NULL)}, &t);
	snprintf(zip, sizeof(zip), APOLLO_LOCAL_CACHE "%s_%d-%02d-%02d-%02d%02d%02d.zip",
		name, t.tm_year+1900, t.tm_mon+1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
	zip_name = strrchr(zip, '/') + 1;

	ret = _export_vmu_save(save->path, save->dir_name, FILE_TYPE_VMI, APOLLO_LOCAL_CACHE, res);
	snprintf(vmi, sizeof(vmi), APOLLO_LOCAL_CACHE "%s.VMI", ret ? res : "");
	snprintf(vms, sizeof(vms), APOLLO_LOCAL_CACHE "%s.VMS", ret ? res : "");

	if (ret)
		ret = zip_files((const char*[]) { vmi, vms, NULL }, zip);

	unlink(vmi);
	unlink(vms);
	stop_loading_screen();

	if (!ret)
	{
		LOG("Error! Couldn't export save: %s", save->dir_name);
		unlink(zip);
		return 0;
	}

	snprintf(line, sizeof(line), "%s=(%s) %d-%02d-%02d %02d:%02d:%02d %s\r\n", zip_name, save->dir_name,
		t.tm_year+1900, t.tm_mon+1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, save->name);
	ret = _write_text(FTP_TMP_SAVES, line);

	snprintf(line, sizeof(line), "%s %08X\n", zip_name, (unsigned int) _file_crc32(zip));
	ret &= _write_text(FTP_TMP_SFV, line);

	ret &= ftp_upload(zip, remote, zip_name, 1);
	unlink(zip);
	if (!ret)
		return 0;

	init_loading_screen("Sync with FTP Server...");
	games = readTextFile(FTP_TMP_GAMES, NULL);
	snprintf(line, sizeof(line), "%s=", title_id);
	if (!games || strstr(games, line) == NULL)
	{
		uint8_t *icon, *png;
		size_t len;

		LOG("Updating games index...");
		// the icon is optional: the FTP menu shows the game without one
		if ((icon = get_vmu_save_icon(save)) != NULL && (png = icon_to_png(icon, &len)) != NULL)
		{
			if (write_buffer(FTP_TMP_ICON, png, len) == SUCCESS)
				ftp_upload(FTP_TMP_ICON, remote, "icon0.png", 0);
			free(png);
		}

		snprintf(line, sizeof(line), "%s=%s\r\n", title_id, game);
		ret &= _write_text(FTP_TMP_GAMES, line) && ftp_append(FTP_TMP_GAMES, base, "games.txt");
	}
	free(games);

	ret &= ftp_append(FTP_TMP_SAVES, remote, "saves.txt");
	ret &= ftp_append(FTP_TMP_SFV, remote, "checksum.sfv");
	stop_loading_screen();

	return ret;
}

static void _ftp_cleanup(void)
{
	unlink(FTP_TMP_GAMES);
	unlink(FTP_TMP_SAVES);
	unlink(FTP_TMP_SFV);
	unlink(FTP_TMP_ICON);
}

static int _ftp_ready(void)
{
	if (!apollo_config.ftp_url[0])
	{
		show_message("%s\n\n%s", _("No FTP Server URL set"), _("Set it in Settings > Set FTP Server URL"));
		return 0;
	}

	if (!network_up())
	{
		show_message("%s\n\n%s", _("Error! No network connection"), _("A Broadband Adapter or LAN Adapter is needed"));
		return 0;
	}

	return 1;
}

static void uploadSaveFTP(const save_entry_t* save)
{
	int ret;

	if (!_ftp_ready() || !show_dialog(DIALOG_TYPE_YESNO, _("Do you want to upload %s?"), save->dir_name))
		return;

	ftp_init();
	ret = _upload_save_ftp(save);
	_ftp_cleanup();
	ftp_end();

	if (ret)
		show_message("%s\n%s", _("Save successfully uploaded:"), save->dir_name);
	else
		show_message("%s\n%s", _("Error! Couldn't upload save:"), save->dir_name);
}

static void uploadSavesFTP(const save_entry_t* bulk)
{
	int done = 0, err_count = 0;
	list_node_t *node;
	save_entry_t *item;
	list_t *list = ((void**)bulk->dir_name)[0];

	if (!_ftp_ready() || !show_dialog(DIALOG_TYPE_YESNO, _("Do you want to upload the selected saves to FTP?")))
		return;

	ftp_init();
	LOG("Uploading selected saves to FTP server...");
	for (node = list_head(list); (item = list_get(node)); node = list_next(node))
	{
		if (!(item->flags & SAVE_FLAG_SELECTED) || !ftp_can_upload(item))
			continue;

		(_upload_save_ftp(item)) ? done++ : err_count++;
	}

	_ftp_cleanup();
	ftp_end();

	if (!done && !err_count)
		show_message(_("No saves selected"));
	else
		show_message("%d/%d %s", done, done+err_count, _("Saves uploaded to FTP"));
}

// Remove the files a DB save was unzipped to (only save files: the RAM disk is shared)
static void clean_savedb_tmp(void)
{
	char path[256];
	struct dirent* e;
	DIR* d = opendir(SAVEDB_TMP_PATH);

	while (d && (e = readdir(d)) != NULL)
	{
		if (!wildcard_match_icase(e->d_name, "*.VMI") && !wildcard_match_icase(e->d_name, "*.VMS") &&
			!wildcard_match_icase(e->d_name, "*.DCI"))
			continue;

		snprintf(path, sizeof(path), SAVEDB_TMP_PATH "%s", e->d_name);
		unlink(path);
	}

	if (d)
		closedir(d);
}

// Saves DB entry -> VMU: unzip to RAM, then import the .VMI (+ .VMS) or .DCI inside
static int importDbSave(const save_entry_t* game, const char* zip_name, const char* vmu_path)
{
	char zip[256], save[256] = "";
	struct dirent* e;
	DIR* d;
	int ret = 0;

	clean_savedb_tmp();
	mkdirs(SAVEDB_TMP_PATH);

	// online Saves DB: download the zip to the RAM disk first
	if (game->path[0] != '/')
	{
		snprintf(zip, sizeof(zip), APOLLO_LOCAL_CACHE "tmpsave.zip");
		if (!http_download(game->path, zip_name, zip, 1))
		{
			show_message("%s\n%s%s", _("Error downloading save game from:"), game->path, zip_name);
			return 0;
		}
	}
	else
		snprintf(zip, sizeof(zip), "%s%s", game->path, zip_name);

	if (!extract_zip(zip, SAVEDB_TMP_PATH))
	{
		show_message("%s\n%s", _("Error extracting save game:"), zip);
		if (game->path[0] != '/')
			unlink(zip);
		return 0;
	}

	if (game->path[0] != '/')
		unlink(zip);

	if ((d = opendir(SAVEDB_TMP_PATH)) != NULL)
	{
		while ((e = readdir(d)) != NULL && !save[0])
			if (wildcard_match_icase(e->d_name, "*.VMI") || wildcard_match_icase(e->d_name, "*.DCI"))
				snprintf(save, sizeof(save), SAVEDB_TMP_PATH "%s", e->d_name);
		closedir(d);
	}

	if (save[0])
		ret = importVmuSave(save, vmu_path);
	else
		show_message("%s\n%s", _("Error! No .VMI or .DCI save found in:"), zip);

	clean_savedb_tmp();
	return ret;
}

static int deleteSave(const save_entry_t* save)
{
	int ret = 0;

	if (!show_dialog(DIALOG_TYPE_YESNO, "%s\n%s%s\n%s\n\n%s", _("Delete this save?"), save->path, save->dir_name, save->name, _("This can't be undone!")))
		return 0;

	if (save->type == FILE_TYPE_VMS)
	{
		init_loading_screen("Deleting save...");
		ret = vmu_save_delete(save);
		stop_loading_screen();
	}

	if (ret)
		show_message("%s\n%s", _("Save successfully deleted:"), save->dir_name);
	else
		show_message("%s\n%s", _("Error! Couldn't delete save:"), save->dir_name);

	return ret;
}

/*
 * VMZip (see vmzip.h). Both directions write plain data files: VMZIPDAT.NNN
 * when compressing, the original name when decompressing. Each returns 1 if
 * the source file was deleted afterwards (the save menu has nothing left to show).
 *
 * The format has no room for the save's date, so the VMZip file itself carries
 * it: VMZIPDAT.NNN gets the original save's timestamp, and unpacking gives it
 * back. VMZip 1.0 ignores it (its files carry the time they were made).
 */

// The next free VMZIPDAT.NNN on a card: one past the highest in use, as VMZip numbers them
static int vmzip_next_name(const char* vmu_path, char* name, size_t size)
{
	vmudev_file_t* files;
	vmu_dirent_t ent;
	int count, ext = 0;

	if (!vmucard_scan(vmu_path, &files, &count))
		return 0;

	for (int i = 0; i < count; i++)
	{
		vmu_dirent_decode(files[i].dirent, &ent);
		if (vmzip_name_ext(ent.filename) > ext)
			ext = vmzip_name_ext(ent.filename);
	}
	free(files);

	if (ext >= VMZIP_MAX_EXT)
		return 0;

	snprintf(name, size, VMZIP_PREFIX "%03u", (unsigned)(ext + 1) % 1000u);
	return 1;
}

// A new data file's directory entry: no copy protection, header at block 0
static void vmzip_dirent(const char* name, size_t len, const vmu_timestamp_t* ts, uint8_t raw[VMUDEV_DIRENT_SIZE])
{
	vmu_dirent_t ent;

	memset(&ent, 0, sizeof(ent));
	ent.filetype = VMU_FILE_DATA;
	ent.copyprotect = VMU_COPY_OK;
	snprintf(ent.filename, sizeof(ent.filename), "%s", name);
	ent.timestamp = *ts;
	ent.filesize = len / VMU_BLOCK_SIZE;
	vmu_dirent_encode(&ent, raw);
}

// Free blocks on a card once `name` (if it's there) is replaced
static int vmzip_room(const char* vmu_path, const char* name)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	vmu_dirent_t ent;
	int free_blocks = vmucard_free_blocks(vmu_path);

	if (name && vmucard_find(vmu_path, name, raw))
	{
		vmu_dirent_decode(raw, &ent);
		free_blocks += ent.filesize;
	}

	return free_blocks;
}

// question: "Delete the original save?" or "Delete the VMZip save?"
static int vmzip_delete_source(const save_entry_t* save, const char* dst, const char* question)
{
	int ret;

	if (strcmp(dst, save->path) != 0 ||
		!show_dialog(DIALOG_TYPE_YESNO, "%s\n%s%s", question, save->path, save->dir_name))
		return 0;

	init_loading_screen("Deleting save...");
	ret = vmu_save_delete(save);
	stop_loading_screen();

	if (!ret)
		show_message("%s\n%s", _("Error! Couldn't delete save:"), save->dir_name);

	return ret;
}

static int compressVmuSave(const save_entry_t* save, const char* dst)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	uint8_t *data, *zip;
	size_t len, zip_len;
	vmu_dirent_t ent;
	char zip_name[VMU_NAME_LEN + 1];
	int ret, room;

	if (!vmucard_read(save->path, save->dir_name, raw, &data, &len))
	{
		show_message("%s\n%s", _("Error! Couldn't read save:"), save->dir_name);
		return 0;
	}

	vmu_dirent_decode(raw, &ent);
	if (ent.filetype == VMU_FILE_GAME)
	{
		free(data);
		show_message("%s\n%s", _("Error! VMU mini-games can't be compressed:"), save->dir_name);
		return 0;
	}

	init_loading_screen("Compressing save...");
	ret = vmzip_pack(ent.filename, data, len, &zip, &zip_len);
	stop_loading_screen();
	free(data);

	if (!ret)
	{
		show_message("%s\n%s", _("Error! Couldn't compress save:"), save->dir_name);
		return 0;
	}

	if (zip_len >= len && !show_dialog(DIALOG_TYPE_YESNO, "%s\n%s\n%d -> %d %s\n\n%s", _("VMZip doesn't make this save smaller:"),
		save->dir_name, (int)(len / VMU_BLOCK_SIZE), (int)(zip_len / VMU_BLOCK_SIZE), _("blocks"), _("Compress it anyway?")))
	{
		free(zip);
		return 0;
	}

	if (!vmzip_next_name(dst, zip_name, sizeof(zip_name)))
	{
		free(zip);
		show_message(_("Error! Couldn't find a free VMZip file name on %s"), dst);
		return 0;
	}

	if ((room = vmzip_room(dst, NULL)) < (int)(zip_len / VMU_BLOCK_SIZE))
	{
		free(zip);
		show_message("%s\n%s\n%d %s, %d %s", _("Error! Not enough free blocks on:"), dst, (int)(zip_len / VMU_BLOCK_SIZE), _("needed"), room, _("free"));
		return 0;
	}

	vmzip_dirent(zip_name, zip_len, &ent.timestamp, raw);
	init_loading_screen("Writing VMZip save...");
	ret = vmucard_write(dst, raw, zip, zip_len);
	stop_loading_screen();
	free(zip);

	if (!ret)
	{
		show_message(_("Error! Couldn't write %s to %s"), zip_name, dst);
		return 0;
	}

	LOG("VMZip: %s%s (%d blocks) -> %s%s (%d blocks)", save->path, save->dir_name, (int)(len / VMU_BLOCK_SIZE),
		dst, zip_name, (int)(zip_len / VMU_BLOCK_SIZE));
	show_message("%s\n%s%s\n\n%d -> %d %s", _("Save compressed to:"), dst, zip_name,
		(int)(len / VMU_BLOCK_SIZE), (int)(zip_len / VMU_BLOCK_SIZE), _("blocks"));

	return vmzip_delete_source(save, dst, _("Delete the original save?"));
}

static int decompressVmuSave(const save_entry_t* save, const char* dst)
{
	uint8_t raw[VMUDEV_DIRENT_SIZE];
	uint8_t *data, *out;
	size_t len, out_len;
	vmu_dirent_t ent;
	char name[VMU_NAME_LEN + 1];
	int ret, room;

	if (!vmucard_read(save->path, save->dir_name, raw, &data, &len))
	{
		show_message("%s\n%s", _("Error! Couldn't read save:"), save->dir_name);
		return 0;
	}
	vmu_dirent_decode(raw, &ent);

	init_loading_screen("Decompressing save...");
	ret = vmzip_unpack(data, len, name, &out, &out_len);
	stop_loading_screen();
	free(data);

	if (!ret)
	{
		show_message("%s\n%s", _("Error! Not a valid VMZip save:"), save->dir_name);
		return 0;
	}

	if (vmu_target_has(dst, name) &&
		!show_dialog(DIALOG_TYPE_YESNO, "%s\n%s%s\n\n%s", _("The save already exists:"), dst, name, _("Overwrite it?")))
	{
		free(out);
		return 0;
	}

	if ((room = vmzip_room(dst, name)) < (int)(out_len / VMU_BLOCK_SIZE))
	{
		free(out);
		show_message("%s\n%s\n%d %s, %d %s", _("Error! Not enough free blocks on:"), dst, (int)(out_len / VMU_BLOCK_SIZE), _("needed"), room, _("free"));
		return 0;
	}

	vmzip_dirent(name, out_len, &ent.timestamp, raw);
	init_loading_screen("Writing save...");
	ret = vmucard_write(dst, raw, out, out_len);
	stop_loading_screen();
	free(out);

	if (!ret)
	{
		show_message(_("Error! Couldn't write %s to %s"), name, dst);
		return 0;
	}

	LOG("VMZip: %s%s -> %s%s (%d blocks)", save->path, save->dir_name, dst, name, (int)(out_len / VMU_BLOCK_SIZE));
	show_message("%s\n%s%s", _("Save decompressed to:"), dst, name);

	return vmzip_delete_source(save, dst, _("Delete the VMZip save?"));
}

// Downloads a URL typed with the on-screen keyboard to the root of a storage device
static void downloadLink(int dst)
{
	char url[256] = "http://";
	char out_path[256];
	char name[256];
	const char *host, *file;

	if (!osk_dialog_get_text(_("Download URL"), url, sizeof(url)))
		return;

	// the file name is the last part of the URL path, without a query or fragment
	// ("http://host/dir/file.zip?x=1" -> "file.zip")
	host = strstr(url, "://");
	host = host ? host + 3 : url;
	snprintf(name, sizeof(name), "%.*s", (int) strcspn(host, "?#"), host);
	file = strrchr(name, '/');

	if (!file || !file[1])
	{
		show_message("%s\n%s", _("Error! The URL has no file name:"), url);
		return;
	}

	if (!_set_dest_path(out_path, dst, "") || !check_export_dir(out_path))
		return;

	strncat(out_path, file + 1, sizeof(out_path) - strlen(out_path) - 1);

	if (http_download(url, NULL, out_path, 1))
		show_message("%s\n%s", _("File successfully downloaded to:"), out_path);
	else
		show_message(_("Error! File couldn't be downloaded"));
}

void execCodeCommand(code_entry_t* code, const char* codecmd)
{
	switch (codecmd[0])
	{
		case CMD_DOWNLOAD_USB:
			downloadSave(selected_entry, code->file, codecmd[1]);
			code->activated = 0;
			break;

		case CMD_COPY_SAVE_USB:
			exportVmuSave(selected_entry, code->options[0].id, codecmd[1]);
			code->activated = 0;
			break;

		case CMD_COPY_SAVE_HDD:
			// External Saves: a .DCI / .VMI file; otherwise a save on a VMU (or VMU image)
			if (selected_entry->type == FILE_TYPE_DCI || selected_entry->type == FILE_TYPE_VMI)
				importVmuSave(selected_entry->path, codecmd + 2);
			else
				copyVmuSave(selected_entry, codecmd + 2);
			code->activated = 0;
			break;

		case CMD_COPY_SAVES_USB:
		case CMD_COPY_ALL_SAVES_USB:
			exportAllVmuSaves(selected_entry, codecmd[1], codecmd[0] == CMD_COPY_ALL_SAVES_USB);
			code->activated = 0;
			break;

		case CMD_IMP_SAVE_MC:
			if (importVmuSave(code->file, selected_entry->dir_name))
				selected_entry->flags |= SAVE_FLAG_UPDATED;
			code->activated = 0;
			break;

		case CMD_RESIGN_SAVE:
			resignSave(selected_entry);
			code->activated = 0;
			break;

		case CMD_COPY_SAVES_HDD:
		case CMD_COPY_ALL_SAVES_HDD:
			copyAllSaves(selected_entry, codecmd + 2, codecmd[0] == CMD_COPY_ALL_SAVES_HDD);
			code->activated = 0;
			break;

		case CMD_DOWNLOAD_HDD:
			importDbSave(selected_entry, code->file, codecmd + 2);
			code->activated = 0;
			break;

		case CMD_EXP_VMU_IMAGE:
			dumpVmuImage(selected_entry, codecmd[1]);
			code->activated = 0;
			break;

		case CMD_VMZIP_PACK:
		case CMD_VMZIP_UNPACK:
			// the card the save is on has a new file: its list must be re-read
			if (strcmp(codecmd + 2, selected_entry->path) == 0)
				selected_entry->flags |= SAVE_FLAG_UPDATED;
			// stays activated if the source save was deleted (see doCodeOptionsMenu)
			code->activated = (codecmd[0] == CMD_VMZIP_PACK) ?
				compressVmuSave(selected_entry, codecmd + 2) : decompressVmuSave(selected_entry, codecmd + 2);
			break;

		case CMD_DELETE_SAVE:
			if (deleteSave(selected_entry))
				selected_entry->flags |= SAVE_FLAG_UPDATED;
			else
				code->activated = 0;
			break;

		case CMD_UPLOAD_SAVE:
			uploadSaveFTP(selected_entry);
			code->activated = 0;
			break;

		case CMD_UPLOAD_SAVES:
			uploadSavesFTP(selected_entry);
			code->activated = 0;
			break;

		case CMD_SAVE_WEBSERVER:
			{
				web_vmu_t web = { selected_entry, ((void**)selected_entry->dir_name)[0], 0 };

				pthread_mutex_init(&web_lock, NULL);
				enableWebServer(webVmuHandler, &web, WEB_SERVER_PORT);
				pthread_mutex_destroy(&web_lock);

				// saves were uploaded: re-read the list
				if (web.imported)
					selected_entry->flags |= SAVE_FLAG_UPDATED;
			}
			code->activated = 0;
			break;

		case CMD_EXTRACT_ARCHIVE:
			extractArchive(code->file);
			code->activated = 0;
			break;

		case CMD_URL_DOWNLOAD:
			downloadLink(codecmd[1]);
			code->activated = 0;
			break;

		case CMD_NET_LAN_HOST:
			hostSavesLAN();
			code->activated = 0;
			break;

		case CMD_NET_LAN_CONNECT:
			connectLAN();
			code->activated = 0;
			break;

		case CMD_NET_WEBSERVER:
			{
				// storage only: not KOS' /dev, /pty or /sock
				static const char* dc_mounts[] = { "/cd", "/sd", "/pc", "/ram", "/vmu", NULL };

				web_set_root_devices(dc_mounts);
				enableWebServer(web_simple_handler, NULL, WEB_SERVER_PORT);
				web_set_root_devices(NULL);
			}
			code->activated = 0;
			break;

		default:
			break;
	}

	return;
}
