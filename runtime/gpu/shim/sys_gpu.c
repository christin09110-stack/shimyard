/* sys_gpu.c - Linux DRM for shimx: the GPU ioctls of an unmodified Linux program go to QNX's own
 * GPU driver.
 *
 * QNX 8.0's virtio GPU driver (drm-virtio, apk qnx-screen-virtio) is the Linux virtio_gpu DRM
 * driver running as a QNX resource manager. It takes the Linux DRM request numbers through
 * devctl(), with QNX/BSD direction bits (QNX IOC_IN = bit 31, Linux _IOC_WRITE = bit 30), and
 * reads/writes pointers inside the request structs straight from the client's memory. A Linux
 * program in shimx IS that client, so forwarding is:
 *
 *   ioctl(fd, req, arg)  with type 'd' (DRM)  ->  devctl(fd, swap30_31(req), arg, size(req), &ret)
 *
 * plus:
 *   - nested buffers (VERSION strings, GETPARAM value, GET_CAPS, EXECBUFFER command/handles,
 *     CONTEXT_INIT params) are committed first, because shimx commits big anonymous maps lazily
 *     and the driver reading an uncommitted page would get EFAULT instead of a fault;
 *   - file descriptors the driver hands back (PRIME_HANDLE_TO_FD, EXECBUFFER fence_fd,
 *     SYNCOBJ_HANDLE_TO_FD) are numbers in the DRIVER's fd table; QNX libdrm's drmGetClientFD()
 *     turns them into fds of this process (measured: runtime/gpu/results/04-drmprobe.txt);
 *   - an EXECBUFFER in-fence is waited for here (poll) and dropped, the driver never sees our fd;
 *   - stat()/fstat()/statx() of /dev/dri nodes report Linux's DRM major 226 and the node's
 *     minor (card0 = 0, renderD128 = 128), which libdrm's device enumeration needs. The
 *     /sys/dev/char/226:N tree that libdrm then reads is a static tree in the Linux root.
 *
 * Environment: SHIMX_GPU_TRACE=1 logs every DRM call. SHIMX_DRM_NOFENCE=1 reports DRM driver version 0.0 (instead of 0.1) to the program,
 *   which makes Mesa's virgl winsys use buffer waits instead of fence fds.
 *   SHIMX_QNX_LIBDRM: path of QNX libdrm.so.2 (default: "libdrm.so.2" on LD_LIBRARY_PATH).
 *
 * Hook: dispatch.c's group table gets sys_gpu first; for everything that is not DRM it returns
 * SC_NEXT (stat calls are run through sys_fs and only their result is touched).
 */
#include <devctl.h>
#include <dirent.h>
#include <dlfcn.h>
#include <poll.h>
#include <sys/sysmacros.h>
#include "shimx.h"

long sys_gpu(long nr, regs_t *c, struct tb *t);

/* uapi layouts (include/uapi/drm/drm.h, virtgpu_drm.h): fixed-width, identical on Linux and QNX */
struct lx_drm_version { int32_t major, minor, patch, pad; uint64_t name_len, name, date_len, date, desc_len, desc; };
struct lx_drm_prime_handle { uint32_t handle, flags; int32_t fd; };
struct lx_drm_syncobj_handle { uint32_t handle, flags; int32_t fd; uint32_t pad; };
struct lx_virtgpu_execbuffer { uint32_t flags, size; uint64_t command, bo_handles; uint32_t num_bo_handles; int32_t fence_fd;
                               uint32_t ring_idx, syncobj_stride, num_in_syncobjs, num_out_syncobjs; uint64_t in_syncobjs, out_syncobjs; };
struct lx_virtgpu_getparam { uint64_t param, value; };
struct lx_virtgpu_get_caps { uint32_t cap_set_id, cap_set_ver; uint64_t addr; uint32_t size, pad; };
struct lx_virtgpu_context_init { uint32_t num_params, pad; uint64_t ctx_set_params; };

