/* drmprobe: checks the shimx DRM forwarding plan on QNX 8.0 against QNX's own drm-virtio.
 *
 * Every request number is built the way a LINUX program builds it (Linux _IOC: write = bit 30,
 * read = bit 31), then translated the way shimx would (swap bits 30 and 31) and sent with
 * devctl(fd, req, arg, size, &ret). The translated number is cross-checked against the same
 * ioctl built with QNX's own <sys/ioctl.h> macros (drm.h's BSD branch).
 *
 *   drmprobe [/dev/dri/renderD128]
 */
#include <devctl.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/virtgpu_drm.h>

/* Linux encoding */
#define LX_IOC(dir, type, nr, size) (((uint32_t)(dir) << 30) | ((uint32_t)(size) << 16) | ((uint32_t)(type) << 8) | (uint32_t)(nr))
#define LX_IOW(nr, T)  LX_IOC(1u, 'd', nr, sizeof(T))
#define LX_IOR(nr, T)  LX_IOC(2u, 'd', nr, sizeof(T))
#define LX_IOWR(nr, T) LX_IOC(3u, 'd', nr, sizeof(T))

static uint32_t lx2qnx(uint32_t req)
{
    uint32_t dir = req >> 30, q = 0;
    if (dir & 1) q |= 0x80000000u;  /* Linux _IOC_WRITE (user -> driver) = QNX IOC_IN  */
    if (dir & 2) q |= 0x40000000u;  /* Linux _IOC_READ  (driver -> user) = QNX IOC_OUT */
    return (req & 0x3fffffffu) | q;
}

