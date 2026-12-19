#include <apollo.h>
#include <dbglogger.h>
#include "mini18n.h"
#define LOG dbglogger_log

#define APOLLO_PATH				"ms0:/APOLLO/"
#define APOLLO_APP_PATH			"mass:/APOLLO/"
#define APOLLO_USER_PATH		USB_PATH "PS2/EXPORT/"
#define APOLLO_DATA_PATH		"/cd/APOLLO/DATA/"      // read-only app data on the disc: dctitleid.txt, *.savepatch, lang_*.po
#define APOLLO_LOCAL_CACHE		"/ram/"                // downloads and the online Saves DB cache (RAM disk)
#define APOLLO_UPDATE_URL		"https://api.github.com/repos/bucanero/apollo-dc/releases/latest"
#define APOLLO_RELEASES_URL		"github.com/bucanero/apollo-dc/releases"

#define MAX_USB_DEVICES         5
#define MAX_VMU_DEVICES         8           // 4 maple ports x 2 expansion slots
#define VMU_PATH                "/vmu/"     // KOS fs_vmu mount, e.g. "/vmu/a1/"
#define DC_TITLEID_FILE         "dctitleid.txt"
#define USB_PATH                "/sd/"      // SD card adapter (FAT)
#define HOST_PATH               "/pc/"      // PC through dcload-ip / dcload-serial
#define DC_SAVES_PATH           "DC/SAVEDATA/"
#define DC_VMU_PATH             "DC/VMU/"   // full VMU images, as apollo-ps3 reads them
#define USER_PATH_USB           "DC/SAVEDATA/"

#define PS1_SAVES_PATH_USB      "PS1/SAVEDATA/"
#define PS3_SAVES_PATH_USB      "PS3/EXPORT/PSV/"

#define PS1_SAVES_PATH_HDD      APOLLO_PATH "PS1/"
#define DC_SAVES_PATH_SD        USB_PATH USER_PATH_USB

#define PS1_IMP_PATH_USB        "PS1/SAVEDATA/"

#define EXPORT_PATH             "APOLLO/EXPORT/"

#define ONLINE_URL              "https://bucanero.github.io/apollo-saves/"
#define SAVEDB_PATH             "APOLLO/DC/"        // offline Saves DB on the disc (or /sd/, /pc/)
#define SAVEDB_TMP_PATH         "/ram/"             // where a DB save is unzipped before importing (no subfolders: the RAM disk has no mkdir)
#define ONLINE_PATCH_URL        "https://bucanero.github.io/apollo-patches/DC/"
#define ONLINE_CACHE_TIMEOUT    24*3600     // 1-day local cache

// FTP backups: <ftp_url>FTP_USER_FOLDER DC/, laid out like the online Saves DB.
// Other platforms use their account ID here; a Dreamcast has none.
#define FTP_USER_ID             "0000000000000000"
#define FTP_USER_FOLDER         FTP_USER_ID "/"


enum storage_enum
{
    STORAGE_MC0,
    STORAGE_MC1,
    STORAGE_MASS,
    STORAGE_HOST,
    STORAGE_VMU,
};

enum save_sort_enum
{
    SORT_DISABLED,
    SORT_BY_NAME,
    SORT_BY_TITLE_ID,
};

enum cmd_code_enum
{
    CMD_CODE_NULL,

// Save commands
    CMD_RESIGN_SAVE,
    CMD_DOWNLOAD_USB,
    CMD_DOWNLOAD_HDD,
    CMD_COPY_SAVE_USB,
    CMD_COPY_SAVE_HDD,
    CMD_VIEW_DETAILS,
    CMD_VIEW_RAW_PATCH,
    CMD_HEX_EDIT_FILE,

// Bulk commands
    CMD_COPY_SAVES_USB,
    CMD_COPY_ALL_SAVES_USB,
    CMD_COPY_SAVES_HDD,
    CMD_COPY_ALL_SAVES_HDD,
    CMD_SAVE_WEBSERVER,

// Import commands
    CMD_IMP_SAVE_MC,
    CMD_EXTRACT_ARCHIVE,
    CMD_URL_DOWNLOAD,
    CMD_NET_WEBSERVER,
    CMD_NET_LAN_HOST,
    CMD_NET_LAN_CONNECT,

// Dreamcast VMU commands
    CMD_DELETE_SAVE,
    CMD_EXP_VMU_IMAGE,
    CMD_VMZIP_PACK,
    CMD_VMZIP_UNPACK,

// FTP server backups
    CMD_UPLOAD_SAVE,
    CMD_UPLOAD_SAVES,
};

