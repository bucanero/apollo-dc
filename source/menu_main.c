#include <unistd.h>
#include <string.h>

#include "saves.h"
#include "lan_host.h"
#include "menu.h"
#include "menu_gui.h"
#include "libfont.h"
#include "ttf_render.h"
#include "dcpad.h"
#include "common.h"
#include "utils.h"

extern save_list_t hdd_saves;
extern save_list_t usb_saves;
extern save_list_t vmc_saves;
extern save_list_t online_saves;
extern save_list_t ftp_saves;
extern save_list_t user_backup;

extern int close_app;

int menu_options_maxopt = 0;
int * menu_options_maxsel;

int menu_id = 0;												// Menu currently in
int menu_sel = 0;												// Index of selected item (use varies per menu)
int menu_old_sel[TOTAL_MENU_IDS] = { 0 };						// Previous menu_sel for each menu
int last_menu_id[TOTAL_MENU_IDS] = { 0 };						// Last menu id called (for returning)

save_entry_t* selected_entry;
code_entry_t* selected_centry;
int option_index = 0;
static hexedit_data_t hex_data;


void initMenuOptions(void)
{
	menu_options_maxopt = 0;
	while (menu_options[menu_options_maxopt].name)
	{
		menu_options[menu_options_maxopt].name = (char*) _(menu_options[menu_options_maxopt].name);
		menu_options_maxopt++;
	}
	
	menu_options_maxsel = (int *)calloc(menu_options_maxopt, sizeof(int));
	
	for (int i = 0; i < menu_options_maxopt; i++)
	{
		if (menu_options[i].type == APP_OPTION_LIST)
		{
			while (menu_options[i].options[menu_options_maxsel[i]])
			{
				menu_options[i].options[menu_options_maxsel[i]] = (char*) _(menu_options[i].options[menu_options_maxsel[i]]);
				menu_options_maxsel[i]++;
			}
		}
	}
}

static int LoadUserSaves(save_list_t* save_list, int update_path)
{
	if (save_list->list)
	{
		UnloadGameList(save_list->list);
		save_list->list = NULL;
	}

	if (update_path && save_list->UpdatePath)
		save_list->UpdatePath(save_list->path);

	init_loading_screen("Loading saves...");

	save_list->list = save_list->ReadList(save_list->path);
	if (apollo_config.doSort == SORT_BY_NAME)
		list_bubbleSort(save_list->list, &sortSaveList_Compare);
	else if (apollo_config.doSort == SORT_BY_TITLE_ID)
		list_bubbleSort(save_list->list, &sortSaveList_Compare_TitleID);

    stop_loading_screen();

	if (!save_list->list)
	{
		show_message(_("No save-games found"));
		return 0;
	}

	return list_count(save_list->list);
}

static int ReloadUserSaves(save_list_t* save_list)
{
	return LoadUserSaves(save_list, 1);
}

// Re-read a list from the same place (same VMU), keeping the cursor in range
static int RefreshUserSaves(save_list_t* save_list, int menu)
{
	int count = LoadUserSaves(save_list, 0);

	if (menu_old_sel[menu] >= count)
		menu_old_sel[menu] = count ? count - 1 : 0;

	return count;
}

static code_entry_t* LoadRawPatch(void)
{
	char patchPath[256];
	code_entry_t* centry = calloc(1, sizeof(code_entry_t));

	centry->name = strdup(selected_entry->title_id);
	snprintf(patchPath, sizeof(patchPath), APOLLO_DATA_PATH "%s.savepatch", selected_entry->title_id);
	centry->codes = readTextFile(patchPath, NULL);

	return centry;
}

static code_entry_t* LoadOnlineSaveDetails(void)
{
	code_entry_t* centry = calloc(1, sizeof(code_entry_t));
	centry->name = strdup(selected_entry->title_id);
	centry->file = strdup(selected_centry->name+2);

	for (int i = 35, len = strlen(centry->file); i < len; i += 35)
		for (int j = i; j < len; j++)
			if (centry->file[j] == ' ')
			{
				centry->file[j] = '\n';
				i = j;
				break;
			}

	char url[256];

	asprintf(&centry->codes, "Game: %s\nTitle ID: %s\nFile: %s\n%s%s\n----- Details -----\n%s\n",
		selected_entry->name, selected_entry->title_id, selected_centry->file,
		url_to_display(selected_entry->path, url, sizeof(url)), selected_centry->file, centry->file);
	free(centry->file);
	centry->file = NULL;

	return centry;
}

