/* Read-only DualSense Gyro & Accelerometer probe for PS5 GTA VI (PPSA38500).
 * Temporarily hooks CPad::Update's scePadReadState call (0x084123fd -> cave 0x08f6a200)
 * to snapshot ScePadData into 0x0e7c2200 for 10 seconds, then restores original 5 bytes.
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
#define LOG_PATH    DIR_ "/gyro_probe.log"
#define TITLE       "PPSA38500"

#define RVA_HOOK         0x084123fdull
#define RVA_CAVE         0x08f6a200ull
#define RVA_SNAP         0x0e7c2200ull
#define RVA_CAM_DIR      0x0adb8a30ull
#define RVA_DIR_INVEH    0x0c1cull

typedef struct { char pad[45]; char msg[3075]; } notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);
int sceKernelGetAppInfo(pid_t pid, void *info);

typedef struct { uint16_t x; uint16_t y; uint8_t finger; uint8_t pad[3]; } ScePadTouch;
typedef struct {
    uint8_t fingers; uint8_t pad1[3]; uint32_t pad2; ScePadTouch touch[2];
} ScePadTouchData;
typedef struct {
    uint32_t buttons;
    struct { uint8_t x; uint8_t y; } leftStick;
    struct { uint8_t x; uint8_t y; } rightStick;
    struct { uint8_t l2; uint8_t r2; } analogButtons;
    uint16_t padding;
    struct { float x, y, z, w; } quat;
    struct { float x, y, z; } vel;
    struct { float x, y, z; } accel;
    ScePadTouchData touchData;
    uint8_t connected;
    uint8_t _align[3];
} ScePadDataHead;

typedef struct {
    uint32_t hits;
    int32_t  rc;
    int32_t  handle;
    uint32_t _pad;
    ScePadDataHead pad;
} GyroSnap;

static const uint8_t ORIG_BYTES[5] = { 0xe8, 0x8e, 0x4f, 0xb5, 0x00 };
static const uint8_t CAVE_BYTES[116] = {
    0x56, 0x57, 0x48, 0x83, 0xec, 0x08, 0xe8, 0x85, 0xd1, 0xff, 0xff, 0x48,
    0x83, 0xc4, 0x08, 0x5f, 0x5e, 0x51, 0x52, 0x48, 0x8d, 0x15, 0xe6, 0x7f,
    0x85, 0x05, 0xff, 0x02, 0x89, 0x42, 0x04, 0x89, 0x7a, 0x08, 0x48, 0x8b,
    0x0e, 0x48, 0x89, 0x4a, 0x10, 0x48, 0x8b, 0x4e, 0x08, 0x48, 0x89, 0x4a,
    0x18, 0x48, 0x8b, 0x4e, 0x10, 0x48, 0x89, 0x4a, 0x20, 0x48, 0x8b, 0x4e,
    0x18, 0x48, 0x89, 0x4a, 0x28, 0x48, 0x8b, 0x4e, 0x20, 0x48, 0x89, 0x4a,
    0x30, 0x48, 0x8b, 0x4e, 0x28, 0x48, 0x89, 0x4a, 0x38, 0x48, 0x8b, 0x4e,
    0x30, 0x48, 0x89, 0x4a, 0x40, 0x48, 0x8b, 0x4e, 0x38, 0x48, 0x89, 0x4a,
    0x48, 0x48, 0x8b, 0x4e, 0x40, 0x48, 0x89, 0x4a, 0x50, 0x48, 0x8b, 0x4e,
    0x48, 0x48, 0x89, 0x4a, 0x58, 0x5a, 0x59, 0xc3
};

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
    klog_printf("[gyro-probe] %s\n", b);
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
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info)) return -1;
    for (size_t i = 0; i + 9 <= sizeof info; i++) {
        size_t k;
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
    uint8_t *buf;
    pid_t found = -1;
    char tid[16];
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !(buf = malloc(sz))) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0)) { free(buf); return -1; }
    for (uint8_t *p = buf; p < buf + sz;) {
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
        va += c; p += c; len -= c;
    }
    return 0;
}

static uint64_t rd_u64(uint64_t va) {
    uint64_t v = 0;
    if (va >= 0x400000ull && (va & 7) == 0) phys_rw(va, &v, 8, 0);
    return v;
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

    uint8_t cur[5] = {0};
    if (phys_rw(base + RVA_HOOK, cur, sizeof cur, 0) != 0) {
        lg("ERROR: failed reading hook site");
        if (g_log) fclose(g_log);
        return 1;
    }
    if (memcmp(cur, ORIG_BYTES, sizeof cur) != 0) {
        lg("ERROR: hook bytes mismatch: %02x %02x %02x %02x %02x",
           cur[0], cur[1], cur[2], cur[3], cur[4]);
        if (g_log) fclose(g_log);
        return 1;
    }

    uint8_t zeros[128];
    memset(zeros, 0, sizeof zeros);
    uint8_t patch[5];
    int32_t rel = (int32_t)((int64_t)RVA_CAVE - ((int64_t)RVA_HOOK + 5));
    patch[0] = 0xe8;
    memcpy(patch + 1, &rel, 4);

    if (phys_rw(base + RVA_SNAP, zeros, sizeof zeros, 1) != 0 ||
        phys_rw(base + RVA_CAVE, (void *)CAVE_BYTES, sizeof CAVE_BYTES, 1) != 0 ||
        phys_rw(base + RVA_HOOK, patch, sizeof patch, 1) != 0) {
        lg("ERROR: failed installing cave/hook");
        phys_rw(base + RVA_HOOK, (void *)ORIG_BYTES, sizeof ORIG_BYTES, 1);
        if (g_log) fclose(g_log);
        return 1;
    }

    uint64_t dir = rd_u64(base + RVA_CAM_DIR);
    uint8_t inveh = 0;
    if (dir) phys_rw(dir + RVA_DIR_INVEH, &inveh, 1, 0);
    lg("ATTACHED pid=%d base=0x%llx dir=0x%llx in_veh=%u",
       pid, (unsigned long long)base, (unsigned long long)dir, (unsigned)inveh);

    notify("Gyro Probe: Tilt & rotate DualSense now (10s)...");
    float vx_min = 1e9f, vx_max = -1e9f, vy_min = 1e9f, vy_max = -1e9f, vz_min = 1e9f, vz_max = -1e9f;
    float ax_min = 1e9f, ax_max = -1e9f, ay_min = 1e9f, ay_max = -1e9f, az_min = 1e9f, az_max = -1e9f;

    for (int i = 0; i < 50; i++) {
        GyroSnap s;
        memset(&s, 0, sizeof s);
        phys_rw(base + RVA_SNAP, &s, sizeof s, 0);

        if (s.hits > 0 && s.rc == 0 && s.pad.connected) {
            if (s.pad.vel.x < vx_min) vx_min = s.pad.vel.x; if (s.pad.vel.x > vx_max) vx_max = s.pad.vel.x;
            if (s.pad.vel.y < vy_min) vy_min = s.pad.vel.y; if (s.pad.vel.y > vy_max) vy_max = s.pad.vel.y;
            if (s.pad.vel.z < vz_min) vz_min = s.pad.vel.z; if (s.pad.vel.z > vz_max) vz_max = s.pad.vel.z;
            if (s.pad.accel.x < ax_min) ax_min = s.pad.accel.x; if (s.pad.accel.x > ax_max) ax_max = s.pad.accel.x;
            if (s.pad.accel.y < ay_min) ay_min = s.pad.accel.y; if (s.pad.accel.y > ay_max) ay_max = s.pad.accel.y;
            if (s.pad.accel.z < az_min) az_min = s.pad.accel.z; if (s.pad.accel.z > az_max) az_max = s.pad.accel.z;
        }

        if ((i % 5) == 0) {
            lg("[%02d] hits=%u rc=0x%x h=0x%x conn=%u btn=0x%08x L=%u,%u R=%u,%u vel=(%.3f,%.3f,%.3f) acc=(%.3f,%.3f,%.3f) quat=(%.3f,%.3f,%.3f,%.3f)",
               i, s.hits, (unsigned)s.rc, (unsigned)s.handle, s.pad.connected, (unsigned)s.pad.buttons,
               s.pad.leftStick.x, s.pad.leftStick.y, s.pad.rightStick.x, s.pad.rightStick.y,
               s.pad.vel.x, s.pad.vel.y, s.pad.vel.z,
               s.pad.accel.x, s.pad.accel.y, s.pad.accel.z,
               s.pad.quat.x, s.pad.quat.y, s.pad.quat.z, s.pad.quat.w);
        }
        usleep(200000);
    }

    phys_rw(base + RVA_HOOK, (void *)ORIG_BYTES, sizeof ORIG_BYTES, 1);
    usleep(50000);
    lg("Hook restored cleanly");
    lg("VEL range: x=[%.3f..%.3f] y=[%.3f..%.3f] z=[%.3f..%.3f]",
       vx_min, vx_max, vy_min, vy_max, vz_min, vz_max);
    lg("ACC range: x=[%.3f..%.3f] y=[%.3f..%.3f] z=[%.3f..%.3f]",
       ax_min, ax_max, ay_min, ay_max, az_min, az_max);

    notify("Gyro Probe: Done!");
    if (g_log) fclose(g_log);
    return 0;
}