#define DRM_NR(req)   ((req) & 0xff)
#define DRM_TYPE(req) (((req) >> 8) & 0xff)
#define DRM_SIZE(req) (((req) >> 16) & 0x3fff)
#define NR_VERSION 0x00
#define NR_PRIME_HANDLE_TO_FD 0x2d
#define NR_PRIME_FD_TO_HANDLE 0x2e
#define NR_SYNCOBJ_HANDLE_TO_FD 0xc1
#define NR_SYNCOBJ_FD_TO_HANDLE 0xc2
#define NR_VIRTGPU_EXECBUFFER 0x42
#define NR_VIRTGPU_GETPARAM 0x43
#define NR_VIRTGPU_GET_CAPS 0x49
#define NR_VIRTGPU_CONTEXT_INIT 0x4b
#define EXECBUF_FENCE_FD_IN 0x01
#define EXECBUF_FENCE_FD_OUT 0x02

/* SHIMX_GPU_TRACE=1: log every DRM call (independent of -v -v) */
static int trace = -1;
#define T(...) do { if (trace < 0) { const char *_s = getenv("SHIMX_GPU_TRACE"); trace = _s && *_s == '1'; } \
	if (trace || verbose > 1) fprintf(stderr, "shimx: gpu: " __VA_ARGS__); } while (0)

static uint32_t dir_l2q(uint32_t req)
{
	uint32_t d = req >> 30, q = 0;
	if (d & 1) q |= 0x80000000u;   /* Linux _IOC_WRITE (to the driver)   = QNX IOC_IN  */
	if (d & 2) q |= 0x40000000u;   /* Linux _IOC_READ  (from the driver) = QNX IOC_OUT */
	return (req & 0x3fffffffu) | q;
}

/* ---- QNX libdrm's drmGetClientFD, loaded on first use ---- */
/* int drmGetClientFD(int drm_fd, int driver_fd, int oflags): the third argument is easy to miss (it is
 * not in the probe's first version either); left as garbage it gave EEXIST most of the time. 0 = defaults. */
static int (*getclientfd)(int, int, int);
static int libdrm_tried;
static int client_fd(int drmfd, int server_fd)
{
	if (!libdrm_tried) {
		libdrm_tried = 1;
		const char *p = getenv("SHIMX_QNX_LIBDRM");
		void *h = dlopen(p && *p ? p : "libdrm.so.2", RTLD_NOW | RTLD_LOCAL);
		if (h) getclientfd = (int (*)(int, int, int))dlsym(h, "drmGetClientFD");
		T("QNX libdrm %s, drmGetClientFD %s\n", h ? "loaded" : dlerror(), getclientfd ? "found" : "missing");
	}
	if (!getclientfd) return -1;
	int cfd = -1;
	int i;
	for (i = 0; i < 50 && cfd < 0; i++) {
		cfd = getclientfd(drmfd, server_fd, 0);
		if (cfd < 0) usleep(200);
	}
	if (cfd < 0) fprintf(stderr, "shimx: gpu: drmGetClientFD(%d, %d) failed: %s\n", drmfd, server_fd, strerror(errno));
	else if (i > 1) T("drmGetClientFD(%d, %d) needed %d tries\n", drmfd, server_fd, i);
	return cfd;
}

static void commit(uint64_t p, uint64_t len) { if (p >= 0x10000 && len) lazy_commit_range((unsigned long)p, (unsigned long)len); }