static code_entry_t* LoadSaveDetails(void)
{
	code_entry_t* centry = calloc(1, sizeof(code_entry_t));
	centry->name = strdup(selected_entry->title_id);

	if (!get_save_details(selected_entry, &centry->codes))
		asprintf(&centry->codes, _("Error getting details (%s)"), selected_entry->name);

	LOG("%s", centry->codes);
	return (centry);
}

static void SetMenu(int id)
{
	switch (menu_id) //Leaving menu
	{
		case MENU_VMC_SAVES:
			// back to External Saves (or the main menu): the image's changes are already
			// written to its file, the list can go
			if (id == MENU_MAIN_SCREEN || id == MENU_EXT_SAVES)
			{
				UnloadGameList(vmc_saves.list);
				vmc_saves.list = NULL;
			}

		case MENU_MAIN_SCREEN: //Main Menu
		case MENU_EXT_SAVES: //USB Saves Menu
		case MENU_ONLINE_DB: //Cheats Online Menu
			// leaving a LAN host: the next visit asks for the database again
			if (menu_id == MENU_ONLINE_DB && lan_db_url[0] && id == MENU_MAIN_SCREEN)
			{
				lan_db_url[0] = 0;
				UnloadGameList(online_saves.list);
				online_saves.list = NULL;
			}

		case MENU_FTP_SAVES: //FTP Server Menu
		case MENU_USER_BACKUP: //Backup Menu
			menu_textures[icon_png_file_index].size = 0;
			break;

		case MENU_VMU_SAVES: //HHD Saves Menu
			// back to the main menu: drop the list, so coming back asks for the VMU again
			if (id == MENU_MAIN_SCREEN && hdd_saves.list)
			{
				UnloadGameList(hdd_saves.list);
				hdd_saves.list = NULL;
				menu_old_sel[MENU_VMU_SAVES] = 0;
			}
			menu_textures[icon_png_file_index].size = 0;
			break;

		case MENU_PATCHES: //Cheat Selection Menu
			// The patch menu's own screens (code options, hex editor, details) come back
			// to it: keep the flag until we leave to the save list.
			// Clear the flag before reloading: reloading the list frees every entry,
			// selected_entry included.
			if ((selected_entry->flags & SAVE_FLAG_UPDATED) && (id == MENU_VMU_SAVES || id == MENU_VMC_SAVES))
			{
				selected_entry->flags ^= SAVE_FLAG_UPDATED;
				RefreshUserSaves((id == MENU_VMU_SAVES) ? &hdd_saves : &vmc_saves, id);
			}
			break;

		case MENU_SETTINGS: //Options Menu
		case MENU_CREDITS: //About Menu
			break;

		case MENU_SAVE_DETAILS:
			if (apollo_config.doAni)
				Draw_CheatsMenu_View_Ani_Exit();

			if (selected_centry->name)
				free(selected_centry->name);
			if (selected_centry->codes)
				free(selected_centry->codes);
			free(selected_centry);
			break;

		case MENU_PATCH_VIEW: //Cheat View Menu
			if (apollo_config.doAni)
				Draw_CheatsMenu_View_Ani_Exit();
			break;

		case MENU_CODE_OPTIONS: //Cheat Option Menu
			if (apollo_config.doAni)
				Draw_CheatsMenu_Options_Ani_Exit();
			break;

		case MENU_HEX_EDITOR: //Hex Editor Menu
			//(hack) restore patch menu prev-id
			last_menu_id[MENU_PATCHES] = last_menu_id[MENU_HEX_EDITOR];
			last_menu_id[menu_id] = id;
			break;
	}
	
	switch (id) //going to menu
	{
		case MENU_MAIN_SCREEN: //Main Menu
			if (apollo_config.doAni || menu_id == MENU_MAIN_SCREEN) //if load animation
				Draw_MainMenu_Ani();
			break;

		case MENU_VMC_SAVES: //Trophies Menu
			if (!vmc_saves.list && !ReloadUserSaves(&vmc_saves))
				return;

			if (apollo_config.doAni)
				Draw_UserCheatsMenu_Ani(&vmc_saves);
			break;

		case MENU_EXT_SAVES: //USB saves Menu
			if (!usb_saves.list && !ReloadUserSaves(&usb_saves))
				return;
			
			if (apollo_config.doAni)
				Draw_UserCheatsMenu_Ani(&usb_saves);
			break;

		case MENU_VMU_SAVES: //HDD saves Menu
			if (!hdd_saves.list && !ReloadUserSaves(&hdd_saves))
				return;

			if (apollo_config.doAni)
				Draw_UserCheatsMenu_Ani(&hdd_saves);
			break;

		case MENU_ONLINE_DB: //Cheats Online Menu
//			network_up();
			if (!online_saves.list && !ReloadUserSaves(&online_saves))
				return;

			if (apollo_config.doAni)
				Draw_UserCheatsMenu_Ani(&online_saves);
			break;

		case MENU_FTP_SAVES: //FTP Server Menu
			if (!apollo_config.ftp_url[0])
			{
				show_message("%s\n\n%s", _("No FTP Server URL set"), _("Set it in Settings > Set FTP Server URL"));
				return;
			}

			// from the main menu: always the server's current backups
			if (ftp_saves.list && menu_id == MENU_MAIN_SCREEN)
			{
				UnloadGameList(ftp_saves.list);
				ftp_saves.list = NULL;
			}

			if (!ftp_saves.list && !ReloadUserSaves(&ftp_saves))
				return;

			if (apollo_config.doAni)
				Draw_UserCheatsMenu_Ani(&ftp_saves);
			break;

		case MENU_CREDITS: //About Menu
			if (apollo_config.doAni)
				Draw_AboutMenu_Ani();
			break;

		case MENU_SETTINGS: //Options Menu
			if (apollo_config.doAni)
				Draw_OptionsMenu_Ani();
			break;

		case MENU_USER_BACKUP: //User Backup Menu
			if (!user_backup.list && !ReloadUserSaves(&user_backup))
				return;

			if (apollo_config.doAni)
				Draw_UserCheatsMenu_Ani(&user_backup);
			break;

		case MENU_PATCHES: //Cheat Selection Menu
			//if entering from game list, don't keep index, otherwise keep
			if (menu_id == MENU_EXT_SAVES || menu_id == MENU_VMU_SAVES || menu_id == MENU_ONLINE_DB ||
				menu_id == MENU_FTP_SAVES || menu_id == MENU_VMC_SAVES)
				menu_old_sel[MENU_PATCHES] = 0;

			char iconfile[256] = {0};

			menu_textures[icon_png_file_index].size = 0;
			if ((selected_entry->flags & SAVE_FLAG_ONLINE) && selected_entry->path[0] == '/')
				snprintf(iconfile, sizeof(iconfile), "%sicon0.png", selected_entry->path);

			else if (selected_entry->flags & SAVE_FLAG_ONLINE)
			{
				// FTP backups and other databases (a LAN host, a custom URL) keep their
				// own copy, always the current one: the Saves DB's is cached
				int official = !(selected_entry->flags & SAVE_FLAG_FTP) && is_official_db(selected_entry->path);

				snprintf(iconfile, sizeof(iconfile), APOLLO_LOCAL_CACHE "%s%s.PNG",
					(selected_entry->flags & SAVE_FLAG_FTP) ? "FTP_" : official ? "" : "URL_", selected_entry->title_id);

				if (selected_entry->flags & SAVE_FLAG_DC && (!official || file_exists(iconfile) != SUCCESS))
					http_download(selected_entry->path, "icon0.png", iconfile, 1);

//				if (selected_entry->flags & SAVE_FLAG_PSV && file_exists(iconfile) != SUCCESS)
//					http_download(selected_entry->path, "icon0.png", iconfile, 0);
			}
			else if (selected_entry->type == FILE_TYPE_VMS)
				LoadVmuIconTexture(get_vmu_save_icon(selected_entry), icon_png_file_index);

			else if (selected_entry->type == FILE_TYPE_DCI || selected_entry->type == FILE_TYPE_VMI)
				LoadVmuIconTexture(get_dc_file_icon(selected_entry->path), icon_png_file_index);

			else if (selected_entry->flags & SAVE_FLAG_VMC)
			{
//				LoadRawIconTexture(loadVmcIcon(selected_entry->dir_name, selected_entry->icon), icon_png_file_index);
			}
			else if ((selected_entry->flags & SAVE_FLAG_PS1) && selected_entry->icon)
				snprintf(iconfile, sizeof(iconfile), "%s%s", selected_entry->path, selected_entry->icon);

			if (file_exists(iconfile) == SUCCESS)
				LoadIconTexture(iconfile, icon_png_file_index);

			if (apollo_config.doAni && menu_id != MENU_PATCH_VIEW && menu_id != MENU_CODE_OPTIONS)
				Draw_CheatsMenu_Selection_Ani();
			break;

		case MENU_PATCH_VIEW: //Cheat View Menu
			menu_old_sel[MENU_PATCH_VIEW] = 0;
			if (apollo_config.doAni)
				Draw_CheatsMenu_View_Ani(_("Patch view"));
			break;

		case MENU_SAVE_DETAILS: //Save Detail View Menu
			menu_old_sel[MENU_SAVE_DETAILS] = 0;
			if (apollo_config.doAni)
				Draw_CheatsMenu_View_Ani(selected_entry->name);
			break;

		case MENU_CODE_OPTIONS: //Cheat Option Menu
			menu_old_sel[MENU_CODE_OPTIONS] = 0;
			if (apollo_config.doAni)
				Draw_CheatsMenu_Options_Ani();
			break;

		case MENU_HEX_EDITOR: //Hex Editor Menu
			//(hack) save patch menu prev-id
			last_menu_id[MENU_HEX_EDITOR] = last_menu_id[MENU_PATCHES];
			last_menu_id[menu_id] = id;

			if (apollo_config.doAni)
				Draw_HexEditor_Ani(&hex_data);
			break;
	}
	
	menu_old_sel[menu_id] = menu_sel;
	if (last_menu_id[menu_id] != id)
		last_menu_id[id] = menu_id;
	menu_id = id;
	
	menu_sel = menu_old_sel[menu_id];
}

