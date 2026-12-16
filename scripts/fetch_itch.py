"""Download one Nasdaq ITCH 5.0 sample day and cut the messages of one stock out of it.

No Nasdaq data is stored in this repository. This script fetches a named file from the
public Nasdaq directory, computes its md5 and size, checks them against the md5sum file
when the server serves one, and writes a slice that holds only the messages of one stock
locate code, in the same two byte length framing as the file. A record of what was read
goes next to the slice.

    python scripts/fetch_itch.py --file 01302020.NASDAQ_ITCH50.gz --symbol AAPL --out data

The slice and the record are written to the output folder. Keep that folder out of git.
"""

import argparse
import hashlib
import json
import os
import sys
import urllib.error
import urllib.request
import zlib

BASE = "https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/"
CHUNK = 1 << 20


def download(url, path):
    """Fetch url to path and return its md5 and size. Skips the fetch if the size matches."""
    request = urllib.request.Request(url, method="HEAD")
    with urllib.request.urlopen(request, timeout=60) as head:
        expected = int(head.headers["Content-Length"])
    if os.path.exists(path) and os.path.getsize(path) == expected:
        print("already downloaded:", path, file=sys.stderr)
    else:
        print("downloading", expected, "bytes to", path, file=sys.stderr)
        with urllib.request.urlopen(url, timeout=120) as src, open(path, "wb") as dst:
            while True:
                block = src.read(CHUNK)
                if not block:
                    break
                dst.write(block)
        if os.path.getsize(path) != expected:
            sys.exit("size differs from Content-Length: " + path)
    md5 = hashlib.md5()
    with open(path, "rb") as f:
        while True:
            block = f.read(CHUNK)
            if not block:
                break
            md5.update(block)
    return md5.hexdigest(), expected


def published_md5(url):
    """Return the md5 from the md5sum file, or None when the server does not serve it."""
    try:
        with urllib.request.urlopen(url + ".md5sum", timeout=60) as r:
            text = r.read().decode("ascii", "replace").strip()
    except urllib.error.HTTPError as err:
        if err.code == 404:
            return None
        raise
    word = text.split()[0].lower() if text else ""
    return word if len(word) == 32 and all(c in "0123456789abcdef" for c in word) else None


def stream(path):
    """Yield the decompressed bytes of a gzip file in blocks."""
    inflater = zlib.decompressobj(16 + zlib.MAX_WBITS)
    with open(path, "rb") as f:
        while True:
            block = f.read(CHUNK)
            if not block:
                break
            yield inflater.decompress(block)
    yield inflater.flush()
    if not inflater.eof or inflater.unused_data:
        sys.exit("the gzip stream is truncated or holds more than one member: " + path)


def cut(path, symbol, out_path):
    """Write the frames whose stock locate matches the symbol. Return a summary."""
    symbol = symbol.upper()
    wanted = symbol.ljust(8).encode("ascii")
    locate = None
    total = 0
    kept = 0
    types = {}
    buf = b""
    with open(out_path, "wb") as out:
        for block in stream(path):
            buf += block
            pos = 0
            end = len(buf)
            while end - pos >= 2:
                length = (buf[pos] << 8) | buf[pos + 1]
                if end - pos - 2 < length:
                    break
                body = pos + 2
                total += 1
                if length >= 3:
                    kind = buf[body]
                    if kind == 0x52 and length == 39 and buf[body + 11:body + 19] == wanted:
                        locate = buf[body + 1:body + 3]
                    if locate is not None and buf[body + 1:body + 3] == locate:
                        out.write(buf[pos:body + length])
                        kept += 1
                        key = chr(kind)
                        types[key] = types.get(key, 0) + 1
                pos = body + length
            buf = buf[pos:]
    if buf:
        sys.exit("the file ends inside a frame, " + str(len(buf)) + " bytes left")
    if locate is None:
        sys.exit("no stock directory message for " + symbol)
    return {
        "stock_locate": (locate[0] << 8) | locate[1],
        "frames_in_file": total,
        "frames_kept": kept,
        "kept_by_type": dict(sorted(types.items())),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--file", required=True, help="file name in the Nasdaq directory")
    parser.add_argument("--symbol", required=True, help="stock symbol to keep, such as AAPL")
    parser.add_argument("--out", default="data", help="folder for the download and the slice")
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    url = BASE + args.file
    gz_path = os.path.join(args.out, args.file)
    md5, size = download(url, gz_path)
    expected = published_md5(url)
    if expected is None:
        check = "no md5sum file served, size matched Content-Length"
    elif expected == md5:
        check = "md5 matches the md5sum file"
    else:
        sys.exit("md5 " + md5 + " differs from the md5sum file " + expected)

    slice_path = os.path.join(args.out, args.symbol + "." + args.file.split(".")[0] + ".itch")
    summary = cut(gz_path, args.symbol, slice_path)
    record = {
        "source": url,
        "file": args.file,
        "size_bytes": size,
        "md5": md5,
        "integrity_check": check,
        "symbol": args.symbol,
        "slice": os.path.basename(slice_path),
    }
    record.update(summary)
    with open(slice_path + ".json", "w") as f:
        json.dump(record, f, indent=2)
        f.write("\n")
    print(json.dumps(record, indent=2))


if __name__ == "__main__":
    main()
