/* Fault-injected driver/socket contracts for the production FTP server. */
#include "FtpClient.h"
#include "FtpControl.h"
#include "FtpMessages.h"
#include "FtpServer.h"
#include <assert.h>
#define MAX_NODES 64
#define PAYLOAD_SIZE 100003
#define MAX_SOCKETS 48

typedef struct {
	iop_device_t *device;
	int unit, dir;
	char path[256];
	unsigned char *data;
	size_t size;
	u64 reported_size;
} Node;
typedef struct {
	int used, index;
	Node *node;
	size_t position;
} Handle;
typedef struct {
	unsigned char input[PAYLOAD_SIZE + 1024], output[PAYLOAD_SIZE + 4096];
	int size, pos, out, closed, read_cap, write_cap, read_error, write_error;
} Socket;
static Node nodes[MAX_NODES];
static int node_count;
static Handle handles[32];
static int open_count, close_count, rename_calls, truncations;
static int write_cap, read_cap, write_error, read_error, dir_error, close_error, seek_error;
static int dir_calls, dir_fail_on, mount_calls, unmount_calls;
static char mounted_sources[FS_PFS_UNITS][40];
static Socket sockets[MAX_SOCKETS];
static int next_socket = 30, connect_error;
static iop_device_t *devices[FS_IOMANX_DEVICES];
static iop_device_t usb, mass, mc, mmce, pfs, duplicate_usb, ata;
static unsigned char payload[PAYLOAD_SIZE];
static sceCdCLOCK rtc;
static int rtc_ok = 1, interrupts_disabled;
int CpuSuspendIntr(int *state)
{
	*state = interrupts_disabled;
	interrupts_disabled = 1;
	return 0;
}
int CpuResumeIntr(int state)
{
	interrupts_disabled = state;
	return 0;
}
int lwip_shutdown(int fd, int how)
{
	(void)how;
	assert(!interrupts_disabled);
	sockets[fd].write_error = EPIPE;
	sockets[fd].read_error = ECONNRESET;
	return 0;
}
static Node *find(iop_device_t *device, int unit, const char *path)
{
	for (int i = 0; i < node_count; i++)
		if (nodes[i].device == device && nodes[i].unit == unit && !strcmp(nodes[i].path, path))
			return &nodes[i];
	return NULL;
}
static Node *add(iop_device_t *device, int unit, const char *path, int dir, const void *data, size_t size)
{
	assert(node_count < MAX_NODES);
	Node *n = &nodes[node_count++];
	memset(n, 0, sizeof(*n));
	n->device = device;
	n->unit = unit;
	n->dir = dir;
	strcpy(n->path, path);
	n->data = calloc(PAYLOAD_SIZE + 1024, 1);
	assert(n->data);
	if (size)
		memcpy(n->data, data, size);
	n->size = n->reported_size = size;
	return n;
}
static Handle *allocate(Node *node)
{
	for (unsigned i = 0; i < sizeof(handles) / sizeof(handles[0]); i++)
		if (!handles[i].used) {
			handles[i] = (Handle){.used = 1, .node = node};
			open_count++;
			return &handles[i];
		}
	assert(0);
	return NULL;
}
static int drv_open(iop_file_t *f, const char *name, int flags, int mode)
{
	(void)mode;
	Node *n = find(f->device, f->unit, name);
	if (!n && (flags & O_CREAT))
		n = add(f->device, f->unit, name, 0, NULL, 0);
	if (!n)
		return -ENOENT;
	if (n->dir)
		return -EISDIR;
	if (flags & O_TRUNC) {
		n->size = n->reported_size = 0;
		truncations++;
	}
	f->privdata = allocate(n);
	return 0;
}
static int drv_close(iop_file_t *f)
{
	Handle *h = f->privdata;
	assert(h && h->used);
	h->used = 0;
	f->privdata = NULL;
	close_count++;
	return close_error ? -EIO : 0;
}
static int drv_read(iop_file_t *f, void *data, int length)
{
	Handle *h = f->privdata;
	assert(h && h->used);
	if (read_error)
		return read_error;
	if (length > read_cap)
		length = read_cap;
	if ((size_t)length > h->node->size - h->position)
		length = h->node->size - h->position;
	memcpy(data, h->node->data + h->position, length);
	h->position += length;
	return length;
}
static int drv_write(iop_file_t *f, void *data, int length)
{
	Handle *h = f->privdata;
	assert(h && h->used);
	if (write_error)
		return write_error;
	if (length > write_cap)
		length = write_cap;
	assert(h->position + length <= PAYLOAD_SIZE + 1024);
	memcpy(h->node->data + h->position, data, length);
	h->position += length;
	if (h->position > h->node->size)
		h->node->size = h->node->reported_size = h->position;
	return length;
}
static s64 drv_seek64(iop_file_t *f, s64 offset, int whence)
{
	Handle *h = f->privdata;
	assert(h && h->used);
	if (seek_error)
		return -EIO;
	s64 position = offset + (whence == SEEK_END	  ? (s64)h->node->reported_size
							 : whence == SEEK_CUR ? (s64)h->position
												  : 0);
	if (position < 0)
		return -EINVAL;
	h->position = position;
	return position;
}
static int drv_seek(iop_file_t *f, int offset, int whence)
{
	return drv_seek64(f, offset, whence);
}
static int mc_not_ready, usb_not_ready;
static int drv_dopen(iop_file_t *f, const char *name)
{
	if (!f->unit && !strcmp(name, "/")) {
		if (f->device == &mc && mc_not_ready > 0) {
			mc_not_ready--;
			return -EIO;
		}
		if (f->device == &usb && usb_not_ready > 0) {
			usb_not_ready--;
			return -ENODEV;
		}
	}
	Node *n = find(f->device, f->unit, name);
	if (!n || !n->dir)
		return -ENOENT;
	f->privdata = allocate(n);
	return 0;
}
static void metadata(iox_stat_t *s, Node *n)
{
	memset(s, 0, sizeof(*s));
	s->mode = (n->device->type & IOP_DT_FSEXT) ? (n->dir ? FIO_S_IFDIR : FIO_S_IFREG) | (0777)
											   : (n->dir ? FIO_SO_IFDIR : FIO_SO_IFREG) | 7;
	s->size = n->reported_size;
	s->hisize = n->reported_size >> 32;
	if (!strcmp(n->device->name, "hdd")) {
		s->mode = n->dir ? 0x0100 : 0x0040;
		s->attr = 0;
	}
	s->mtime[4] = 31;
	s->mtime[5] = 10;
	s->mtime[6] = 0xea;
	s->mtime[7] = 7;
}
static int drv_stat(iop_file_t *f, const char *name, iox_stat_t *s)
{
	char path[258];
	if (!strcmp(f->device->name, "hdd") && name[0] != '/') {
		snprintf(path, sizeof(path), "/%s", name);
		name = path;
	}
	Node *n = find(f->device, f->unit, name);
	if (!n)
		return -ENOENT;
	metadata(s, n);
	return 0;
}
static int drv_dread(iop_file_t *f, iox_dirent_t *entry)
{
	Handle *h = f->privdata;
	assert(h && h->used);
	if (dir_error)
		return dir_error;
	if (++dir_calls == dir_fail_on)
		return -EIO;
	while (h->index < node_count) {
		Node *n = &nodes[h->index++];
		const char *leaf;
		size_t parent = strlen(h->node->path);
		if (n == h->node || n->device != f->device || n->unit != f->unit)
			continue;
		if (parent == 1) {
			leaf = n->path + 1;
		} else {
			if (strncmp(n->path, h->node->path, parent) || n->path[parent] != '/')
				continue;
			leaf = n->path + parent + 1;
		}
		if (strchr(leaf, '/'))
			continue;
		if (f->device->type & IOP_DT_FSEXT) {
			memset(entry, 0, sizeof(*entry));
			strcpy(entry->name, leaf);
			metadata(&entry->stat, n);
		} else {
			io_dirent_t *old = (io_dirent_t *)entry;
			iox_stat_t s;
			memset(old, 0, sizeof(*old));
			strcpy(old->name, leaf);
			metadata(&s, n);
			old->stat.mode = s.mode;
			old->stat.size = s.size;
			old->stat.hisize = s.hisize;
			memcpy(old->stat.mtime, s.mtime, 8);
		}
		return 1;
	}
	return 0;
}
static int drv_rename(iop_file_t *f, const char *old, const char *newname)
{
	rename_calls++;
	Node *n = find(f->device, f->unit, old);
	if (!n)
		return -ENOENT;
	if (find(f->device, f->unit, newname))
		return -EEXIST;
	strcpy(n->path, newname);
	return 0;
}
static int drv_remove(iop_file_t *file, const char *name)
{
	Node *node = find(file->device, file->unit, name);
	if (!node)
		return -ENOENT;
	if (node->dir)
		return -EISDIR;
	node->device = NULL;
	return 0;
}
static int drv_mkdir(iop_file_t *file, const char *name, int mode)
{
	(void)mode;
	if (find(file->device, file->unit, name))
		return -EEXIST;
	add(file->device, file->unit, name, 1, NULL, 0);
	return 0;
}
static int drv_rmdir(iop_file_t *file, const char *name)
{
	Node *node = find(file->device, file->unit, name);
	if (!node || !node->dir)
		return -ENOENT;
	for (int i = 0; i < node_count; i++)
		if (nodes[i].device == file->device && nodes[i].unit == file->unit &&
			!strncmp(nodes[i].path, name, strlen(name)) && nodes[i].path[strlen(name)] == '/')
			return -ENOTEMPTY;
	node->device = NULL;
	return 0;
}
static int drv_mount(iop_file_t *f, const char *fs, const char *dev, int flags, void *arg, int len)
{
	(void)f;
	(void)fs;
	mount_calls++;
	strcpy(mounted_sources[f->unit], dev);
	(void)flags;
	(void)arg;
	(void)len;
	return 0;
}
static int drv_umount(iop_file_t *f, const char *name)
{
	unmount_calls++;
	for (unsigned i = 0; i < sizeof(handles) / sizeof(handles[0]); i++)
		assert(!handles[i].used || handles[i].node->device != &pfs || handles[i].node->unit != f->unit);
	mounted_sources[f->unit][0] = 0;
	(void)name;
	return 0;
}
static iop_device_ops_t ops = {.remove = drv_remove,
							   .mkdir = drv_mkdir,
							   .rmdir = drv_rmdir,
							   .open = drv_open,
							   .close = drv_close,
							   .read = drv_read,
							   .write = drv_write,
							   .lseek = drv_seek,
							   .dopen = drv_dopen,
							   .dclose = drv_close,
							   .dread = drv_dread,
							   .getstat = drv_stat,
							   .rename = drv_rename,
							   .lseek64 = drv_seek64,
							   .mount = drv_mount,
							   .umount = drv_umount};
