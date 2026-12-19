/*
 * Networking for the online Saves DB: KallistiOS' network stack (Broadband
 * Adapter, LAN Adapter or W5500 through DHCP) and libcurl, with mbedTLS for
 * https. The modem (PPP) is not supported.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <kos/net.h>
#include <arch/timer.h>
#include <arch/rtc.h>
#include <curl/curl.h>

#include "common.h"
#include "saves.h"

#define HTTP_SUCCESS        1
#define HTTP_FAILED         0
#define HTTP_USER_AGENT     "Mozilla/5.0 (Dreamcast; Apollo Save Tool)"

// KOS' Ethernet drivers; they're only registered when the app asks for networking
void eth_init(void);

static int net_state = 0;   // 0 = not tried yet, 1 = up, -1 = no adapter / no DHCP lease
static int net_started = 0; // net_init() succeeded: the stack must be shut down on exit

// Bring the network up the first time it's needed, so a Dreamcast without an
// adapter doesn't pay for it at boot; a failed attempt isn't retried
int network_up(void)
{
	if (net_state)
		return (net_state > 0);

	net_state = -1;
	init_loading_screen("Connecting to the network...");

	eth_init();
	if (net_init(0) < 0)
	{
		stop_loading_screen();
		LOG("No network adapter found");
		return HTTP_FAILED;
	}

	net_started = 1;
	if (!net_default_dev)
	{
		stop_loading_screen();
		LOG("No network adapter found");
		return HTTP_FAILED;
	}

	stop_loading_screen();
	if (!net_default_dev->ip_addr[0])
	{
		LOG("No IP address from DHCP");
		return HTTP_FAILED;
	}

	LOG("Network up: %d.%d.%d.%d", net_default_dev->ip_addr[0], net_default_dev->ip_addr[1],
		net_default_dev->ip_addr[2], net_default_dev->ip_addr[3]);

	if (curl_global_init(CURL_GLOBAL_ALL) != CURLE_OK)
	{
		LOG("curl_global_init() failed");
		return HTTP_FAILED;
	}

	net_state = 1;
	return HTTP_SUCCESS;
}

// The Dreamcast's IP address ("192.168.1.10"), once the network is up
int network_get_ip(char* ip, size_t len)
{
	if (net_state <= 0 || !net_default_dev)
		return 0;

	snprintf(ip, len, "%d.%d.%d.%d", net_default_dev->ip_addr[0], net_default_dev->ip_addr[1],
		net_default_dev->ip_addr[2], net_default_dev->ip_addr[3]);
	return 1;
}

// The network's netmask ("255.255.255.0"), once the network is up
int network_get_netmask(char* mask, size_t len)
{
	if (net_state <= 0 || !net_default_dev)
		return 0;

	snprintf(mask, len, "%d.%d.%d.%d", net_default_dev->netmask[0], net_default_dev->netmask[1],
		net_default_dev->netmask[2], net_default_dev->netmask[3]);
	return 1;
}

int http_init(void)
{
	return HTTP_SUCCESS;
}

/* follow the CURLOPT_XFERINFOFUNCTION callback definition */
static int update_progress(void *p, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
	update_progress_bar(dlnow, dltotal, (const char*) p);
	return 0;
}

static void set_curl_opts(CURL* curl)
{
	curl_easy_setopt(curl, CURLOPT_USERAGENT, HTTP_USER_AGENT);
	// no CA certificates on the Dreamcast (same as the other Apollo ports)
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
	curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
	curl_easy_setopt(curl, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 20L);
	// fail the request if the HTTP code returned is 400 or larger
	curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
	// FTP: use TLS if the server offers it
	curl_easy_setopt(curl, CURLOPT_USE_SSL, CURLUSESSL_TRY);
	// give up on a stalled transfer (less than 1 byte/s for 30 seconds)
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
}

// An FTP server that offers TLS but fails the handshake: try again without it
static CURLcode curl_perform(CURL* curl)
{
	CURLcode res = curl_easy_perform(curl);

	if (res == CURLE_SSL_CONNECT_ERROR)
	{
		LOG("TLS failed, retrying without it");
		curl_easy_setopt(curl, CURLOPT_USE_SSL, CURLUSESSL_NONE);
		res = curl_easy_perform(curl);
		curl_easy_setopt(curl, CURLOPT_USE_SSL, CURLUSESSL_TRY);
	}

	return res;
}

