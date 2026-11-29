/* Live PS5 keyboard/input discovery probe for GTA VI (PPSA38500 v01.002.001).
 * Inspects g_Devices[32], ioKeyboardMouse (0xe063540), listener list,
 * staging/double-buffer keyboard arrays, and tests writing VK_W (0x57) to staging.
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
#define LOG_PATH    DIR_ "/kbm_probe.log"
#define TITLE       "PPSA38500"

#define RVA_DEVICES      0x0e63afa8ull
#define RVA_KBM_DEV      0x0e063540ull
#define RVA_KBM_INIT     0x0e063580ull
#define RVA_KB_KEYS      0x0e063108ull
#define RVA_KB_STAGING   0x0e063308ull
#define RVA_KB_ACTIVE    0x0e063408ull
#define RVA_KB_FLAG1     0x0e063434ull
#define RVA_KB_FLAG2     0x0e063435ull
#define RVA_KB_FLAG3     0x0e065fc8ull
#define RVA_IDLE_FLAG    0x0aae958dull
#define RVA_LAST_IN_TIME 0x0aae9594ull

#define VK_W 0x57u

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
    klog_printf("[kbm-probe] %s\n", b);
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

static uint8_t rd_u8(uint64_t va) {
    uint8_t v = 0;
    if (va >= 0x400000ull) phys_rw(va, &v, 1, 0);
    return v;
}

static int wr_u8(uint64_t va, uint8_t v) {
    if (va < 0x400000ull) return -1;
    return phys_rw(va, &v, 1, 1);
}

static void fmt_rva(uint64_t ptr, uint64_t base, char *out, size_t sz) {
    if (ptr >= base && ptr < base + 0x10000000ull) {
        snprintf(out, sz, "0x%llx (RVA +0x%llx)",
                 (unsigned long long)ptr, (unsigned long long)(ptr - base));
    } else {
        snprintf(out, sz, "0x%llx", (unsigned long long)ptr);
    }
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
    lg("ATTACHED pid=%d base=0x%llx cr3=0x%llx dmap=0x%llx",
       pid, (unsigned long long)base, (unsigned long long)g_cr3, (unsigned long long)g_dmap);

    /* 2. Dump non-NULL entries of g_Devices[0..31] */
    uint64_t devs[32];
    memset(devs, 0, sizeof devs);
    phys_rw(base + RVA_DEVICES, devs, sizeof devs, 0);
    lg("=== g_Devices[0..31] ===");
    for (int i = 0; i < 32; i++) {
        if (!devs[i]) continue;
        uint64_t vt = rd_u64(devs[i]);
        char pbuf[64], vbuf[64];
        fmt_rva(devs[i], base, pbuf, sizeof pbuf);
        fmt_rva(vt, base, vbuf, sizeof vbuf);
        lg("  slot[%2d]: obj=%s  vt=%s", i, pbuf, vbuf);
    }

    /* 3. Dump ioKeyboardMouse (0xe063540, 0x48 bytes) & listener list */
    uint64_t kbm_q[9];
    memset(kbm_q, 0, sizeof kbm_q);
    phys_rw(base + RVA_KBM_DEV, kbm_q, sizeof kbm_q, 0);
    lg("=== ioKeyboardMouse (0x%llx) ===", (unsigned long long)(base + RVA_KBM_DEV));
    for (int i = 0; i < 9; i++) {
        uint32_t lo = (uint32_t)(kbm_q[i] & 0xffffffffu);
        uint32_t hi = (uint32_t)(kbm_q[i] >> 32);
        float flo, fhi;
        memcpy(&flo, &lo, 4);
        memcpy(&fhi, &hi, 4);
        lg("  +0x%02x: 0x%016llx  (u32: 0x%08x / 0x%08x, f: %.4f / %.4f)",
           i * 8, (unsigned long long)kbm_q[i], lo, hi, flo, fhi);
    }

    lg("=== ioKeyboardMouse listeners (+0x08) ===");
    uint64_t node = kbm_q[1];
    uint64_t visited[16];
    int nvis = 0;
    for (int step = 0; step < 16 && node >= 0x400000ull && (node & 7) == 0; step++) {
        int dup = 0;
        for (int k = 0; k < nvis; k++) {
            if (visited[k] == node) { dup = 1; break; }
        }
        if (dup) { lg("  [loop detected at 0x%llx]", (unsigned long long)node); break; }
        visited[nvis++] = node;
        uint64_t nd[4] = {0, 0, 0, 0};
        if (phys_rw(node, nd, sizeof nd, 0) != 0) {
            lg("  [%d] unreadable node 0x%llx", step, (unsigned long long)node);
            break;
        }
        char obuf[64], cbuf[64];
        fmt_rva(nd[0], base, obuf, sizeof obuf);
        fmt_rva(nd[1], base, cbuf, sizeof cbuf);
        lg("  [%2d] node=0x%llx obj=%s cb=%s next=0x%llx",
           step, (unsigned long long)node, obuf, cbuf, (unsigned long long)nd[3]);
        node = nd[3];
    }
    if (nvis == 0) lg("  (empty listener list: head=0x%llx)", (unsigned long long)kbm_q[1]);

    /* 4. Flags & timestamps */
    uint8_t f1 = rd_u8(base + RVA_KB_FLAG1);
    uint8_t f2 = rd_u8(base + RVA_KB_FLAG2);
    uint8_t f3 = rd_u8(base + RVA_KB_FLAG3);
    uint8_t kinit = rd_u8(base + RVA_KBM_INIT);
    uint8_t idle = rd_u8(base + RVA_IDLE_FLAG);
    uint32_t last_in = rd_u32(base + RVA_LAST_IN_TIME);
    lg("=== Flags ===");
    lg("  flag1(0xe063434)=%u flag2(0xe063435)=%u flag3(0xe065fc8)=%u kbm_init(0xe063580)=%u",
       f1, f2, f3, kinit);
    lg("  idle_flag(0xaae958d)=%u last_in_time(0xaae9594)=%u", idle, last_in);

    /* 5. Sample active_buf twice 100ms apart */
    uint32_t act0 = rd_u32(base + RVA_KB_ACTIVE);
    usleep(100000);
    uint32_t act1 = rd_u32(base + RVA_KB_ACTIVE);
    lg("=== active_buf (0xe063408) === t0=%u -> t+100ms=%u", act0, act1);

    /* 6. Notify and test VK_W (0x57) in staging */
    notify("KBM Probe: Holding W for 1.5s...");
    if (wr_u8(base + RVA_KB_STAGING + VK_W, 0x80) != 0) {
        lg("ERROR: failed to write staging[0x57]");
    }
    lg("=== VK_W (0x57) staging test (1.5s, no rewrite) ===");
    for (int it = 0; it < 30; it++) {
        usleep(50000);
        if (it == 0 || it == 5 || it == 15 || it == 29) {
            uint8_t stg = rd_u8(base + RVA_KB_STAGING + VK_W);
            uint32_t act = rd_u32(base + RVA_KB_ACTIVE);
            uint8_t k0 = rd_u8(base + RVA_KB_KEYS + VK_W);
            uint8_t k1 = rd_u8(base + RVA_KB_KEYS + 0x100 + VK_W);
            uint8_t idl = rd_u8(base + RVA_IDLE_FLAG);
            uint32_t lit = rd_u32(base + RVA_LAST_IN_TIME);
            lg("  iter=%2d: staging=0x%02x active=%u keys[0]=0x%02x keys[1]=0x%02x idle=%u last_in=%u",
               it, stg, act, k0, k1, idl, lit);
        }
    }

    /* 8. Always clear staging[VK_W] */
    wr_u8(base + RVA_KB_STAGING + VK_W, 0x00);
    notify("KBM Probe: Done (W released)");

    if (g_log) fclose(g_log);
    return 0;
}