static void move_selection_back(int game_count, int steps)
{
	menu_sel -= steps;
	if ((menu_sel == -1) && (steps == 1))
		menu_sel = game_count - 1;
	else if (menu_sel < 0)
		menu_sel = 0;
}

static void move_selection_fwd(int game_count, int steps)
{
	menu_sel += steps;
	if ((menu_sel == game_count) && (steps == 1))
		menu_sel = 0;
	else if (menu_sel >= game_count)
		menu_sel = game_count - 1;
}

static int updatePadSelection(int total)
{
	if(dcPadGetButtonHold(CONT_DPAD_UP))
		move_selection_back(total, 1);

	else if(dcPadGetButtonHold(CONT_DPAD_DOWN))
		move_selection_fwd(total, 1);

	else if (dcPadGetButtonHold(CONT_DPAD_LEFT))
		move_selection_back(total, 5);

	else if (dcPadGetButtonHold(CONT_LTRIGGER))
		move_selection_back(total, 25);

	else if (dcPadGetButtonHold(CONT_L2TRIGGER))
		menu_sel = 0;

	else if (dcPadGetButtonHold(CONT_DPAD_RIGHT))
		move_selection_fwd(total, 5);

	else if (dcPadGetButtonHold(CONT_RTRIGGER))
		move_selection_fwd(total, 25);

	else if (dcPadGetButtonHold(CONT_R2TRIGGER))
		menu_sel = total - 1;

	else return 0;

	return 1;
}

