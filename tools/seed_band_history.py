"""Build JTDX's per-hour band history (band_history.json) from ALL.TXT logs.

JTDX records this history itself as it runs; this seeds it from past logs
so the band planner knows from the start which bands are dead at which UTC
hours from this station. Run it only while JTDX is closed: JTDX rewrites
the file from memory when it saves.

Usage: python seed_band_history.py ALL_TXT [ALL_TXT ...] [--days N] [--out PATH]

Each RX cycle ("Decoder started" ... "Decoding finished") counts its decode
lines on the band the rig was on. Cycles within 18 s after one of our
transmissions or 30 s after a band change are skipped, as in JTDX. Old
cycles count less: half weight after a week, matching BandPlanner.
"""
import argparse
import json
import os
import re
import time
from datetime import datetime, timezone

HALF_LIFE_S = 7 * 24 * 3600
BANDS = [(1800000, 2000000, "160m"), (3500000, 4000000, "80m"), (5330000, 5410000, "60m"),
         (7000000, 7300000, "40m"), (10100000, 10150000, "30m"), (14000000, 14350000, "20m"),
         (18068000, 18168000, "17m"), (21000000, 21450000, "15m"), (24890000, 24990000, "12m"),
         (28000000, 29700000, "10m"), (50000000, 54000000, "6m")]

TS = re.compile(r"^(\d{8})_(\d{6})")
DECODE = re.compile(r"^\d{8}_\d{6}\s+-?\d+\s+-?[\d.]+\s+\d+\s+~")
RIG_FREQ = re.compile(r"s\.frequency:(\d+)")
TX = re.compile(r"Transmitting (\d+\.\d+) MHz")


def band_of(hz):
    for lo, hi, name in BANDS:
        if lo <= hz <= hi:
            return name
    return None


def stamp(line):
    m = TS.match(line)
    if not m:
        return None
    dt = datetime.strptime(m.group(1) + m.group(2), "%Y%m%d%H%M%S").replace(tzinfo=timezone.utc)
    return dt.timestamp()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("logs", nargs="+")
    ap.add_argument("--days", type=float, default=21.)
    ap.add_argument("--out", default=os.path.join(os.environ.get("APPDATA", "."), "JTDX", "band_history.json"))
    a = ap.parse_args()

    now = time.time()
    since = now - a.days * 86400
    hist = {}

    def add(band, t, cycles=0., decodes=0., qsos=0.):
        w = 0.5 ** ((now - t) / HALF_LIFE_S)
        key = "%s@%d" % (band, datetime.fromtimestamp(t, timezone.utc).hour)
        s = hist.setdefault(key, {"cycles": 0., "decodes": 0., "qsos": 0.})
        s["cycles"] += w * cycles
        s["decodes"] += w * decodes
        s["qsos"] += w * qsos

    for path in a.logs:
        band, band_t, last_tx = None, 0., 0.
        in_cycle, cycle_t, count = False, 0., 0
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                t = stamp(line)
                if t is None or t < since:
                    continue
                m = RIG_FREQ.search(line) or TX.search(line)
                if m:
                    hz = int(m.group(1)) if m.re is RIG_FREQ else int(float(m.group(1)) * 1e6)
                    b = band_of(hz)
                    if b and b != band:
                        band, band_t = b, t
                    if m.re is TX:
                        last_tx = t
                    continue
                if "Decoder started" in line:
                    in_cycle, cycle_t, count = True, t, 0
                elif in_cycle and DECODE.match(line):
                    count += 1
                elif in_cycle and "Decoding finished" in line:
                    in_cycle = False
                    if band and cycle_t - last_tx > 18 and cycle_t - band_t > 30:
                        add(band, cycle_t, cycles=1., decodes=count)
                elif "QSO logged:" in line and band:
                    add(band, t, qsos=1.)

    out = {k: dict(v, last_ms=int(now * 1000)) for k, v in hist.items()}
    with open(a.out, "w", encoding="utf-8") as f:
        json.dump(out, f, separators=(",", ":"))
    print("wrote %d band-hours to %s" % (len(out), a.out))
    for band in sorted({k.split("@")[0] for k in out}, key=lambda b: int(b[:-1]) if b[:-1].isdigit() else 0):
        row = []
        for h in range(24):
            s = out.get("%s@%d" % (band, h))
            row.append("  ." if not s or s["cycles"] < 10 else "%3.0f" % (s["decodes"] / s["cycles"]))
        print("%-4s %s" % (band, " ".join(row)))


if __name__ == "__main__":
    main()
