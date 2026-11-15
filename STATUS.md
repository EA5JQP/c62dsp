# Project status

Last update: 2026-11-14. Goal (`docs/milestone2-plan.md`): replace ListenAI's closed DSP image
(`dsp_firmware.bin` at flash `0x100000`) with one built from this repo, which OpenRTX's c62 audio
driver (`csk6_codec.c`) accepts **unmodified**.

| Milestone / phase | State |
|---|---|
| 1. DSP boots under OpenRTX, LSF connects (`apps/lsf_test`) | done (before this log, see `SETUP.md` §8) |
| 2a. "DSP ready" and the three ICStreams | **done, verified on hardware** |
| 2b. Binder services (ServiceManager, AudioFlinger, Policy, Track, Record) | **done, verified** (`csk6codec_init()` succeeds) |
| 2c. Capture from ADC01 (mic left, BK4819 RX right) | **done, verified** without a speaker (DMA/stream counters) |
| 2d. Playback to DAC01 (speaker left, BK4819 TX right) | **done, verified** without a speaker (DMA/stream counters) |
| 2e. Hardening and integration | **partly**: ARM-reboot hang and codec glitches fixed; first audible tests on a stock radio pass (2026-11-15); rest of the test plan, soak, docs pending |

Nothing is committed yet (see "Repository state").

---

## 0. Latest: first stock radio (2026-11-15)

- Stock C62, chip ID `300EC702988F32DB`: full 4 MB backup (two identical reads,
  `dist/c62-openrtx-dsp/backup_20261115_300EC702988F32DB/`, copy in `backup/`), then flashed
  with the `dist/c62-openrtx-dsp` images (MD5 verified).
- First boot: `DSP ready`, `All services initialized`, no `csk6_codec` errors, factory TX
  calibration used.
- **FM RX audio heard on the speaker** (voice from a second radio) and **FM TX works** (mic
  → BK4819): capture and playback paths and their left/right order are correct.
- The Kenwood jack mutes the internal speaker while a plug is in: console (UART2 on that jack)
  and speaker cannot be used together.
- Audio quality judged fine by ear (no clicks heard), on RX and on TX.
- **M17 TX works**: a second radio hears a digital signal (no M17 receiver available to decode
  it, and no M17 transmitter to test M17 RX).
- Still to do from the test plan: voice prompts, M17 decode/RX, start/stop and power cycles,
  1-hour soak.

## 1. Test setup

Two radios:

- **SWD radio** (the one on the bench): OpenRTX built with `C62_ENABLE_SWD`, J-Link on the ARM's
  SWD pins, CH340 on UART2 (ARM console, `/dev/ttyUSB0`). **No speaker, no keyboard.** Audio can
  only be observed through DSP diag counters. Its FM squelch on 430.000 MHz opens by itself on
  noise, which starts the RX audio route (capture + playback) on its own; the green LED blinking
  is exactly that (OpenRTX `OpMode_FM`: green = RF squelch open), not a DSP effect.
- **Stock radio** (not yet used): for everything audible. Package: `dist/c62-openrtx-dsp/`.

Loop on the SWD radio (no BOOT mode, no manual steps):

```bash
R=$PWD; podman exec -w $R hifi4-dev bash -c "cmake --build build/audio_fw -j"
JLINK_DIR=~/tools/jlink-venus tools/flash_dsp_jlink.sh build/audio_fw/venus_cp.bin
tools/jlink_diag.sh        # + mem32 0x280BF0C0.. for the audio_fw counters (section 4)
```

---

## 2. What OpenRTX expects, and how `apps/audio_fw` provides it

