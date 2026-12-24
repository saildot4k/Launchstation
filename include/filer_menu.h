#ifndef FILER_MENU_H
#define FILER_MENU_H
/* File Browser action identifiers. */
enum {
	COPY,
	CUT,
	PASTE,
	CREATE_ARCHIVE,
	DELETE,
	RENAME,
	NEWDIR,
	NEWICON,
	MOUNTVMC0,
	MOUNTVMC1,
	GETSIZE,
	OPEN_TEXTEDITOR,
	LAUNCH_ELF_ARGS,
	TIMEMANIP_CUSTOM,
	TITLE_CFG,
	IMPORT_SAVE,
	EXPORT_PS1,
	NUM_MENU
};
/* Omit unavailable optional actions and show core disabled operations. */
int filerMenuVisible(int command, const char enable[NUM_MENU]);
#endif