iomanX_iop_device_t **iomanX_GetDeviceList(void)
{
	return devices;
}
int sceCdReadClock(sceCdCLOCK *clock)
{
	assert(!interrupts_disabled);
	*clock = rtc;
	return rtc_ok;
}
static unsigned int probe_wait_us;
int DelayThread(unsigned int delay)
{
	probe_wait_us += delay;
	return 0;
}
int ftp_test_send(int fd, void *data, int length, unsigned int flags)
{
	(void)flags;
	Socket *s = &sockets[fd];
	assert(!s->closed);
	if (s->write_error) {
		errno = s->write_error;
		s->write_error = 0;
		return -1;
	}
	if (length > s->write_cap)
		length = s->write_cap;
	assert(s->out + length < (int)sizeof(s->output));
	memcpy(s->output + s->out, data, length);
	s->out += length;
	s->output[s->out] = 0;
	return length;
}
int ftp_test_recv(int fd, void *data, int length, int flags)
{
	(void)flags;
	Socket *s = &sockets[fd];
	if (s->read_error) {
		errno = s->read_error;
		s->read_error = 0;
		return -1;
	}
	if (length > s->read_cap)
		length = s->read_cap;
	if (length > s->size - s->pos)
		length = s->size - s->pos;
	memcpy(data, s->input + s->pos, length);
	s->pos += length;
	return length;
}
int ftp_test_disconnect(int fd)
{
	assert(fd >= 0 && fd < MAX_SOCKETS);
	sockets[fd].closed++;
	return 0;
}
int ftp_test_select(int count, fd_set *r, fd_set *w, fd_set *e, struct timeval *t)
{
	(void)e;
	(void)t;
	int ready = 0;
	for (int fd = 0; fd < count; fd++) {
		if (FD_ISSET(fd, r)) {
			if (sockets[fd].pos < sockets[fd].size || sockets[fd].read_error)
				ready++;
			else
				FD_CLR(fd, r);
		}
		if (FD_ISSET(fd, w))
			ready++;
	}
	return ready;
}
int ftp_test_socket(int family, int type, int protocol)
{
	(void)family;
	(void)type;
	(void)protocol;
	assert(next_socket < MAX_SOCKETS);
	return next_socket++;
}
int ftp_test_connect(int fd, const struct sockaddr *address, socklen_t length)
{
	(void)fd;
	(void)address;
	(void)length;
	if (connect_error) {
		errno = connect_error;
		return -1;
	}
	return 0;
}
int ftp_test_accept(int fd, struct sockaddr *address, socklen_t *length)
{
	(void)fd;
	(void)address;
	(void)length;
	errno = EAGAIN;
	return -1;
}
int ftp_test_bind(int fd, const struct sockaddr *address, socklen_t length)
{
	(void)fd;
	(void)address;
	(void)length;
	return 0;
}
int ftp_test_listen(int fd, int backlog)
{
	(void)fd;
	(void)backlog;
	return 0;
}
int ftp_test_getsockname(int fd, struct sockaddr *address, socklen_t *length)
{
	(void)fd;
	struct sockaddr_in a = {
		.sin_family = AF_INET, .sin_port = htons(12345), .sin_addr.s_addr = htonl(0x7f000001)};
	memcpy(address, &a, sizeof(a));
	*length = sizeof(a);
	return 0;
}
int ftp_test_getsockopt(int fd, int level, int option, void *value, socklen_t *length)
{
	(void)fd;
	(void)level;
	(void)option;
	*(int *)value = connect_error;
	*length = sizeof(int);
	return 0;
}
int ftp_test_setsockopt(int fd, int level, int option, const void *value, socklen_t length)
{
	(void)fd;
	(void)level;
	(void)option;
	(void)value;
	(void)length;
	return 0;
}
static void clear_output(int fd)
{
	sockets[fd].out = 0;
	sockets[fd].output[0] = 0;
}
static int reply(int fd)
{
	return atoi((char *)sockets[fd].output);
}
static void command(FtpClient *c, const char *text)
{
	clear_output(c->m_iControlSocket);
	FtpClient_OnCommand(c, text);
}
static void setup(void)
{
	FileSystem_SetHddEnabled(1);
	FileSystem_SetXfromEnabled(0);
	FileSystem_SetDvrEnabled(0);
	FileSystem_ResetMounts();
	FtpControl_Init(NULL);
	for (int i = 0; i < node_count; i++) {
		free(nodes[i].data);
	}
	memset(nodes, 0, sizeof(nodes));
	node_count = 0;
	memset(handles, 0, sizeof(handles));
	open_count = close_count = rename_calls = truncations = 0;
	write_cap = read_cap = 32768;
	write_error = read_error = dir_error = close_error = seek_error = 0;
	dir_calls = dir_fail_on = mount_calls = unmount_calls = 0;
	memset(mounted_sources, 0, sizeof(mounted_sources));
	memset(sockets, 0, sizeof(sockets));
	for (int i = 0; i < MAX_SOCKETS; i++)
		sockets[i].read_cap = sockets[i].write_cap = 32768;
	memset(devices, 0, sizeof(devices));
	usb = (iop_device_t){.name = "usb", .type = IOP_DT_FS | IOP_DT_FSEXT, .ops = &ops};
	mass = (iop_device_t){.name = "mass", .type = IOP_DT_FS | IOP_DT_FSEXT, .ops = &ops};
	mc = (iop_device_t){.name = "mc", .type = IOP_DT_FS, .ops = &ops};
	mmce = (iop_device_t){.name = "mmce", .type = IOP_DT_FS | IOP_DT_FSEXT, .ops = &ops};
	pfs = (iop_device_t){.name = "pfs", .type = IOP_DT_FS | IOP_DT_FSEXT, .ops = &ops};
	ata = (iop_device_t){.name = "ata", .type = IOP_DT_FS | IOP_DT_FSEXT, .ops = &ops};
	duplicate_usb = usb;
	devices[0] = &mass;
	devices[2] = &usb;
	devices[3] = &usb;
	devices[4] = &duplicate_usb;
	devices[6] = &mc;
	devices[9] = &mmce;
	devices[14] = &ata;
	devices[31] = &pfs;
	add(&usb, 0, "/", 1, NULL, 0);
	add(&usb, 1, "/", 1, NULL, 0);
	add(&usb, 0, "/folder", 1, NULL, 0);
	add(&usb, 0, "/file.elf", 0, payload, sizeof(payload));
	add(&usb, 0, "/other.elf", 0, payload, 7);
	add(&usb, 1, "/file.elf", 0, payload, 13);
	add(&mc, 0, "/", 1, NULL, 0);
	add(&mc, 0, "/file.elf", 0, payload, 7);
	add(&mmce, 0, "/", 1, NULL, 0);
	add(&mmce, 1, "/", 1, NULL, 0);
	add(&pfs, 0, "/", 1, NULL, 0);
	add(&pfs, 1, "/", 1, NULL, 0);
	add(&pfs, 0, "/file.elf", 0, payload, 7);
	next_socket = 30;
	connect_error = 0;
	rtc = (sceCdCLOCK){.year = 0x26, .month = 0x10, .day = 0x31, .hour = 0x16, .minute = 0x59};
	rtc_ok = 1;
}
static FtpClient *client(FtpServer *server, int fd, const char *cwd)
{
	FtpClient *c = FtpServer_OnClientConnect(server, fd, htonl(0xc0a80114));
	assert(c);
	c->m_eAuthState = AUTHSTATE_VALID;
	assert(FileSystem_ChangeDir(&c->m_kContext, cwd) == 0);
	clear_output(fd);
	return c;
}
static void test_paths_and_listing(void)
{
	setup();
	FSContext ctx;
	FSFileInfo info;
	char path[FS_PATH_MAX];
	FileSystem_Create(&ctx);
	assert(!FileSystem_BuildPath(path, "/usb0/folder/", ".././file.elf") &&
		   !strcmp(path, "/usb0/file.elf"));
	assert(!FileSystem_BuildPath(path, "/", "../../") && !strcmp(path, "/"));
	strcpy(path, "/usb0/folder");
	assert(!FileSystem_BuildPath(path, path, "../other.elf") && !strcmp(path, "/usb0/other.elf"));
	char oversized[FS_PATH_MAX + 1];
	memset(oversized, 'a', sizeof(oversized) - 1);
	oversized[sizeof(oversized) - 1] = 0;
	assert(FileSystem_BuildPath(path, "/", oversized) == -ENAMETOOLONG);
	assert(FileSystem_ScanDevice("usb") == &usb);
	assert(!FileSystem_ScanDevice("usb-extra"));
	assert(!FileSystem_ScanDevice("mass"));
	assert(!FileSystem_OpenDir(&ctx, "/"));
	const char *expected[] = {"mc0", "usb0", "usb1"};
	for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); i++)
		assert(FileSystem_ReadDir(&ctx, &info) == 1 && !strcmp(info.m_Name, expected[i]) &&
			   info.m_eType == FT_DIRECTORY);
	assert(FileSystem_ReadDir(&ctx, &info) == 0);
	assert(FileSystem_ReadDir(&ctx, &info) == 0);
	assert(!FileSystem_ChangeDir(&ctx, "/usb0"));
	assert(!FileSystem_ChangeDir(&ctx, "."));
	assert(!strcmp(ctx.m_Path, "/usb0/"));
	assert(FileSystem_ChangeDir(&ctx, "missing") < 0);
	assert(!strcmp(ctx.m_Path, "/usb0/"));
	assert(!FileSystem_ChangeDir(&ctx, ".."));
	assert(!strcmp(ctx.m_Path, "/"));
	assert(!FileSystem_OpenDir(&ctx, "/usb0"));
	int count = 0;
	while (FileSystem_ReadDir(&ctx, &info) > 0)
		count++;
	assert(count == 3);
	dir_error = -EIO;
	assert(FileSystem_ReadDir(&ctx, &info) == -EIO);
	dir_error = 0;
	FileSystem_Close(&ctx);
	assert(open_count == close_count);
	/* Missing unit 0 must not hide unit 1, including legacy USB mass. */
	devices[2] = devices[3] = devices[4] = NULL;
	mass.type = IOP_DT_FS;
	add(&mass, 1, "/", 1, NULL, 0);
	find(&mc, 0, "/")->device = NULL;
	add(&mc, 1, "/", 1, NULL, 0);
	assert(FileSystem_ScanDevice("usb") == &mass);
	assert(!FileSystem_OpenDir(&ctx, "/"));
	assert(FileSystem_ReadDir(&ctx, &info) == 1 && !strcmp(info.m_Name, "mc1"));
	assert(FileSystem_ReadDir(&ctx, &info) == 1 && !strcmp(info.m_Name, "usb1"));
	assert(FileSystem_ReadDir(&ctx, &info) == 0);
	assert(!FileSystem_OpenDir(&ctx, "/usb1"));
	assert(ctx.m_kFile.device == &mass && ctx.m_kFile.unit == 1);
	FileSystem_Close(&ctx);
	assert(open_count == close_count);
	puts("PASS: sparse device discovery, duplicate drivers, usb-only namespace, unit probing, paths and "
		 "directory errors");
}
static void test_hdd_listing(void)
{
	setup();
	iop_device_t hdd = {.name = "hdd", .type = IOP_DT_BLOCK | IOP_DT_FSEXT, .ops = &ops};
	devices[16] = &hdd;
	add(&hdd, 0, "/", 1, NULL, 0);
	add(&hdd, 0, "/not-pfs", 0, NULL, 0);
	add(&hdd, 0, "/PP.GAME.PCB", 1, NULL, 0);
	add(&hdd, 0, "/__common", 1, NULL, 0);
	FSContext ctx;
	FSFileInfo info;
	FileSystem_Create(&ctx);
	assert(!FileSystem_OpenDir(&ctx, "/hdd0"));
	dir_calls = 0;
	dir_fail_on = 2;
	assert(FileSystem_ReadDir(&ctx, &info) == -EIO);
	dir_fail_on = 0;
	assert(!FileSystem_OpenDir(&ctx, "/hdd0"));
	assert(FileSystem_ReadDir(&ctx, &info) == 1 && !strcmp(info.m_Name, "__common"));
	assert(FileSystem_ReadDir(&ctx, &info) == 0);
	assert(!FileSystem_ChangeDir(&ctx, "/hdd0/__common/"));
	assert(!strcmp(ctx.m_Path, "/hdd0/__common/"));
	FileSystem_Close(&ctx);
	assert(open_count == close_count);
	puts("PASS: HDD partition filtering terminates on errors and CWD preserves virtual partition paths");
}