static void doSaveMenu(save_list_t * save_list)
{
	if (updatePadSelection(list_count(save_list->list)))
		(void)0;

	else if (dcPadGetButtonPressed(CONT_B))
	{
		// a VMU image was opened from External Saves: go back there
		SetMenu(save_list == &vmc_saves ? MENU_EXT_SAVES : MENU_MAIN_SCREEN);
		return;
	}
	else if (dcPadGetButtonPressed(CONT_A))
	{
		selected_entry = list_get_item(save_list->list, menu_sel);

		// a VMU image: open it like a VMU (always re-read: it may not be the one opened last)
		if (selected_entry->type == FILE_TYPE_VMC && selected_entry->flags & SAVE_FLAG_VMC)
		{
			if (vmc_saves.list)
			{
				UnloadGameList(vmc_saves.list);
				vmc_saves.list = NULL;
			}
			snprintf(vmc_saves.path, sizeof(vmc_saves.path), "%s", selected_entry->path);
			menu_old_sel[MENU_VMC_SAVES] = 0;
			SetMenu(MENU_VMC_SAVES);
			return;
		}

		if (!selected_entry->codes && !save_list->ReadCodes(selected_entry))
		{
			show_message("%s\n%s", _("No data found in folder:"), selected_entry->path);
			return;
		}

		if (apollo_config.doSort && 
			((save_list->icon_id == cat_bup_png_index) || (save_list->icon_id == cat_db_png_index)))
			list_bubbleSort(selected_entry->codes, &sortCodeList_Compare);

		SetMenu(MENU_PATCHES);
		return;
	}
	else if (dcPadGetButtonPressed(CONT_Y) && save_list->UpdatePath)
	{
		selected_entry = list_get_item(save_list->list, menu_sel);
		if (selected_entry->type != FILE_TYPE_MENU)
		{
			selected_centry = LoadSaveDetails();
			SetMenu(MENU_SAVE_DETAILS);
			return;
		}
	}
	else if (dcPadGetButtonPressed(CONT_START) && 
		(save_list->icon_id == cat_hdd_png_index || save_list->icon_id == cat_usb_png_index || save_list->icon_id == cat_warning_png_index))
	{
		selected_entry = list_get_item(save_list->list, menu_sel);
		if (selected_entry->type != FILE_TYPE_MENU)
			selected_entry->flags ^= SAVE_FLAG_SELECTED;
	}
	else if (dcPadGetButtonPressed(CONT_X) && !ReloadUserSaves(save_list))
	{
		SetMenu(MENU_MAIN_SCREEN);
		return;
	}

	Draw_UserCheatsMenu(save_list, menu_sel, 0xFF);
}

