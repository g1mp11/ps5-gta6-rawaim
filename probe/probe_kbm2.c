/* Read-only live PS5 probe v2 for GTA VI (PPSA38500 v01.002.001).
 * Inspects InputStateTable SwissTable (0x0d7b3390), g_ActiveDeviceIdx (0x0d7b6640),
 * HUD prompt source (0x0d7b6674/0x0d7b6678), and device-context slots (0x0d7b55d0).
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
#define LOG_PATH    DIR_ "/kbm_probe2.log"
#define TITLE       "PPSA38500"

#define RVA_INPUT_TABLE  0x0d7b3390ull
#define RVA_DEV_SLOTS    0x0d7b55d0ull
#define RVA_ACTIVE_DEV   0x0d7b6640ull
#define RVA_PROMPT_SRC1  0x0d7b6674ull
#define RVA_PROMPT_SRC2  0x0d7b6678ull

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
    klog_printf("[kbm-probe2] %s\n", b);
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

static uint8_t rd_u8(uint64_t va) {
    uint8_t v = 0;
    if (va >= 0x400000ull) phys_rw(va, &v, 1, 0);
    return v;
}

typedef struct { uint32_t val; uint32_t cnt; } hist_entry_t;
static void hist_add(hist_entry_t *h, int *n, int max_n, uint32_t val) {
    for (int i = 0; i < *n; i++) {
        if (h[i].val == val) { h[i].cnt++; return; }
    }
    if (*n < max_n) {
        h[*n].val = val;
        h[*n].cnt = 1;
        (*n)++;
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
    lg("ATTACHED pid=%d base=0x%llx cr3=0x%llx",
       pid, (unsigned long long)base, (unsigned long long)g_cr3);

    /* 1. Active device & prompt sources */
    uint8_t active_dev = rd_u8(base + RVA_ACTIVE_DEV);
    uint32_t psrc1 = rd_u32(base + RVA_PROMPT_SRC1);
    uint32_t psrc2 = rd_u32(base + RVA_PROMPT_SRC2);
    lg("=== Globals ===");
    lg("  ACTIVE_DEV  (0x0d7b6640) = %u (0x%02x)", active_dev, active_dev);
    lg("  PROMPT_SRC1 (0x0d7b6674) = 0x%08x", psrc1);
    lg("  PROMPT_SRC2 (0x0d7b6678) = 0x%08x", psrc2);

    /* 2. 8 device-context slots at 0x0d7b55d0 (stride 0x38) */
    lg("=== Device-Context Slots (0x0d7b55d0, stride 0x38) ===");
    for (int i = 0; i < 8; i++) {
        uint8_t slot[0x38];
        memset(slot, 0, sizeof slot);
        phys_rw(base + RVA_DEV_SLOTS + (uint64_t)i * 0x38ull, slot, sizeof slot, 0);
        uint64_t q0 = 0, q1 = 0;
        memcpy(&q0, slot + 0x00, 8);
        memcpy(&q1, slot + 0x08, 8);
        uint8_t dev_idx = slot[0x30];
        lg("  slot[%d]: dev_idx=%3u (0x%02x) q0=0x%016llx q1=0x%016llx",
           i, dev_idx, dev_idx, (unsigned long long)q0, (unsigned long long)q1);
    }

    /* 3. InputStateTable SwissTable at 0x0d7b3390 */
    uint64_t tbl_hdr[2] = {0, 0};
    phys_rw(base + RVA_INPUT_TABLE, tbl_hdr, sizeof tbl_hdr, 0);
    uint32_t num_groups = (uint32_t)(tbl_hdr[0] & 0xffffffffu);
    uint64_t groups_ptr = tbl_hdr[1];
    lg("=== InputStateTable (0x0d7b3390) ===");
    lg("  num_groups=%u  groups_ptr=0x%llx", num_groups, (unsigned long long)groups_ptr);

    if (num_groups == 0 || num_groups > 4096 || groups_ptr < 0x400000ull) {
        lg("ERROR: invalid InputStateTable header");
        if (g_log) fclose(g_log);
        return 1;
    }

    /* 4. Walk SwissTable groups (stride 0x790) */
    uint8_t *group_buf = malloc(0x790);
    if (!group_buf) {
        lg("ERROR: malloc failed");
        if (g_log) fclose(g_log);
        return 1;
    }

    hist_entry_t h_dev[64], h_lo[64], h_hi[64];
    int n_dev = 0, n_lo = 0, n_hi = 0;
    int total_occ = 0;

    lg("=== First 80 occupied InputStateTable entries ===");
    for (uint32_t g = 0; g < num_groups; g++) {
        if (phys_rw(groups_ptr + (uint64_t)g * 0x790ull, group_buf, 0x790, 0) != 0) {
            lg("  ERROR: unreadable group %u", g);
            break;
        }
        const uint8_t *ctrl = group_buf;
        for (int j = 0; j < 16; j++) {
            if (ctrl[j] & 0x80) continue;
            const uint8_t *slot = group_buf + 0x10 + j * 0x78;
            uint32_t key = 0, s30 = 0, s34 = 0, s38 = 0;
            float val_f = 0.0f;
            memcpy(&key, slot + 0x00, 4);
            memcpy(&s30, slot + 0x30, 4);
            memcpy(&s34, slot + 0x34, 4);
            memcpy(&s38, slot + 0x38, 4);
            memcpy(&val_f, slot + 0x3c, 4);

            if (total_occ < 80) {
                lg("  [%3d] key=0x%08x s30=0x%x s34=0x%x s38=0x%x val=%.3f",
                   total_occ, key, s30, s34, s38, val_f);
            }
            hist_add(h_dev, &n_dev, 64, key & 0x1fu);
            hist_add(h_lo,  &n_lo,  64, key & 0xf000u);
            hist_add(h_hi,  &n_hi,  64, key & 0x00ff0000u);
            total_occ++;
        }
    }
    free(group_buf);

    lg("=== Summary ===");
    lg("  total_occupied = %d", total_occ);
    lg("  (key & 0x1f) histogram (%d distinct):", n_dev);
    for (int i = 0; i < n_dev; i++) {
        lg("    dev_bits=0x%02x (%2u): %u", h_dev[i].val, h_dev[i].val, h_dev[i].cnt);
    }
    lg("  (key & 0xf000) histogram (%d distinct):", n_lo);
    for (int i = 0; i < n_lo; i++) {
        lg("    0x%04x: %u", h_lo[i].val, h_lo[i].cnt);
    }
    lg("  (key & 0x00ff0000) histogram (%d distinct):", n_hi);
    for (int i = 0; i < n_hi; i++) {
        lg("    0x%08x: %u", h_hi[i].val, h_hi[i].cnt);
    }

    if (g_log) fclose(g_log);
    return 0;
}
