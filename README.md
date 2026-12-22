# Ottocast Allwinner V831 — USB-Writable Firmware & Minecraft 1.21.8 Server

Turning a stock **Ottocast wireless CarPlay dongle** (Allwinner **V831** / `sun8iw19p1`, single-core 816 MHz Cortex-A7, 64 MB DDR2, 16 MB SPI-NOR flash) into a permanently **USB-C writable/recoverable Linux box** running a tuned **Minecraft 1.21.8 (protocol 772)** server — plus a quick DOOM detour along the way.

![Ottocast Wireless CarPlay Dongle](assets/ottocast.jpg)

## Hardware Specs

| Spec | Value |
| --- | --- |
| Device | Ottocast Wireless CarPlay dongle |
| SoC | Allwinner V831 (`sun8iw19p1`, ARMv7 Cortex-A7, single core, 816 MHz) |
| ISA / FPU | ARMv7-A, NEON, `vfpv4`, `idiva`/`idivt`, `vfpd32` |
| RAM | 64 MB DDR2 (`60,728 KB` / ~59.3 MB usable, no swap) |
| Flash | 16 MB SPI-NOR — Winbond `25Q128JV` (`16,777,216 B`) |
| PCB Revision | `CP*76-V2.0` (`2021-12-18`) |
| OS | Tina Linux (`Linux 4.9.118 #248 PREEMPT armv7l`) |
| USB | USB-C gadget exposing `ffs.adb` + `acm.usb0` |

---

## 1. Getting Access (DEBUG UART → ESP32-S3 Bridge)

The PCB exposes an unlabeled 3-hole `DEBUG UART` header (3.3 V logic) near the micro-USB/edge of the board.

In order across the 3 holes (**from the PCB photo**):

**`GND` · `16` · `17`**

| PCB Hole (left → right) | Signal | ESP32-S3 Pin |
| --- | --- | --- |
| 1 | `GND` | `GND` |
| 2 | Dongle `RX` | `GPIO16` (ESP32 TX) |
| 3 | Dongle `TX` | `GPIO17` (ESP32 RX) |

> If you only get silence on the first power-cycle, swap `16` and `17` in [`uart_bridge/uart_bridge.ino`](uart_bridge/uart_bridge.ino) — no re-soldering required. Both lines are 3.3 V, so reversing them can't damage the board.

![Ottocast PCB DEBUG UART holes: GND, 16, 17](assets/pcb_uart.jpg)

*(Unannotated photo: [`assets/pcb_uart_raw.jpg`](assets/pcb_uart_raw.jpg).)*

### Finding GND / TX / RX

1. Unplugged, multimeter in continuity mode against the USB-C metal shield → the hole that beeps is `GND`.
2. Powered on, both remaining holes idle around **3.23 V / 3.28 V** (the console only transmits briefly during boot, faster than most multimeters update).
3. Flash [`uart_bridge/uart_bridge.ino`](uart_bridge/uart_bridge.ino) to an ESP32-S3 (115200 8N1 USB-CDC bridge) and watch boot with [`tools/con.py`](tools/con.py):

```bash
python3 tools/con.py --raw 30
```

We confirmed wiring by shorting `16 ↔ 17` at the ESP32 and then at the Ottocast pads (both echoed cleanly). The Linux startup log printed to UART, with **no interactive shell** attached after boot — so the clean entry point was interrupting **U-Boot** at power-on (and using FEL over USB-C).

---

## 2. Making It Permanently Writable & Recoverable Over USB-C

Once inside U-Boot/FEL with `xfel`, the first step was a **full 16 MB SPI-NOR backup** (`flash_backup_orig.bin`, not included in this repo because it contains vendor firmware/data).

To make the dongle permanently flashable, readable, and unbrickable **over USB-C alone** (letting us desolder the UART wires completely), we modified the U-Boot environment (`env` partition) with a **6-second double-power-cycle-to-FEL** hook:

```text
# Original
boot_normal=sunxi_flash read 0x4007f800 ${boot_partition};bootm 0x4007f800

# Modified (6 s double-plug -> FEL)
boot_k=sunxi_flash read 0x4007f800 ${boot_partition};bootm 0x4007f800
boot_normal=run boot_s${ly_bstep}
boot_s0=setenv ly_bstep 1;saveenv;sleep 6;setenv ly_bstep 0;saveenv;run boot_k
boot_s1=setenv ly_bstep 0;saveenv;efex
ly_bstep=0
```

### How it works
1. Normal boot sets `ly_bstep=1`, saves env, waits **6 seconds**, resets `ly_bstep=0`, saves env, and boots Linux (`boot_k`).
2. **Unplug and replug USB-C within 6 seconds** → on the second boot `ly_bstep` is still `1`, so U-Boot resets it to `0` and immediately runs `efex`, dropping straight into Allwinner **FEL mode (`1f3a:efe8`)** over USB-C.
3. From FEL, `xfel` can read/write any byte of the 16 MB SPI-NOR flash (`xfel spinor read/write`), and `xfel reset` boots straight back into Tina Linux.
4. During normal boots, Tina Linux runs `/bin/adbd` over USB-C (`ffs.adb`), giving full root shell access and file transfers (`adb shell`, `adb push`, `adb forward`).

