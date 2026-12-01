# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
"""Example: a small network for the c62's NPU, from training to model.bin.

A waveform classifier: 64 samples in, 4 classes out (sine, square,
triangle, noise; random frequency, phase and amplitude). Two Conv1d layers
and a Linear layer, a few kilobytes of int8 weights.

Runs in the c62-nn container (tools/nn/nn.sh) and writes to OUT:
    config.yaml    Linger's quantization config (platform: venus = CSK6)
    model.onnx     the quantized graph Linger exports
    model.bin      the Thinker resource tpacker packs from it (for the NPU)
    input_N.bin    test inputs, as the model takes them
    output_N.bin   their outputs from Thinker's x86 executor (emulates the
                   NPU): what the radio must reproduce byte for byte
    labels.txt     each test input's class, and the class the model gives

Steps (Linger's two-stage quantization-aware training):
1. linger.constrain: train in floating point with weights and activations
   constrained to the ranges the quantized model will have;
2. linger.init: replace the layers with quantized ones, fine-tune;
3. linger.onnx.export, then tpacker -p venus.
"""
import argparse
import warnings
warnings.filterwarnings("ignore")  # PyTorch/Linger deprecation noise
import os
import subprocess
import sys

import numpy as np
import onnx
import torch
import torch.nn as nn
import yaml

import linger

N = 64  # samples per input
CLASSES = ["sine", "square", "triangle", "noise"]


class Net(nn.Module):
    def __init__(self):
        super().__init__()
        self.conv1 = nn.Conv1d(1, 8, kernel_size=5, stride=2, padding=2)
        self.conv2 = nn.Conv1d(8, 16, kernel_size=5, stride=2, padding=2)
        self.relu1 = nn.ReLU()
        self.relu2 = nn.ReLU()
        self.fc = nn.Linear(16 * (N // 4), len(CLASSES))

    def forward(self, x):
        x = self.relu1(self.conv1(x))
        x = self.relu2(self.conv2(x))
        return self.fc(torch.flatten(x, 1))


def waveforms(count, rng):
    """COUNT random waveforms (count, 1, N) and their classes."""
    t = np.arange(N) / N
    x = np.zeros((count, 1, N), np.float32)
    y = rng.integers(0, len(CLASSES), count)
    for i in range(count):
        f = rng.uniform(1.0, 6.0)
        ph = rng.uniform(0, 1)
        a = rng.uniform(0.3, 1.0)
        p = (f * t + ph) % 1.0
        if y[i] == 0:
            w = np.sin(2 * np.pi * p)
        elif y[i] == 1:
            w = np.where(p < 0.5, 1.0, -1.0)
        elif y[i] == 2:
            w = 4 * np.abs(p - 0.5) - 1
        else:
            w = rng.uniform(-1, 1, N)
        x[i, 0] = a * w + rng.normal(0, 0.05, N)
    return torch.from_numpy(np.clip(x, -1, 1)), torch.from_numpy(y)


def train(model, x, y, epochs, lr):
    opt = torch.optim.Adam(model.parameters(), lr=lr)
    loss_fn = nn.CrossEntropyLoss()
    model.train()
    for _ in range(epochs):
        perm = torch.randperm(len(x))
        for i in range(0, len(x), 64):
            b = perm[i:i + 64]
            opt.zero_grad()
            loss_fn(model(x[b]), y[b]).backward()
            opt.step()


def accuracy(model, x, y):
    model.eval()
    with torch.no_grad():
        return (model(x).argmax(1) == y).float().mean().item()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out", nargs="?", default="out")
    ap.add_argument("--tests", type=int, default=8, help="test inputs to write")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    os.chdir(args.out)
    torch.manual_seed(0)
    rng = np.random.default_rng(0)
    xtr, ytr = waveforms(4000, rng)
    xte, yte = waveforms(1000, rng)

    # Linger's config, for the CSK6 NPU (platform venus), on the CPU
    linger.config_save_to_yaml("./config.yaml")  # needs a directory part
    cfg = yaml.safe_load(open("config.yaml"))
    cfg["platform"] = "venus"
    cfg["device"] = "cpu"
    yaml.safe_dump(cfg, open("config.yaml", "w"))

    model = linger.constrain(Net(), config_file="config.yaml")
    train(model, xtr, ytr, epochs=15, lr=1e-2)
    print("constrained float: %.1f%% correct" % (100 * accuracy(model, xte, yte)))

    model = linger.init(model, config_file="config.yaml")
    train(model, xtr, ytr, epochs=5, lr=1e-3)
    print("quantized:         %.1f%% correct" % (100 * accuracy(model, xte, yte)))

    model.eval()
    with torch.no_grad():
        linger.onnx.export(model, torch.zeros(1, 1, N), "model.onnx", opset_version=12,
                           input_names=["input"], output_names=["output"])
    subprocess.run(["tpacker", "-g", "model.onnx", "-p", "venus", "-o", "model.bin"],
                   check=True, stdout=subprocess.DEVNULL)
    print("model.bin: %d bytes" % os.path.getsize("model.bin"))

    # The packed model takes and gives int8: tpacker folds the graph's Quant
    # (input) and Dequant (output) into it. Their scales, from the graph:
    # q = floor(x * scale_in + 0.5), clamped; y = q / scale_out.
    graph = onnx.load("model.onnx").graph
    scale_in = attr(next(n for n in graph.node if n.op_type == "Quant"), "scale_x")
    scale_out = attr(next(n for n in graph.node if n.op_type == "Dequant"), "scale_o")
    print("input int8 = x * %g, output = int8 / %g" % (scale_in, scale_out))

    # Test inputs, and Thinker's x86 executor's outputs for them
    xs, ys = waveforms(args.tests, np.random.default_rng(1))
    with open("labels.txt", "w") as lab:
        for i in range(args.tests):
            q = np.clip(np.floor(xs[i].numpy() * scale_in + 0.5), -128, 127)
            q.astype(np.int8).tofile("input_%d.bin" % i)
            if os.path.exists("output_%d.bin" % i):
                os.remove("output_%d.bin" % i)  # test_thinker appends
            subprocess.run(["test_thinker", "model.bin", "input_%d.bin" % i,
                            "output_%d.bin" % i], check=True, stdout=subprocess.DEVNULL)
            out = np.fromfile("output_%d.bin" % i, np.int8)
            torch_out = model(xs[i:i + 1])[0]
            lab.write("%d %-8s -> %-8s (torch: %-8s) output %s\n" % (
                i, CLASSES[ys[i]], CLASSES[int(out.argmax())],
                CLASSES[int(torch_out.argmax())], " ".join("%d" % v for v in out)))
    print(open("labels.txt").read(), end="")


def attr(node, name):
    return next(onnx.helper.get_attribute_value(a) for a in node.attribute if a.name == name)


if __name__ == "__main__":
    sys.exit(main())
