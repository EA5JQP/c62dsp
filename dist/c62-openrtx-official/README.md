# C62: official OpenRTX + official DSP firmware

For radio #2 (the "official releases" radio; radio #1 is for our DSP experiments).

| File | Goes to | What |
|---|---|---|
| `openrtx_c62.bin` | `0x000000` | OpenRTX upstream `Retevis-c62` @ `bc77d23d` ("c62: implement mic level"), unmodified, normal build (`west build -b c62`), built 2026-11-15 |
| `dsp_firmware.bin` | `0x100000` | ListenAI DSP image pinned by that OpenRTX (`OpenRTX/lsf-zephyr-sdk` `2ac60552`, sha256 `9579b617…`, 466,832 bytes) |

The `.bin` files are not in git. `openrtx_c62.bin` is `openrtx_c62_upstream.bin` from the
release `dist-2026-11-25` (see `../c62-openrtx-dsp/README.md`), renamed. `dsp_firmware.bin` is
ListenAI's closed image, not redistributed here: an OpenRTX build downloads it and leaves it
next to the ARM image (`<build dir>/zephyr/dsp_firmware.bin`). Check both with
`sha256sum -c SHA256SUMS`.

Flash (radio in BOOT mode), as in OpenRTX's `platform/targets/c62/README.md`:

```bash
cskburn -s /dev/ttyUSB0 -C venus -b 115200 --verify-all 0x100000 dsp_firmware.bin 0x000000 openrtx_c62.bin
```

Radio #2's own stock backup: `../c62-openrtx-dsp/backup_20261115_173722/` (restore with
`../c62-openrtx-dsp/restore.sh backup_20261115_173722`).