static long drm_ioctl(int fd, uint32_t req, unsigned long arg)
{
	uint32_t nr = DRM_NR(req), q = dir_l2q(req), size = DRM_SIZE(req);
	void *a = (void *)arg;
	int fence_in_cleared = 0;
	if (size) commit(arg, size);

	switch (nr) {
	case NR_VERSION: if (size >= sizeof(struct lx_drm_version)) {
		struct lx_drm_version *v = a;
		commit(v->name, v->name_len); commit(v->date, v->date_len); commit(v->desc, v->desc_len);
	} break;
	case NR_VIRTGPU_GETPARAM: if (size >= sizeof(struct lx_virtgpu_getparam)) commit(((struct lx_virtgpu_getparam *)a)->value, 8); break;
	case NR_VIRTGPU_GET_CAPS: if (size >= sizeof(struct lx_virtgpu_get_caps)) { struct lx_virtgpu_get_caps *g = a; commit(g->addr, g->size); } break;
	case NR_VIRTGPU_CONTEXT_INIT: if (size >= sizeof(struct lx_virtgpu_context_init)) { struct lx_virtgpu_context_init *ci = a; commit(ci->ctx_set_params, (uint64_t)ci->num_params * 16); } break;
	case NR_VIRTGPU_EXECBUFFER: if (size >= 32) {
		struct lx_virtgpu_execbuffer *eb = a;
		commit(eb->command, eb->size); commit(eb->bo_handles, (uint64_t)eb->num_bo_handles * 4);
		if ((eb->flags & EXECBUF_FENCE_FD_IN) && eb->fence_fd >= 0) {
			/* the driver would look the fd up in ITS table: wait for the fence here instead */
			struct pollfd p = { eb->fence_fd, POLLIN, 0 };
			int pr = poll(&p, 1, 10000);
			T("in-fence fd %d waited: poll=%d revents=%#x\n", eb->fence_fd, pr, p.revents);
			eb->flags &= ~EXECBUF_FENCE_FD_IN; fence_in_cleared = 1;
		}
	} break;
	case NR_PRIME_FD_TO_HANDLE: case NR_SYNCOBJ_FD_TO_HANDLE:
		/* the fd is ours, not the driver's; importing needs the reverse of drmGetClientFD */
		T("DRM ioctl %#x (fd -> handle import) not supported\n", req);
		return -LX_ENOSYS;
	}

	int ret = 0, e = devctl(fd, (int)q, a, size, &ret);
	if (fence_in_cleared) ((struct lx_virtgpu_execbuffer *)a)->flags |= EXECBUF_FENCE_FD_IN;
	T("DRM ioctl nr %#x req %#x -> devctl %#x size %u: %s ret %d\n", nr, req, q, size, e ? strerror(e) : "ok", ret);
	if (nr == NR_VIRTGPU_GET_CAPS) { struct lx_virtgpu_get_caps *g = a; T("  GET_CAPS id %u ver %u size %u addr %#llx\n", g->cap_set_id, g->cap_set_ver, g->size, (unsigned long long)g->addr); }
	if (e) { if (e != EINVAL || nr != NR_VIRTGPU_GET_CAPS) fprintf(stderr, "shimx: gpu: DRM ioctl nr %#x failed: %s\n", nr, strerror(e)); return lx_err(e); }

	switch (nr) {
	case NR_VERSION: {
		static int nofence = -1;
		if (nofence < 0) { const char *s = getenv("SHIMX_DRM_NOFENCE"); nofence = s && *s == '1'; }
		if (nofence && size >= sizeof(struct lx_drm_version)) ((struct lx_drm_version *)a)->minor = 0;
		break;
	}
	case NR_PRIME_HANDLE_TO_FD: {
		struct lx_drm_prime_handle *p = a;
		int cfd = client_fd(fd, p->fd);
		T("PRIME fd: driver %d -> ours %d\n", p->fd, cfd);
		if (cfd < 0) return -LX_ENOSYS;
		p->fd = cfd; break;
	}
	case NR_SYNCOBJ_HANDLE_TO_FD: {
		struct lx_drm_syncobj_handle *s = a;
		int cfd = client_fd(fd, s->fd);
		if (cfd < 0) return -LX_ENOSYS;
		s->fd = cfd; break;
	}
	case NR_VIRTGPU_EXECBUFFER: {
		struct lx_virtgpu_execbuffer *eb = a;
		if ((eb->flags & EXECBUF_FENCE_FD_OUT) && eb->fence_fd >= 0) {
			int cfd = client_fd(fd, eb->fence_fd);
			T("fence fd: driver %d -> ours %d\n", eb->fence_fd, cfd);
			if (cfd < 0) return -LX_ENOSYS;
			eb->fence_fd = cfd;
		}
		break;
	}
	}
	return ret;
}

