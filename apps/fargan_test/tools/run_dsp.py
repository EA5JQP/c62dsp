#!/usr/bin/env python3
"""
run_dsp.py - drive fargan_test on the CSK6 over SWD: decode every test
utterance on the DSP, save the 16 kHz output and the timings.

  run_dsp.py <out_dir> [utt ...]       default: all

Writes <out_dir>/<name>.raw (16-bit LE, 16 kHz) and <out_dir>/timing.csv.
Needs the SWD radio running OpenRTX (C62_ENABLE_SWD) and fargan_test flashed
(tools/flash_dsp_jlink.sh). Env: JLINK (default /opt/SEGGER/JLink/JLinkExe).
"""
import os, re, struct, subprocess, sys, tempfile, time

JLINK = os.environ.get("JLINK", "/opt/SEGGER/JLink/JLinkExe")
IO = 0x200C0000
DATA = IO + 0x400
MAGIC = 0x4E414746
W = dict(MAGIC=0, STATE=1, NUTT=2, C2F_SIZE=3, CPU_HZ=4, NPU_HZ=5, ST_LAYERS=6, ST_WRONG=7,
         ST_COMPARED=8, REQ=9, ACK=10, NSAMP=11, TOTAL=12, FRAMES=13, CYC_MAX=14, CYC_LO=15,
         CYC_HI=16, NPU_LO=17, NPU_HI=18, QUANT_LO=19, QUANT_HI=20, COND_LO=21, COND_HI=22,
         CALLS=23, ST_FIRST_BAD=24, UPTIME=25, KT_RESULT=26, KT_ERR=27, UNALIGNED=28, ACT_LO=29,
         ACT_HI=30)

class Restarted(Exception):
    """the ARM rebooted and reloaded the DSP"""

def jlink(cmds):
    with tempfile.NamedTemporaryFile("w", suffix=".jlink", delete=False) as f:
        f.write("exec DisableAutoUpdateFW\nconnect\n" + "\n".join(cmds) + "\nqc\n")
        path = f.name
    try:
        r = subprocess.run([JLINK, "-device", "Cortex-M33", "-if", "SWD", "-speed", "4000",
                            "-autoconnect", "1", "-nogui", "1", "-CommandFile", path],
                           stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=120)
    finally:
        os.unlink(path)
    return r.stdout

def words(out, addr, n):
    w = []
    for line in out.splitlines():
        m = re.match(r"^([0-9A-F]{8}) = ((?:[0-9A-F]{8} ?)+)", line)
        if m and int(m.group(1), 16) >= addr:
            w += [int(x, 16) for x in m.group(2).split()]
    return w[:n]

def savebin(addr, size, tries=5):
    """J-Link's savebin now and then returns a short file: check and retry"""
    for _ in range(tries):
        with tempfile.TemporaryDirectory() as td:
            fn = os.path.join(td, "w.bin")
            jlink(["savebin %s, 0x%08X, 0x%X" % (fn, addr, size)])
            d = open(fn, "rb").read() if os.path.exists(fn) else b""
        if len(d) == size:
            return d
    sys.exit("savebin 0x%08X: %d of %d bytes" % (addr, len(d), size))

def header(extra=()):
    out = jlink(["mem32 0x%08X, 32" % IO, *extra])
    return words(out, IO, 32), out

def fetch(u, seq):
    """decode utterance u on the DSP, return (pcm bytes, stats header, seq)"""
    h, _ = header()
    up = h[W["UPTIME"]]
    pcm, win, stats = b"", 0, None
    while True:
        if h[W["MAGIC"]] != MAGIC:
            raise Restarted("header gone")
        req = (seq & 0xFF) << 24 | u << 12 | win
        seq += 1
        jlink(["w4 0x%08X, 0x%08X" % (IO + 4 * W["REQ"], req)])
        t0 = time.time()
        while True:
            h, _ = header()
            if h[W["MAGIC"]] != MAGIC or h[W["UPTIME"]] < up:
                raise Restarted("uptime %d -> %d" % (up, h[W["UPTIME"]]))
            up = h[W["UPTIME"]]
            if h[W["ACK"]] == req:
                break
            if time.time() - t0 > 120:
                raise Restarted("no answer for win %d, state %08x" % (win, h[W["STATE"]]))
            time.sleep(1)
        n = h[W["NSAMP"]]
        if stats is None:
            stats = h
        if n:
            pcm += savebin(DATA, 2 * n)
            h2, _ = header()
            if h2[W["UPTIME"]] < up or h2[W["ACK"]] != req:
                raise Restarted("during the read")
        if n < 32000:
            return pcm, stats, seq
        win += 1