static int fails;
static int lxioctl(int fd, uint32_t lxreq, uint32_t qnxhdr, void *arg, const char *name)
{
    uint32_t q = lx2qnx(lxreq);
    int ret = 0, e = devctl(fd, (int)q, arg, (q >> 16) & 0x3fff, &ret);
    printf("%-34s linux 0x%08x -> qnx 0x%08x %s  devctl=%d%s%s ret=%d\n", name, lxreq, q,
           q == qnxhdr ? "(= QNX header)" : "(!= QNX header)", e, e ? " " : "", e ? strerror(e) : "", ret);
    if (q != qnxhdr) printf("    QNX header value 0x%08x\n", qnxhdr);
    if (e) { fails++; errno = e; return -1; }
    return ret;
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/dev/dri/renderD128";
    struct stat st;
    if (stat(path, &st) == 0)
        printf("stat %s: st_rdev=0x%llx major=%u minor=%u mode=0%o\n", path, (unsigned long long)st.st_rdev,
               (unsigned)major(st.st_rdev), (unsigned)minor(st.st_rdev), (unsigned)st.st_mode);
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror(path); return 1; }
    printf("open %s = fd %d\n", path, fd);

    /* 1. DRM_IOCTL_VERSION: the driver writes the strings into our buffers itself. */
    char name[64] = "", date[64] = "", desc[128] = "";
    struct drm_version v = { .name_len = sizeof name, .name = name, .date_len = sizeof date, .date = date,
                             .desc_len = sizeof desc, .desc = desc };
    if (lxioctl(fd, LX_IOWR(0x00, struct drm_version), DRM_IOCTL_VERSION, &v, "DRM_IOCTL_VERSION") >= 0)
        printf("    driver %d.%d.%d name=\"%.*s\" date=\"%.*s\" desc=\"%.*s\"\n", v.version_major, v.version_minor,
               v.version_patchlevel, (int)v.name_len, name, (int)v.date_len, date, (int)v.desc_len, desc);

    /* 2. GET_CAP (Mesa/libdrm ask PRIME, SYNCOBJ, ...) */
    static const struct { uint64_t cap; const char *n; } caps[] = {
        { DRM_CAP_PRIME, "PRIME" }, { DRM_CAP_SYNCOBJ, "SYNCOBJ" }, { DRM_CAP_SYNCOBJ_TIMELINE, "SYNCOBJ_TIMELINE" },
        { DRM_CAP_DUMB_BUFFER, "DUMB_BUFFER" }, { DRM_CAP_TIMESTAMP_MONOTONIC, "TIMESTAMP_MONOTONIC" } };
    for (unsigned i = 0; i < sizeof caps / sizeof caps[0]; i++) {
        struct drm_get_cap gc = { .capability = caps[i].cap };
        char n[64]; snprintf(n, sizeof n, "GET_CAP %s", caps[i].n);
        if (lxioctl(fd, LX_IOWR(0x0c, struct drm_get_cap), DRM_IOCTL_GET_CAP, &gc, n) >= 0) printf("    value %llu\n", (unsigned long long)gc.value);
    }

    /* 3. VIRTGPU_GETPARAM: value is a pointer to an int in our memory. */
    static const char *pn[] = { "", "3D_FEATURES", "CAPSET_QUERY_FIX", "RESOURCE_BLOB", "HOST_VISIBLE",
                                "CROSS_DEVICE", "CONTEXT_INIT", "SUPPORTED_CAPSET_IDs", "EXPLICIT_DEBUG_NAME" };
    uint64_t capset_mask = 0;
    for (int p = 1; p <= 8; p++) {
        uint64_t val = 0; struct drm_virtgpu_getparam gp = { .param = p, .value = (uintptr_t)&val };
        char n[64]; snprintf(n, sizeof n, "VIRTGPU_GETPARAM %s", pn[p]);
        if (lxioctl(fd, LX_IOWR(0x40 + 0x03, struct drm_virtgpu_getparam), DRM_IOCTL_VIRTGPU_GETPARAM, &gp, n) >= 0)
            printf("    value %llu (0x%llx)\n", (unsigned long long)val, (unsigned long long)val);
        if (p == 7) capset_mask = val;
    }

    /* 4. GET_CAPS for virgl2 (id 2), falling back to virgl (id 1). */
    static uint32_t capsbuf[1024];
    for (uint32_t id = 2; id >= 1; id--) {
        if (capset_mask && !(capset_mask & (1ull << id))) continue;
        struct drm_virtgpu_get_caps gc = { .cap_set_id = id, .cap_set_ver = id == 2 ? 2 : 1,
                                           .addr = (uintptr_t)capsbuf, .size = sizeof capsbuf };
        char n[64]; snprintf(n, sizeof n, "VIRTGPU_GET_CAPS set %u", id);
        if (lxioctl(fd, LX_IOWR(0x40 + 0x09, struct drm_virtgpu_get_caps), DRM_IOCTL_VIRTGPU_GET_CAPS, &gc, n) >= 0) {
            printf("    caps words: max_version=%u first words %08x %08x %08x %08x\n", capsbuf[0], capsbuf[1], capsbuf[2], capsbuf[3], capsbuf[4]);
            break;
        }
    }

    /* 5. CONTEXT_INIT with capset virgl2, as Mesa 23+ does when CONTEXT_INIT is available. */
    struct drm_virtgpu_context_set_param cp[] = { { VIRTGPU_CONTEXT_PARAM_CAPSET_ID, 2 } };
    struct drm_virtgpu_context_init ci = { .num_params = 1, .ctx_set_params = (uintptr_t)cp };
    lxioctl(fd, LX_IOWR(0x40 + 0x0b, struct drm_virtgpu_context_init), DRM_IOCTL_VIRTGPU_CONTEXT_INIT, &ci, "VIRTGPU_CONTEXT_INIT capset=virgl2");

    /* 6. RESOURCE_CREATE a 256x256 BGRA texture-like buffer (PIPE_BUFFER keeps it simple: target 0). */
    struct drm_virtgpu_resource_create rc = { .target = 0 /* PIPE_BUFFER */, .format = 64 /* R8_UNORM */,
        .bind = 1u << 16 /* VIRGL_BIND_CUSTOM-ish: staging */, .width = 65536, .height = 1, .depth = 1, .array_size = 1,
        .size = 65536 };
    if (lxioctl(fd, LX_IOWR(0x40 + 0x04, struct drm_virtgpu_resource_create), DRM_IOCTL_VIRTGPU_RESOURCE_CREATE, &rc, "VIRTGPU_RESOURCE_CREATE 64 KiB buffer") >= 0) {
        printf("    bo_handle=%u res_handle=%u size=%u stride=%u\n", rc.bo_handle, rc.res_handle, rc.size, rc.stride);

        struct drm_virtgpu_resource_info ri = { .bo_handle = rc.bo_handle };
        if (lxioctl(fd, LX_IOWR(0x40 + 0x05, struct drm_virtgpu_resource_info), DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &ri, "VIRTGPU_RESOURCE_INFO") >= 0)
            printf("    res_handle=%u size=%u blob_mem=%u\n", ri.res_handle, ri.size, ri.blob_mem);

        struct drm_virtgpu_map mp = { .handle = rc.bo_handle };
        if (lxioctl(fd, LX_IOWR(0x40 + 0x01, struct drm_virtgpu_map), DRM_IOCTL_VIRTGPU_MAP, &mp, "VIRTGPU_MAP") >= 0) {
            printf("    mmap offset 0x%llx\n", (unsigned long long)mp.offset);
            uint8_t *m = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)mp.offset);
            if (m == MAP_FAILED) { printf("    mmap(fd, offset): %s\n", strerror(errno)); fails++; }
            else {
                for (int i = 0; i < 65536; i++) m[i] = (uint8_t)(i * 7);
                int bad = 0; for (int i = 0; i < 65536; i++) bad += m[i] != (uint8_t)(i * 7);
                printf("    mmap(MAP_SHARED, fd, offset) = %p, wrote+read 64 KiB, %d mismatches\n", (void *)m, bad);
                /* second mapping of the same object must alias the first */
                uint8_t *m2 = mmap(NULL, 65536, PROT_READ, MAP_SHARED, fd, (off_t)mp.offset);
                if (m2 != MAP_FAILED) { printf("    second mapping %p aliases: %s\n", (void *)m2, memcmp(m, m2, 65536) == 0 ? "yes" : "NO"); munmap(m2, 65536); }
                munmap(m, 65536);
            }
        }

        struct drm_virtgpu_3d_transfer_to_host th = { .bo_handle = rc.bo_handle, .box = { 0, 0, 0, 65536, 1, 1 } };
        lxioctl(fd, LX_IOWR(0x40 + 0x07, struct drm_virtgpu_3d_transfer_to_host), DRM_IOCTL_VIRTGPU_TRANSFER_TO_HOST, &th, "VIRTGPU_TRANSFER_TO_HOST");
        struct drm_virtgpu_3d_wait wt = { .handle = rc.bo_handle };
        lxioctl(fd, LX_IOWR(0x40 + 0x08, struct drm_virtgpu_3d_wait), DRM_IOCTL_VIRTGPU_WAIT, &wt, "VIRTGPU_WAIT");

        /* 7. fd-returning ioctls: what kind of number comes back? */
        struct drm_prime_handle ph = { .handle = rc.bo_handle, .flags = DRM_CLOEXEC | DRM_RDWR, .fd = -1 };
        if (lxioctl(fd, LX_IOWR(0x2d, struct drm_prime_handle), DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph, "PRIME_HANDLE_TO_FD") >= 0) {
            struct stat fst; int ok = fstat(ph.fd, &fst) == 0;
            printf("    returned fd=%d; fstat in this process: %s\n", ph.fd, ok ? "valid" : strerror(errno));
        }

        struct drm_virtgpu_execbuffer eb = { .flags = VIRTGPU_EXECBUF_FENCE_FD_OUT, .size = 0, .fence_fd = -1 };
        if (lxioctl(fd, LX_IOWR(0x40 + 0x02, struct drm_virtgpu_execbuffer), DRM_IOCTL_VIRTGPU_EXECBUFFER, &eb, "VIRTGPU_EXECBUFFER (empty, FENCE_FD_OUT)") >= 0) {
            struct stat fst; int ok = eb.fence_fd >= 0 && fstat(eb.fence_fd, &fst) == 0;
            printf("    fence_fd=%d; fstat in this process: %s\n", eb.fence_fd, ok ? "valid" : strerror(errno));
        }

        /* libdrm's helper for such numbers, if this QNX libdrm has it */
        void *ld = dlopen("libdrm.so.2", RTLD_NOW);
        int (*getclientfd)(int, int, int) = ld ? (int (*)(int, int, int))dlsym(ld, "drmGetClientFD") : NULL;
        printf("libdrm.so.2 drmGetClientFD: %s\n", getclientfd ? "present" : (ld ? "absent" : dlerror()));
        int sfd[2] = { ph.fd, eb.fence_fd };
        for (int i = 0; getclientfd && i < 2; i++) {
            if (sfd[i] < 0) continue;
            int cfd = getclientfd(fd, sfd[i], 0); struct stat fst;
            printf("    drmGetClientFD(drm, %d /* %s */) = %d; fstat: %s", sfd[i], i ? "fence_fd" : "prime fd", cfd,
                   cfd >= 0 && fstat(cfd, &fst) == 0 ? "valid" : strerror(errno));
            if (cfd >= 0 && fstat(cfd, &fst) == 0) printf(" (mode 0%o, rdev 0x%llx, size %lld)", (unsigned)fst.st_mode, (unsigned long long)fst.st_rdev, (long long)fst.st_size);
            printf("\n");
        }

        struct drm_gem_close gcl = { .handle = rc.bo_handle };
        lxioctl(fd, LX_IOW(0x09, struct drm_gem_close), DRM_IOCTL_GEM_CLOSE, &gcl, "GEM_CLOSE");
    }
    printf("%s: %d failed calls\n", fails ? "SOME FAILED" : "ALL OK", fails);
    close(fd);
    return fails != 0;
}