// Save patches (PATCH_SFO codes), applied with "Apply Changes"
enum sfo_patch_enum
{
    SFO_UNLOCK_COPY = 1,    // toggle the VMU copy protection flag: locked saves get unlocked, unlocked ones locked
};

// Save flags
#define SAVE_FLAG_MEMCARD       1
#define SAVE_FLAG_SELECTED      2
#define SAVE_FLAG_ZIP           4
#define SAVE_FLAG_PS1           8
#define SAVE_FLAG_VMZIP         16          // a VMZip compressed save (VMZIPDAT.NNN)
#define SAVE_FLAG_DC            32
#define SAVE_FLAG_PACKED        64
#define SAVE_FLAG_LOCKED        128
#define SAVE_FLAG_ONLINE        256
#define SAVE_FLAG_VMC           512
#define SAVE_FLAG_UPDATED       1024        // the list it came from must be re-read
#define SAVE_FLAG_VMU_GAME      2048        // a VMU mini-game, not a data file
#define SAVE_FLAG_FTP           4096        // an FTP server backup (with SAVE_FLAG_ONLINE)

enum save_type_enum
{
    FILE_TYPE_NULL,
    FILE_TYPE_PSV,
    FILE_TYPE_MENU,
    FILE_TYPE_PS2,
    FILE_TYPE_VMC,
    FILE_TYPE_VMS,
    FILE_TYPE_DCI,
    FILE_TYPE_VMI,

    // PS1 File Types
    FILE_TYPE_MCS,
    FILE_TYPE_PSX,
    FILE_TYPE_ZIP,

    // License Files
    FILE_TYPE_MAX,
    FILE_TYPE_CBS,
    FILE_TYPE_XPS,
    FILE_TYPE_PSU,

    // ISO Files
    FILE_TYPE_ISO,
    FILE_TYPE_NET,
};

enum char_flag_enum
{
    CHAR_TAG_NULL,
    CHAR_TAG_PS1,
    CHAR_TAG_UNUSED0,       // was PS2: the codes are positional, keep the slot
    CHAR_TAG_UNUSED1,
    CHAR_TAG_DC,
    CHAR_TAG_UNUSED2,
    CHAR_TAG_APPLY,
    CHAR_TAG_OWNER,
    CHAR_TAG_LOCKED,
    CHAR_TAG_NET,
    CHAR_RES_LF,
    CHAR_TAG_TRANSFER,
    CHAR_TAG_ZIP,
    CHAR_RES_CR,
    CHAR_TAG_PACK,
    CHAR_TAG_WARNING,
    CHAR_BTN_X,
    CHAR_BTN_Y,
    CHAR_BTN_A,
    CHAR_BTN_B,
    CHAR_TRP_BRONZE,
    CHAR_TRP_SILVER,
    CHAR_TRP_GOLD,
    CHAR_TRP_PLATINUM,
    CHAR_TRP_SYNC,
};

enum code_type_enum
{
    PATCH_NULL,
    PATCH_GAMEGENIE = APOLLO_CODE_GAMEGENIE,
    PATCH_BSD = APOLLO_CODE_BSD,
    PATCH_PYTHON = APOLLO_CODE_PYTHON,
    PATCH_COMMAND,
    PATCH_SFO,
    PATCH_TROP_UNLOCK,
    PATCH_TROP_LOCK,
};

typedef struct save_entry
{
    char * name;
    char * title_id;
    char * path;
    char * dir_name;
    char * icon;
    uint16_t flags;
    uint16_t type;
    list_t * codes;
} save_entry_t;

typedef struct
{
    list_t * list;
    char path[256];
    char* title;
    uint8_t icon_id;
    void (*UpdatePath)(char *);
    int (*ReadCodes)(save_entry_t *);
    list_t* (*ReadList)(const char*);
} save_list_t;