static void doMainMenu(void)
{
	// Check the pads.
	if(dcPadGetButtonHold(CONT_DPAD_LEFT))
		move_selection_back(MENU_CREDITS, 1);

	else if(dcPadGetButtonHold(CONT_DPAD_RIGHT))
		move_selection_fwd(MENU_CREDITS, 1);

	else if (dcPadGetButtonPressed(CONT_A))
	{
		SetMenu(menu_sel+1);
		drawScene();
		return;
	}

	else if(dcPadGetButtonPressed(CONT_B) && show_dialog(DIALOG_TYPE_YESNO, _("Exit Apollo?")))
		close_app = 1;
	
	Draw_MainMenu();
}

static void doAboutMenu(void)
{
	// Leon & Luna screen: 0 if closed, else 0x02 | the music setting to restore
	static int ll = 0;

	// Check the pads.
	if (dcPadGetButtonPressed(CONT_B))
	{
		if (ll)
			music_callback(!(ll & 0x01));

		ll = 0;
		SetMenu(MENU_MAIN_SCREEN);
		return;
	}
	else if (!ll && dcPadGetButtonPressed(CONT_START))
	{
		ll = (0x02 | apollo_config.music);
		music_callback(0);
	}

	Draw_AboutMenu(ll);
}

static void doOptionsMenu(void)
{
	// Check the pads.
	if(dcPadGetButtonHold(CONT_DPAD_UP))
		move_selection_back(menu_options_maxopt, 1);

	else if(dcPadGetButtonHold(CONT_DPAD_DOWN))
		move_selection_fwd(menu_options_maxopt, 1);

	else if (dcPadGetButtonPressed(CONT_B))
	{
		save_app_settings(&apollo_config);
		SetMenu(MENU_MAIN_SCREEN);
		return;
	}
	else if (dcPadGetButtonHold(CONT_DPAD_LEFT))
	{
		if (menu_options[menu_sel].type == APP_OPTION_LIST)
		{
			if (*menu_options[menu_sel].value > 0)
				(*menu_options[menu_sel].value)--;
			else
				*menu_options[menu_sel].value = menu_options_maxsel[menu_sel] - 1;
		}
		else if (menu_options[menu_sel].type == APP_OPTION_INC)
			(*menu_options[menu_sel].value)--;
		
		if (menu_options[menu_sel].type != APP_OPTION_CALL)
			menu_options[menu_sel].callback(*menu_options[menu_sel].value);
	}
	else if (dcPadGetButtonHold(CONT_DPAD_RIGHT))
	{
		if (menu_options[menu_sel].type == APP_OPTION_LIST)
		{
			if (*menu_options[menu_sel].value < (menu_options_maxsel[menu_sel] - 1))
				*menu_options[menu_sel].value += 1;
			else
				*menu_options[menu_sel].value = 0;
		}
		else if (menu_options[menu_sel].type == APP_OPTION_INC)
			*menu_options[menu_sel].value += 1;

		if (menu_options[menu_sel].type != APP_OPTION_CALL)
			menu_options[menu_sel].callback(*menu_options[menu_sel].value);
	}
	else if (dcPadGetButtonPressed(CONT_A))
	{
		if (menu_options[menu_sel].type == APP_OPTION_BOOL)
			menu_options[menu_sel].callback(*menu_options[menu_sel].value);

		else if (menu_options[menu_sel].type == APP_OPTION_CALL)
			menu_options[menu_sel].callback(0);
	}
	
	Draw_OptionsMenu();
}

