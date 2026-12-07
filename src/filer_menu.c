#include "filer_menu.h"

static const unsigned char hide_when_disabled[NUM_MENU] = {
	[CREATE_ARCHIVE] = 1, [IMPORT_SAVE] = 1, [NEWICON] = 1,
	[OPEN_TEXTEDITOR] = 1, [MOUNTVMC0] = 1, [MOUNTVMC1] = 1,
	[LAUNCH_ELF_ARGS] = 1, [TIMEMANIP_CUSTOM] = 1, [TITLE_CFG] = 1, [EXPORT_PS1] = 1
};

int filerMenuVisible(int command, const char enable[NUM_MENU])
{
	if (command < 0 || command >= NUM_MENU)
		return 0;
	return enable[command] || !hide_when_disabled[command];
}
