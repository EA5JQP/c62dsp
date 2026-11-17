#!/usr/bin/env python3
"""
compare.py - score fargan_test outputs (16 kHz 16-bit .raw, one per utterance).

  compare.py <ref_wav_dir> <name>=<dir> [<name>=<dir> ...]

The first directory is the baseline: every other one is also compared with it
sample by sample (SNR, max difference, LSD). PESQ-WB against the original
speech for all of them. Files are matched by basename; .raw (int16) or .wav.
A directory may hold PyTorch outputs (synth.py convention, 160 samples ahead
of the C decoder): the lag is searched in 0..400 samples.
"""
import glob, os, sys
import numpy as np
import scipy.signal as ss
import soundfile as sf
from pesq import pesq

def load(path):
    if path.endswith(".raw"):
        return np.fromfile(path, dtype="<i2").astype(np.float32) / 32768
    return sf.read(path, dtype="float32")[0]

def find(d, base):
    for ext in (".raw", ".wav"):
        p = os.path.join(d, base + ext)
        if os.path.exists(p):
            return p
    return None

def align(a, b):
    """lag L >= 0 such that a[L:] ~ b, or b[L:] ~ a (negative L)"""
    n = min(len(a), len(b), 48000)
    best, bl = -1, 0
    for L in range(-400, 401):
        x, y = (a[L:L + n], b[:n]) if L >= 0 else (a[:n], b[-L:-L + n])
        m = min(len(x), len(y))
        c = np.dot(x[:m], y[:m]) / (np.linalg.norm(x[:m]) * np.linalg.norm(y[:m]) + 1e-12)
        if c > best:
            best, bl = c, L
    return bl

def lsd(a, b):
    _, _, A = ss.stft(a, 16000, nperseg=512)
    _, _, B = ss.stft(b, 16000, nperseg=512)
    la, lb = 10 * np.log10(np.abs(A) ** 2 + 1e-10), 10 * np.log10(np.abs(B) ** 2 + 1e-10)
    return float(np.mean(np.sqrt(np.mean((la - lb) ** 2, axis=0))))

def main():
    refdir = sys.argv[1]
    sets = [a.split("=", 1) for a in sys.argv[2:]]
    bases = sorted(os.path.splitext(os.path.basename(p))[0]
                   for p in glob.glob(os.path.join(sets[0][1], "*.raw")) + glob.glob(os.path.join(sets[0][1], "*.wav")))
    pq = {name: [] for name, _ in sets}
    diff = {name: [] for name, _ in sets[1:]}
    for b in bases:
        ref = sf.read(os.path.join(refdir, b + ".wav"), dtype="float32")[0]
        base = load(find(sets[0][1], b))
        for name, d in sets:
            p = find(d, b)
            if p is None:
                continue
            y = load(p)
            n = min(len(ref), len(y))
            pq[name].append(pesq(16000, ref[:n], y[:n], "wb"))
            if name == sets[0][0]:
                continue
            L = align(y, base) if "torch" in name else 0
            yy, bb = (y[L:], base) if L >= 0 else (y, base[-L:])
            m = min(len(yy), len(bb))
            yy, bb = yy[:m], bb[:m]
            e = yy - bb
            snr = 10 * np.log10(np.sum(bb ** 2) / max(np.sum(e ** 2), 1e-20))
            diff[name].append((snr, np.abs(e).max() * 32768, lsd(bb, yy), L))
    print("%-12s %8s %s" % ("", "PESQ-WB", "vs %s: SNR dB (min), max |diff| LSB, LSD dB, lag" % sets[0][0]))
    for name, _ in sets:
        line = "%-12s %8.3f" % (name, np.mean(pq[name])) if pq[name] else "%-12s %8s" % (name, "-")
        if name in diff and diff[name]:
            d = np.array(diff[name])
            line += "   %6.1f (%5.1f)  %7.0f  %5.2f  %s" % (d[:, 0].mean(), d[:, 0].min(), d[:, 1].max(),
                                                          d[:, 2].mean(), sorted(set(d[:, 3].astype(int))))
        print(line + "   (%d files)" % len(pq[name]))

if __name__ == "__main__":
    main()