def main():
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)
    h, _ = header()
    if len(h) < 32 or h[W["MAGIC"]] != MAGIC:
        sys.exit("fargan_test not running (header %s)" % (["%08x" % x for x in h[:4]]))
    print("CP %d Hz, NPU %d Hz, %d utterances, self-test: %d/%d NPU outputs wrong (%d layers)"
          % (h[W["CPU_HZ"]], h[W["NPU_HZ"]], h[W["NUTT"]], h[W["ST_WRONG"]], h[W["ST_COMPARED"]],
             h[W["ST_LAYERS"]]))
    print("SIMD kernel self-test: %d (0 = pass), max tanh/sigmoid difference %g"
          % (h[W["KT_RESULT"]], struct.unpack("<f", struct.pack("<I", h[W["KT_ERR"]]))[0]))
    hz = h[W["CPU_HZ"]]
    seq = (h[W["ACK"]] >> 24) + 1
    names = read_names(h[W["NUTT"]])
    utts = [int(u) for u in sys.argv[2:]] or range(h[W["NUTT"]])
    path = os.path.join(outdir, "timing.csv")
    fresh = not sys.argv[2:] or not os.path.exists(path)
    csv = open(path, "w" if fresh else "a")
    if fresh:
        csv.write("utt,name,frames,cycles_total,cycles_max_frame,npu,quant,cond,npu_calls\n")
    for u in utts:
        for attempt in range(5):
            try:
                pcm, stats, seq = fetch(u, seq)
                break
            except Restarted as e:
                print("   DSP restarted (%s), utterance %d again" % (e, u), flush=True)
                time.sleep(5)
                seq = 1
        else:
            sys.exit("utterance %d: too many restarts" % u)
        assert len(pcm) == 2 * stats[W["TOTAL"]], (len(pcm), stats[W["TOTAL"]])
        open(os.path.join(outdir, names[u] + ".raw"), "wb").write(pcm)
        q = lambda lo: stats[W[lo + "_LO"]] | stats[W[lo + "_HI"]] << 32
        fr = stats[W["FRAMES"]]
        cyc = q("CYC")
        csv.write("%d,%s,%d,%d,%d,%d,%d,%d,%d\n" % (u, names[u], fr, cyc, stats[W["CYC_MAX"]], q("NPU"),
                                                    q("QUANT"), q("COND"), stats[W["CALLS"]]))
        csv.flush()
        print("%2d %-18s %4d frames  %5.1f%% of real time (max frame %5.1f%%)  per 20 ms frame: "
              "NPU %.2f ms, quant %.2f ms, cond %.2f ms, act %.2f ms, other %.2f ms, %d NPU calls, %d scalar fallbacks"
              % (u, names[u], fr, 100 * cyc / (fr * 0.02 * hz), 100 * stats[W["CYC_MAX"]] / (0.02 * hz),
                 1e3 * q("NPU") / fr / hz, 1e3 * q("QUANT") / fr / hz, 1e3 * q("COND") / fr / hz,
                 1e3 * q("ACT") / fr / hz, 1e3 * (cyc - q("NPU") - q("QUANT") - q("COND") - q("ACT")) / fr / hz,
                 stats[W["CALLS"]] // fr, stats[W["UNALIGNED"]] // fr), flush=True)

def read_names(n):
    """names from the local model/testvec.bin (the same file is in the image)"""
    tv = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "model", "testvec.bin"), "rb").read()
    assert tv[:4] == b"C2TV" and struct.unpack_from("<I", tv, 4)[0] == n
    return [struct.unpack_from("<II24s", tv, 8 + 32 * i)[2].rstrip(b"\0").decode() for i in range(n)]

if __name__ == "__main__":
    main()