OpenRTX (`platform/targets/c62/lsf.c`, `csk6_codec.c`, ListenAI's `af` client library) does, in
order: `lsf_init`/`lsf_connect`, waits on **fence 0** ("DSP ready"), connects **ICStreams 0, 1**
(playback, ARM produces) and **3** (capture, ARM consumes), then calls binder services over LSF
properties to set gains and sample format and to open a 48 kHz stereo record and track.

### 2.1 Structure (`apps/audio_fw/`, ~1900 lines)

| File | Role |
|---|---|
| `main.c` | Boot, XOS threads, LSF bring-up: fence 0 + streams created before `lsf_connect()`, then `ICFence_syncWithRemote` + `ICFence_notify` ("DSP ready"), stream syncs, then the pump thread |
| `af_proto.h` | The wire contract, copied from the `af` client sources: property IDs, binder encoding, all function IDs, every `_ARGS`/`_RETS` struct, `audio_track_cblk_t` (one cache line per field) |
| `af_service.c` | The five services as LSF property handlers, run in a task (`LSF_PROPERTY_CONTEXT_TASK` + XOS msgq; `CONTEXT_NONE` does nothing in this LSF version). Replies are allocated from `g_pAllocator`, flushed, and returned as the int `lsf_set()` gives back to the client |
| `audio_capture.c` | ADC01 → ring of 4×10 ms frames in shared SRAM → ICStream 3 |
| `audio_playback.c` | ICStream 0 → ring of 4×10 ms frames → DAC01, volume/mute applied per sample |
| `audio_pump.c` | Highest-priority thread on a 10 ms XOS periodic timer: moves finished capture frames to the ARM, refills played DAC frames; before the DAC runs, discards playback at 10 ms pace |
| `audio_fw.h` | Shared state (`g_af`), stream/PCM constants, diag word map |

Threads (priority): pump 9, ctl 8 (bring-up, then idle), svc 7 (binder calls), heartbeat 6.

### 2.2 Services (what the client really sends)

Only these calls go over the wire; the rest of the `af` API is local in the client:

- ServiceManager `getService(123 | 234)` → AudioFlinger / AudioPolicy binders.
- AudioFlinger `createTrack`, `openRecord`, `setParameters`, `getParameters`, master volume/mute.
  (Output sample rate, frame count and latency are hard-coded client-side: 16000 / 160 / 20.)
- AudioPolicy `getOutput` (→ handle 1), `getInput` (→ handle 2). Start/stop/release are local stubs.
- AudioTrack `getCblk`, `start`, `stop`, `flush`, `mute`, `pause`, unref (funcID −1).
- AudioRecord `getCblk`, `start`, `stop`, unref.

Details that matter:
- `setParameters` takes `key=value;...` (ADC/DAC gains in dB, `samplingRate`, `channels`); gains
  are applied to the codec immediately once it is set up.
- Record cblk: `frameCount 480`, `channels 2`, `streamID 0` (the client adds input base 3).
  Track cblk: `frameCount 1920`, `frameSize 4`, `channels 2`, `streamID 0`.
- `createTrack`'s `sharedBuffer` is **never NULL**: the client forwards the address of a local
  (`void **`). Rejecting non-NULL made the track open fail with −22 (fixed).
- Record and track START bring the codec up **synchronously**: OpenRTX writes ADC01 R6
  (`disableAdcHpf2()`) right after `AudioRecord_start()` returns and expects the ADC enabled.

### 2.3 Streams and memory

- ICStreams: 48 kHz, 16-bit, stereo, 480 samples/frame, 4 frames of FIFO, PCM buffers and
  `ICStreamShare` in **AP SYS_RAM bank 4** (`0x200C0000`, `.share_sram.data`, same address on both
  cores, `apAddrOffset 0`). The ARM zeroes the bank before starting the CP. ~46 KB of 64 KB used.
- Codec DMA rings (capture and playback, 4×1920 bytes each) also in bank 4. The stock image puts
  its capture buffer there too (`0x200C7800`).

### 2.4 Codec

- **ADC01** (AON codec), analog mic mode, 48 kHz OSR 250 from the 24 MHz XTAL (no audio PLL),
  16-bit, `RXCFG_MIXED` = interleaved L/R in one DMA stream, HPF1 on, HPF2 off. Order:
  `Initialize → PowerControl(FULL) → Control → SetVolume → SetMute(0) → Receive(START_NOW)`
  (`Control` needs the ADC powered).
- **DAC01**: 48 kHz **OSR 125** (driver table), XTAL clock, stereo source. Same order with `Send`.
  Starts with the first track and then runs for good (silence when idle).
- Gains reach the registers exactly as OpenRTX specifies them (checked: ADC A 9/9, D 0x5F/0x69;
  DAC A 9/3, D 0xE1/0xE1 = mic +6/+10 dB, RX +6/+20 dB, speaker −6/0 dB, TX −18/0 dB).
- DMA: one transfer per 4-frame ring, re-armed from the completion callback (every 40 ms). The
  pump finds finished frames from the DMA's current address (`ADC_PDM_DmaAddr`/`DAC_DmaAddr`,
  added to the SDK). FIFO overrun/underrun events are recovered by re-enabling the channel.

---

## 3. Problems found and fixed (chronological)

1. **ARM reboot loop after "All services initialized"** (2a). Not the DSP: OpenRTX's power-off
   check is `Vbat > 3 V`, and power-off on the C62 is a reset. The `C62_ENABLE_SWD` build already
   skipped the boot wait; now it also skips the shutdown check
   (`~/Repos/OpenRTX/openrtx/src/core/threads.c`, `#ifndef C62_ENABLE_SWD`, uncommitted).
2. **`createTrack` −22** (2b): see `sharedBuffer` above.
3. **Record START never returned** (2d smoke test). The SDK libraries log at debug level; without
   `logInit()`, `logDbg()` writes into an uninitialized ring buffer/event and blocks the caller.
   `apps/audio_fw/CMakeLists.txt` now builds all SDK libraries with `CLOG_LEVEL=0` too.