static void doHexEditor(void)
{
	// Check the pads.
	if(dcPadGetButtonHold(CONT_DPAD_UP))
	{
		if (hex_data.pos >= 0x10)
			hex_data.pos -= 0x10;
	}
	else if(dcPadGetButtonHold(CONT_DPAD_DOWN))
	{
		if (hex_data.pos + 0x10 < hex_data.size)
			hex_data.pos += 0x10;
	}
	else if (dcPadGetButtonHold(CONT_DPAD_LEFT))
	{
		if (hex_data.low_nibble)
			hex_data.low_nibble ^= 1;

		else if (hex_data.pos > 0)
		{
			hex_data.pos--;
			hex_data.low_nibble ^= 1;
		}
	}
	else if (dcPadGetButtonHold(CONT_DPAD_RIGHT))
	{
		if (!hex_data.low_nibble)
			hex_data.low_nibble ^= 1;

		else if (hex_data.pos + 1 < hex_data.size)
		{
			hex_data.pos++;
			hex_data.low_nibble ^= 1;
		}
	}
	else if (dcPadGetButtonHold(CONT_LTRIGGER))
	{
		hex_data.pos -= 0x140;
		if (hex_data.pos < 0)
			hex_data.pos = 0;
	}
	else if (dcPadGetButtonHold(CONT_RTRIGGER))
	{
		if (hex_data.pos + 0x140 < hex_data.size)
			hex_data.pos += 0x140;
	}
	else if (dcPadGetButtonPressed(CONT_L2TRIGGER))
		hex_data.pos = 0;
	else if (dcPadGetButtonPressed(CONT_R2TRIGGER))
		hex_data.pos = hex_data.size - 1;

	else if (dcPadGetButtonPressed(CONT_B))
	{
		if (show_dialog(DIALOG_TYPE_YESNO, _("Save changes to %s?"), strrchr(hex_data.filepath, '/') + 1) &&
			!((selected_entry->type == FILE_TYPE_VMS) ?
				vmu_save_write(selected_entry, hex_data.data, hex_data.size) :
				(write_buffer(hex_data.filepath, hex_data.data, hex_data.size) == SUCCESS)))
			show_message("%s\n%s", _("Error! Couldn't save changes to:"), hex_data.filepath);
		selected_centry->activated = 0;
		free(hex_data.data);

		SetMenu(MENU_PATCHES);
		return;
	}
	else if (dcPadGetButtonPressed(CONT_A))
	{
		if ((hex_data.data[hex_data.pos] & (0xF0 >> hex_data.low_nibble * 4)) == (0xF0 >> hex_data.low_nibble * 4))
			hex_data.data[hex_data.pos] &= (0x0F << hex_data.low_nibble * 4);
		else
			hex_data.data[hex_data.pos] += (0x10 >> hex_data.low_nibble * 4);
	}
	else if (dcPadGetButtonPressed(CONT_X))
	{
		if ((hex_data.data[hex_data.pos] & (0xF0 >> hex_data.low_nibble * 4)) == 0)
			hex_data.data[hex_data.pos] |= (0xF0 >> hex_data.low_nibble * 4);
		else
			hex_data.data[hex_data.pos] -= (0x10 >> hex_data.low_nibble * 4);
	}

	if ((hex_data.pos < hex_data.start) || (hex_data.pos >= hex_data.start + 0x140))
		hex_data.start = (hex_data.pos) & ~15;

	Draw_HexEditor(&hex_data);
}

static int count_code_lines(const char * str)
{
	//Calc max
	int max = 0;

	for(max = 0; *str; ++str)
		max += (*str == '\n');

	if (max <= 0)
		max = 1;

	return max;
}

static void doPatchViewMenu(void)
{
	// Check the pads.
	if (updatePadSelection(count_code_lines(selected_centry->codes)))
		(void)0;

	else if (dcPadGetButtonPressed(CONT_B))
	{
		SetMenu(last_menu_id[MENU_PATCH_VIEW]);
		return;
	}
	
	Draw_CheatsMenu_View(_("Patch view"));
}

