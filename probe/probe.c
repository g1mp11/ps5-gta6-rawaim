/* Read-only component & heading/pitch scan v4 for GTA VI (PPSA38500 v01.002.001).
 * Reads g_camGameplayDirector (base+0xadb8a30) -> active_cam (+0x230),
 * dumps component arrays (+0x1a4/1a8, +0x1b4/1b8, +0x1c4/1c8, +0x1dc/1e0),
 * and tracks changing angle floats (|v| < 7.0) during hipfire & weapon ADS.
 */
#include <math.h>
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
#define LOG_PATH    DIR_ "/probe.log"
#define TITLE       "PPSA38500"

#define RVA_A30     0xadb8a30u
#define VT_LO       0x9ecc000ull
#define VT_HI       0xa3f0000ull

#define MAX_COMPS   48
#define COMP_FLOATS (0x200 / 4)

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
    if (g_log) { fprintf(g_log, "%s\n", b); fflush(g_log); }
    klog_printf("[rawaim-probe] %s\n", b);
}
static void notify(const char *fmt, ...) {
    notify_t n;
    va_list ap;
    memset(&n, 0, sizeof n);
    strcpy(n.msg, "Probe v4: ");
    va_start(ap, fmt);
    vsnprintf(n.msg + strlen(n.msg), 2000, fmt, ap);
    va_end(ap);
    lg("NOTE %s", n.msg);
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

static int is_vt(uint64_t vt, uint64_t base) {
    return vt >= base + VT_LO && vt < base + VT_HI && (vt & 7) == 0;
}

typedef struct {
    uint64_t ptr;
    uint64_t vt_rva;
    uint64_t fn18_rva;
    uint64_t fn20_rva;
    int have_prev;
    float prev[COMP_FLOATS];
    float min_v[COMP_FLOATS];
    float max_v[COMP_FLOATS];
    uint32_t chg[COMP_FLOATS];
} comp_t;

static void dump_comp_array(const char *tag, uint64_t cam, uint32_t cnt_off, uint32_t ptr_off,
                            uint64_t base, comp_t *list, int *n, int max_n) {
    uint32_t cnt = rd_u32(cam + cnt_off);
    uint64_t arr = rd_u64(cam + ptr_off);
    lg("ARR %s cnt=%u arr=0x%llx", tag, cnt, (unsigned long long)arr);
    if (cnt > 64) cnt = 64;
    if (arr < 0x400000ull) return;

    for (uint32_t i = 0; i < cnt; i++) {
        uint64_t p = rd_u64(arr + (uint64_t)i * 8);
        if (p < 0x400000ull || (p & 7) != 0) continue;
        uint64_t vt = rd_u64(p);
        uint64_t vt_rva = is_vt(vt, base) ? (vt - base) : 0;
        uint64_t fn18 = vt_rva ? rd_u64(vt + 0x18) : 0;
        uint64_t fn20 = vt_rva ? rd_u64(vt + 0x20) : 0;
        uint64_t fn18_rva = (fn18 > base) ? (fn18 - base) : 0;
        uint64_t fn20_rva = (fn20 > base) ? (fn20 - base) : 0;

        lg("  COMP %s[%u] ptr=0x%llx vt=0x%llx fn18=0x%llx fn20=0x%llx",
           tag, i, (unsigned long long)p, (unsigned long long)vt_rva,
           (unsigned long long)fn18_rva, (unsigned long long)fn20_rva);

        int found = 0;
        for (int j = 0; j < *n; j++) {
            if (list[j].ptr == p) { found = 1; break; }
        }
        if (!found && *n < max_n) {
            list[*n].ptr = p;
            list[*n].vt_rva = vt_rva;
            list[*n].fn18_rva = fn18_rva;
            list[*n].fn20_rva = fn20_rva;
            (*n)++;
        }
    }
}

int main(void) {
    mkdir(DIR_, 0777);
    g_log = fopen(LOG_PATH, "w");

    pid_t pid = find_gta();
    if (pid < 0) {
        notify("GTA VI (PPSA38500) calismiyor! Once oyunu acin.");
        if (g_log) fclose(g_log);
        return 1;
    }

    uint64_t base = eboot_base(pid);
    g_cr3 = proc_cr3(pid);
    lg("GTA pid=%d base=0x%llx cr3=0x%llx", pid,
       (unsigned long long)base, (unsigned long long)g_cr3);
    if (!base || !g_cr3) {
        notify("Oyuna erisilemedi");
        if (g_log) fclose(g_log);
        return 2;
    }

    uint64_t dir = rd_u64(base + RVA_A30);
    uint64_t cam = rd_u64(dir + 0x230);
    lg("dir=0x%llx cam=0x%llx", (unsigned long long)dir, (unsigned long long)cam);

    comp_t *comps = calloc(MAX_COMPS, sizeof(comp_t));
    float *cur_f = calloc(COMP_FLOATS, sizeof(float));
    int n_comps = 0;

    notify("10 sn! 0-4s serbest cevir, 4-10s silahla nisan alip cevir");
    for (int t = 0; t < 20; t++) {
        usleep(500000);
        if (t == 0 || t == 12) {
            cam = rd_u64(dir + 0x230);
            lg("=== DUMP t=%02d cam=0x%llx ===", t, (unsigned long long)cam);
            dump_comp_array("1a4", cam, 0x1a4, 0x1a8, base, comps, &n_comps, MAX_COMPS);
            dump_comp_array("1b4", cam, 0x1b4, 0x1b8, base, comps, &n_comps, MAX_COMPS);
            dump_comp_array("1c4", cam, 0x1c4, 0x1c8, base, comps, &n_comps, MAX_COMPS);
            dump_comp_array("1dc", cam, 0x1dc, 0x1e0, base, comps, &n_comps, MAX_COMPS);
        }

        for (int c = 0; c < n_comps; c++) {
            if (phys_rw(comps[c].ptr, cur_f, COMP_FLOATS * 4, 0)) continue;
            if (!comps[c].have_prev) {
                memcpy(comps[c].prev, cur_f, COMP_FLOATS * 4);
                memcpy(comps[c].min_v, cur_f, COMP_FLOATS * 4);
                memcpy(comps[c].max_v, cur_f, COMP_FLOATS * 4);
                comps[c].have_prev = 1;
            } else {
                for (int k = 0; k < COMP_FLOATS; k++) {
                    float v = cur_f[k];
                    if (__builtin_isfinite(v) && fabsf(v) < 7.0f && fabsf(v - comps[c].prev[k]) > 1e-3f) {
                        comps[c].chg[k]++;
                        if (v < comps[c].min_v[k]) comps[c].min_v[k] = v;
                        if (v > comps[c].max_v[k]) comps[c].max_v[k] = v;
                    }
                    comps[c].prev[k] = v;
                }
            }
        }
    }

    lg("=== CHANGING ANGLE FLOATS IN COMPONENTS (n_comps=%d) ===", n_comps);
    for (int c = 0; c < n_comps; c++) {
        int printed = 0;
        for (int k = 0; k < COMP_FLOATS; k++) {
            if (comps[c].chg[k] >= 2) {
                if (!printed) {
                    lg("COMP 0x%llx (vt=0x%llx fn20=0x%llx):",
                       (unsigned long long)comps[c].ptr,
                       (unsigned long long)comps[c].vt_rva,
                       (unsigned long long)comps[c].fn20_rva);
                }
                lg("  +0x%03x: changes=%u min=%.4f max=%.4f last=%.4f",
                   k * 4, comps[c].chg[k], comps[c].min_v[k], comps[c].max_v[k], comps[c].prev[k]);
                if (++printed >= 8) break;
            }
        }
    }

    free(comps);
    free(cur_f);
    notify("Bitti! /data/rawaim/probe.log hazir");
    if (g_log) fclose(g_log);
    return 0;
}
