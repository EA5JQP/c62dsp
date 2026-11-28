# C62: OpenRTX + open DSP firmware (milestone 2e test set)

Built 2026-11-14; DSP images rebuilt 2026-11-15 (refactored `audio_fw`: jitter buffer, DAC
standby, idle pump, fault reporting; CPU caches enabled, checked by ear on radio #1). For a **stock C62** (speaker, keys, battery): back up, flash, run the 2e tests,
restore if needed.

| File | Goes to | What |
|---|---|---|
| `openrtx_c62_upstream.bin` | `0x000000` | **default** (2026-11-25): upstream OpenRTX `bc77d23d` ("c62: implement mic level"), unmodified normal build, same file as `../c62-openrtx-official/openrtx_c62.bin` |
| `openrtx_c62.bin` | `0x000000` | older OpenRTX `af710205` (EA5JQP branch `c62-enable-swd`), normal build: audio clearly worse than upstream on radio #2. `OPENRTX=openrtx_c62.bin ./flash.sh` |
| `dsp_firmware.bin` | `0x100000` | `apps/audio_fw` (hifi4-base): LSF + audio services, ADC01 capture, DAC01 playback |
| `dsp_firmware_gcc.bin` | `0x100000` | `apps/audio_fw` built with GCC (`XTENSA_TOOLCHAIN=gcc`, github.com/EA5JQP/xtensa-gcc-venus), older soft-float toolchain |
| `dsp_firmware_gcc_fpu.bin` | `0x100000` | the same with xtensa-gcc-venus's hardware floating point (2026-11-28; tested on air). Built locally, not in the release yet. `DSP=dsp_firmware_gcc_fpu.bin ./flash.sh` |
| `dsp_firmware_tone.bin` | `0x100000` | fallback: same without any codec access (1 kHz capture tone, playback discarded) |

The C62 flash is 4 MB: OpenRTX `0x000000` (1 MB), DSP `0x100000` (1 MB), factory resources
`0x200000`, settings `0x2B0000`, factory resources `0x350000`, **factory calibration `0x3B0000`**,
channels `0x3C0000`. Flashing writes only the first two regions.

The `.bin` files are not in git: they are attached to the GitHub release
[`dist-2026-11-25`](https://github.com/EA5JQP/c62dsp/releases/tag/dist-2026-11-25).
Download them into this folder; `flash.sh` checks them against `SHA256SUMS`:

```bash
gh release download dist-2026-11-25 -R EA5JQP/c62dsp -p '*.bin'
sha256sum -c SHA256SUMS
```

## What you need

- USB-serial adapter on the radio's programming port (CH340 seen as `/dev/ttyUSB0`), your user in
  group `dialout`.
- `podman` and the `localhost/openrtx-c62` image (it contains `cskburn`).
- `PORT`, `BAUD` (default 115200) and `CHIP` (default `venus`; `tools/flash_c62.sh` uses `6`)
  can be overridden in the environment. `DRY_RUN=1` only prints the `cskburn` commands.

**BOOT mode**: radio off, hold the **lower side key**, switch on, release. The screen stays dark.
Every script asks for it before each `cskburn` run: through the CH340 cable `cskburn` cannot
reset the radio, so **each `cskburn` session needs a fresh BOOT mode entry** (otherwise
`ERROR [E5003]: Failed to load RAM burner`). The radio is on `/dev/ttyUSB0` (the CH340); on a
laptop `/dev/ttyACM*` may be a built-in LTE modem, not the radio.

## 1. Back up the stock firmware (do not skip)

```bash
./backup.sh
```

Reads the whole 4 MB twice (about 12 min each at 115200 baud) and keeps the backup only if both
reads are identical: `backup_<date>/flash_full_4M.bin` + `SHA256SUMS`. Copy that folder somewhere
safe; it also holds this radio's own **factory calibration**, which no other radio's backup replaces.

## 2. Flash

```bash
./flash.sh                              # audio_fw
DSP=dsp_firmware_tone.bin ./flash.sh    # or the fallback
```

Checks the image checksums, refuses to run without a verified backup (override: `NO_BACKUP=1`),
writes and verifies both images. Then **power-cycle in NORMAL mode**.

Optional console: `picocom -b 115200 /dev/ttyUSB0` (OpenRTX logs on UART2). The console is on the
Kenwood jack, which **mutes the internal speaker** while a plug is in: unplug for audio tests.

## 3. Test plan (milestone 2e)

Expected at boot on the console: `DSP synced`, `DSP ready`, `All services initialized`, and **no**
`csk6_codec` error lines.

| # | Test | Pass |
|---|---|---|
| 1 | Voice prompts / key beeps | Clean on the speaker, no clicks |
| 2 | FM RX, another radio transmitting | Clear audio on the speaker (capture → ARM → playback) |
| 3 | M17 RX | Callsign decodes, audio clean |
| 4 | FM TX into a dummy load / on a frequency you may use, monitored by a 2nd radio | Your voice, normal level, no clicks |
| 5 | M17 TX, decoded by a 2nd radio | Decodes, voice clean |
| 6 | Start/stop cycles: 20 short PTT presses, squelch open/close, prompts in between | Audio every time, no hang |
| 7 | Power off/on with the knob 10 times, also while receiving | Boots every time (no frozen dark screen) |
| 8 | Soak: 1 hour FM RX with squelch open (or M17 RX) | No reboot, no stutter, no growing delay |

Known so far (from the radio without speaker): ADC/DAC streams run continuously, codec FIFO
glitches ~1 in 17000 capture frames and 0 in 45000 playback frames over 8 minutes.

Verified on the first stock radio (2026-11-15, previous DSP build): tests 2, 4 and 5 (by ear),
left/right order and levels.

New in the 2026-11-15 DSP images, worth listening for:
- **Playback starts ~20 ms later** (2-frame jitter buffer): prompts and RX audio should have no
  clicks even when the ARM is briefly late.
- **DAC standby** 3 s after the last sound: the first prompt after a quiet period must still be
  complete (not clipped at the start).

If something fails: try the tone image. Stable with the tone image but not with `audio_fw` =
codec problem; both fail = transport problem. Note the test number and, if possible, the console
output.

## 4. Back to stock

```bash
./restore.sh backup_<date>
```

Writes the full 4 MB backup back and verifies it, then power-cycle in NORMAL mode.