extern int process_args(FtpServer *server, int argc, char *argv[]);
static void test_model_device_scope(void)
{
	setup();
	FtpServer server;
	FtpServer_Create(&server);
	char *argv[] = {"ps2ftpd", "-anonymous", "-no-hdd"};
	assert(!process_args(&server, 3, argv) && server.m_iAnonymous);
	FileSystem_ResetMounts(); /* Server startup must preserve the argument. */
	iop_device_t hdd = {.name = "hdd", .type = IOP_DT_BLOCK | IOP_DT_FSEXT, .ops = &ops};
	devices[16] = &hdd;
	add(&hdd, 0, "/", 1, NULL, 0);
	add(&ata, 0, "/", 1, NULL, 0);
	FSContext ctx;
	FSFileInfo info;
	FileSystem_Create(&ctx);
	assert(!FileSystem_OpenDir(&ctx, "/"));
	assert(FileSystem_ReadDir(&ctx, &info) == 1 && !strcmp(info.m_Name, "mc0"));
	assert(FileSystem_ReadDir(&ctx, &info) == 1 && !strcmp(info.m_Name, "usb0"));
	assert(FileSystem_ReadDir(&ctx, &info) == 1 && !strcmp(info.m_Name, "usb1"));
	assert(FileSystem_ReadDir(&ctx, &info) == 0);
	/* Even a registered driver cannot bypass the startup capability mask. */
	assert(FileSystem_OpenDir(&ctx, "/ata0") < 0);
	assert(FileSystem_OpenDir(&ctx, "/hdd0") < 0);
	assert(FileSystem_OpenFile(&ctx, "/ata0/target.bin", FM_WRITE, 0) < 0);
	assert(FileSystem_GetFileSize(&ctx, "/ata0/target.bin") < 0);
	assert(FileSystem_CreateDir(&ctx, "/hdd0/new") < 0);
	assert(!mount_calls && !truncations);
	assert(!FileSystem_OpenDir(&ctx, "/mc0"));
	FileSystem_Close(&ctx);
	assert(!FileSystem_OpenFile(&ctx, "/usb0/file.elf", FM_READ, 0));
	FileSystem_Close(&ctx);
	assert(open_count == close_count);
	FileSystem_SetHddEnabled(1);
	assert(!process_args(&server, 2, argv));
	assert(!FileSystem_OpenDir(&ctx, "/"));
	int count = 0;
	while (FileSystem_ReadDir(&ctx, &info) > 0)
		count++;
	assert(count == 5);
	FileSystem_Close(&ctx);
	FtpServer_Destroy(&server);
	puts("PASS: no-HDD startup argument hides HDD/ATA, rejects direct paths, and preserves MC/USB access");
}
static void test_ftp_scope(void)
{
	setup();
	FSContext ctx;
	FileSystem_Create(&ctx);
	const char *denied[] = {
		"/pfs0/file.elf", "/mass0/file.elf", "/mmce0/file.elf", "/mx4sio0/file.elf",
		"/usb2/file.elf", "/usb10/file.elf", "/mc2/file.elf", "/ata1/file.elf",
		"/hdd1/__common/file.elf", "/usb00/file.elf", "/mc01/file.elf", "/usb0-extra/file.elf",
		"/mc", "/usb", "/hdd", "/ata", "/mc/0/file.elf", "/mc/1/file.elf",
		"/usb/0/file.elf", "/usb/1/file.elf", "/hdd/0/__common/file.elf", "/ata/0/file.elf",
	};
	int opens = open_count;
	for (unsigned i = 0; i < sizeof(denied) / sizeof(denied[0]); i++) {
		FSRename rename;
		assert(FileSystem_OpenDir(&ctx, denied[i]) < 0);
		assert(FileSystem_OpenFile(&ctx, denied[i], FM_READ, 0) < 0);
		assert(FileSystem_OpenFile(&ctx, denied[i], FM_WRITE, 0) < 0);
		assert(FileSystem_GetFileSize(&ctx, denied[i]) < 0);
		assert(FileSystem_DeleteFile(&ctx, denied[i]) < 0);
		assert(FileSystem_CreateDir(&ctx, denied[i]) < 0);
		assert(FileSystem_DeleteDir(&ctx, denied[i]) < 0);
		assert(FileSystem_PrepareRename(&ctx, denied[i], &rename) < 0);
	}
	assert(open_count == opens && !truncations && !rename_calls);
	/* Resolving .. must not turn a forbidden family into a driver prefix. */
	assert(FileSystem_OpenFile(&ctx, "/usb0/../mmce0/file.elf", FM_WRITE, 0) < 0);
	assert(FileSystem_DeleteFile(&ctx, "/") < 0 && FileSystem_CreateDir(&ctx, "/mc") < 0);
	assert(FileSystem_DeleteDir(&ctx, "/usb0") < 0);
	add(&ata, 0, "/", 1, NULL, 0);
	add(&ata, 0, "/ata.txt", 0, payload, 17);
	assert(!FileSystem_OpenFile(&ctx, "/ata0/ata.txt", FM_READ, 0));
	char value[17];
	assert(FileSystem_ReadFile(&ctx, value, 17) == 17 && !memcmp(value, payload, 17));
	FileSystem_Close(&ctx);
	assert(open_count == close_count);
	puts("PASS: fixed FTP scope enforced for listing, reads, writes, stat, rename and deletion");
}
static void test_hdd_mount_ownership(void)
{
	setup();
	iop_device_t hdd = {.name = "hdd", .type = IOP_DT_BLOCK | IOP_DT_FSEXT, .ops = &ops};
	devices[16] = &hdd;
	add(&hdd, 0, "/", 1, NULL, 0);
	const char *names[] = {"__common", "DATA1", "DATA2", "DATA3", "DATA4"};
	FSContext contexts[5];
	char path[80];
	for (int i = 0; i < 5; i++) {
		snprintf(path, sizeof(path), "/%s", names[i]);
		add(&hdd, 0, path, 1, NULL, 0);
		FileSystem_Create(&contexts[i]);
		if (i < 4) {
			if (i >= 2)
				add(&pfs, i, "/", 1, NULL, 0);
			if (i > 0)
				add(&pfs, i, "/file.elf", 0, payload, 7 + i);
		}
	}
	for (int i = 0; i < 4; i++) {
		snprintf(path, sizeof(path), "/hdd0/%s/file.elf", names[i]);
		assert(!FileSystem_OpenFile(&contexts[i], path, FM_READ, 0));
		assert(contexts[i].m_kFile.unit == i);
	}
	assert(mount_calls == 4 && !unmount_calls);
	assert(FileSystem_OpenFile(&contexts[4], "/hdd0/DATA4/file.elf", FM_READ, 0) < 0);
	assert(mount_calls == 4 && !unmount_calls);
	FileSystem_Close(&contexts[1]);
	assert(!FileSystem_OpenFile(&contexts[4], "/hdd0/DATA4/file.elf", FM_READ, 0));
	assert(contexts[4].m_kFile.unit == 1 && unmount_calls == 1 && mount_calls == 5);
	assert(!strcmp(mounted_sources[0], "hdd0:__common") && !strcmp(mounted_sources[1], "hdd0:DATA4"));
	char byte;
	assert(FileSystem_ReadFile(&contexts[0], &byte, 1) == 1 && byte == (char)payload[0]);
	for (int i = 0; i < 5; i++)
		FileSystem_Close(&contexts[i]);
	assert(!FileSystem_ChangeDir(&contexts[0], "/hdd0/__common"));
	assert(!strcmp(contexts[0].m_Path, "/hdd0/__common/"));
	assert(!FileSystem_ChangeDir(&contexts[0], "..") && !strcmp(contexts[0].m_Path, "/hdd0/"));
	FSRename root_rename;
	assert(FileSystem_PrepareRename(&contexts[0], "__common", &root_rename) < 0);
	assert(FileSystem_DeleteDir(&contexts[0], "__common") < 0);
	assert(FileSystem_OpenFile(&contexts[0], "__common", FM_WRITE, 0) < 0);
	FileSystem_Close(&contexts[0]);
	assert(!FileSystem_CreateDir(&contexts[0], "__common/newdir") && contexts[0].m_iMount == -1);
	assert(!FileSystem_DeleteDir(&contexts[0], "__common/newdir") && contexts[0].m_iMount == -1);
	FSRename rename;
	assert(!FileSystem_PrepareRename(&contexts[0], "__common/file.elf", &rename));
	assert(!FileSystem_Rename(&contexts[0], &rename, "__common/renamed.elf") && contexts[0].m_iMount == -1);
	assert(!FileSystem_DeleteFile(&contexts[0], "__common/renamed.elf") && contexts[0].m_iMount == -1);
	FileSystem_UnmountAll();
	assert(open_count == close_count && unmount_calls == 5);
	puts("PASS: virtual HDD paths, four pinned mounts, safe eviction, parent navigation and partition "
		 "protection");
}
static void test_renames(void)
{
	setup();
	FtpServer s;
	FtpServer_Create(&s);
	FtpClient *a = client(&s, 10, "/usb0"), *b = client(&s, 11, "/usb0");
	command(a, "RNFR file.elf");
	assert(reply(10) == 350);
	assert(!a->m_kContext.m_iOpen);
	command(b, "PWD");
	command(b, "PASV");
	command(b, "SIZE other.elf");
	command(b, "RNFR other.elf");
	assert(reply(11) == 350);
	command(a, "RNTO moved.elf");
	assert(reply(10) == 250);
	assert(find(&usb, 0, "/moved.elf") && !find(&usb, 0, "/file.elf"));
	command(b, "RNTO renamed.elf");
	assert(reply(11) == 250 && find(&usb, 0, "/renamed.elf"));
	command(a, "RNTO stale.elf");
	assert(reply(10) == 503);
	command(a, "RNFR moved.elf");
	command(a, "RNTO /usb1/wrong.elf");
	assert(reply(10) == 550);
	assert(find(&usb, 0, "/moved.elf") && !find(&usb, 1, "/wrong.elf"));
	assert(find(&usb, 1, "/file.elf")->size == 13);
	command(a, "RNFR moved.elf");
	command(a, "RNTO /mmce/0/wrong.elf");
	assert(reply(10) == 550 && !find(&mmce, 0, "/wrong.elf"));
	command(a, "RNFR moved.elf");
	command(a, "NOOP");
	command(a, "RNTO cancelled.elf");
	assert(reply(10) == 503);
	command(a, "RNFR missing.elf");
	assert(reply(10) == 550 && !a->m_Rename.path[0]);
	command(a, "CWD /mc0");
	command(a, "RNFR file.elf");
	assert(reply(10) == 502 && !a->m_Rename.path[0]);
	command(a, "CWD /usb0");
	command(a, "RNFR folder");
	assert(reply(10) == 350);
	command(a, "RNTO new-folder");
	assert(reply(10) == 250 && find(&usb, 0, "/new-folder"));
	command(a, "CWD /pfs/0");
	assert(reply(10) == 550);
	FtpServer_Destroy(&s);
	assert(open_count == close_count);
	puts("PASS: interleaved rename sources, sequencing, folders, cross-device rejection and hidden PFS "
		 "generations");
}
static void start_data(FtpClient *c, int fd, DataAction action)
{
	c->m_iDataSocket = fd;
	c->m_eDataAction = action;
	c->m_uiDataBufferSize = 32768;
	c->m_eConnState = CONNSTATE_RUNNING;
	c->m_eDataMode = action == DATAACTION_STOR ? DATAMODE_READ : DATAMODE_WRITE;
	clear_output(c->m_iControlSocket);
}
/* A FileZilla-style passive LIST after CWD, using the production handlers. */
static void passive_listing_command(FtpClient *c, int data_fd, const char *request)
{
	command(c, "PASV");
	assert(reply(c->m_iControlSocket) == 227);
	/* Model the accepted data socket; socket acceptance itself is tested live. */
	ftp_test_disconnect(c->m_iDataSocket);
	c->m_iDataSocket = data_fd;
	c->m_eConnState = CONNSTATE_RUNNING;
	clear_output(data_fd);
	sockets[data_fd].closed = 0;
	sockets[data_fd].write_cap = 7;
	command(c, request);
	assert(reply(c->m_iControlSocket) == 150);
	clear_output(c->m_iControlSocket);
	int steps = 0;
	while (c->m_iDataSocket >= 0) {
		assert(++steps < MAX_NODES);
		FtpClient_OnDataWrite(c);
	}
	assert(reply(c->m_iControlSocket) == 226 && !c->m_kContext.m_iOpen);
}
static void passive_listing(FtpClient *c, int data_fd)
{
	passive_listing_command(c, data_fd, "LIST");
}

