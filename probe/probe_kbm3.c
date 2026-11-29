/* Live PS5 HUD-icon & slot[0] probe v3 for GTA VI (PPSA38500 v01.002.001).
 * Reads PROMPT_SRC1/2, ICON_MODE, slot[0], temporarily writes 0x00005700 (VK_W on dev 0)
 * for 5 seconds, observes if the game keeps it, and restores original values.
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
#define LOG_PATH    DIR_ "/kbm_probe3.log"
#define TITLE       "PPSA38500"

#define RVA_PROMPT_SRC1  0x0d7b6674ull
#define RVA_PROMPT_SRC2  0x0d7b6678ull
#define RVA_ICON_MODE    0x0d7b3074ull
#define RVA_DEV_SLOTS    0x0d7b55d0ull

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
    klog_printf("[kbm-probe3] %s\n", b);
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

static uint32_t rd_u32(uint64_t va) {
    uint32_t v = 0;
    if (va >= 0x400000ull && (va & 3) == 0) phys_rw(va, &v, 4, 0);
    return v;
}

static int wr_u32(uint64_t va, uint32_t v) {
    if (va < 0x400000ull || (va & 3) != 0) return -1;
    return phys_rw(va, &v, 4, 1);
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
        lg("ERROR: attach failed pid=%d base=0x%llx cr3=0x%llx",
           pid, (unsigned long long)base, (unsigned long long)g_cr3);
        if (g_log) fclose(g_log);
        return 1;
    }
    lg("ATTACHED pid=%d base=0x%llx cr3=0x%llx",
       pid, (unsigned long long)base, (unsigned long long)g_cr3);

    uint32_t orig_s1 = rd_u32(base + RVA_PROMPT_SRC1);
    uint32_t orig_s2 = rd_u32(base + RVA_PROMPT_SRC2);
    uint32_t icon_mode = rd_u32(base + RVA_ICON_MODE);
    lg("=== Initial Prompt State ===");
    lg("  PROMPT_SRC1 (0x0d7b6674) = 0x%08x", orig_s1);
    lg("  PROMPT_SRC2 (0x0d7b6678) = 0x%08x", orig_s2);
    lg("  ICON_MODE   (0x0d7b3074) = 0x%08x (%u)", icon_mode, icon_mode);

    uint64_t slot0[7];
    memset(slot0, 0, sizeof slot0);
    phys_rw(base + RVA_DEV_SLOTS, slot0, sizeof slot0, 0);
    lg("=== slot[0] (0x0d7b55d0, 0x38 bytes) ===");
    for (int i = 0; i < 7; i++) {
        lg("  +0x%02x: 0x%016llx", i * 8, (unsigned long long)slot0[i]);
    }

    notify("KBM Icon Test: Switching to Keyboard mode (5s)...");
    uint32_t test_val = 0x00005700u;
    wr_u32(base + RVA_PROMPT_SRC1, test_val);
    wr_u32(base + RVA_PROMPT_SRC2, test_val);

    lg("=== Keyboard Icon Test (5s, val=0x%08x) ===", test_val);
    for (int it = 0; it < 50; it++) {
        usleep(100000);
        if (it == 0 || it == 10 || it == 25 || it == 49) {
            uint32_t s1 = rd_u32(base + RVA_PROMPT_SRC1);
            uint32_t s2 = rd_u32(base + RVA_PROMPT_SRC2);
            lg("  iter=%2d: PROMPT_SRC1=0x%08x PROMPT_SRC2=0x%08x", it, s1, s2);
        }
    }

    wr_u32(base + RVA_PROMPT_SRC1, orig_s1);
    wr_u32(base + RVA_PROMPT_SRC2, orig_s2);
    notify("KBM Icon Test: Restored DualSense");

    if (g_log) fclose(g_log);
    return 0;
}