list_t * ReadUsbList(const char* userPath);
list_t * ReadUserList(const char* userPath);
list_t * ReadOnlineList(const char* urlPath);
list_t * ReadBackupList(const char* userPath);
void UnloadGameList(list_t * list);
char * readTextFile(const char * path, long* size);
int sortSaveList_Compare(const void* A, const void* B);
int sortSaveList_Compare_TitleID(const void* A, const void* B);
int sortCodeList_Compare(const void* A, const void* B);
int ReadVmuCodes(save_entry_t * save);
int ReadExtCodes(save_entry_t * save);
uint8_t* get_dc_file_icon(const char* path);
uint8_t* get_vmu_save_icon(const save_entry_t* save);
int vmu_save_read(const save_entry_t* save, uint8_t** data, size_t* len);
int vmu_save_write(const save_entry_t* save, const uint8_t* data, size_t len);
int vmu_file_read(const char* vmu_path, const char* name, uint8_t** data, size_t* len);
int vmu_file_write(const char* vmu_path, const char* name, const uint8_t* data, size_t len);
int vmu_save_delete(const save_entry_t* save);
int dc_save_file_read(const char* path, uint8_t dirent[32], uint8_t** data, size_t* len);
int ReadOnlineSaves(save_entry_t * game);
int is_official_db(const char* url);
int ReadBackupCodes(save_entry_t * bup);

int network_up(void);
int network_get_ip(char* ip, size_t len);
int network_get_netmask(char* mask, size_t len);
int http_init(void);
void http_end(void);
int http_download(const char* url, const char* filename, const char* local_dst, int show_progress);

void ftp_init(void);
void ftp_end(void);
int ftp_download(const char* url, const char* filename, const char* local_dst, int show_progress);
int ftp_upload(const char* local_file, const char* url, const char* filename, int show_progress);
int ftp_append(const char* local_file, const char* url, const char* filename);
const char* url_to_display(const char* url, char* buf, size_t size);
int ftp_can_upload(const save_entry_t* save);
// the Saves DB folder of all VMU mini-games
#define SAVEDB_MINIGAMES_ID     "minigames"
#define SAVEDB_MINIGAMES_NAME   "VMU Mini Games"

int dc_savedb_game(const char* filename, int vmu_game, char* id, size_t id_size, char* name, size_t name_size);

int extract_7zip(const char* zip_file, const char* dest_path);
int extract_rar(const char* rar_file, const char* dest_path);
int extract_zip(const char* zip_file, const char* dest_path);
int zip_directory(const char* basedir, const char* inputdir, const char* output_zipfile);
int zip_files(const char* const* input_files, const char* output_zipfile);
int zip_append_directory(const char* basedir, const char* inputdir, const char* output_filename);

int show_dialog(int dialog_type, const char * format, ...);
int show_multi_dialog(const char** options, const char * msg);
int osk_dialog_get_text(const char* title, char* text, uint32_t size);
int init_progress_bar(const char* msg);
void update_progress_bar(uint64_t progress, const uint64_t total_size, const char* msg);
void end_progress_bar(void);
#define show_message(...)	show_dialog(DIALOG_TYPE_OK, __VA_ARGS__)

int init_loading_screen(const char* msg);
int is_loading_screen_active(void);
void stop_loading_screen(void);

void execCodeCommand(code_entry_t* code, const char* codecmd);

int create_savegame_folder(const char* folder);
int get_save_details(const save_entry_t *save, char** details);

int importCBS(const char *save, const char *mc_path);
int importPSU(const char *save, const char *mc_path);
int importXPS(const char *save, const char *mc_path);
int importMAX(const char *save, const char *mc_path);
int importPSV(const char *save, const char *mc_path);
int importVMC(const char *save, const char *mc_path);

int exportPSU(const char *mc_save, const char* out_path);
int exportPSV(const char *mc_save, const char* out_path);
int exportCBS(const char *mc_save, const char* out_path, const char* title);

int vmc_export_psv(const char* save, const char* out_path);
int vmc_export_psu(const char* path, const char* output);
int vmc_import_psv(const char *input);
int vmc_import_psu(const char *input);

uint8_t* loadVmcIcon(const char *save, const char* icon);
int sjis2ascii(uint8_t* bData);
int vmp_resign(const char *src_vmp);
int ps1_mcr2vmp(const char* mcrfile, const char* vmp_path);
int ps1_vmp2mcr(const char* vmpfile, const char* mcr_path);
