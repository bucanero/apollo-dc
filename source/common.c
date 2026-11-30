#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <dirent.h>
#include <zlib.h>

#include "types.h"
#include "common.h"

#include <dc/flashrom.h>
#include <kos/net.h>

#define TMP_BUFF_SIZE 0x20000

int chmod(const char *path, mode_t mode)
{
    return 0;
}

//----------------------------------------
//String Utils
//----------------------------------------
int is_char_integer(char c)
{
	if (c >= '0' && c <= '9')
		return SUCCESS;
	return FAILED;
}

int is_char_letter(char c)
{
	if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
		return SUCCESS;
	return FAILED;
}

//----------------------------------------
//FILE UTILS
//----------------------------------------

int file_exists(const char *path)
{
    struct stat s;

    if (stat(path, &s) == SUCCESS && S_ISREG(s.st_mode))
        return SUCCESS;

    return (FAILED);
}

int dir_exists(const char *path)
{
    DIR *d;

    if ((d = opendir(path)) != NULL)
    {
        closedir(d);
        return SUCCESS;
    }

    return FAILED;
}

int unlink_secure(const char *path)
{
    if(file_exists(path)==SUCCESS)
    {
        chmod(path, 0777);
        return remove(path);
    }
    return FAILED;
}

/*
* Creates all the directories in the provided path. (can include a filename)
* (directory must end with '/')
*/
int mkdirs(const char* dir)
{
    char path[256];
    snprintf(path, sizeof(path), "%s", dir);

    char* ptr = strrchr(path, '/');
    *ptr = 0;

    if (dir_exists(path) == SUCCESS)
        return SUCCESS;

    ptr = strchr(path, '/');
    if (!ptr)
        return FAILED;
    else
        ptr++;

    while (*ptr)
    {
        while (*ptr && *ptr != '/')
            ptr++;

        char last = *ptr;
        *ptr = 0;

        if (dir_exists(path) == FAILED)
        {
            if (mkdir(path, 0777) < 0)
                return FAILED;
            else
                chmod(path, 0777);
        }

        *ptr++ = last;
        if (last == 0)
            break;

    }

    return SUCCESS;
}

int copy_file(const char* input, const char* output)
{
    size_t read, written;
    FILE *fd, *fd2;

    if (mkdirs(output) != SUCCESS)
        return FAILED;

    if((fd = fopen(input, "rb")) == NULL)
        return FAILED;

    if((fd2 = fopen(output, "wb")) == NULL)
    {
        fclose(fd);
        return FAILED;
    }

    char* buffer = malloc(TMP_BUFF_SIZE);

    if (!buffer)
    {
        fclose(fd);
        fclose(fd2);
        return FAILED;
    }

    do
    {
        read = fread(buffer, 1, TMP_BUFF_SIZE, fd);
        written = fwrite(buffer, 1, read, fd2);
    }
    while ((read == written) && (read == TMP_BUFF_SIZE));

    free(buffer);
    fclose(fd);
    fclose(fd2);
    chmod(output, 0777);

    return (read - written);
}

uint32_t file_crc32(const char* input)
{
    char buffer[TMP_BUFF_SIZE];
    uLong crc = crc32(0L, Z_NULL, 0);
    size_t read;

    FILE* in = fopen(input, "rb");

    if (!in)
        return FAILED;

    do
    {
        read = fread(buffer, 1, TMP_BUFF_SIZE, in);
        crc = crc32(crc, (u8*)buffer, read);
    }
    while (read == TMP_BUFF_SIZE);

    fclose(in);

    return crc;
}

int copy_directory(const char* startdir, const char* inputdir, const char* outputdir)
{
	char fullname[256];
	char out_name[256];
	struct dirent *dirp;
	int len = strlen(startdir);
	DIR *dp = opendir(inputdir);

	if (!dp) {
		return FAILED;
	}

	while ((dirp = readdir(dp)) != NULL) {
		if ((strcmp(dirp->d_name, ".")  != 0) && (strcmp(dirp->d_name, "..") != 0)) {
			snprintf(fullname, sizeof(fullname), "%s%s", inputdir, dirp->d_name);

			if (dir_exists(fullname) == SUCCESS) {
				strcat(fullname, "/");
				copy_directory(startdir, fullname, outputdir);
			} else {
				snprintf(out_name, sizeof(out_name), "%s%s", outputdir, &fullname[len]);
				if (copy_file(fullname, out_name) != SUCCESS)
					return FAILED;
			}
		}
	}
	closedir(dp);

	return SUCCESS;
}

int clean_directory(const char* inputdir)
{
	DIR *d;
	struct dirent *dir;
	char dataPath[256];

	d = opendir(inputdir);
	if (!d)
		return FAILED;

	while ((dir = readdir(d)) != NULL)
	{
		if (strcmp(dir->d_name, ".") != 0 && strcmp(dir->d_name, "..") != 0)
		{
			snprintf(dataPath, sizeof(dataPath), "%s%s", inputdir, dir->d_name);
			unlink_secure(dataPath);
		}
	}
	closedir(d);

	return SUCCESS;
}
/*
//----------------------------------------
//POWER UTILS
//----------------------------------------

int sys_shutdown()
{
    unlink_secure("/dev_hdd0/tmp/turnoff");

    lv2syscall4(379,0x1100,0,0,0);
    return_to_user_prog(int);
}

int sys_reboot()
{
    unlink_secure("/dev_hdd0/tmp/turnoff");

    lv2syscall4(379,0x1200,0,0,0);
    return_to_user_prog(int);
}
*/

//----------------------------------------
//SYSTEM UTILS
//----------------------------------------

// KOS' flashrom_get_syscfg() never checks the partition's first block (its search loop
// stops at user block 1), so it misses a system config that's only there: the case
// after a flash reset, and in Flycast. Look for the latest valid one ourselves.
static int read_bios_language(void)
{
	flashrom_syscfg_t cfg;
	uint8_t blk[64];
	int start, size, lang = -1;

	if (flashrom_get_syscfg(&cfg) == FLASHROM_ERR_NONE)
		return cfg.language;

	if (flashrom_info(FLASHROM_PT_BLOCK_1, &start, &size) < 0)
		return -1;

	// block 0 is the partition header, the last one the allocation bitmap
	for (int i = 1; i < size / 64 - 1; i++)
	{
		if (flashrom_read(start + i * 64, blk, sizeof(blk)) < 0)
			break;

		// blocks are written in order: the last valid one wins
		if (blk[0] == FLASHROM_B1_SYSCFG && blk[1] == 0 &&
			(net_crc16ccitt(blk, FLASHROM_OFFSET_CRC, 0xffff) ^ 0xffff) == (blk[FLASHROM_OFFSET_CRC] | blk[FLASHROM_OFFSET_CRC + 1] << 8))
			lang = blk[7];
	}

	return lang;
}

// The language set in the Dreamcast BIOS: Japanese, English, German, French, Spanish or Italian
const char* get_user_language(void)
{
	static const char* const langs[] = {
		[FLASHROM_LANG_JAPANESE] = "ja",
		[FLASHROM_LANG_ENGLISH]  = "en",
		[FLASHROM_LANG_GERMAN]   = "de",
		[FLASHROM_LANG_FRENCH]   = "fr",
		[FLASHROM_LANG_SPANISH]  = "es",
		[FLASHROM_LANG_ITALIAN]  = "it",
	};
	int lang = read_bios_language();

	if (lang < FLASHROM_LANG_JAPANESE || lang > FLASHROM_LANG_ITALIAN)
	{
		LOG("BIOS language not available (%d), using English", lang);
		return "en";
	}

	return langs[lang];
}