/* ---- /dev/dri identity: QNX (rdev, ino) of each node -> Linux 226:minor ---- */
struct dri_node { ino_t ino; dev_t rdev; unsigned minor; };
static struct dri_node dri[8];
static int ndri = -1;
static void dri_scan(void)
{
	ndri = 0;
	DIR *d = opendir("/dev/dri");
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d)) && ndri < 8) {
		unsigned m;
		if (sscanf(e->d_name, "renderD%u", &m) != 1 && sscanf(e->d_name, "card%u", &m) != 1) continue;
		char p[300]; struct stat st;
		snprintf(p, sizeof p, "/dev/dri/%s", e->d_name);
		if (stat(p, &st) < 0 || !S_ISCHR(st.st_mode)) continue;
		dri[ndri].ino = st.st_ino; dri[ndri].rdev = st.st_rdev; dri[ndri].minor = m;
		V("gpu: %s = QNX %u:%u ino %llu -> Linux 226:%u\n", p, (unsigned)major(st.st_rdev), (unsigned)minor(st.st_rdev),
		  (unsigned long long)st.st_ino, m);
		ndri++;
	}
	closedir(d);
}
static int dri_minor(uint32_t mode, uint64_t ino, uint64_t rdev_major, uint64_t rdev_minor)
{
	if (!S_ISCHR(mode)) return -1;
	if (ndri < 0) dri_scan();
	for (int i = 0; i < ndri; i++)
		if (major(dri[i].rdev) == rdev_major && minor(dri[i].rdev) == rdev_minor && dri[i].ino == ino) return dri[i].minor;
	return -1;
}
static uint64_t lx_makedev(uint64_t ma, uint64_t mi)
{
	return ((ma & 0xfffff000ULL) << 32) | ((ma & 0xfffULL) << 8) | ((mi & 0xffffff00ULL) << 12) | (mi & 0xffULL);
}

long sys_gpu(long nr, regs_t *c, struct tb *t)
{
	switch (nr) {
	case LX_ioctl:
		if (DRM_TYPE((uint32_t)c->rsi) == 'd') return drm_ioctl((int)c->rdi, (uint32_t)c->rsi, c->rdx);
		return SC_NEXT;
	case LX_stat: case LX_lstat: case LX_fstat: case LX_newfstatat: {
		long r = sys_fs(nr, c, t);
		if (r != 0) return r;
		struct lx_stat *l = (void *)(nr == LX_newfstatat ? c->rdx : c->rsi);
		int m = dri_minor(l->st_mode, l->st_ino, major((dev_t)l->st_rdev), minor((dev_t)l->st_rdev));
		if (m >= 0) l->st_rdev = lx_makedev(226, m);
		return r;
	}
	case LX_statx: {
		long r = sys_fs(nr, c, t);
		if (r != 0) return r;
		unsigned char *sx = (void *)c->r8;
		uint16_t mode; uint64_t ino; uint32_t rma, rmi;
		memcpy(&mode, sx + 28, 2); memcpy(&ino, sx + 32, 8); memcpy(&rma, sx + 128, 4); memcpy(&rmi, sx + 132, 4);
		int m = dri_minor(mode, ino, rma, rmi);
		if (m >= 0) { uint32_t ma = 226, mi = m; memcpy(sx + 128, &ma, 4); memcpy(sx + 132, &mi, 4); }
		return r;
	}
	}
	return SC_NEXT;
}