static void test_initial_listing(void)
{
	setup();
	FtpServer server;
	FtpServer_Create(&server);
	FtpClient *c = client(&server, 10, "/");
	probe_wait_us = 0;
	mc_not_ready = 1;
	usb_not_ready = 2;
	passive_listing(c, 20);
	const char *listing = (char *)sockets[20].output;
	assert(strstr(listing, " mc0\r\n") && strstr(listing, " usb0\r\n"));
	assert(!strstr(listing, " mc1\r\n"));
	/* One MC0 retry, two empty MC1 retries, two USB0 retries. */
	assert(probe_wait_us == 250000);
	probe_wait_us = 0;
	passive_listing_command(c, 21, "NLST -al /");
	assert(!strcmp((char *)sockets[21].output, "mc0\r\nusb0\r\nusb1\r\n"));
	passive_listing_command(c, 22, "LIST -a");
	assert(!strcmp(listing, (char *)sockets[22].output));
	find(&mc, 0, "/")->device = NULL;
	find(&usb, 0, "/")->device = NULL;
	passive_listing_command(c, 23, "NLST /");
	assert(!strcmp((char *)sockets[23].output, "usb1\r\n"));
	FtpServer_Destroy(&server);
	assert(!probe_wait_us && open_count == close_count);
	puts("PASS: initial FTP listing retries settling cards and USB, handles listing flags and detects removal");
}