No UART wires, no opening the case, and no way to soft-brick it.

---

## 3. Repartitioning Flash for Writable Storage

The stock firmware dedicated ~6 MB to the read-only `customer` SquashFS (the CarPlay app) and only ~1.6 MB to writable `UDISK`. We replaced `customer` with a minimal 256 KB SquashFS (leaving `boot`, `recovery`, `rootfs`, and the FEL `env` intact) and expanded `UDISK` (JFFS2) to **8.9 MB**:

```text
dev:    size     erasesize  name
mtd0:   00060000 00001000   "uboot"     (384 KB)
mtd1:   00040000 00001000   "env"       (256 KB - 6s FEL hook)
mtd2:   001e0000 00001000   "boot"      (1.9 MB)
mtd3:   001e0000 00001000   "recovery"  (1.9 MB)
mtd4:   00280000 00001000   "rootfs"    (2.5 MB)
mtd5:   00040000 00001000   "customer"  (256 KB - shrunk from 6.0 MB)
mtd6:   008e0000 00001000   "UDISK"     (8.9 MB JFFS2 - expanded from 1.6 MB; 7.7 MB free)
```

Current `/mnt/UDISK` usage with the full Minecraft 1.21.8 server + world: **1.2 MB / 8.9 MB (7.7 MB free)**.

---

## 4. Quick Detour: DOOM Over USB

After desoldering the UART wires and verifying USB-only recovery, we cross-compiled `doomgeneric` for ARMv7 Cortex-A7 and streamed the framebuffer + audio over USB to a Mac viewer:

![DOOM running live on the Allwinner V831](assets/doom_live_v831.png)

---

## 5. Minecraft 1.21.8 (Protocol 772) Server on 64 MB RAM

