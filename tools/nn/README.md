# Neural networks on the c62's NPU

Everything needed to go from a PyTorch model to a network running on the
CSK6's NPU (LUNA), in a container: train and quantize, pack, get a reference
output, then run it on the radio and check it against that reference.

| Piece | What it does |
|---|---|
| [Linger](https://github.com/LISTENAI/linger) 3.1.1 | PyTorch quantization-aware training for ListenAI's NPUs; exports the quantized graph as ONNX |
| [Thinker](https://github.com/LISTENAI/thinker) 3.1 (`b9961deb`) | `tpacker` packs the ONNX graph into a model resource (`model.bin`); its x86 executor runs that resource on an emulation of the NPU; its C executor runs it on the chip |

The CSK6 is the platform **`venus`** of both (Linger: `platform: venus` in its
config; `tpacker -p venus`). Thinker `b9961deb` is also where
`third_party/luna/lib/libluna.a` comes from (the same file).

## What you need

- podman (or docker; `DOCKER=docker`) and network access for the first build
  (about 2 GB of Python packages; CPU only, no GPU or CUDA).
- To run on the radio: the GNU toolchain ([xtensa-gcc-venus](https://github.com/EA5JQP/xtensa-gcc-venus),
  `README.md`, "Building with the GNU toolchain") or Cadence's (`hifi4-dev`),
  and a J-Link with SWD (`SETUP.md` section 3), or the serial cable.

## 1. Train, quantize and pack

```bash
tools/nn/nn.sh                    # tools/nn/example.py; builds the image c62-nn the first time
tools/nn/nn.sh my_model.py        # your own script
```

`example.py` trains a small waveform classifier (64 samples in; sine, square,
triangle, noise out; 98.7% correct after quantization, `model.bin` 4.9 KB) in a
few seconds. It is the template for your own: a script gets the output
directory as its argument and must write there

- `model.bin`: the packed model (`tpacker -g model.onnx -p venus -o model.bin`);
- `input_N.bin`: test inputs in the model's input format. The packed model takes
  and gives **int8**: `tpacker` folds the graph's input `Quant` and output
  `Dequant` into it, so a float `x` is `floor(x * scale_x + 0.5)` (the `Quant`
  node's `scale_x`) and an output is `int8 / scale_o` (the `Dequant` node);
- `output_N.bin`: Thinker's x86 executor's output for each input
  (`test_thinker model.bin input_N.bin output_N.bin`; it appends, so delete the
  file first): the reference the NPU must reproduce byte for byte;
- optionally `labels.txt` (`N` and a description), shown by `check_npu.sh`.

`nn.sh` writes them to `tools/nn/out/` and copies Thinker's executor sources,
the same version as the packer, to `tools/nn/thinker/` (both git-ignored).

## 2. Build the DSP app

`apps/thinker_demo` embeds `tools/nn/out/model.bin` and the inputs, builds
Thinker's executor from `tools/nn/thinker/`, and runs every input on the NPU.

```bash
# GNU toolchain
R=$PWD; podman run --rm --userns=keep-id --security-opt label=disable \
    -v "$(dirname "$R"):$(dirname "$R")" -w "$R" xtensa-gcc-build bash -c \
    "cmake -S apps/thinker_demo -B build/thinker_demo -DSDK_PATH=$R -DXTENSA_TOOLCHAIN=gcc &&
     cmake --build build/thinker_demo -j"
# or Cadence's
APP=thinker_demo DSP_ONLY=1 tools/build_c62.sh
```

## 3. Run it and check it

```bash
JLINK_DIR=~/tools/jlink-venus tools/flash_dsp_jlink.sh build/thinker_demo/venus_cp.bin
tools/nn/check_npu.sh             # reads the results over SWD and compares them
```

`check_npu.sh` prints each output, whether it is identical to the x86 executor's,
the memory the model used and the cycles of one inference. The example on the
radio: all 8 outputs identical, with both GCC and xt-clang builds; 11,000 to
27,000 cycles per inference (37 to 91 µs at 300 MHz). Flash `audio_fw` back
afterwards: `thinker_demo` replaces the audio firmware.

## Limits and notes

- The demo copies data between PSRAM and the NPU's memory with the CPU: the
  SDK's `opicpy` uses the DMA controller and waits for its interrupt, and the
  demo runs without XOS. Under XOS, link `opicpy` instead and call `dma_init()`.
- Memory: the DSP image is at most 1 MB (code, model, data); the NPU's working
  memory is HiFi4 Data RAM 1 (the demo reserves 64 KB, `SHARE_SIZE` in
  `main.c`). The NPU's own limits are in `CLAUDE.md` ("NPU (LUNA)").
- Training runs on the CPU: fine for small networks like the example; larger
  ones want a GPU (Linger's CUDA build, outside this container).
- GCC builds compile Thinker with `-fpermissive` and `thinker_gcc.h` (it was
  written for clang; see `apps/thinker_demo/CMakeLists.txt`).
