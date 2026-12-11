#!/usr/bin/env python3
"""Write award_needs.json for JTDX's passive mode.

Two inputs:
  * Wavelog (over SSH, read-only SQL): which Worked All States entities are
    still missing a confirmation. JTDX knows a station's DXCC entity but not
    its state, so only the states that are their own entities (Alaska and
    Hawaii) can be acted on; the other missing states are listed for
    information only.
  * contestcalendar.com's RSS feed (the same feed Wavelog's contest calendar
    shows): digital contests that FT8 operators take part in.

JTDX runs this itself at startup and every 6 hours while in passive mode
(it is installed next to cty.dat) and re-reads the file within a minute of it
changing. It can also be run by hand:

    python tools/wavelog_needs_sync.py

Options: --ssh-host (default JY1), --out (default %LOCALAPPDATA%/JTDX/award_needs.json).
"""

import argparse
import datetime as dt
import json
import os
import re
import subprocess
import sys
import urllib.request
import xml.etree.ElementTree as ET

US_STATES = [
    "AL", "AK", "AZ", "AR", "CA", "CO", "CT", "DE", "FL", "GA", "HI", "ID", "IL", "IN", "IA",
    "KS", "KY", "LA", "ME", "MD", "MA", "MI", "MN", "MS", "MO", "MT", "NE", "NV", "NH", "NJ",
    "NM", "NY", "NC", "ND", "OH", "OK", "OR", "PA", "RI", "SC", "SD", "TN", "TX", "UT", "VT",
    "VA", "WA", "WV", "WI", "WY",
]
# States that are DXCC entities of their own, as JTDX's cty.dat names them.
STATE_ENTITIES = {"AK": ("Alaska", 6), "HI": ("Hawaii", 110)}

# Confirmed by LoTW or a paper QSL card, as ARRL accepts for WAS.
SQL = r"""
SELECT DISTINCT CASE WHEN COL_DXCC = 6 THEN 'AK' WHEN COL_DXCC = 110 THEN 'HI' ELSE UPPER(COL_STATE) END
FROM TABLE_HRD_CONTACTS_V01
WHERE (COL_DXCC = 291 OR COL_DXCC IN (6, 110))
  AND (COL_LOTW_QSL_RCVD = 'Y' OR COL_QSL_RCVD = 'Y');
"""

CONTEST_FEED = "https://www.contestcalendar.com/calendar.rss"
# Digital contests that show up on the HF FT8 frequencies.
DIGITAL = re.compile(r"FT8|\bDigi|RTTY Roundup|FT Roundup|Field Day", re.I)
NOT_HF = re.compile(r"VHF|UHF|\bSHF|Microwave", re.I)
MONTHS = {m: i for i, m in enumerate(
    ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"], 1)}


def confirmed_states(ssh_host):
    remote = 'docker exec -i wavelog-db sh -c "mariadb -u\\$MARIADB_USER -p\\$MARIADB_PASSWORD \\$MARIADB_DATABASE -N -B"'
    # No console window when JTDX (a GUI app) runs this on Windows.
    flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
    out = subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=15", ssh_host, remote],
                         input=SQL, capture_output=True, text=True, timeout=60, check=True,
                         creationflags=flags).stdout
    return {line.strip() for line in out.splitlines() if line.strip()}


def _date(month, day, now):
    """The feed gives no year: pick the one that puts the date nearest now."""
    best = None
    for year in (now.year - 1, now.year, now.year + 1):
        d = dt.datetime(year, MONTHS[month], int(day), tzinfo=dt.timezone.utc)
        if best is None or abs(d - now) < abs(best - now):
            best = d
    return best


def _at(date, hhmm):
    return date + dt.timedelta(hours=int(hhmm[:2]), minutes=int(hhmm[2:]))


def parse_ranges(text, now):
    """'0000Z, Dec 12 to 2400Z, Dec 13', '0100Z-0130Z, Dec 11' and
    'A and B' combinations, as UTC (start, end) pairs."""
    ranges = []
    for part in text.split(" and "):
        part = part.strip()
        m = re.fullmatch(r"(\d{4})Z, (\w{3}) (\d{1,2}) to (\d{4})Z, (\w{3}) (\d{1,2})", part)
        if m and m.group(2) in MONTHS and m.group(5) in MONTHS:
            start = _at(_date(m.group(2), m.group(3), now), m.group(1))
            end = _at(_date(m.group(5), m.group(6), now), m.group(4))
        else:
            m = re.fullmatch(r"(\d{4})Z-(\d{4})Z, (\w{3}) (\d{1,2})", part)
            if not m or m.group(3) not in MONTHS:
                continue
            day = _date(m.group(3), m.group(4), now)
            start, end = _at(day, m.group(1)), _at(day, m.group(2))
            if end <= start:
                end += dt.timedelta(days=1)
        if end > start:
            ranges.append((start, end))
    return ranges


def digital_contests(now):
    req = urllib.request.Request(CONTEST_FEED, headers={"User-Agent": "JTDX-award-sync"})
    with urllib.request.urlopen(req, timeout=30) as resp:
        root = ET.fromstring(resp.read())
    contests = []
    for item in root.iter("item"):
        name = (item.findtext("title") or "").strip()
        if not DIGITAL.search(name) or NOT_HF.search(name):
            continue
        for start, end in parse_ranges((item.findtext("description") or "").strip(), now):
            if end > now:
                contests.append({"name": name,
                                 "start": start.strftime("%Y-%m-%dT%H:%M:%SZ"),
                                 "end": end.strftime("%Y-%m-%dT%H:%M:%SZ")})
    return sorted(contests, key=lambda c: c["start"])


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--ssh-host", default="JY1")
    ap.add_argument("--out", default=os.path.join(os.environ.get("LOCALAPPDATA", "."), "JTDX", "award_needs.json"))
    args = ap.parse_args()
    now = dt.datetime.now(dt.timezone.utc)

    # Keep the last good half of the file if one source is down.
    previous = {}
    try:
        with open(args.out, encoding="utf-8") as f:
            previous = json.load(f)
    except (OSError, ValueError):
        pass

    doc = {"updated": now.strftime("%Y-%m-%dT%H:%MZ")}
    try:
        cnf = confirmed_states(args.ssh_host)
        missing = [s for s in US_STATES if s not in cnf]
        doc["needed_entities"] = [{"entity": STATE_ENTITIES[s][0], "award": "WAS"}
                                  for s in missing if s in STATE_ENTITIES]
        doc["was_missing_states"] = missing
    except (subprocess.SubprocessError, OSError) as e:
        print(f"Wavelog query failed, keeping previous award needs: {e}", file=sys.stderr)
        doc["needed_entities"] = previous.get("needed_entities", [])
        doc["was_missing_states"] = previous.get("was_missing_states", [])
    try:
        doc["contests"] = digital_contests(now)
    except Exception as e:  # network or feed format; the award half still matters
        print(f"Contest calendar failed, keeping previous contests: {e}", file=sys.stderr)
        doc["contests"] = [c for c in previous.get("contests", []) if c.get("end", "") > doc["updated"]]

    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    tmp = args.out + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=2)
    os.replace(tmp, args.out)
    print(f"WAS missing: {', '.join(doc['was_missing_states']) or 'none'}; "
          f"JTDX targets: {', '.join(e['entity'] for e in doc['needed_entities']) or 'none'}; "
          f"digital contests ahead: {len(doc['contests'])}")


if __name__ == "__main__":
    main()
