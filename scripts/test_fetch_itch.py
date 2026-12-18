"""Tests for the slice cutter in fetch_itch.py. They build a small gzip file by hand."""

import gzip
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fetch_itch  # noqa: E402


def frame(body):
    return struct.pack(">H", len(body)) + body


def directory(locate, symbol):
    body = b"R" + struct.pack(">HH", locate, 0) + b"\0" * 6 + symbol.ljust(8).encode()
    return frame(body.ljust(39, b"\0"))


def add(locate, ref):
    body = b"A" + struct.pack(">HH", locate, 0) + b"\0" * 6 + struct.pack(">Q", ref)
    body += b"B" + struct.pack(">I", 100) + b"AAPL    " + struct.pack(">I", 1500000)
    return frame(body)


def delete(locate, ref):
    body = b"D" + struct.pack(">HH", locate, 0) + b"\0" * 6 + struct.pack(">Q", ref)
    return frame(body)


class CutTest(unittest.TestCase):
    def run_cut(self, frames, symbol, block=None):
        with tempfile.TemporaryDirectory() as d:
            gz = os.path.join(d, "day.gz")
            out = os.path.join(d, "slice.itch")
            with gzip.open(gz, "wb") as f:
                f.write(b"".join(frames))
            if block:
                old = fetch_itch.CHUNK
                fetch_itch.CHUNK = block
            try:
                summary = fetch_itch.cut(gz, symbol, out)
            finally:
                if block:
                    fetch_itch.CHUNK = old
            with open(out, "rb") as f:
                return summary, f.read()

    def test_keeps_only_the_locate_of_the_symbol(self):
        frames = [directory(5, "AAPL"), directory(6, "MSFT"), add(5, 1), add(6, 2), delete(6, 2),
                  delete(5, 1)]
        summary, data = self.run_cut(frames, "AAPL")
        self.assertEqual(summary["stock_locate"], 5)
        self.assertEqual(summary["frames_in_file"], 6)
        self.assertEqual(summary["frames_kept"], 3)
        self.assertEqual(data, directory(5, "AAPL") + add(5, 1) + delete(5, 1))

    def test_small_blocks_give_the_same_slice(self):
        frames = [directory(5, "AAPL"), directory(6, "MSFT")] + [add(5, i) for i in range(50)]
        _, whole = self.run_cut(frames, "AAPL")
        _, small = self.run_cut(frames, "AAPL", block=7)
        self.assertEqual(whole, small)

    def test_unknown_symbol_stops(self):
        with self.assertRaises(SystemExit):
            self.run_cut([directory(5, "AAPL")], "NOPE")


if __name__ == "__main__":
    unittest.main()