4. **Streams died after seconds.** On an RX overrun / TX underrun the SDK's APC IRQ handler
   disables the channel and drops its DMA request, so the in-flight block never completes and the
   chain stops for good. Fix: re-enable the channel from the callback (`ADC_PDM_Enable` /
   `DAC_Enable`). `ADC_PDM_Abort`/`DAC_Abort` must **not** be used there: they spin until the DMA
   FIFO drains into the disabled channel, i.e. forever, with interrupts masked (hung the CP).
5. **ARM hung after a reboot while the DSP streamed** (needed a power cycle; happened on most
   J-Link flashes and would happen on power-off while receiving). Cause, confirmed over SWD: one
   unread CP→AP mailbox message (`REG_CP_MAILBOX_IRQ`, `0x46100028` = `0x4`); OpenRTX enables its
   mailbox IRQ at `POST_KERNEL 0` before URPC registers a handler → `Default_Handler`. Writing
   the bit back clears it (W1C) and the ARM then boots normally. Fixes, DSP side only (OpenRTX
   stays untouched):
   - `modules/urpc/src/urpc_mbox_server.c`: if the AP has not read a message within 20 ms, withdraw
     it and drop further sends (reported as sent) until the AP sends something again. Verified: a
     withdrawal happened on a reboot and the ARM came up.
   - `tools/flash_dsp_jlink.sh` clears the register before each reboot.
6. **Codec FIFO glitches** (~2% of frames per direction at first). Measured with ISR probes: the
   DMA re-arm inside the interrupt took up to **259 µs** and interrupt entry jittered by **176 µs**,
   while a 16-entry FIFO lasts ~170 µs. Steps:
   - APC stereo DMA threshold/burst from full to half FIFO depth (`apc_venus.c`): ~½ the faults.
     (The stock driver uses full depth; kept as extra margin.)
   - Re-arm once per 4-frame ring instead of every frame: capture faults ÷4, playback unchanged.
   - **Root cause:** SDK "fast" data (`.dram0.*`: APC/DMA driver state, DMA channel bookkeeping and
     the 8 KB **XOS interrupt stack**) was folded into PSRAM by the board port. Moved to HiFi4
     **Data RAM 0** (`0x5FDE0000`), as the stock image does. Result over 8 minutes: **1 capture
     glitch in 16,776 frames, 0 in ~45,000 playback frames.**
   - Tried without effect: DMA rings in PSRAM, SRAM or Data RAM 0; phase-aligning ADC and DAC
     block boundaries. Tried and abandoned: code in IRAM (code at `0x5FF01C28` never ran; the stock
     image uses only ~2.5 KB of IRAM), DMA auto-reload (`CFG_LO.RELOAD_*`: the transfer stops after
     the first block, then FIFO events storm at ~10 kHz).

Pitfalls noted on the way:
- J-Link reads and writes of **ARM RAM** bypass the M33's D-cache (old probe firmware). A write to
  OpenRTX's `rtxStatus` hung the ARM; reads of `state`/RSSI were stale. Only DSP diag words and
  peripheral registers are reliable over SWD.
- Python rewrites of the vendor sources turned CRLF files into LF; restored (diffs are minimal).

---

## 4. Diagnostics

DSP words in the Data RAM 1 mirror, read over SWD at AP `0x280BF000` (`tools/jlink_diag.sh`):

| AP address | Meaning |
|---|---|
| `+00` | boot status (1 = bootstrap done) |
| `+0C` DIAG0 | `0xCC00000N` boot, `0x2A0000nn` bring-up stage (`0B` = pump started), `0x2AEE00nn` bring-up failed, `0xDEADxxxx` XOS fatal |
| `+10` DIAG1 | `0xBEEFnnnn` 4 Hz heartbeat |
| `+40` | `entry.S` stage: `0x201` vectors, `0x202` bss/sharedmem/Data RAM 0, `0x204` before `main` |
| `+C0..+EC` | RPC count, last binder, funcID, result; capture frames/drops; playback frames/underruns (ARM late); state bits; rate; channels; setParameters count |
| `+F0..+FC` | ADC setup error, gain registers, frames taken, faults (`overruns \| errors<<16 \| rings<<24`) |
| `+100..+110` | DAC setup error, gain registers, frames played, faults, effective volume |
| `+114..+12C` | pump stage/loops, ADC/DAC ISR counts and last events, mailbox withdrawals (bit 31 = AP lost now) |

The flash script zeroes `+00..+FF`; `af_service_init()` zeroes all audio words at boot.

---

## 5. Changes outside `apps/audio_fw`

All marked "c62 port" in the code.