static void test_denied_commands(void)
{
	setup();
	FtpServer server;
	FtpServer_Create(&server);
	FtpClient *c = client(&server, 10, "/usb0");
	command(c, "PASV");
	assert(reply(10) == 227);
	command(c, "LIST /mmce/0");
	assert(reply(10) == 550 && c->m_iDataSocket < 0 && c->m_eDataAction == DATAACTION_NONE);
	command(c, "SITE MNT /pfs/0 hdd0:__common");
	assert(reply(10) == 502 && !mount_calls);
	command(c, "CWD /ata1");
	assert(reply(10) == 550 && !strcmp(c->m_kContext.m_Path, "/usb0/"));
	command(c, "PASV");
	assert(reply(10) == 227);
	command(c, "LIST /usb/0");
	assert(reply(10) == 550 && c->m_iDataSocket < 0 && c->m_eDataAction == DATAACTION_NONE);
	command(c, "CWD /mc/0");
	assert(reply(10) == 550 && !strcmp(c->m_kContext.m_Path, "/usb0/"));
	FtpServer_Destroy(&server);
	assert(open_count == close_count);
	puts("PASS: denied absolute LIST and SITE cannot leave data actions armed or bypass the FTP scope");
}
static void test_memory_card_browsing(void)
{
	for (int extended = 0; extended <= 1; extended++) {
		setup();
		if (extended)
			mc.type |= IOP_DT_FSEXT;
		add(&mc, 0, "/APP_LAUNCHSTATION", 1, NULL, 0);
		add(&mc, 0, "/APP_LAUNCHSTATION/LAUNCHSTATION.ELF", 0, payload, 23);
		add(&mc, 1, "/", 1, NULL, 0);
		add(&mc, 1, "/other card.txt", 0, payload, 13);
		FtpServer server;
		FtpServer_Create(&server);
		FtpClient *first = client(&server, 10, "/"), *second = client(&server, 11, "/");
		command(first, "TYPE I");
		assert(reply(10) == 200);
		passive_listing(first, 20);
		assert(strstr((char *)sockets[20].output, " mc0\r\n") &&
			   strstr((char *)sockets[20].output, " mc1\r\n") &&
			   strstr((char *)sockets[20].output, " usb0\r\n") &&
			   strstr((char *)sockets[20].output, " usb1\r\n") &&
			   !strstr((char *)sockets[20].output, " mc\r\n"));
		command(first, "CWD mc0");
		assert(reply(10) == 250);
		command(second, "CWD /mc1");
		assert(reply(11) == 250);
		passive_listing(first, 21);
		assert(strstr((char *)sockets[21].output, " APP_LAUNCHSTATION\r\n") &&
			   strstr((char *)sockets[21].output, " file.elf\r\n") &&
			   !strstr((char *)sockets[21].output, " other card.txt\r\n"));
		passive_listing(second, 22);
		assert(strstr((char *)sockets[22].output, " other card.txt\r\n") &&
			   !strstr((char *)sockets[22].output, " file.elf\r\n"));
		command(first, "CWD APP_LAUNCHSTATION");
		assert(reply(10) == 250);
		passive_listing(first, 23);
		assert(strstr((char *)sockets[23].output, " LAUNCHSTATION.ELF\r\n"));
		command(first, "PWD");
		assert(strstr((char *)sockets[10].output, "/mc0/APP_LAUNCHSTATION/"));
		command(first, "SIZE LAUNCHSTATION.ELF");
		assert(!strcmp((char *)sockets[10].output, "213 23\r\n"));
		assert(!FileSystem_OpenFile(&first->m_kContext, "LAUNCHSTATION.ELF", FM_READ, 0));
		start_data(first, 24, DATAACTION_RETR);
		while (first->m_iDataSocket >= 0)
			FtpClient_OnDataWrite(first);
		assert(reply(10) == 226 && sockets[24].out == 23 && !memcmp(sockets[24].output, payload, 23));
		command(first, "CWD /mc0/missing");
		assert(reply(10) == 550 && !strcmp(first->m_kContext.m_Path, "/mc0/APP_LAUNCHSTATION/"));
		command(first, "CDUP");
		assert(reply(10) == 250 && !strcmp(first->m_kContext.m_Path, "/mc0/"));
		command(first, "CDUP");
		assert(reply(10) == 250 && !strcmp(first->m_kContext.m_Path, "/"));
		FtpServer_Destroy(&server);
		assert(open_count == close_count);
	}
	puts("PASS: legacy/extended MC, FileZilla-style passive LIST, two slots/clients, nested CWD and ELF "
		 "download");
}
static void test_desr_storage(void)
{
	setup();
	FtpServer server;
	FtpServer_Create(&server);
	iop_device_t xfrom = {.name = "xfrom", .type = IOP_DT_FS, .ops = &ops};
	iop_device_t dvr = {.name = "dvr_pfs", .type = IOP_DT_FS | IOP_DT_FSEXT, .ops = &ops};
	devices[15] = &xfrom;
	devices[16] = &dvr;
	add(&xfrom, 0, "/", 1, NULL, 0);
	add(&dvr, 1, "/", 1, NULL, 0);
	add(&mc, 1, "/", 1, NULL, 0);
	FtpClient *c = client(&server, 10, "/");
	FSContext *ctx = &c->m_kContext;
	passive_listing(c, 20);
	assert(!strstr((char *)sockets[20].output, "xfrom") && !strstr((char *)sockets[20].output, "dvr"));
	assert(FileSystem_OpenFile(ctx, "/xfrom0/file", FM_WRITE, 0) < 0);
	assert(FileSystem_CreateDir(ctx, "/dvr_hdd0/__xdata/dir") < 0);

	char *argv[] = {"ps2ftpd", "-anonymous", "-dvr", "-xfrom"};
	assert(!process_args(&server, 4, argv));
	FileSystem_ResetMounts();
	passive_listing(c, 21);
	const char *listing = (char *)sockets[21].output;
	assert(strstr(listing, " xfrom0\r\n") && strstr(listing, " dvr_hdd0\r\n"));
	assert(strstr(listing, " mc0\r\n") && strstr(listing, " mc1\r\n"));
	command(c, "CWD /dvr_hdd0");
	assert(reply(10) == 250);
	passive_listing(c, 22);
	assert(strstr((char *)sockets[22].output, " __xdata\r\n"));
	assert(!strstr((char *)sockets[22].output, "__xcontents"));
	add(&dvr, 0, "/", 1, NULL, 0);
	const char *paths[] = {"/xfrom0", "/dvr_hdd0/__xcontents", "/dvr_hdd0/__xdata"};
	for (int i = 0; i < 3; i++) {
		int up = 23 + 2 * i, down = up + 1;
		assert(!FileSystem_ChangeDir(ctx, paths[i]));
		assert(!FileSystem_CreateDir(ctx, "folder"));
		assert(!FileSystem_OpenFile(ctx, "folder/file", FM_WRITE, 0));
		start_data(c, up, DATAACTION_STOR);
		memcpy(sockets[up].input, payload, sizeof(payload));
		sockets[up].size = sizeof(payload);
		while (c->m_iDataSocket >= 0)
			FtpClient_OnDataRead(c);
		assert(reply(10) == 226 && find(i ? &dvr : &xfrom, i ? i - 1 : 0, "/folder/file"));
		assert(FileSystem_GetFileSize(ctx, "folder/file") == sizeof(payload));
		assert(!FileSystem_OpenFile(ctx, "folder/file", FM_READ, 0));
		start_data(c, down, DATAACTION_RETR);
		while (c->m_iDataSocket >= 0)
			FtpClient_OnDataWrite(c);
		assert(reply(10) == 226 && sockets[down].out == sizeof(payload));
		assert(!memcmp(sockets[down].output, payload, sizeof(payload)));
		if (i) {
			FSRename rename;
			assert(!FileSystem_PrepareRename(ctx, "folder/file", &rename));
			assert(FileSystem_Rename(ctx, &rename, i == 1 ? "/dvr_hdd0/__xdata/other" :
			                         "/dvr_hdd0/__xcontents/other") < 0);
			assert(!FileSystem_Rename(ctx, &rename, "folder/new"));
		}
		assert(!FileSystem_DeleteFile(ctx, i ? "folder/new" : "folder/file"));
		assert(!FileSystem_DeleteDir(ctx, "folder"));
		assert(FileSystem_DeleteDir(ctx, paths[i]) < 0);
	}
	assert(FileSystem_CreateDir(ctx, "/dvr_hdd0/__other") < 0);
	assert(FileSystem_OpenFile(ctx, "/dvr_hdd0/__xdata", FM_WRITE, 0) < 0);
	assert(FileSystem_OpenFile(ctx, "/dvr_pfs0/raw", FM_WRITE, 0) < 0);
	assert(FileSystem_OpenFile(ctx, "/xfrom1/file", FM_WRITE, 0) < 0);
	FileSystem_SetHddEnabled(0);
	assert(FileSystem_OpenDir(ctx, "/dvr_hdd0") < 0);
	assert(FileSystem_OpenFile(ctx, "/dvr_hdd0/__xcontents/file", FM_WRITE, 0) < 0);
	assert(!FileSystem_ChangeDir(ctx, "/xfrom0"));
	devices[15] = devices[16] = NULL;
	FileSystem_SetHddEnabled(1);
	assert(FileSystem_OpenDir(ctx, "/xfrom0") < 0 && FileSystem_OpenDir(ctx, "/dvr_hdd0") < 0);
	FtpServer_Destroy(&server);
	assert(!mount_calls && !unmount_calls && open_count == close_count);
	puts("PASS: gated DESR flash and recorder FTP transfers, two cards, volume isolation and protected roots");
}