static int _curl_download(CURL* curl, const char* url, const char* filename, const char* local_dst, int show_progress)
{
	char full_url[1024];
	CURLcode res;
	FILE* fd;

	if (!network_up())
		return HTTP_FAILED;

	if (!curl)
	{
		LOG("ERROR: CURL INIT");
		return HTTP_FAILED;
	}

	fd = fopen(local_dst, "wb");
	if (!fd)
	{
		LOG("fopen Error: File path '%s'", local_dst);
		return HTTP_FAILED;
	}

	snprintf(full_url, sizeof(full_url), "%s%s", url, filename ? filename : "");
	LOG("URL: %s >> %s", full_url, local_dst);

	curl_easy_setopt(curl, CURLOPT_URL, full_url);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, fwrite);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, fd);

	// no progress bar inside another loading screen (e.g. "Loading saves...")
	if (show_progress)
		show_progress = init_progress_bar("Downloading...");

	if (show_progress)
	{
		curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &update_progress);
		curl_easy_setopt(curl, CURLOPT_XFERINFODATA, (void*) full_url);
		curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
	}
	else
		curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 1L);

	res = curl_perform(curl);
	fclose(fd);

	if (show_progress)
		end_progress_bar();

	if (res != CURLE_OK)
	{
		LOG("curl_easy_perform() failed: %s", curl_easy_strerror(res));
		unlink(local_dst);
		return HTTP_FAILED;
	}

	return HTTP_SUCCESS;
}

int http_download(const char* url, const char* filename, const char* local_dst, int show_progress)
{
	CURL* curl;
	int ret;

	if (!network_up())
		return HTTP_FAILED;

	if ((curl = curl_easy_init()) != NULL)
		set_curl_opts(curl);

	ret = _curl_download(curl, url, filename, local_dst, show_progress);

	if (curl)
		curl_easy_cleanup(curl);

	return ret;
}

// ---------------------------------------------------------------------------
// FTP: one connection for a whole backup (ftp_init() ... ftp_end())
// ---------------------------------------------------------------------------
static CURL* ftp_ctx = NULL;
static int ftp_uploading = 0;

/*
 * curl closes an upload's data connection as soon as the last byte is handed
 * to the socket. KOS then sends whatever it still holds after the close(), and
 * that path has lost data and crashed KOS (see apollo-lib's web server). KOS
 * can't half-close a socket (shutdown() sends no FIN) or tell how much is still
 * unsent, so give the data time to go out first. KOS sends the end of a
 * transfer that doesn't fit the peer's window only on its 2 s retransmit timer,
 * but a save is small: on a LAN it's all acknowledged well within this.
 */
#define UPLOAD_CLOSE_DELAY_MS	1000

// curl keeps the close callback a connection was made with (its data
// connections included): ftp_init() sets it, and it waits only for uploads
static int ftp_close_socket(void *clientp, curl_socket_t sock)
{
	if (ftp_uploading)
	{
		LOG("Closing upload socket %d in %d ms", (int) sock, UPLOAD_CLOSE_DELAY_MS);
		usleep(UPLOAD_CLOSE_DELAY_MS * 1000);
	}

	return close(sock);
}

void ftp_init(void)
{
	if (!ftp_ctx && network_up() && (ftp_ctx = curl_easy_init()) != NULL)
	{
		set_curl_opts(ftp_ctx);
		curl_easy_setopt(ftp_ctx, CURLOPT_CLOSESOCKETFUNCTION, &ftp_close_socket);
	}
}

void ftp_end(void)
{
	if (ftp_ctx)
		curl_easy_cleanup(ftp_ctx);

	ftp_ctx = NULL;
}

int ftp_download(const char* url, const char* filename, const char* local_dst, int show_progress)
{
	if (!ftp_ctx)
		return HTTP_FAILED;

	curl_easy_setopt(ftp_ctx, CURLOPT_UPLOAD, 0L);
	curl_easy_setopt(ftp_ctx, CURLOPT_APPEND, 0L);

	return _curl_download(ftp_ctx, url, filename, local_dst, show_progress);
}

typedef struct
{
	const uint8_t* data;
	size_t size;
	size_t pos;
} ul_read_t;

static size_t read_callback(char *ptr, size_t size, size_t nmemb, void *userdata)
{
	ul_read_t* r = userdata;
	size_t len = size * nmemb;

	if (len > r->size - r->pos)
		len = r->size - r->pos;

	memcpy(ptr, r->data + r->pos, len);
	r->pos += len;
	return len;
}

static int upload_progress(void *p, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
	update_progress_bar(ulnow, ultotal, (const char*) p);
	return 0;
}

/*
 * Uploads local_file to url+filename, creating the folders it needs. Saves
 * are small (a whole VMU is 128 KB): the file is read into memory first.
 * append: add to the end of the remote file (the index files) instead of
 * replacing it.
 */
