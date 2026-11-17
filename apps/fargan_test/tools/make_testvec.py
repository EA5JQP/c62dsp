#!/usr/bin/env python3
"""
make_testvec.py - pack Codec2 3200 bitstreams (.c2, 8 bytes per 20 ms frame) for
fargan_test.

  make_testvec.py <out.bin> file.c2...

Layout (little endian): magic "C2TV", count, then per file {offset, bytes,
name[24]} (32 bytes), then the bitstreams. Offsets are from the start.
"""
import os, struct, sys

def main():
    out, files = sys.argv[1], sorted(sys.argv[2:])
    hdr = 8 + 32 * len(files)
    table, data = b"", b""
    for f in files:
        d = open(f, "rb").read()
        assert len(d) % 8 == 0, f
        name = os.path.splitext(os.path.basename(f))[0].encode()[:23]
        table += struct.pack("<II24s", hdr + len(data), len(d), name)
        data += d
    open(out, "wb").write(b"C2TV" + struct.pack("<I", len(files)) + table + data)
    print("%d files, %d frames, %d bytes" % (len(files), len(data) // 8, hdr + len(data)))

if __name__ == "__main__":
    main()
