# HiBy R1 — measured device facts

Hardware, kernel, driver, and stock-firmware facts measured over ADB on the HiBy R1 (Ingenic X1600E
single-core MIPS32r2 with FPU, 1104 MHz, 64 MiB RAM, Linux 4.4.94, glibc 2.22). Measured on stock firmware 1.6 unless a
note says otherwise; koto's image is now built on 2.0 (see "Stock firmware 2.0").

## MTD layout and rootfs budget

`/proc/cmdline`:
`console=ttyS2,3000000n8 quiet mem=64M@0x0 init=/linuxrc flashtype=nand root=/dev/mtdblock_bbt_ro2 rootfstype=squashfs ro`

| mtd | size | name | use |
|---|---|---|---|
| mtd0 | 0x00080000 (512 KiB) | uboot | bootloader (not in `.upt`) |
| mtd1 | 0x00500000 (5 MiB) | kernel | normal kernel |
| mtd2 | 0x02d00000 (45 MiB) | rootfs | LZO squashfs, mounted ro via `mtdblock_bbt_ro2` |
| mtd3 | 0x00500000 (5 MiB) | kernel2 | recovery kernel |
| mtd4 | 0x01800000 (24 MiB) | rootfs2 | recovery rootfs |
| mtd5 | 0x00080000 (512 KiB) | ota | boot-mode flag (`bootmode.sh Recovery` writes `ota:kernel2`); theme byte at `0x20000` |
| mtd6 | 0x02d00000 (45 MiB) | userdata | UBIFS, mounted at `/usr/data` (35.8 MiB usable) |

- NAND erase block: 128 KiB. `/data` is a symlink to `/usr/data` (canonical paths in `/proc/mounts` start with `/usr/data`).
- **Rootfs budget:** `mtd2` is 47,185,920 bytes; stock squashfs is 40,103,936 bytes (1.6: 37,507,072). Keeping 2 MiB (16 erase blocks) in reserve for NAND bad blocks sets the packer limit at **45,088,768 bytes** (`pack.py --max-rootfs-bytes`, 4.8 MiB headroom over stock 2.0). koto on all of 2.0 is 16 KB over it, so the Makefile's `STOCK_DROP` leaves out `iperf3` and Broadcom's unused BSA Bluetooth server.
- **RAM:** 56,936 KiB total (~36 MiB available with stock `hiby_player` stopped; stock uses ~18 MiB). **`/tmp` is tmpfs (RAM)** with no swap — never write large scratch or media temp files there.
- **Recovery and `/data`:** `bootmode.sh Recovery` sets `ota:kernel2` in `mtd5`; recovery flashes `/r1.upt` from the SD card and resets `mtd5` to `ota:kernel`, leaving `/data` untouched.

## Stock firmware 2.0

From comparing the 2.0 and 1.6 images. koto runs on it on an X1600E R1 (Broadcom radio); no X1600EN/HN R1 has been tried. 2.0 adds support for a newer R1 board:

- **SoC and power:** 2.0's `axp2101.ko` reads the SoC ID from efuse (`/sys/module/axp2101/parameters/detected_soc_id`). X1600E (`0x0a00`) keeps `dcdc4` at 1.2 V; X1600EN (`0x4a00`) and X1600HN (`0x4900`) get 1.8 V. 1.6 always asks for 1.2 V, so a 1.6-based image must never carry 2.0's `ota_compatibility.in`. `dcdc4` is probably the DRAM supply.
- **Radio:** `r1_wireless_select.sh` picks the driver by SoC ID and writes `/run/r1_wireless_type`: `bcm` (X1600E, as before) or `aic` (AIC8800D40). On `aic`, `wlan0` exists only after `aic_wifi_load` (`/usr/bin/aic_radio.sh`) and Bluetooth comes up through `bt_enable_aic.sh` (`hciattach`, 1.5 Mbaud), with `bluetoothd` already running. koto (`src/device/radio.c`) runs those and `wifi_off.sh` and `bt_disable`, all HiBy's, and keeps its own `wpa_supplicant`, `udhcpc`, BlueZ and bluealsa. Before a suspend both must be off (no `aic8800_fdrv`, no `hci0`, the `bluetooth` rfkill at 0), or koto doesn't suspend. Never run on the chip: `tools/packer/tests/test_aic_radio.py` runs koto's calls with HiBy's scripts against a faked one. A failed step's output and the driver's kernel messages are in `koto.log` (lines starting `radio:`). The driver is loaded with 5 GHz off.
- **Panel:** the two panels and their set-up registers are unchanged. `bldo1`/`bldo2` are 3.0 V (were 2.8 V); VCCIO settles for 50 ms (was 5); at least 300 ms off before the next power-on; at power-off the ST7701S now gets Display Off and Sleep In, VCC goes first and VCCIO 50 ms later; `soc_fb` stops the LCD signals before the panel's power-off (was after); the panel is powered off at halt and power-off. A wake should take about 45 ms longer.
- **DAC:** `codec_cs43131.ko` has a new mixer control `DRE_EN` (dynamic range enhancement, registers `0x10010` and `0xC0001`), applied at every `prepare`; the driver's default is on. koto doesn't set it.
- **`bt_suspend`** no longer kills `bluetoothd`, `bluealsa` and `dbus-daemon`.
- The kernel has the same device tree and module version; only a few functions changed.