static void test_transfers(void)
{
	const int caps[][3] = {{32768, 32768, 32768}, {17, 23, 37}, {1, 1, 1}, {4096, 7, 19}};
	for (unsigned k = 0; k < sizeof(caps) / sizeof(caps[0]); k++) {
		setup();
		FtpServer s;
		FtpServer_Create(&s);
		FtpClient *c = client(&s, 10, "/usb0");
		assert(!FileSystem_OpenFile(&c->m_kContext, "upload.bin", FM_WRITE, 0));
		start_data(c, 20, DATAACTION_STOR);
		memcpy(sockets[20].input, payload, sizeof(payload));
		sockets[20].size = sizeof(payload);
		sockets[20].read_cap = caps[k][0];
		write_cap = caps[k][1];
		while (c->m_iDataSocket >= 0) {
			FtpClient_OnDataRead(c);
		}
		Node *n = find(&usb, 0, "/upload.bin");
		assert(n->size == sizeof(payload) && !memcmp(n->data, payload, sizeof(payload)));
		assert(reply(10) == 226 && c->m_uiDataOffset == sizeof(payload));
		assert(!FileSystem_OpenFile(&c->m_kContext, "upload.bin", FM_READ, 0));
		start_data(c, 21, DATAACTION_RETR);
		read_cap = caps[k][1];
		sockets[21].write_cap = caps[k][2];
		while (c->m_iDataSocket >= 0)
			FtpClient_OnDataWrite(c);
		assert(sockets[21].out == sizeof(payload) && !memcmp(sockets[21].output, payload, sizeof(payload)) &&
			   reply(10) == 226);
		FtpServer_Destroy(&s);
		assert(open_count == close_count);
	}
	setup();
	FtpServer s;
	FtpServer_Create(&s);
	FtpClient *c = client(&s, 10, "/usb0");
	assert(!FileSystem_OpenFile(&c->m_kContext, "file.elf", FM_READ, 0));
	start_data(c, 20, DATAACTION_RETR);
	read_error = -ENOENT;
	FtpClient_OnDataWrite(c);
	assert(reply(10) == 500 && !sockets[20].out);
	read_error = 0;
	assert(!FileSystem_OpenFile(&c->m_kContext, "file.elf", FM_READ, 0));
	start_data(c, 21, DATAACTION_RETR);
	FtpClient_OnDataWrite(c);
	assert(sockets[21].out > 0);
	sockets[21].write_error = EPIPE;
	FtpClient_OnDataWrite(c);
	assert(reply(10) == 500 && c->m_iDataSocket < 0);
	assert(!FileSystem_OpenFile(&c->m_kContext, "bad.bin", FM_WRITE, 0));
	start_data(c, 22, DATAACTION_STOR);
	sockets[22].read_error = ECONNRESET;
	FtpClient_OnDataRead(c);
	assert(reply(10) == 500 && c->m_iDataSocket < 0);
	assert(!FileSystem_OpenFile(&c->m_kContext, "bad.bin", FM_WRITE, 0));
	start_data(c, 23, DATAACTION_STOR);
	sockets[23].size = 100;
	write_error = -EIO;
	FtpClient_OnDataRead(c);
	assert(reply(10) == 500 && !find(&usb, 0, "/bad.bin")->size);
	write_error = 0;
	assert(!FileSystem_OpenDir(&c->m_kContext, "/usb0"));
	start_data(c, 24, DATAACTION_LIST);
	dir_error = -EIO;
	FtpClient_OnDataWrite(c);
	assert(reply(10) == 500 && !sockets[24].out);
	dir_error = 0;
	assert(!FileSystem_OpenDir(&c->m_kContext, "/"));
	start_data(c, 25, DATAACTION_LIST);
	sockets[25].write_cap = 1;
	while (c->m_iDataSocket >= 0)
		FtpClient_OnDataWrite(c);
	assert(reply(10) == 226 && strstr((char *)sockets[25].output, " usb0\r\n") &&
		   strstr((char *)sockets[25].output, " usb1\r\n") &&
		   !strstr((char *)sockets[25].output, " mass0\r\n") &&
		   !strstr((char *)sockets[25].output, " usb\r\n"));
	assert(!FileSystem_OpenDir(&c->m_kContext, "/"));
	start_data(c, 26, DATAACTION_NLST);
	sockets[26].write_error = EPIPE;
	FtpClient_OnDataWrite(c);
	assert(reply(10) == 500);
	assert(!FileSystem_OpenFile(&c->m_kContext, "close.bin", FM_WRITE, 0));
	start_data(c, 27, DATAACTION_STOR);
	close_error = 1;
	FtpClient_OnDataRead(c);
	assert(reply(10) == 451 && !strstr((char *)sockets[10].output, "226 "));
	close_error = 0;
	assert(!FileSystem_OpenFile(&c->m_kContext, "empty.bin", FM_WRITE, 0));
	start_data(c, 28, DATAACTION_STOR);
	FtpClient_OnDataRead(c);
	assert(reply(10) == 226 && !find(&usb, 0, "/empty.bin")->size);
	FtpServer_Destroy(&s);
	assert(open_count == close_count);
	puts("PASS: exact upload/download bytes with short I/O, directory sends and network/filesystem failures");
}