static int _ftp_upload(const char* local_file, const char* url, const char* filename, int show_progress, int append)
{
	char remote_url[1024];
	ul_read_t ul = { 0 };
	uint8_t* data;
	size_t size;
	CURLcode res;

	if (!ftp_ctx || !network_up())
		return HTTP_FAILED;

	if (read_buffer(local_file, &data, &size) != SUCCESS)
	{
		LOG("Couldn't read '%s'", local_file);
		return HTTP_FAILED;
	}

	ul.data = data;
	ul.size = size;
	snprintf(remote_url, sizeof(remote_url), "%s%s", url, filename);
	LOG("Uploading %s (%d bytes) -> %s", local_file, (int) size, filename);

	curl_easy_setopt(ftp_ctx, CURLOPT_URL, remote_url);
	curl_easy_setopt(ftp_ctx, CURLOPT_UPLOAD, 1L);
	curl_easy_setopt(ftp_ctx, CURLOPT_APPEND, append ? 1L : 0L);
	curl_easy_setopt(ftp_ctx, CURLOPT_FTP_CREATE_MISSING_DIRS, CURLFTP_CREATE_DIR);
	// ignore the IP in the PASV response (a server behind NAT)
	curl_easy_setopt(ftp_ctx, CURLOPT_FTP_SKIP_PASV_IP, 1L);
	curl_easy_setopt(ftp_ctx, CURLOPT_READFUNCTION, &read_callback);
	curl_easy_setopt(ftp_ctx, CURLOPT_READDATA, &ul);
	curl_easy_setopt(ftp_ctx, CURLOPT_INFILESIZE_LARGE, (curl_off_t) size);

	if (show_progress)
		show_progress = init_progress_bar("Uploading...");

	if (show_progress)
	{
		curl_easy_setopt(ftp_ctx, CURLOPT_XFERINFOFUNCTION, &upload_progress);
		curl_easy_setopt(ftp_ctx, CURLOPT_XFERINFODATA, (void*) filename);
		curl_easy_setopt(ftp_ctx, CURLOPT_NOPROGRESS, 0L);
	}
	else
		curl_easy_setopt(ftp_ctx, CURLOPT_NOPROGRESS, 1L);

	ftp_uploading = 1;
	res = curl_perform(ftp_ctx);
	ftp_uploading = 0;

	// the handle is reused: back to downloads
	curl_easy_setopt(ftp_ctx, CURLOPT_UPLOAD, 0L);
	curl_easy_setopt(ftp_ctx, CURLOPT_APPEND, 0L);
	curl_easy_setopt(ftp_ctx, CURLOPT_READDATA, NULL);
	free(data);

	if (show_progress)
		end_progress_bar();

	if (res != CURLE_OK)
	{
		LOG("curl_easy_perform() failed: %s", curl_easy_strerror(res));
		return HTTP_FAILED;
	}

	return HTTP_SUCCESS;
}

int ftp_upload(const char* local_file, const char* url, const char* filename, int show_progress)
{
	return _ftp_upload(local_file, url, filename, show_progress, 0);
}

int ftp_append(const char* local_file, const char* url, const char* filename)
{
	return _ftp_upload(local_file, url, filename, 0, 1);
}

// KOS only shuts the network down on exit when it started it (INIT_NET), and
// it stops G2 DMA first: the BBA's DHCP job could then send a packet through
// the dead DMA channel and crash. Stop the network ourselves before that.
void http_end(void)
{
	if (net_state > 0)
		curl_global_cleanup();

	if (net_started)
		net_shutdown();

	net_state = net_started = 0;
}

/*
 * mbedTLS entropy source (the kos-ports mbedTLS is built with
 * MBEDTLS_ENTROPY_HARDWARE_ALT). The Dreamcast has no hardware RNG, so this
 * mixes the clock with the low bits of the nanosecond timer sampled around
 * irregular busy loops. It's enough to seed TLS, but it isn't strong entropy.
 */
int mbedtls_hardware_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
	uint32_t seed = (uint32_t) rtc_unix_secs();

	(void) data;
	for (size_t i = 0; i < len; i++)
	{
		uint8_t b = (uint8_t)(seed >> ((i & 3) * 8));

		for (int k = 0; k < 8; k++)
		{
			uint64_t t = timer_ns_gettime64();

			for (volatile int d = (t & 0x3F) + 16; d > 0; d--);
			b = (uint8_t)((b << 1 | b >> 7) ^ t ^ (t >> 8));
		}
		output[i] = b;
	}

	*olen = len;
	return 0;
}