**`boards/c62`** (all apps):
- `c62_dsp.ld`: `.dram0.*` in Data RAM 0 (`dram0_seg`, loaded from PSRAM); comment on IRAM.
- `entry.S`: copies/zeroes Data RAM 0 before C, boot stage markers, `callx8 main`.

**`modules/driver`** (vendor SDK):
- `apc_venus.c`: stereo DMA threshold = half FIFO; `apc_dual_channel_dma_addr()`.
- `dma_venus.c`: `dma_channel_cur_addr()`. `adc_pdm_venus.c` / `dac_venus.c`: `ADC_PDM_DmaAddr`,
  `DAC_DmaAddr`.
- `mbox.c` / `Driver_MBX.h`: `CSK_MBX_CP_CTRL_WITHDRAW`, `CSK_MBX_CP_CTRL_GET_TX`.

**`modules/urpc/src/urpc_mbox_server.c`**: send timeout, withdrawal, resume (section 3, item 5).

**`tools/flash_dsp_jlink.sh`**: clears the CP→AP mailbox before rebooting.

**`CLAUDE.md`**: memory layout, boot sequence, two new pitfalls.

**`~/Repos/OpenRTX`** (branch `c62-enable-swd`, uncommitted):
- `threads.c`: skips the power-off check in `C62_ENABLE_SWD` builds.
- `platform.c`: the earlier boot-wait change.

**Builds checked:** `audio_fw`, `audio_fw` with `-DAUDIO_FW_TEST_TONE=ON`, `lsf_test`,
`hello_world`, `npu_test`.

---

## 6. Reverse engineering of the stock image

Ghidra project "LUNA DSP" (`~/Repos/luna_dsp_re`) holds `dsp_firmware.bin` as raw
`Xtensa:LE:32:default` at `0x60000000`, with named functions (`ADC_PDM_Receive 0x60046C70`,
`apc_dual_channel_setup 0x60048AB0`, `AudioStreamInVenus_read 0x6001B200` / `_ctor 0x6001B130`,
`DAC_Send_Body 0x6004B228`) and labels (APC FIFO table `0x60069064`, IRAM image `0x60071648`).
Ghidra cannot decompile it (no HiFi4 FLIX support); `build/re/dis.sh <start> <stop>` disassembles
with the Xtensa toolchain instead. The Ghidra plugin can be driven over HTTP on `127.0.0.1:8089`.

Findings:
- The driver comes from a newer SDK (`cp_6012_nano`).
- APC FIFO depth is 16 on every channel, and the stereo threshold is the full depth, both the same
  as our original SDK.
- Capture: one 10 ms `ADC_PDM_Receive(START_NOW)` per read, then the thread waits on a semaphore.
  That is a thread-context re-arm at every frame, more exposed than our ISR re-arm per ring.
- Linked-list DMA is compiled in but unused.
- Driver data lives in Data RAM 0 (e.g. `0x5FDE19F4`).
- The IRAM image is ~2.5 KB and uses L32R from IRAM.
- Header words `0x8000/0x4000/0x1000` are cache-invalidate loop bounds, not memory sizes.

---

## 7. Open items (2e)

1. **Audible tests on a stock radio** with `dist/c62-openrtx-dsp/`:
   - backup (`backup.sh`, full 4 MB read twice), then flash;
   - test plan in its README: prompts, FM/M17 RX and TX, start/stop cycles, power cycles,
     1-hour soak.
   - Not verified yet: L/R order of the codec data, absolute levels, long-term ARM/DAC clock drift.
2. Make `audio_fw` the default `dsp_firmware.bin`:
   - `build_c62.sh` builds `hello_world` by default;
   - OpenRTX pins the stock image's SHA-256 (`C62_DSP_FIRMWARE_SHA256`), which needs a local
     override.
3. Docs: update `SETUP.md` (§8 status, audio_fw workflow); retire `docs/mailbox-ipc-issues.md`.
4. Optional:
   - move XOS's own globals to Data RAM 0 as well;
   - revisit the half-FIFO threshold now that the ISR path is fast;
   - fix the SDK's `apc_channel_read_LLP_internal()` range check (checks OUT channels for reads).
5. Commit: everything is uncommitted, and `dist/` is not in `.gitignore`.

---

## 8. Repository state

- Base commit `460f9fe` (vendor import). Board port, scripts and docs from milestone 1 are staged.
- This milestone's work is unstaged or untracked:
  - `apps/audio_fw/`, `apps/lsf_test/`, `apps/npu_test/`
  - the SDK, board and tool changes listed in section 5
  - `STATUS.md`
  - `dist/c62-openrtx-dsp/`
- `build/` holds the builds and `build/re/` (stock image copy + `dis.sh`).
- The SWD radio currently runs the final `audio_fw` image (DSP region only); its ARM image is the
  `C62_ENABLE_SWD` build with the `threads.c` change.