static void test_client_count(void)
{
	setup();
	FtpServer server;
	FtpServer_Create(&server);
	FtpControl_Init(&server);
	FtpClient *a = client(&server, 10, "/usb0");
	FtpClient *b = client(&server, 11, "/usb0");
	FtpClient *c = client(&server, 12, "/usb0");
	LsFtpStatus status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(status.clients == 1 && !status.transfers);
	/* A PORT command's data address cannot change the source host's identity. */
	command(c, "PORT 192,168,1,99,10,1");
	assert(reply(12) == 200 && c->m_iRemoteAddress[3] == 99);
	assert(c->m_uiPeerAddress == htonl(0xc0a80114));
	assert(!FileSystem_OpenFile(&a->m_kContext, "file.elf", FM_READ, 0));
	assert(!FileSystem_OpenFile(&b->m_kContext, "file.elf", FM_READ, 0));
	start_data(a, 20, DATAACTION_RETR);
	start_data(b, 21, DATAACTION_RETR);
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(status.clients == 1 && status.transfers == 2);
	FtpClient *d = FtpServer_OnClientConnect(&server, 13, htonl(0xc0a80115));
	assert(d && d->m_uiPeerAddress == htonl(0xc0a80115));
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(status.clients == 2 && status.transfers == 2);
	FtpServer_OnClientDisconnect(&server, a);
	FtpServer_OnClientDisconnect(&server, b);
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(status.clients == 2 && !status.transfers);
	FtpServer_OnClientDisconnect(&server, c);
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(status.clients == 1);
	/* Reusing a released slot must count the new peer, not its former address. */
	a = FtpServer_OnClientConnect(&server, 14, htonl(0xc0a80116));
	assert(a && a->m_uiPeerAddress == htonl(0xc0a80116));
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(status.clients == 2);
	FtpServer_OnClientDisconnect(&server, d);
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(status.clients == 1);
	FtpServer_OnClientDisconnect(&server, a);
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(!status.clients && !status.transfers);
	FtpServer_Destroy(&server);
	assert(open_count == close_count);
	puts("PASS: unique control-peer IP counts, parallel transfers, PORT independence, disconnects and slot reuse");
}
static void test_command_history(void)
{
	setup();
	FtpServer server;
	FtpServer_Create(&server);
	FtpControl_Init(&server);
	FtpServer_SetUsername(&server, "private-user");
	FtpServer_SetPassword(&server, "hidden-password");
	FtpClient *a = FtpServer_OnClientConnect(&server, 10, htonl(0xc0a80114));
	assert(a);
	command(a, "uSeR private-user");
	command(a, "pAsS hidden-password");
	assert(a->m_eAuthState == AUTHSTATE_VALID);
	LsFtpStatus status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	for (int i = 0; i < LS_FTP_HISTORY_COUNT; i++)
		assert(!status.history[i].text[0]);
	FtpClient *b = client(&server, 11, "/");
	rtc.second = 0x01;
	command(a, "PWD");
	rtc.second = 0x02;
	command(b, "TYPE I");
	rtc.second = 0x03;
	command(a, "CWD /usb0");
	rtc.second = 0x04;
	command(b, "NOOP");
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	const char *expected[] = {"NOOP", "CWD /usb0", "TYPE I"};
	for (int i = 0; i < LS_FTP_HISTORY_COUNT; i++) {
		const LsFtpCommand *entry = &status.history[i];
		assert(!strcmp(entry->text, expected[i]));
		assert(entry->year == 2026 && entry->month == 10 && entry->day == 31);
		assert(entry->hour == 16 && entry->minute == 59 && entry->second == 4 - i);
	}
	assert(sizeof(status) == 512 && status.version == LS_FTP_PROTOCOL_VERSION);
	/* Status polling never retimestamps the commands or changes their order. */
	rtc.second = 0x30;
	LsFtpStatus polled = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(!memcmp(status.history, polled.history, sizeof(status.history)));
	command(a, "USER should-not-appear");
	command(a, "PASS should-not-appear");
	polled = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(!memcmp(status.history, polled.history, sizeof(status.history)));
	char long_command[300];
	memset(long_command, 'x', sizeof(long_command) - 1);
	memcpy(long_command, "CWD ", 4);
	long_command[sizeof(long_command) - 1] = 0;
	command(a, long_command);
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(strlen(status.history[0].text) == sizeof(status.history[0].text) - 1);
	assert(!strncmp(status.history[0].text, long_command, sizeof(status.history[0].text) - 1));
	assert(!strcmp(status.history[1].text, "NOOP"));
	rtc_ok = 0;
	command(a, "PWD");
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(!strcmp(status.history[0].text, "PWD") && !status.history[0].year);
	rtc_ok = 1;
	rtc.stat = 1;
	command(a, "NOOP");
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(!status.history[0].year);
	rtc.stat = 0;
	rtc.hour = 0x2a;
	command(a, "PWD");
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(!status.history[0].year);
	rtc.hour = 0x16;
	rtc.month = 0x90; /* RTC month carries a separate high-bit flag. */
	a->m_eDataMode = DATAMODE_WRITE;
	command(a, "CWD /mc0");
	assert(reply(10) == 450);
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(!strcmp(status.history[0].text, "CWD /mc0") && status.history[0].month == 10);
	FtpControl_Init(&server);
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	for (int i = 0; i < LS_FTP_HISTORY_COUNT; i++)
		assert(!status.history[i].text[0]);
	FtpServer_Destroy(&server);
	assert(open_count == close_count);
	puts("PASS: newest-first timestamped history across sessions, credential exclusion, truncation, RTC failures and reset");
}

