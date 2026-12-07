//---------------------------------------------------------------------------
// File name:   config_network.c
//---------------------------------------------------------------------------
#include "config_private.h"
#include <stdlib.h>

/* Write an immutable first line while preserving the existing tail.
 * A failed read must not turn a settings update into a truncated file. */
int configWriteNetworkSnapshot(const char *target_path, const char *firstline)
{
	char path[MAX_PATH];
	char *old = NULL;
	int fd, size = 0, skip = 0, ret = -1, close_ret;
	int first_size = strlen(firstline);
	if (target_path == NULL || !target_path[0] || genFixPath(target_path, path) < 0)
		return -1;
	fd = genOpen(path, FIO_O_RDONLY);
	if (fd >= 0) {
		size = genLseek(fd, 0, SEEK_END);
		if (size < 0 || size > 1024 * 1024) {
			genClose(fd);
			return -1;
		}
		if (size > 0) {
			old = memalign(64, size);
			if (old == NULL || genLseek(fd, 0, SEEK_SET) < 0 || genRead(fd, old, size) != size) {
				genClose(fd);
				free(old);
				return -1;
			}
			while (skip < size && old[skip] != '\r' && old[skip] != '\n')
				skip++;
			while (skip < size && (old[skip] == '\r' || old[skip] == '\n'))
				skip++;
		}
		if (genClose(fd) < 0) {
			free(old);
			return -1;
		}
	}
	configEnsureSysconfDir(target_path);
	fd = genOpen(path, FIO_O_WRONLY | FIO_O_TRUNC | FIO_O_CREAT);
	if (fd >= 0) {
		if (genWrite(fd, (void *)firstline, first_size) == first_size &&
		    (skip == size || genWrite(fd, old + skip, size - skip) == size - skip))
			ret = 0;
		close_ret = genClose(fd);
		if (close_ret < 0)
			ret = -1;
	}
	free(old);
	return ret;
}