We ported, stripped, tuned, and extended [`TheShovel/irongingot`](https://github.com/TheShovel/irongingot) (base commit `4f9b57a`) into a **1.3 MB static ARMv7 Cortex-A7 musl binary** built with `zig`.

<img src="assets/serverIcon.png" alt="Ottocast Minecraft server icon" width="64" height="64">

### Deploying & Running Over USB-C
`adbd` can stall on large single pushes, so [`scripts/deploy_v831.sh`](scripts/deploy_v831.sh) compiles statically with `zig`, splits the binary into **256 KB chunks**, pushes each chunk, and verifies `sha256sum` on the dongle:

```bash
./scripts/deploy_v831.sh build
./scripts/deploy_v831.sh deploy
adb forward tcp:25565 tcp:25565
adb shell 'cd /mnt/UDISK/mc && exec ./irongingot'
```

Connect Minecraft Java **1.21.8** to `localhost:25565`.

### What We Changed in `irongingot`
Full diff is in [`minecraft/irongingot_v831.patch`](minecraft/irongingot_v831.patch) plus [`minecraft/v831_features.h`](minecraft/v831_features.h) and [`minecraft/v831_features.c`](minecraft/v831_features.c), with tuned settings in [`configs/server.conf`](configs/server.conf).

- **Fixed `"Block changes limit exceeded"`:** `src/serialize.c` was overwriting `block_changes_capacity` from `100000` down to `count + 100` on load and leaking the preallocated buffer.
- **Performance & RAM tuning for single-core 816 MHz / 64 MB:**
  - Reused per-thread zlib `z_stream` (`Z_BEST_SPEED`, `memLevel=7`, saving ~128 KB + alloc/zero churn per packet).
  - Honored `config.compression_threshold = 512` (was hardcoded to `256`).
  - Single-pass chunk encoding (`get_cached_chunk_copy_meta`), `O(1)` hash index on `chunk_cache` (192 chunks), staggered ambient mob scans, reduced 41-slot inventory resync (`2s` → `10s`), sequential single-core player updates.
  - Crash-safe atomic saves (`world.json.tmp` → `fflush` → `fsync` → `fclose` → `rename`).
  - Fixed idle-gap `tps_5s` poisoning and `getDoorBlockFromItem()` `uint8_t` → `uint16_t` truncation.
- **Added features (low-CPU, skipping heavy redstone/hopper/raid graphs):**
  - Live **TPS / MSPT / RAM / block changes** in the **Tab list** (`0x73`, 1×/s).
  - Commands: `/fill` (relative `~`, `keep`, cap 4,096), `/setblock`, `/clone` (cap 1,024), `/summon`, `/clear`, `/sethome` / `/home`, `/effect`, `/kick`, `/ban` / `/unban`, `/dragon [status|hit|respawn]`.
  - Active potion effects, `item_uid`-keyed enchantments (Sharpness, Efficiency, Unbreaking, Protection, Fortune), Golden Apple, Milk Bucket, Totem of Undying, Bone Meal, Enchanting Table, Brewing Stand, Anvil, Grindstone, Stonecutter, Blast Furnace/Smoker, Bell, Jukebox, Cauldron, Lever→TNT, Wolf taming, passive breeding, Fishing, Armor Stands, rideable Minecarts, and Ender Dragon boss bar + exit portal + 12,000 XP.
  - Deterministic lightweight structures in `worldgen.c`: **Igloo**, **Desert Temple**, and **Buried Treasure** chests.
  - Working **creative inventory** (`0x37` `set_creative_mode_slot`), including arbitrary 1.21.8 data components, clearing, `slot=-1` dropping, and equipment sync.
- **Fixed disconnect / protocol errors (from real Minecraft 1.21.8 client debug logs):**
  - Added `isClientInPlay()` guards across broadcasts and a hard Configuration-state packet filter in `endPacket()` (`CONFIG_LEAKS: []`).
  - Fixed 9 mismatched hardcoded `sc_systemChat()` UTF-8 lengths and prevented splitting trailing multi-byte UTF-8 sequences.
  - Added atomic `active_dim` + `dim_epoch` tracking in `ClientState` so concurrent `chunk_streamer_worker` encodes can **never** send a 16-section Nether/End chunk after a 24-section Overworld respawn (or vice versa).
- **Fixed mob movement & block-drop latency:**
  - Stopped `drain_client_queues()` from wiping *unsent* packets (it was silently dropping item spawns, mob moves, block updates, and chunks during chunk bursts).
  - Made `send_head_hi` (mob moves, item drops, block updates, combat, chat, respawn) preempt `send_head_lo` (`0x27` chunks + `0x0C`/`0x0B` batch markers), with a 32-packet burst cap.
  - Added Linux `TIOCOUTQ > 8192` throttling on chunk writes to eliminate kernel TCP send-bufferbloat (`wmem_default` is **307,200 B** on V831 = ~6.4 s of chunks over `adbd`), plus tightened `chunks_per_cycle` (`4/10` → `1/3`) and `chunk_queue_limit = 65536`.

### Benchmarks & Verification

Full log: [`minecraft/bench_results.jsonl`](minecraft/bench_results.jsonl), scripts: [`scripts/mc_bench.py`](scripts/mc_bench.py), [`scripts/verify_all.py`](scripts/verify_all.py).

| Metric | Baseline | Latest (`10_creative_latency_dim_fixes`) |
| --- | --- | --- |
| Block-limit errors (160 edits) | 160 / 160 failed | **0** |
| Login time | 345.6 ms | **339.3 ms** |
| Roam chunk streaming (5 s) | 71 chunks (47.0 KB/s) | **68 chunks (45.4 KB/s)** |
| 4-bot stress test (8 s) | 4/4 alive, 128 chunks | **4/4 alive, 156 chunks (531.9 KB)** |
| TPS (1 s / 5 s) | — | **19.3 / 19.6** (MSPT avg **7.74 ms**) |
| RAM (RSS / Free) | 21.8 MB / 25.7 MB | **22.2 MB / 24.3–26.1 MB** |
| Drop latency during chunk stream | timeout / 1,012 ms / 990 ms | **523 ms / 333 ms / 1.0 ms** |
| Mob moves during 51 chunks (3 s) | — | **145 pkts, med gap 0.0 ms, max 348.2 ms** |
| Overworld ↔ Nether ↔ death ↔ respawn | 10/11 bad chunks → 1/59 | **0 / 71 bad chunks** (4 respawns) |
| Overworld ↔ End (stronghold) ↔ respawn | — | **0 / 120 bad chunks** (3 respawns) |
| Configuration-state packet leaks | `0x01`, `0x1E` | **`[]`** |

> **USB-ADB transport note:** The remaining ~`332 ms` latency floor on drops, pings, and mob gaps is from `/bin/adbd`'s USB-forwarding transport itself (`adb shell true` alternates between `24 ms` and `351 ms`, and raw `status ping` alternates between `5.0 ms` and `332 ms`). Inside the dongle, `irongingot` responds in **1–5 ms**.

---

## Repository Contents

```text
assets/                  Ottocast photo, DOOM screenshot, 64x64 server icon (+ pcb_uart.jpg slot)
configs/server.conf      Tuned V831 Minecraft server config
minecraft/
  irongingot_v831.patch  Diff against TheShovel/irongingot @ 4f9b57a
  v831_features.{h,c}    Extra gameplay features, commands, Ender Dragon, enchantments, effects
  bench_results.jsonl    Benchmark progression from baseline to latest build
scripts/
  deploy_v831.sh         Static zig ARMv7 Cortex-A7 build + verified 256 KB chunked adb deploy
  mc_bench.py            Repeatable login/TPS/dig/roam/4-bot stress benchmark
  verify_all.py          Dimension-switch, config-leak, creative 0x37, and drop-latency checks
tools/con.py             Python serial helper for the ESP32-S3 UART bridge
uart_bridge/             ESP32-S3 115200 USB-CDC <-> UART bridge sketch
```

## Credits & Safety
- Minecraft server base: [`TheShovel/irongingot`](https://github.com/TheShovel/irongingot)
- Allwinner FEL tool: `xfel`
- No proprietary firmware dumps, `doom1.wad`, or player `world.json` data are included in this repo. Always take and verify a full 16 MB flash backup before touching U-Boot `env` or partitions.