static void doCodeOptionsMenu(void)
{
    code_entry_t* code = selected_centry;
	// Check the pads.
	if(dcPadGetButtonHold(CONT_DPAD_UP))
		move_selection_back(list_count(selected_centry->options[option_index].opts), 1);

	else if(dcPadGetButtonHold(CONT_DPAD_DOWN))
		move_selection_fwd(list_count(selected_centry->options[option_index].opts), 1);

	else if (dcPadGetButtonPressed(CONT_B))
	{
		code->activated = 0;
		SetMenu(last_menu_id[MENU_CODE_OPTIONS]);
		return;
	}
	else if (dcPadGetButtonPressed(CONT_A))
	{
		code->options[option_index].sel = menu_sel;

		if (code->type == PATCH_COMMAND)
		{
			option_value_t* optval = list_get_item(code->options[option_index].opts, menu_sel);

			if (optval->value[0] == CMD_HEX_EDIT_FILE)
			{

				memset(&hex_data, 0, sizeof(hex_data));
				snprintf(hex_data.filepath, sizeof(hex_data.filepath), "%s%s", selected_entry->path, optval->name);
				if ((selected_entry->type == FILE_TYPE_VMS) ?
					!vmu_save_read(selected_entry, &hex_data.data, &hex_data.size) :
					(read_buffer(hex_data.filepath, &hex_data.data, &hex_data.size) < 0))
				{
					show_message("%s\n%s", _("Unable to load"), hex_data.filepath);
					SetMenu(last_menu_id[MENU_CODE_OPTIONS]);
					return;
				}

				SetMenu(MENU_HEX_EDITOR);
				return;
			}

			execCodeCommand(code, optval->value);

			// VMZip deleted the save it read: nothing left in its menu, back to the
			// list (leaving the save menu reloads it). Leaving frees selected_entry
			if ((optval->value[0] == CMD_VMZIP_PACK || optval->value[0] == CMD_VMZIP_UNPACK) && code->activated)
			{
				code->activated = 0;
				SetMenu(MENU_PATCHES);
				SetMenu(last_menu_id[MENU_PATCHES]);
				return;
			}
		}

		option_index++;
		
		if (option_index >= code->options_count)
		{
			SetMenu(last_menu_id[MENU_CODE_OPTIONS]);
			return;
		}
		else
			menu_sel = 0;
	}
	
	Draw_CheatsMenu_Options();
}

static void doSaveDetailsMenu(void)
{
	// Check the pads.
	if (updatePadSelection(count_code_lines(selected_centry->codes)))
		(void)0;

	if (dcPadGetButtonPressed(CONT_B))
	{
		SetMenu(last_menu_id[MENU_SAVE_DETAILS]);
		return;
	}
	
	Draw_CheatsMenu_View(selected_entry->name);
}

static void openLanHost(void)
{
	if (online_saves.list)
	{
		UnloadGameList(online_saves.list);
		online_saves.list = NULL;
	}

	SetMenu(MENU_ONLINE_DB);

	// the host's lists couldn't be read: stay here
	if (menu_id != MENU_ONLINE_DB)
	{
		lan_db_url[0] = 0;
		return;
	}

	// SetMenu() only records where a menu was opened from when that isn't the
	// menu it was opened from itself: opened here, from the patch menu, the
	// Online DB would never be recorded as the games' menu, and leaving a game
	// would come back here. Its own way back is the main screen anyway.
	last_menu_id[MENU_ONLINE_DB] = MENU_MAIN_SCREEN;
}

