/* Read-only live PS5 Auto-Layer discovery probe for GTA VI (PPSA38500 v01.002.001).
 * Captures g_camGameplayDirector (0x0adb8a30) across On-Foot, In-Car, and Map/Pause states.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <unistd.h>
#include <ps5/kernel.h>
#include <ps5/klog.h>

#define DIR_        "/data/rawaim"
#define LOG_PATH    DIR_ "/veh_probe.log"
#define TITLE       "PPSA38500"

#define RVA_CAM_DIR      0x0adb8a30ull
#define RVA_CAM_TIME_MS  0x0e799610ull
#define RVA_GAME_TIME    0x0e768850ull

typedef struct { char pad[45]; char msg[3075]; } notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);
int sceKernelGetAppInfo(pid_t pid, void *info);

static FILE *g_log;
static void lg(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    printf("%s\n", b);
    fflush(stdout);
    if (g_log) { fprintf(g_log, "%s\n", b); fflush(g_log); }
    klog_printf("[veh-probe] %s\n", b);
}

static void notify(const char *fmt, ...) {
    notify_t n;
    va_list ap;
    memset(&n, 0, sizeof n);
    va_start(ap, fmt);
    vsnprintf(n.msg, 2000, fmt, ap);
    va_end(ap);
    lg("NOTE: %s", n.msg);
    sceKernelSendNotificationRequest(0, &n, sizeof n, 0);
}

static int title_of(pid_t pid, char out[16]) {
    uint8_t info[0x100];
    size_t i, k;
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info)) return -1;
    for (i = 0; i + 9 <= sizeof info; i++) {
        for (k = 0; k < 9; k++) {
            uint8_t c = info[i + k];
            if (k < 4 ? (c < 'A' || c > 'Z') : (c < '0' || c > '9')) break;
        }
        if (k == 9) { memcpy(out, info + i, 9); out[9] = 0; return 0; }
    }
    return -1;
}

static pid_t find_gta(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t sz = 0;
    uint8_t *buf, *p;
    pid_t found = -1;
    char tid[16];
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !(buf = malloc(sz))) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0)) { free(buf); return -1; }
    for (p = buf; p < buf + sz;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0) break;
        p += ki->ki_structsize;
        if (ki->ki_pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9)) continue;
        if (!title_of(ki->ki_pid, tid) && !strcmp(tid, TITLE)) { found = ki->ki_pid; break; }
    }
    free(buf);
    return found;
}

static uint64_t eboot_base(pid_t pid) {
    uint32_t h;
    if (kernel_dynlib_handle(pid, "eboot.bin", &h)) return 0;
    intptr_t b = kernel_dynlib_mapbase_addr(pid, h);
    return b > 0 ? (uint64_t)b : 0;
}

static uint64_t g_dmap, g_cr3;
static uint64_t proc_cr3(pid_t pid) {
    intptr_t proc = kernel_get_proc(pid);
    if (!proc || !KERNEL_OFFSET_VMSPACE_VM_PMAP) return 0;
    uint64_t vms = (uint64_t)kernel_getlong(proc + KERNEL_OFFSET_PROC_P_VMSPACE);
    uint64_t d[2];
    if (!vms || kernel_copyout((intptr_t)(vms + KERNEL_OFFSET_VMSPACE_VM_PMAP + 32), d, sizeof d)) return 0;
    g_dmap = d[0] - d[1];
    return d[1];
}

static uint64_t v2p(uint64_t va, uint64_t *lim) {
    uint64_t e = g_cr3 & 0x000ffffffffff000ull;
    for (int sh = 39; sh >= 12; sh -= 9) {
        e = (uint64_t)kernel_getlong((intptr_t)(g_dmap + e + ((va >> sh) & 0x1ff) * 8));
        if (!(e & 1)) return (uint64_t)-1;
        if ((e & 0x80) || sh == 12) {
            e &= (1ull << 52) - (1ull << sh);
            e |= va & ((1ull << sh) - 1);
            if (lim) *lim = (e | ((1ull << sh) - 1)) + 1;
            return e;
        }
        e &= 0x000ffffffffff000ull;
    }
    return (uint64_t)-1;
}

static int phys_rw(uint64_t va, void *buf, size_t len, int wr) {
    uint8_t *p = buf;
    while (len) {
        uint64_t lim = 0, pa = v2p(va, &lim);
        if (pa == (uint64_t)-1) return -1;
        size_t c = (size_t)(lim - pa);
        if (c > len) c = len;
        int r = wr ? kernel_copyin(p, (intptr_t)(g_dmap + pa), c)
                   : kernel_copyout((intptr_t)(g_dmap + pa), p, c);
        if (r) return -1;
        va += c;
        p += c;
        len -= c;
    }
    return 0;
}

static uint64_t rd_u64(uint64_t va) {
    uint64_t v = 0;
    if (va >= 0x400000ull && (va & 7) == 0) phys_rw(va, &v, 8, 0);
    return v;
}

static uint32_t rd_u32(uint64_t va) {
    uint32_t v = 0;
    if (va >= 0x400000ull && (va & 3) == 0) phys_rw(va, &v, 4, 0);
    return v;
}

typedef struct {
    uint8_t  buf[0xd00];
    uint32_t d_cam;
    uint32_t d_game;
    uint64_t cam230, vt230;
    uint64_t ptr238, vt238;
    uint64_t cam910, vt910;
} snap_t;

static int is_heap_ptr(uint64_t p) {
    return p >= 0x10000000ull && p < 0x800000000000ull && (p & 7) == 0;
}

static uint64_t safe_vt(uint64_t obj, uint64_t base) {
    if (!is_heap_ptr(obj)) return 0;
    uint64_t vt = rd_u64(obj);
    if (vt >= base && vt < base + 0x10000000ull) return vt - base;
    return vt;
}

static void take_snap(uint64_t base, uint64_t dir, snap_t *s) {
    memset(s, 0, sizeof *s);
    phys_rw(dir, s->buf, sizeof s->buf, 0);
    uint32_t cam_t0  = rd_u32(base + RVA_CAM_TIME_MS);
    uint32_t game_t0 = rd_u32(base + RVA_GAME_TIME);
    usleep(200000);
    uint32_t cam_t1  = rd_u32(base + RVA_CAM_TIME_MS);
    uint32_t game_t1 = rd_u32(base + RVA_GAME_TIME);
    s->d_cam  = cam_t1 - cam_t0;
    s->d_game = game_t1 - game_t0;
    memcpy(&s->cam230, s->buf + 0x230, 8);
    memcpy(&s->ptr238, s->buf + 0x238, 8);
    memcpy(&s->cam910, s->buf + 0x910, 8);
    s->vt230 = safe_vt(s->cam230, base);
    s->vt238 = safe_vt(s->ptr238, base);
    s->vt910 = safe_vt(s->cam910, base);
}

static void print_snap(const char *tag, const snap_t *s) {
    lg("[%s] d_cam=%u d_game=%u", tag, s->d_cam, s->d_game);
    lg("  cam230=0x%llx (vt=+0x%llx)  ptr238=0x%llx (vt=+0x%llx)  cam910=0x%llx (vt=+0x%llx)",
       (unsigned long long)s->cam230, (unsigned long long)s->vt230,
       (unsigned long long)s->ptr238, (unsigned long long)s->vt238,
       (unsigned long long)s->cam910, (unsigned long long)s->vt910);
}

int main(void) {
    mkdir(DIR_, 0777);
    g_log = fopen(LOG_PATH, "w");

    pid_t pid = find_gta();
    if (pid <= 0) {
        lg("ERROR: %s not running", TITLE);
        if (g_log) fclose(g_log);
        return 1;
    }
    uint64_t base = eboot_base(pid);
    g_cr3 = proc_cr3(pid);
    if (!base || !g_cr3) {
        lg("ERROR: attach failed");
        if (g_log) fclose(g_log);
        return 1;
    }
    uint64_t dir = rd_u64(base + RVA_CAM_DIR);
    if (!dir) {
        lg("ERROR: g_camGameplayDirector is NULL");
        if (g_log) fclose(g_log);
        return 1;
    }
    lg("ATTACHED pid=%d base=0x%llx dir=0x%llx",
       pid, (unsigned long long)base, (unsigned long long)dir);

    snap_t *s_foot = malloc(sizeof(snap_t));
    snap_t *s_car  = malloc(sizeof(snap_t));
    snap_t *s_map  = malloc(sizeof(snap_t));
    if (!s_foot || !s_car || !s_map) {
        lg("ERROR: malloc failed");
        free(s_foot); free(s_car); free(s_map);
        if (g_log) fclose(g_log);
        return 1;
    }

    notify("AutoLayer Probe: 1/3 Stay ON FOOT (3s)...");
    sleep(3);
    take_snap(base, dir, s_foot);

    notify("AutoLayer Probe: 2/3 GET INTO CAR now (7s)...");
    sleep(7);
    take_snap(base, dir, s_car);

    notify("AutoLayer Probe: 3/3 OPEN MAP now (5s)...");
    sleep(5);
    take_snap(base, dir, s_map);

    notify("AutoLayer Probe: Done!");

    lg("=== Phase Snapshots ===");
    print_snap("FOOT", s_foot);
    print_snap("CAR ", s_car);
    print_snap("MAP ", s_map);

    lg("=== Byte diffs in dir + 0x0c00 .. 0x0c60 ===");
    for (int off = 0x0c00; off < 0x0c60; off++) {
        uint8_t a = s_foot->buf[off], b = s_car->buf[off], c = s_map->buf[off];
        if (a != b || b != c) {
            lg("  +0x%04x: foot=0x%02x car=0x%02x map=0x%02x", off, a, b, c);
        }
    }

    lg("=== Pointer diffs (FOOT != CAR) in dir + 0x0000 .. 0x0d00 ===");
    for (int off = 0; off < 0x0d00; off += 8) {
        uint64_t a = 0, b = 0, c = 0;
        memcpy(&a, s_foot->buf + off, 8);
        memcpy(&b, s_car->buf  + off, 8);
        memcpy(&c, s_map->buf  + off, 8);
        if (a == b) continue;
        if (!is_heap_ptr(a) && !is_heap_ptr(b)) continue;
        uint64_t vta = safe_vt(a, base);
        uint64_t vtb = safe_vt(b, base);
        lg("  +0x%04x: foot=0x%llx (vt=+0x%llx) car=0x%llx (vt=+0x%llx) map=0x%llx",
           off, (unsigned long long)a, (unsigned long long)vta,
           (unsigned long long)b, (unsigned long long)vtb,
           (unsigned long long)c);
    }

    free(s_foot); free(s_car); free(s_map);
    if (g_log) fclose(g_log);
    return 0;
}