## Framebuffer, wake, and display

`jzfb`, `/dev/fb0`: **RGB565**, 480×800 (~311 ppi), stride 960, virtual 480×1600 (two pages; page flipping works), `U:480x800p-62` (61.3–62 Hz, 16.3 ms/frame).

- **No hardware colour map:** `FBIOGETCMAP` / `FBIOPUTCMAP` fail with `EINVAL` at every length, and sysfs exposes no gamma or LUT control.
- **Forced mode-set at start-up only:** After stock blanks the panel, `echo 0 > /sys/class/graphics/fb0/blank` leaves the screen black until one `FBIOPUT_VSCREENINFO` with `FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE`. Never issue it on every flush (collapses scrolling to 5–6 fps) or on every wake.
- **Page flipping and late pans:** `FBIOPAN_DISPLAY` waits for vsync (~16.3 ms), so `FBIO_WAITFORVSYNC` is unused. Occasionally a pan returns in `< 1 ms` (lands too late for a frame start, leaving the old page on the panel for one more refresh while the next frame draws into it, flashing bands of lower layers). `flush_cb` notes any pan `< 2 ms` and waits until 17 ms after it before the next render (`PAN_LATE_MS` in `src/device/display.c`). Never try a second `FBIOPAN_DISPLAY` — that flashes on every page.
- **While shutting down:** koto's own closing takes about a second or more (Wi-Fi and Bluetooth), then init runs `rcK`, unmounts, signals everything and resets. LVGL has stopped by then, so the "Powering off" ring is drawn straight into the pages: by a thread (`display_run_alone`), then by a forked process named `closing` that ignores SIGTERM (`display_alone_outlive`) and holds no file on `/data`. BusyBox `pidof koto` still finds it, by its `/proc/<pid>/exe`; `S92`'s stop tells it apart by `/proc/<pid>/comm`, or every shutdown would wait its full 8 s (as it does with a newer koto from `tools/deploy.sh` on an image whose `S92` does not know `closing` yet).
- **Backlight:** `/sys/class/backlight/backlight_pwm0`, `max_brightness` 101 (stock default 50). Level 0 turns the backlight off; 1 is the lowest lit level (UI slider range 1–100).
- **Boot screen:** `S11jpeg_display_shell` runs `cmd_jpeg_display` on `/etc/logo.jpeg`, `logo1.jpeg`, or `logo2.jpeg` (selected by `mtd5` byte `0x20000`) and sets backlight 60. The overlay keeps all three stock images.
- **Stock cannot draw after koto in the same boot:** If `hiby_player` starts after koto has already run in the same boot, it maps `/dev/fb0` but writes nothing (koto's last frame stays stuck even with pan reset to 0,0). `koto.sh` therefore writes `boot-stock` and reboots whenever a fallback triggers after koto has drawn.

### Faster wake

- `soc_fb` runs `lcd_lg35583`'s full power-on (~305 ms on 1.6, ~350 ms expected on 2.0, of `usleep_range` waits, CPU idle meanwhile) on every unblank, regardless of `FB_BLANK_NORMAL` vs `FB_BLANK_POWERDOWN`.
- **Wake sequence (no white flash):** run `FBIOBLANK(FB_BLANK_UNBLANK)` on a worker thread while the UI draws the first frame off-screen, pan once the unblank returns (~16 ms later), then restore backlight **60 ms** after the pan (`R1_WAKE_BL_MS`; 30–45 ms flashes white). Total press-to-lit time: ~382 ms. `R1_WAKE_FORCE=1` re-enables forced mode-set on wake if ever needed.

### Panel colour calibration

- Two panels exist (`lcd_lg35583.ko` reads ADC channel 3 at load, also readable at `/dev/jz_adc_aux_3` in mV): `< 1000 mV` is **LG35583** (`lcd_id:0`, 0 mV on test unit; shows neutral greys ~25% low in red / cyan cast), otherwise **ST7701S**.
- On LG35583, gamma tables `E0..E5` (18 values each, BGR order because `MADCTL 3600=08`: E0/E1 blue, E2/E3 green, E4/E5 red; higher value = weaker channel) can be written from user space via bit-banged SPI over `/dev/mem` Port A (`0x10010000`, `PAT0S 0x44` / `PAT0C 0x48`: CS `PA30`, SCK `PA00`, MOSI `PA01`; 16-bit words `0x20hh`, `0x00ll`, `0x40vv`, write-only). Stock's `/proc/lcd_reg` only reaches `C700`.
- Writing all 108 registers takes ~8 ms (`src/device/panelcal.c`); a long spin delays wake backlight. Every unblank resets the panel, so koto rewrites the tables at start-up and on the wake thread right after unblank, before backlight-on. Written while lit, the panel flashes, so Settings > Display > Screen calibration previews a moving slider in the rendered pixels and writes the tables with the backlight off (`display_commit_panel_cal`). Live tuning tool: `tools/paneltune.py`.

## Touch and keys

`/proc/bus/input/devices`:

| node | name | what |
|---|---|---|
| `event0` | `md-gpio-keys` | `KEY_POWER` (GPIO; only key that wakes suspend) and track keys |
| `event1` | `hyn_ts` | CST8xx / Hynitron touch panel: MT protocol A only (`ABS_MT_POSITION_X/Y`, `ABS_MT_TRACKING_ID` always 0, `BTN_TOUCH`; no `ABS_X/Y`, no `ABS_MT_SLOT`, one contact per `SYN_MT_REPORT`; lift is `BTN_TOUCH 0`). Raw coords map 1:1 to 480×800 |
| `event2` | `jz adc keyboard` | ADC volume keys |
| `event3` | `earpods_adc` | in-line headphone remote |

### Touch rate

- **Firmware non-linearity:** The CST8xx chip firmware squashes y between ~440 and ~400 (a noticeable speed bump on slow drags across the middle of the screen); not driver-induced.
- **Stock driver drops every other frame & busy-waits on wake:** Stock `/module_driver/cst8xx_touch.ko` (md5 `5925e643`; 1.6: `9ac0d319`, same code) skips every second frame (`slti $3, $2, 2` at file offset `0x97c` → 46 reports/s, 21.7 ms) and spins for 220 ms in `hyn_resume_work` via `__udelay(1000)` on every wake.
- `tools/packer/patch_touch.py` patches four bytes (result md5 `ed602840`):
  - `0x97c`: `2 → 1`, reporting every frame (**92 reports/s, 10.9 ms**, cleaner jerk and fewer zigzags at ~0.11 ms/frame interrupt cost).
  - `0xbf4` (`200 → 0`), `0xc38` and `0xc88` (`200 → 50` ms): drops the 220 ms CPU spin on wake and relies on the driver's chip-ID retry (~70 ms ready; one harmless `i2c1 TXABRT NOACK` in dmesg per wake).
- `src/device/touchpanel.c` adapts its resampling period per press from kernel monotonic timestamps (`EVIOCSCLOCKID`), reads the latest point at `LV_EVENT_REFR_START` while scrolling, and `third_party/lvgl-patches/0002` applies LVGL's initial 10 px scroll threshold travel so content does not trail the fingertip.

## UI rendering and smoothness

### Scrolling smoothness

- **Frame budget:** ~14 ms at 61.3 Hz (16.3 ms refresh). Use `R1_FRAMELOG=1` (1 MiB in-memory buffer; line-by-line flash logging distorts measurements) with the standardized benchmark runner `tools/perf/bench.py` (isolated `R1_STATE_DIR`, `R1_NO_AUTOSCAN=1`, pinned settings profiles including `default`, `swipe`, and worst-case `stress`/`stress-swipe`, deterministic 60-album default corpus at `/data/mnt/sd_0/.koto-perf` and 30,000-track / 2,500-album / 260-cover + populated `user.db` stress corpus at `/data/mnt/sd_0/.koto-perf-stress`, profile-aware 14-segment user-journey scenarios in `tools/perf/scenarios.py`, RAM tracking, and `tools/perf/compare.py` for cross-run diffs). The walk is a list of fixed coordinates: after changing a page it taps, run `tests/host/check_perf_walk.py` (part of `make check`), which replays it on the PC and checks each page it should reach. Real finger recordings can be captured with `tools/perf/record.py`.
- **Audio burst interference:** A 100 ms ALSA period / 4096-frame decode pass caused ~5 ms single-core bursts that dropped a frame every ~98 ms. Using a **20 ms period** (for 16-bit) and **1024-frame passes** (`pass_frames`, `src/app/player.c`), plus `engine_pace` (`SCHED_BATCH`, nice 10, running decode passes during the UI's vsync wait whenever `>= 250 ms` of audio is queued; back to normal below `150 ms`), eliminates those misses without underruns.
- **LVGL traps on the R1:**
  - `third_party/lvgl-patches/0001` skips clean subtrees during layout walks (previously 68% of pre-render time).
  - Never resize an object (`lv_obj_set_height`) to track a sliding panel: it invalidates the whole area every frame.
  - Setting a style property to its existing value still invalidates the object.
  - LVGL's cover check only inspects the active screen (not `lv_layer_top`), and an `lv_image` with `bg_opa 0` never passes it; full-screen `lv_snapshot` costs ~16–20 ms (prefer `src/ui/fbsnap.h` framebuffer copies when possible).
  - Keep `frame_clock_from_now` on the refresh/animation timers after a pan, but **not** on the touch timer (tying touch to frame phase causes tap lifts to land on the same late phase).

### Control Panel drop-down

- Fading the 40% scrim alpha during a slide redrew the entire 480×800 screen every frame (54–62% missed frames, 14.7 ms median render). Drawing the scrim at fixed 40% only below the panel's rounded corners (`on_scrim_draw` in `src/ui/cpanel.c`) and avoiding `clip_corner` (~1.4 ms/frame layer cost) cut render time to 3.3–6.1 ms (~3–5% missed).

### Control Panel full screen

- Sliding live objects across 800 rows (translucent toggles, sliders, widgets, labels) missed 22–23% of frames (p95 21 ms), and even a tall drop-down with 4 widgets missed 10–26% over Bluetooth.
- Snapshotting the drop once at slide start into a kept RGB565 buffer (480×828, 776 KiB; ~16.5 ms upfront) and sliding that picture cuts slide renders to 4.0–5.2 ms (p95 6–8 ms); the live drop returns when settled (~16–20 ms single frame).
- The picture is freed when the panel closes; the cover's blur (776 KiB) is kept and rebuilt once the UI is still (`bd_refresh`). Built at the pull instead, it cost up to 31 ms more to the first frame and a missed refresh on the second.
- The panel is read and its picture taken when a finger lands on the status bar (`prime`), not after the 16 px that start a pull. Finger down to first frame with FLAC, 30,000 tracks and four widgets: ~63 ms, about 32 ms of it the finger's own travel.

## Audio output

`hw:0,0` (CS43131 DAC). Always use `snd_pcm_writei` directly with `S16_LE` or `S24_LE` — **never** `S32_LE`, `plug`, or `mmap` (`plug` mmap conversion has been traced to kernel memory corruption).

- **Supported hardware rates (1 or 2 channels; >2 channels refused):**
  - **Accepted (`S16_LE` and `S24_LE`):** 8000, 16000, 32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000 Hz.
  - **Refused:** 11025, 12000, 22050, 24000, 64000 Hz (engine integer-upsamples by ×2/3/4/6, e.g. 22050 → 44100 Hz).
- **Mixer controls on card 0:** `Left Playback Volume`, `Right Playback Volume` (0–255 attenuation in 0.5 dB steps; 0 = 0 dB, 255 = mute), `Mute Output` (no-op in driver), `Soft Mute` (no-op), `Digital Filter` (no-op in stock driver, as is the module's exported `codec_digital_filter_set`), `Output Port Switch` (0–5), `DOP_EN` (boolean).
  - **The digital filter** is the CS43131's own default, fast roll-off and low latency: the driver loads `0x90000` (PCM Filter Option) with `02` at every prepare and nothing else writes it. koto had a setting for it, over the mixer control, until 0.9.4. One that works would write that register (datasheet DS1155F2, 7.5.2 and 5.9: bit 7 slow, bit 6 phase compensated, bit 5 NOS, bit 1 the high-pass filter, left on) through `write_reg_val`, below. Not tried on an R1.
  - **Readback is broken:** `amixer cget` always returns 0 for volume controls and off for `DOP_EN`. Never trust readback; track state in the player.
- **Stock volume curve** (`/usr/resource/ot_devices.json`, `MDB`/`LDB` low gain; `HDB` high gain is 12 raw / 6 dB louder): 100→45 in 0.5 dB steps (raw 12→67, −6 dB at 100), 44→10 in 1 dB (68→136), 9→5 in 2 dB (138→154), 4→1 in 5 dB (158→188, −94 dB at 1), 0 = 255 (mute).
- **DSD / DoP:** `DOP_EN=1` with 176.4 kHz/24-bit for DSD64 (~6% CPU) and 352.8 kHz/24-bit for DSD128 (~11% CPU). DSD-to-PCM takes ~32% CPU for DSD64 and ~64% for DSD128 before DSP.
- **MP3 seek table:** Building a full seek table on a ~150 MB podcast takes 13–14 s on the card (~22 MB/s); CBR files (Info header or grid-verified frames) jump by bitrate grid in ~30–45 ms.

### The close pop

- Stock `codec_cs43131.ko` drops the power pin (`PB02`) then reset (`PB21`) on close with the 2 Vrms headphone amp still on and unmuted (`Mute Output`/`Soft Mute` are empty functions, `cs43131_mute_gpio=-1`, no DAPM, `snd_pcm_pause` is a full stop). That causes a loud pop on every PCM close or rate change, even in stock (which waits `CloseDelay: 30` s after pause).
- **Register cure (`src/engine/output_alsa.c`):** `/sys/bus/i2c/devices/3-0030/write_reg_val` (write-only `"%x %hhx"`, updates both the chip while PCM is open and the prepare table; always returns success):
  - **Down (while clocks/stream run):** `90003 93`, `70002 a3` (mute), wait 20 ms, `20000 be` (`PDN_HP`), wait 50 ms, then stop/close. (Must run while clocks are active; writing during a stopped pause still pops. `kill -9` still pops.)
  - **Up (table left muted so open/prepare is silent):** write silence + 50 ms for clocks, `10010 99`, `80032 20`, `10010 00`, `20000 ae`, 10 ms, `10010 99`, 12 ms, `80032 00`, `10010 00`, then `90003 90`, `70002 a0`.
  - Before starting stock in the same boot, `koto.sh` restores the prepare table (`20000 ae`, `90003 90`, `70002 a0`).
- **ALSA note:** No `/proc/asound` in this kernel (check `/proc/<pid>/fd` for `pcmC0D0p`). Driver position updates once per period, so `snd_pcm_delay` has period-sized granularity.

### 24-bit output and the DMA's periods

- The AIC DMA accepts at most **16 periods** in a 24-bit stereo buffer (fails with `AIC: DMA address[0x00000000] ... illegal!` and `writei` `EIO` after ~20 s at 17 periods, at any sample rate) and **25–32 periods** for 16-bit stereo (works at 25, fails at 33). `hw_params` succeeds without rejecting excess periods.
- `output_alsa.c` caps 24-bit buffers to `MAX_PERIODS_24BIT` (period `>= buffer / 12`, ~42 ms); 16-bit keeps 20 ms (25 periods in 500 ms).

### The DAC relay's EQ at hi-res rates

- On the XBurst FPU, single-precision float is no faster than double (~10.7% vs ~10.3% of the core per stereo biquad at 384 kHz, vs ~2.1% in fixed point) and loses too much precision for sub-bass filters (−31 dBFS RMS error at 31 Hz / 384 kHz). `dsp_fq_quantize` falls back to double below ~100 Hz at hi-res rates.
- In USB/Bluetooth DAC relay mode (`src/app/dacpump.c`), 384 kHz with EQ uses ~51% CPU (vs 8.4% EQ off) and underruns at nice 0 under UI load. Running the DAC pump threads at `DP_NICE` (`-10`) eliminates underruns.

## Power and standby

- **RTC and timezone:** `/dev/rtc0` holds UTC and keeps time across power-off. `/etc/localtime` → `/usr/data/localtime`.
- **Sensors and uevents:**
  - Battery: `/sys/class/power_supply/battery` (CW2015: `capacity`, `voltage_now` in 1 mV steps, `time_to_empty_now`, `status`; emits uevents every 3–4 s while awake). `/sys/class/power_supply/axp_battery` is unusable (`capacity` = 0, `current_now` stuck at `200000`). There is no real current sensor.
  - Cable: `power_supply` `ac` and `usb` emit `POWER_SUPPLY_ONLINE` uevents (cannot distinguish charger from PC; use USB gadget `CONFIGURED` state).
  - Headphones: `/sys/class/switch/headset/state` (`1` = plugged), `switch` uevents `SWITCH_NAME=headset SWITCH_STATE=1|0`.
  - Suspend debugging: `mount -t debugfs none /sys/kernel/debug` exposes `suspend_stats` and `wakeup_sources`.
- **Suspend (`echo mem > /sys/power/state`):**
  - Bluetooth **must** be powered down first (`rfkill0` = 0, daemons stopped), or suspend can wake back up immediately (~0.5 s).
  - **Only `KEY_POWER` (`event0`) wakes suspend** (arrives as press + release 2–4 ms apart on resume). ADC keys and USB plug-in do not wake the R1.
  - Open SD card files and WAL SQLite databases survive suspend cleanly. `CLOCK_MONOTONIC` advances ~0.35 s per suspend; `CLOCK_BOOTTIME` includes sleep time.
  - The ADB gadget bound with cable out sleeps cleanly (no reset on wake).

### Charge limit

- Controlled via AXP2101 (I2C bus 0, `0x34`) **REG `0x18` bit 1** (charge enable; default `0x0a`, bit 3 is fuel gauge). Writing `0x08` stops charging immediately (REG `0x01` bits 6:5 = `00`, battery standby, cable powers the R1). Writing `0x0a` resumes charging.
- **Do not use REG `0x64` (charge voltage cap):** setting a voltage cap below the current battery voltage (e.g. 4.0 V when at 4.26 V) causes an immediate reboot on USB plug/unplug.
- **Gauge quirks while charging is held off:** CW2015 `battery/status` still reads `Charging` (follows cable), while `axp_battery/status` reads `Discharging`; koto reports "not charging" from its own hold state. Voltage drops ~0.1 V within 20 s of pausing charge.
- **Low-battery safety (`src/app/standby.c`):** If battery falls to `<= 10%` on a weak USB port while charging is held off (USB DAC or charge limit), `charger_override` forces charging on until `30%` (20-point band prevents flapping). If battery still hits `2%` or `3.3 V` while actively charging on the cable, standby powers off cleanly (skipped if the device was already `<= 2%` when plugged in).
- Always re-enable bit 1 when no cable is present (so a sleeping/powered-off R1 still charges when plugged in) and before falling back to stock.

### Indicator LEDs

- `/sys/class/leds/red` and `/sys/class/leds/blue` (`leds_pwm2`, `max_brightness` 100).
- **Never write `brightness` 100:** full duty is **dark** on `leds_pwm2`; usable range is 1–99 (1 = dim/night, 50 = normal).
- Triggers available: `none`, `breathing` (`breaths_per_min`, default 15; set `brightness` *after* selecting trigger), `battery-charging`, `battery-full`, `usb-online`, `ac-online`, `mmc0/1`, `nand-disk`, `rfkill0-2`. **No `timer`, `heartbeat`, or `oneshot` triggers.**
- Red + blue together read as two separate dots at level 1, blending toward purple only when bright (e.g. 90). Because CW2015 still reports `Charging` during a charge-limit hold, "charged" LED state must be driven by koto, not kernel battery triggers.

## SD card and USB

- **Mounting:** With stock stopped, nothing mounts the card (`sys_server`/`mdev` leave it alone), and stock removes `/data/mnt/sd_0` when unmounting. koto creates `/data/mnt/sd_0` and runs `mount -t exfat -o iocharset=utf8 /dev/mmcblk0p1 /data/mnt/sd_0` (~60 ms). Kernel supports `vfat`, `exfat`, `ntfs`, `fuseblk`.
- **exFAT quirks:**
  - Cluster size on typical 64 GB cards is **128 KiB**: many tiny files waste huge space (hence packed covers), and glibc stdio buffers by cluster size (4 KiB `pread`s cut tag-scan time 5×).
  - Vendor exFAT rounds `mtime` to even seconds on disk, so `adb push` files with odd-second timestamps appear modified on the next scan once the inode reloads.
  - Heavy `pwrite` spills (e.g. huge progressive JPEG covers) outgrow vendor exFAT writeback and trigger the OOM killer (`exfat_write_begin`); write 1 MiB chunks with `fdatasync` + `POSIX_FADV_DONTNEED`.
- **USB gadget / UDC (`13500000.otg_new`):**
  - `SUBSYSTEM=usb_gadget` (`/devices/virtual/usb_gadget/android0`) emits `USB_STATE=CONNECTED`, `CONFIGURED` (~150 ms later), and `DISCONNECTED`.
  - Mass storage exports `/dev/mmcblk0` via `mass_storage.0` (`removable=1, ro=0, nofua=1, cdrom=0`) alongside `ffs.adb`. Host eject clears `lun.0/file` with **no uevent**, so koto polls it.
  - At boot with a PC already attached, `power_supply` briefly reads offline and re-enumeration takes ~0.7 s; exported-mode start waits up to 2 s for `UDC` `configured`.

## USB DAC

### USB DAC probe

- Kernel provides Ingenic's **`uac_sa`** (`functions/uac_sa.<name>`, char dev `/dev/uac_sa` 247:0, sysfs `/sys/devices/virtual/uac_sa/uac_sa/{dynamic_feedback,dsd_native_enable,string_assoc}`). Standard `uac1`/`uac2` do not exist.
- Exposes UAC2 async with feedback EP, 32–384 kHz (`S24_3LE`, `S16_LE`, `S32_LE`, `DSD_U32_BE`), no hardware volume controls.
- **ConfigFS linking order (`src/device/usbgadget.c`):** `uac_sa` hardcodes its IAD to interfaces 0–1, so it **must** be linked into `configs/c.1` **before** `ffs.adb` (and `ffs.hid` after `ffs.adb`).
- **`adbd` race:** After an unbind, `adbd` rewrites FunctionFS descriptors and auto-binds the gadget immediately. `SIGSTOP` `adbd` around unbind/relink/bind, then `SIGCONT`, and verify `UDC` readback (bind writes can return `EBUSY` if `adbd` won the race). Closing FunctionFS files (including on `SIGKILL`) unbinds the gadget; next start detects and cleans up leftover USB DAC state and charger hold.
- **`/dev/uac_sa` behaviour:**
  - `read()` is non-blocking (returns `0` immediately when idle, `EPERM` when unconfigured; ~10 ms chunks = `rate * 8 / 100` bytes while streaming). `poll()` always reports `POLLIN`, and no uevent fires on stream start/stop.
  - `ioctl 1` returns `[1, rate, 32]` tracking host rate changes; `ioctl 0` is unreliable.
  - Samples are 32-bit left-justified full scale regardless of host bit depth; the first read of a new stream can contain stale samples from the previous stream.
- **USB-C dual role (TCS1421):** `/sys/devices/platform/tcs1421/tcs1421_cfg` defaults to `NormalDRP` (resets on boot), which makes the R1 take the **host** role against Android phones. Writing `Sink` forces phones to act as USB audio hosts while leaving PCs unaffected.
- **Media/volume keys (HID via FunctionFS):** Kernel has no `hid` gadget function, so `ffs.hid` serves a Consumer Control HID descriptor (interface class 3, 8-byte interrupt IN EP, `bInterval` 7) over FunctionFS (`SET_IDLE` + `GET_DESCRIPTOR 0x22`).

### The driver's interrupt load

- With `uac_sa` + `ffs.adb` bound and a host connected, `dwc2` (IRQ 9, `13500000.otg_new`) fires **190,000–240,000 interrupts/s** even when idle (~45% CPU stolen in IRQ time invisible to `top`).
- **Cause:** `dwc2_hsotg_ep_enable` sets `DIEPMSK.NAKMSK` (`0x13500810` bit 13) for the ISO IN feedback endpoint's initial frame sync and never clears it; because `DIEPMSK` is global across IN endpoints, every NAK on ADB's continuously polled bulk IN triggers an interrupt.
- **Cure (`src/device/otgnak.c`):** Clear `DIEPMSK.NAKMSK` via `/dev/mem` whenever no active ISO IN endpoint is waiting for its first NAK (`DIEPCTL` `USBACTEP` without `EPENA`). IRQ 9 drops to **0/s idle** and **~4,000/s streaming** with feedback intact.

## Bluetooth

- **Radio:** Broadcom AP6212 (`BCM4343A1_001.002.009.1010.1030.hcd`), BD address in `/usr/data/bt_macaddr.txt`, pairings in `/usr/data/bluetooth/<adapter>`. Daemons must be started with `setsid` (they die with an ADB shell otherwise). Bring-up takes ~6 s (`patchram` + `hci0 up` is ~4.3 s).
- **bluealsa 4.1.1:** ObjectManager at `/org/bluealsa` (not `/`), PCMs at `/org/bluealsa/hci0/dev_XX/a2dpsrc/sink` and `a2dpsnk/source` (`org.bluealsa.PCM1`). Supports SBC, AAC, aptX, aptX-HD, LDAC, UAT; no `--io-rt-priority`.
- **Resampling:** ALSA's built-in `plug` linear interpolation degrades 44.1 → 48 kHz badly, and the XBurst FPU is too slow for float resamplers (~33 cycles/float MAC). `btsrc` (integer polyphase FIR in `output_bt`) takes ~4.8% CPU for 44.1 → 48 kHz.
- **BlueZ 5.54 quirks:**
  - Discovery belongs to the D-Bus connection that started it; keep discovery open while calling `Pair`.
  - Sending `Disconnect` while `Connect` is in flight crashes `bluetoothd` — wait for `Connect` to finish before disconnecting.
  - AirPods taken out of the case self-link (`Connected=true`, `ServicesResolved=false`) without opening A2DP; koto explicitly calls `ConnectProfile` (A2DP) once per link.
- **Bluetooth DAC (A2DP sink):**
  - Runs `bluealsa -p a2dp-source -p a2dp-sink --a2dp-volume --keep-alive=0` (class changes to `0x2c0428`), `bt-agent NoInputNoOutput`, and trusts newly paired devices. `SoftVolume` is false, so koto applies `Volume` (uint16, 0–127 per channel) to the CS43131 DAC and opens ALSA at the transport's `Sampling` rate (LDAC 96 kHz uses ~9% CPU in bluealsa).
  - AVRCP metadata (`org.bluez.MediaPlayer1.Track`) from Android phones can arrive as partial updates (e.g. `Duration` only right after a full track update); merge only present keys.

### A codec switch crashed bluez

- `bluealsa` exposes the A2DP PCM as soon as the stream is `CONFIGURED`, before AVDTP `OPEN` completes. Calling `SelectCodec` immediately aborts the opening stream and triggers a use-after-free SIGSEGV in `bluetoothd 5.54` (`avdtp_free` → `avdtp_ref`).
- **Fix (`src/app/bt.c`):** Wait `CODEC_SETTLE_MS` (1 s) after audio appears with no `Connect` in flight before requesting a codec switch. (The R1 has no `core_pattern`; debug crashes by bind-mounting a wrapper running `bluetoothd -n -d`.)

### Headphone battery

BlueZ 5.54 only populates `org.bluez.Battery1` for BLE battery services. koto runs `bluealsa -p a2dp-source -p hfp-ag --xapl-resp-name=iPhone` and collects battery levels via three paths:

- **Apple devices (`src/device/aap.c`):** AirPods send no HFP battery commands. Connect over Apple's L2CAP channel **PSM `0x1001`** (handshake + notification request; per-earbud and case levels in 1% steps + charging flags). Skip connected senders (e.g. iPhones in BT DAC mode).
- **HFP AT commands (`org.bluealsa.RFCOMM1.Open()`):** `bluealsa` handles `BRSF CIND CMER BIA BAC BCS BCC BTRH NREC VGM VGS XAPL IPHONEACCEV ANDROID` (populating `RFCOMM1.Battery`, 255 = unknown; `--xapl-resp-name=iPhone` makes Bose QC45 report `IPHONEACCEV`) and forwards everything else to koto, which answers `AT+BIEV` (HF indicator 2), `AT+BIND`, and CSR `AT+CSRSF`/`AT+CSRBATT`. For headsets that connect A2DP-only, koto calls `ConnectProfile` for HFP (`0000111e`) 3 s later.
- **HF indicators bluealsa patch (`tools/packer/patch_bluealsa.py`):** Stock `bluealsa` (md5 `3ffc651f`) omits HF indicators (bit 10) in `+BRSF` (`0xE0` at file offset `0x2F5F0`, vaddr `0x43F5F0`). Changing byte `0x2F5F1` from `0x00` to `0x04` (`0x4E0` → `+BRSF:3296`, patched md5 `ab513944`) enables `AT+BIND`/`AT+BIEV` on headsets like EarFun Air Pro 4.

### Bluetooth and the UI's frames

- Unpaced Bluetooth output caused 20–22% missed Control Panel frames because both the engine thread (`btsrc` + DSP) and `bluealsa`'s AAC encoder (`ba-a2dp-aac`, ~12–14% CPU) ran at nice 0.
- **Fix:** `output_bt_queued_frames` reports the ALSA plug ring fill (never the A2DP link delay, which is ~150 ms on AirPods and would mask the 150 ms low-water floor), allowing `engine_pace` to run at nice 10 when queued. Drops panel misses roughly in half without dropouts.
- **Keep `bluealsa` at nice 0:** Renicing `bluealsa` to 10 drops A2DP packets whenever a nice-0 helper (Spotify, LocalSend, radio) saturates the single core (measured with `tools/perf/a2dplate.py` on `btmon` captures: 603 ms drift vs 19.6 ms at nice 0).

### The stock player's Bluetooth

- The image replaces `/etc/init.d/S80_bt_init` with a no-op and preserves HiBy's script at `/usr/libexec/koto/stock-bt-init` (`pack.py --keep-stock`).
- Before starting stock, `koto.sh` terminates `bluealsa`, `bluetoothd`, `bt-agent`, `brcm_patchram_plus`, and `dbus-daemon`, writes `0` to `rfkill0` (so stock resets and reloads firmware), and launches `stock-bt-init start` detached in the background.

## Wi-Fi and the battery

- **Radio:** Broadcom AP6212 (`cywdhd`, 2.4 GHz only). Brought up via `ifconfig wlan0 up`, `wpa_supplicant`, and `udhcpc`. Stock does not bring Wi-Fi up automatically.
- **Power impact:** Staying associated with screen off costs ~1–2 mV of battery voltage droop (~1/10 of a busy CPU), while each reconnect bursts ~7 mV for 6–14 s.
- **Wi-Fi rest (`src/app/wifi.c`):** After 5 min with the screen off and no active network consumer (Spotify, LocalSend, radio, podcasts, or an online current/next track), koto powers Wi-Fi down while preserving `wifi.on`, reconnecting 1 s after wake.

## CPU and platform quirks

- **No cpufreq / cpuidle (and frequency scaling shelved):** Stock runs fixed at 1104 MHz APLL (L2 552 MHz, DDR 350 MHz, audio EPLL) with `NO_HZ_IDLE`. Porting `ingenic-cpufreq` down to 184–276 MHz without scaling core voltage measured **0 mV battery saving** (+0.08 ± 0.07 mV vs −15.2 mV for a busy CPU): with fixed voltage, `wait` idles the core just as efficiently.
- **No IPv6 in kernel:** `librespot`'s zeroconf server fails binding `[::]` (`EAFNOSUPPORT`, errno 124) and is patched to fall back to `0.0.0.0`.
- **No `getrandom()` in cross glibc 2.19:** Rust `std` calls `getrandom()` directly; `spotify/src/shim.rs` shims it via `/dev/urandom`.
- **ADB and busybox quirks:** Device `adbd` always returns exit status 0 and kills background children left by a shell (use `setsid`). Busybox lacks `timeout`.