static void test_stop_control(void)
{
	setup();
	FtpServer server;
	FtpServer_Create(&server);
	FtpControl_Init(&server);
	FtpClient *c = client(&server, 10, "/usb0");
	assert(!FileSystem_OpenFile(&c->m_kContext, "upload.bin", FM_WRITE, 0));
	start_data(c, 20, DATAACTION_STOR);
	c->m_uiDataOffset = ((u64)5 << 30) + 23;
	FtpControl_Operation("STOR upload.bin");
	LsFtpStatus status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(status.version == LS_FTP_PROTOCOL_VERSION && status.clients == 1 && status.transfers == 1);
	assert((((u64)status.bytes_high << 32) | status.bytes_low) == c->m_uiDataOffset);
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STOP, NULL, 0);
	assert(status.state == LS_FTP_STOPPING && FtpControl_Stopping());
	/* The control handler wakes sockets but does not destroy file ownership. */
	assert(c->m_kContext.m_iOpen && open_count == close_count + 1);
	close_error = 1;
	FtpServer_Destroy(&server);
	FtpControl_Stopped();
	status = *(LsFtpStatus *)FtpControl_Exchange(LS_FTP_STATUS, NULL, 0);
	assert(status.state == LS_FTP_STOPPED && !status.clients && !status.transfers && status.error < 0);
	assert(open_count == close_count && sockets[10].closed && sockets[20].closed);
	puts("PASS: stop wakes sockets, preserves active file until owner cleanup, reports close failure and "
		 "STOPPED");
}
static void check_decimal(u64 value)
{
	char actual[24], expected[24];
	extern char *uitoa(char *, u64);
	memset(actual, '~', sizeof(actual));
	snprintf(expected, sizeof(expected), "%llu", (unsigned long long)value);
	assert(uitoa(actual, value) == actual);
	assert(!strcmp(actual, expected));
	assert(actual[21] == '~');
}
static void test_decimal_formatting(void)
{
	u64 power = 1, random = 0xa0761d6478bd642fULL;
	for (int index = 0; index < 20; index++) {
		check_decimal(power - 1);
		check_decimal(power);
		check_decimal(power + 1);
		if (index < 19)
			power *= 10;
	}
	for (int bits = 1; bits < 64; bits++) {
		u64 boundary = (u64)1 << bits;
		check_decimal(boundary - 1);
		check_decimal(boundary);
		check_decimal(boundary + 1);
	}
	check_decimal(~(u64)0);
	for (int index = 0; index < 5000; index++) {
		random ^= random << 13;
		random ^= random >> 7;
		random ^= random << 17;
		check_decimal(random);
	}
	puts("PASS: 64-bit decimal boundaries, maximum, 5000 random values and output bounds");
}
static void test_resume_and_size(void)
{
	setup();
	FtpServer s;
	FtpServer_Create(&s);
	FtpClient *c = client(&s, 10, "/usb0");
	int before = truncations;
	seek_error = 1;
	assert(FileSystem_OpenFile(&c->m_kContext, "file.elf", FM_WRITE, 500) < 0);
	assert(truncations == before && find(&usb, 0, "/file.elf")->size == sizeof(payload));
	seek_error = 0;
	assert(FileSystem_OpenFile(&c->m_kContext, "missing.bin", FM_WRITE, 500) < 0 &&
		   !find(&usb, 0, "/missing.bin"));
	assert(!FileSystem_OpenFile(&c->m_kContext, "append.bin", FM_WRITE, -1));
	FileSystem_Close(&c->m_kContext);
	Node *n = find(&usb, 0, "/file.elf");
	n->reported_size = ((u64)5 << 30) + 123;
	command(c, "SIZE file.elf");
	assert(!strcmp((char *)sockets[10].output, "213 5368709243\r\n"));
	Node *large = add(&usb, 0, "/large.bin", 0, payload, 7);
	large->reported_size = ((u64)5 << 30) + 123;
	assert(!FileSystem_OpenFile(&c->m_kContext, "/usb0/large.bin", FM_READ, large->reported_size));
	read_error = -EIO;
	char byte;
	assert(FileSystem_ReadFile(&c->m_kContext, &byte, 1) == -EIO);
	assert(drv_seek64(&c->m_kContext.m_kFile, large->reported_size - 1, SEEK_SET) >= 0);
	assert(FileSystem_ReadFile(&c->m_kContext, &byte, 1) == -EIO);
	assert(drv_seek64(&c->m_kContext.m_kFile, 0, SEEK_CUR) == (s64)large->reported_size - 1);
	FileSystem_Close(&c->m_kContext);
	read_error = 0;
	char text[21];
	extern char *uitoa(char *, u64);
	uitoa(text, ~(u64)0);
	assert(!strcmp(text, "18446744073709551615"));
	FtpServer_Destroy(&s);
	assert(open_count == close_count);
	puts("PASS: failed resumes preserve files, append creates and 64-bit file sizes are exact");
}
static void feed(Socket *s, const char *text)
{
	int n = strlen(text);
	assert(s->size + n < (int)sizeof(s->input));
	memcpy(s->input + s->size, text, n);
	s->size += n;
}
static void test_command_stream(void)
{
	setup();
	FtpServer s;
	FtpServer_Create(&s);
	FtpClient *c = client(&s, 10, "/usb0");
	feed(&sockets[10], "RNFR file.elf\r\nRNTO pipelined.elf\r\nPWD\r\n");
	assert(FtpServer_HandleEvents(&s) > 0);
	assert(find(&usb, 0, "/pipelined.elf") && strstr((char *)sockets[10].output, "350 ") &&
		   strstr((char *)sockets[10].output, "250 ") && strstr((char *)sockets[10].output, "257 "));
	clear_output(10);
	sockets[10].read_cap = 1;
	feed(&sockets[10], "NOOP\r\n");
	while (sockets[10].pos < sockets[10].size)
		FtpServer_HandleEvents(&s);
	assert(reply(10) == 200 && !c->m_iCommandOffset);
	c->m_eDataMode = DATAMODE_WRITE;
	command(c, "CWD /mc0");
	assert(reply(10) == 450 && !strcmp(c->m_kContext.m_Path, "/usb0/"));
	command(c, "ABOR");
	assert(reply(10) == 226 && c->m_eDataMode == DATAMODE_IDLE);
	memset(c->m_kContext.m_Path, 'a', sizeof(c->m_kContext.m_Path) - 1);
	c->m_kContext.m_Path[0] = '/';
	c->m_kContext.m_Path[sizeof(c->m_kContext.m_Path) - 1] = 0;
	sockets[10].write_cap = 1;
	command(c, "PWD");
	assert(reply(10) == 257 && !strcmp((char *)sockets[10].output + sockets[10].out - 3, "\"\r\n"));
	sockets[10].read_cap = 32768;
	char longline[512];
	memset(longline, 'x', 511);
	longline[511] = 0;
	feed(&sockets[10], longline);
	FtpServer_HandleEvents(&s);
	assert(!c->m_pServer && sockets[10].closed);
	FtpServer_Destroy(&s);
	assert(open_count == close_count);
	setup();
	FtpServer_Create(&s);
	c = client(&s, 10, "/usb0");
	sockets[10].write_error = EPIPE;
	command(c, "PWD");
	assert(!c->m_pServer && sockets[10].closed);
	FtpServer_Destroy(&s);
	puts("PASS: combined/split command streams, transfer guards, oversized commands and control failures");
}
int main(void)
{
	for (int i = 0; i < PAYLOAD_SIZE; i++)
		payload[i] = (unsigned char)(i * 17 + i / 251);
	test_paths_and_listing();
	test_hdd_listing();
	test_model_device_scope();
	test_ftp_scope();
	test_hdd_mount_ownership();
	test_renames();
	test_initial_listing();
	test_denied_commands();
	test_memory_card_browsing();
	test_desr_storage();
	test_transfers();
	test_client_count();
	test_command_history();
	test_stop_control();
	test_decimal_formatting();
	test_resume_and_size();
	test_command_stream();
	setup();
	for (int i = 0; i < node_count; i++) {
		free(nodes[i].data);
	}
	return 0;
}