static void doPatchMenu(void)
{
	// Check the pads.
	if (updatePadSelection(list_count(selected_entry->codes)))
		(void)0;

	else if (dcPadGetButtonPressed(CONT_B))
	{
		SetMenu(last_menu_id[MENU_PATCHES]);
		return;
	}
	else if (dcPadGetButtonPressed(CONT_A))
	{
		selected_centry = list_get_item(selected_entry->codes, menu_sel);

		if (selected_centry->type != PATCH_NULL && !(selected_centry->flags & APOLLO_CODE_FLAG_DISABLED))
			selected_centry->activated = !selected_centry->activated;

		if (selected_centry->type == PATCH_COMMAND)
			execCodeCommand(selected_centry, selected_centry->codes);

		// "LAN Save Sharing: Connect to a host" picked a host: browse it in the save database menu
		if (lan_connect_request)
		{
			lan_connect_request = 0;
			openLanHost();
			return;
		}

		// a deleted save has nothing left to show: go back to the list, which reloads it.
		// Leaving frees selected_entry and its codes, so return right away
		if (selected_centry->codes[0] == CMD_DELETE_SAVE && (selected_entry->flags & SAVE_FLAG_UPDATED))
		{
			SetMenu(last_menu_id[MENU_PATCHES]);
			return;
		}

		if (selected_centry->activated)
		{
			// Only activate Required codes if a cheat is selected
			if (selected_centry->type == PATCH_GAMEGENIE || selected_centry->type == PATCH_BSD)
			{
				code_entry_t* code;
				list_node_t* node;

				for (node = list_head(selected_entry->codes); (code = list_get(node)); node = list_next(node))
					if (wildcard_match_icase(code->name, "*(REQUIRED)*") && code->options_count == 0 &&
						!(code->flags & APOLLO_CODE_FLAG_DISABLED))
						code->activated = 1;
			}
			/*
			if (!selected_centry->options)
			{
				int size;
				selected_entry->codes[menu_sel].options = ReadOptions(selected_entry->codes[menu_sel], &size);
				selected_entry->codes[menu_sel].options_count = size;
			}
			*/
			
			if (selected_centry->options)
			{
				option_index = 0;
				SetMenu(MENU_CODE_OPTIONS);
				return;
			}

			if (selected_centry->codes[0] == CMD_VIEW_RAW_PATCH)
			{
				selected_centry->activated = 0;
				selected_centry = LoadRawPatch();
				SetMenu(MENU_SAVE_DETAILS);
				return;
			}

			if (selected_centry->codes[0] == CMD_VIEW_DETAILS)
			{
				selected_centry->activated = 0;
				selected_centry = LoadSaveDetails();
				SetMenu(MENU_SAVE_DETAILS);
				return;
			}
		}
	}
	else if (dcPadGetButtonPressed(CONT_Y))
	{
		selected_centry = list_get_item(selected_entry->codes, menu_sel);

		if (selected_entry->flags & SAVE_FLAG_ONLINE)
		{
			selected_centry = LoadOnlineSaveDetails();
			SetMenu(MENU_SAVE_DETAILS);
			return;
		}

		if (selected_centry->type == PATCH_GAMEGENIE || selected_centry->type == PATCH_BSD ||
			selected_centry->type == PATCH_TROP_LOCK || selected_centry->type == PATCH_TROP_UNLOCK)
		{
			SetMenu(MENU_PATCH_VIEW);
			return;
		}
	}
	
	Draw_CheatsMenu_Selection(menu_sel, 0xFFFFFFFF);
}

// Resets new frame
void drawScene(void)
{
	switch (menu_id)
	{
		case MENU_MAIN_SCREEN:
			doMainMenu();
			break;

		case MENU_VMC_SAVES: //VMC Menu
			doSaveMenu(&vmc_saves);
			break;

		case MENU_EXT_SAVES: //USB Saves Menu
			doSaveMenu(&usb_saves);
			break;

		case MENU_VMU_SAVES: //HDD Saves Menu
			doSaveMenu(&hdd_saves);
			break;

		case MENU_ONLINE_DB: //Online Cheats Menu
			doSaveMenu(&online_saves);
			break;

		case MENU_FTP_SAVES: //FTP Server Menu
			doSaveMenu(&ftp_saves);
			break;

		case MENU_CREDITS: //About Menu
			doAboutMenu();
			break;

		case MENU_SETTINGS: //Options Menu
			doOptionsMenu();
			break;

		case MENU_USER_BACKUP: //User Backup Menu
			doSaveMenu(&user_backup);
			break;

		case MENU_PATCHES: //Cheats Selection Menu
			doPatchMenu();
			break;

		case MENU_PATCH_VIEW: //Cheat View Menu
			doPatchViewMenu();
			break;

		case MENU_CODE_OPTIONS: //Cheat Option Menu
			doCodeOptionsMenu();
			break;

		case MENU_SAVE_DETAILS: //Save Details Menu
			doSaveDetailsMenu();
			break;

		case MENU_HEX_EDITOR: //Hex Editor Menu
			doHexEditor();
			break;
	}
}
