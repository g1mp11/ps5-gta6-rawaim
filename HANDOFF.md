# Technical Handoff — GTA VI (`PPSA38500 v01.002.001`) Direct 1:1 Raw Mouse Aim

**Author:** `soldsawn` (`https://github.com/soldsawn/ps5-gta6-rawaim`)

## 1. Verified RVAs (`PPSA38500 v01.002.001` `eboot.bin`)

| Symbol / Role | RVA | Notes |
| --- | --- | --- |
| `g_camGameplayDirector` | `0x0adb8a30` | `active_cam = *(dir + 0x230)` (`vt = 0xa2df1d8`), unified across hipfire, ADS, and vehicles |
| `camLookAroundHelper::Update` | `0x04b96dc0` | Called by both 3rd-person/vehicle/ADS (`0x4bd3e8b`) and 1st-person (`0x470dc3c`) |
| **Hook Site** | `0x04b97483` | 13 bytes: `c5 f8 10 43 30 c5 f8 59 03 c5 f8 11 03` (`vmovups xmm0, [rbx+0x30]; vmulps xmm0, xmm0, [rbx]; vmovups [rbx], xmm0`) |
| Hook Return Target | `0x04b97490` | Immediately checks `[rbx+0x3c0] > eps` to set `m_LastLookAroundInputTime` (`[rbx+0x90]`) & `m_IsLookAroundInputActive` (`[rbx+0x94]`) |
| **Code Cave** | `0x08f6a000` | 4 KiB zeroed `.text` padding (`178` bytes used); disjoint from `VI-Patch` (`0x8f692e0..0x8f69fe7`) |
| **Shared `.bss` State** | `0x0e7c2100` | `RawAimState` (`48` bytes, 0 xrefs in `.text`) |
| `g_camTimeMs` (`uint32_t`) | `0x0e799610` | Frame timestamp used by `camLookAroundHelper` |

---

## 2. Camera & Hook Contract (`0x4b97483 -> 0x4b97490`)

* At `0x4b97483`, `rbx` points to the `camLookAroundHelper` instance:
  * `[rbx + 0x00]` (`float`): frame heading delta in radians (`+` turns left, `-` turns right).
  * `[rbx + 0x04]` (`float`): frame pitch delta in radians (`+` looks up, `-` looks down).
  * `[rbx + 0x3c0]` (`float`): stick magnitude (`> 0` triggers `m_LastLookAroundInputTime` at `[rbx+0x90]` and `m_IsLookAroundInputActive` at `[rbx+0x94]`, suppressing walking & vehicle auto-centering natively).
* Multi-camera blend handling:
  * During hipfire ↔ ADS transitions (~0.5 s), the engine updates both the outgoing and incoming camera objects in the same frame (same `g_camTimeMs`).
  * The cave caches `frame_dyaw`/`frame_dpitch` keyed by `last_time == g_camTimeMs` so all cameras updated in the same frame receive the exact same mouse delta.

---

## 3. `RawAimState` Layout (`0x0e7c2100`)

```c
typedef struct {
    uint32_t magic;        /* +0x00: 0x52415736 ('RAW6') */
    uint32_t enabled;      /* +0x04: 1 = apply deltas, 0 = sync only */
    float    total_yaw;    /* +0x08: producer cumulative rad */
    float    total_pitch;  /* +0x0c: producer cumulative rad */
    float    last_yaw;     /* +0x10: consumer last applied */
    float    last_pitch;   /* +0x14: consumer last applied */
    uint32_t frame_hits;   /* +0x18: consumer increments every call */
    uint32_t reset_req;    /* +0x1c: producer increments to resync without delta */
    uint32_t last_reset;   /* +0x20: consumer ack */
    uint32_t last_time;    /* +0x24: g_camTimeMs of last delta sample */
    float    frame_dyaw;   /* +0x28: cached frame delta yaw */
    float    frame_dpitch; /* +0x2c: cached frame delta pitch */
} RawAimState;
```

---

## 4. `PS5-KBM-Bridge` Integration

* **`PS5-KBM-Bridge/src/kbm_gta6_rawaim.c` / `.h`:**
  * Uses `proc_cr3` + direct-map `phys_rw` via `<ps5/kernel.h>` to read/write `eboot.bin` without `ptrace`.
  * `gta6_rawaim_poll()` attaches when `g_rt.title == "PPSA38500"` and monitors `frame_hits` (`+0x18`) every 150 ms to detect live gameplay vs pause/menus.
  * `gta6_rawaim_update_active()` enables raw aim iff attached, `hook_live`, `!pointer_mode`, `!mouse_dpad`, `!calib_active`, and `!l1_held` (`Tab` weapon wheel).
  * `gta6_rawaim_feed()` runs directly on USB mouse HID reports (`on_report` in `kbm_bridge.c`) and updates `total_yaw`/`total_pitch` with a single 8-byte `phys_rw` write.
  * `inject_thread` forces `pad.rightStick.x = 128; pad.rightStick.y = 128;` while raw aim is active.
  * `gta6_rawaim_shutdown()` disables raw aim and restores the original 13 bytes at `0x4b97483` before exiting.

---

## 5. Roadmap / TODO & Porting to Future GTA VI Patches

### Pending TODO
* **Vehicle Follow-Cam Auto-Centering (`0x470e4a0`):** High-speed vehicle camera auto-centering is driven separately from `camLookAroundHelper::Update` inside `0x470e4a0` (called by `0x4bd4bf4`). Future work: disassemble `0x470e4a0` / `0x472e900` to add an optional vehicle free-look toggle.

### Porting to Future Patches

1. Unpack the new `eboot.bin` with `tools/unpack_fself.py`.
2. Locate the `vmovups xmm0, [rbx+0x30]; vmulps xmm0, xmm0, [rbx]; vmovups [rbx], xmm0` pattern inside `camLookAroundHelper::Update` (byte pattern `c5 f8 10 43 30 c5 f8 59 03 c5 f8 11 03`).
3. Verify `g_camTimeMs` (referenced right after the hook before `mov [rbx+0x90], eax`), a free `.text` cave, and a free `.bss` slot.
4. Re-assemble the cave with the updated `--defsym` addresses and update `CAVE_BYTES` and RVAs in `kbm_gta6_rawaim.c`.
