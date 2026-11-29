# PS5 GTA VI — PC-Like Mouse & Keyboard Support (`PPSA38500`)

**By [`soldsawn`](https://github.com/soldsawn)** · Built on [`PS5-KBM-Bridge`](https://github.com/coru182/PS5-KBM-Bridge)

Play **Grand Theft Auto VI (`PPSA38500`, `v01.002.001`)** on jailbroken PS5 with **true 1:1 raw mouse aim** (no right-stick emulation), full keyboard controls, and automatic on-foot / vehicle / menu switching.

Instead of emulating a right analog stick (which suffers from Rockstar's deadzone, acceleration ramp-up, and turn-speed cap), this payload injects USB mouse deltas directly in radians into GTA VI's live camera update while automatically switching keyboard layers between on-foot, vehicle, and menu/map modes.

---

## Features

* **True 1:1 Raw Input:** Zero deadzone, zero stick acceleration, zero turn-speed cap in hipfire, weapon ADS, and vehicle cameras.
* **Smooth Hipfire ↔ ADS Blending:** Shares the per-frame delta across blended cameras using the engine's camera timestamp (`0xe799610`) so entering or exiting ADS never stalls.
* **No Walking Auto-Centering:** Injects directly into `camLookAroundHelper::Update` (`0x4b97483`) and signals look-around activity (`[rbx+0x3c0]`), so walking, ADS, and first-person follow-cam timers stay natively suppressed.
* **Live-Memory Auto-Layer Switching:** Automatically switches between **On-Foot**, **Vehicle** (preserving manual **`B`** bike/aircraft mode), and **Pause/Map Menu** (`WASD` = Left Stick) directly from GTA VI memory (`g_camGameplayDirector+0x0c1c`) without needing to press `F` (manual `F` mode-toggle is gated while auto-layer is active to prevent desyncs).
* **Smart Mode Switching:**
  * Holding **`Tab` (`L1`)** temporarily hands control back to the virtual right stick for the weapon wheel.
  * **`F11` (Pointer / Settings mode)** or opening the pause menu automatically pauses raw aim and resyncs cleanly on return with zero camera jump.
  * **`F12`** cleanly restores the original 13 bytes in GTA VI memory before exiting.
* **`VI-Patch` Compatible:** Uses code cave `0x8f6a000` and `.bss` `0xe7c2100`, completely disjoint from [`VI-Patch`](https://github.com/ZiZc3/VI-Patch) (`0x8f692e0..0x8f69fe7`).
* **Live Web UI (`http://<PS5-IP>:8099` / `F11`):** Shows live `Raw Aim` status (`Active / Attached / Waiting`), a dynamic **PS5 Icon → Keyboard Reference** card for the active mode/bindings, and adjusts **Sensitivity**, **Vertical (% of X)**, **Aiming sensitivity (ADS)**, and **Invert vertical axis** in real time.

---

## Requirements

* Jailbroken PS5 with `elfldr` (port `9021`) or etaHEN payload loader
* **Grand Theft Auto VI (`PPSA38500` v01.002.001)**
* USB Keyboard + USB Mouse connected to the PS5
* Physical DualSense turned **OFF** (so GTA VI listens to the virtual DualSense created by the bridge)

---

## Quick Usage (PS5)

1. Turn off your physical DualSense controller.
2. Send `ps5-kbm-bridge-rawaim.elf` to your PS5 via `elfldr` (port `9021`).
3. Press any key on the keyboard and move the mouse until you see **`DualSense active`** on screen.
4. Launch or switch to **GTA VI (`PPSA38500`)** — raw mouse aim attaches automatically.
5. Open `http://<PS5-IP>:8099` in a browser (or press **`F11`**) to customize keybinds and mouse sensitivity.
6. Press **`F12`** at any time to cleanly unhook GTA VI and stop the payload.

---

## Building from Source (WSL / Ubuntu)

Prerequisites: `clang`, `lld`, `gcc`, `make`, `python3`, `git`, `unzip`, and [`ps5-payload-sdk`](https://github.com/ps5-payload-dev/sdk) installed at `/opt/ps5-payload-sdk`.

```bash
cd PS5-KBM-Bridge
PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk KBM_SKIP_LAUNCHER=1 bash build_wsl.sh
```

The compiled bridge ELF is written to `PS5-KBM-Bridge/out/etaHEN/payloads/ps5-kbm-bridge.elf`.

---

## Repository Layout

* `PS5-KBM-Bridge/src/kbm_gta6_rawaim.c` / `.h` — Kernel/physical R/W attachment, code cave installer, lock-free delta producer, live-memory auto-layer detection, and clean unhook.
* `PS5-KBM-Bridge/src/kbm_bridge.c` — Integrates raw mouse feeding on USB HID reports, centers virtual `rx/ry` when raw aim is active, and applies auto-layer switching.
* `probe/` — Lightweight read-only PS5 memory probes (`probe.c`, `probe_kbm*.c`, `probe_veh.c`) used during reverse engineering.
* `tools/unpack_fself.py` — Helper to unpack decrypted fSELF `eboot.bin` into an ELF for offline analysis.
* `HANDOFF.md` — Full reverse-engineering notes, RVAs, memory layout, and cave disassembly for future updates.

---

## Credits & License

* GTA VI Raw Aim reverse engineering, code cave & integration by [`soldsawn`](https://github.com/soldsawn).
* Built on [`PS5-KBM-Bridge`](https://github.com/coru182/PS5-KBM-Bridge) by `coru182` and [`Ghostcontrol`](https://github.com/srbraboo/Ghostcontrol-PS5-USB-Controller-Patcher) by `srbraboo` (**GPL-3.0-or-later**).
* `proc_cr3` / `phys_rw` approach inspired by [`VI-Patch`](https://github.com/ZiZc3/VI-Patch).
