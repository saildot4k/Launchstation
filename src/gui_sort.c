#include "gui_sort.h"

int hddPartitionPriority(const char *name)
{
	static const char *const first[] = {"__mbr", "__net", "__system", "__sysconf", "__common"};
	int i, count = (int)(sizeof(first) / sizeof(first[0]));

	for (i = 0; i < count; i++) {
		if (!stricmp(name, first[i]))
			return i;
	}
	return count;
}
