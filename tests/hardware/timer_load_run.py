"""Does Timer 1 underflow load raise a2picoMb's read-miss rate? (real Apple II, via an a2kit receiver)
Runs mbexp.bin (131,072 card reads per run) under three Timer 1 settings, interleaved:
quiet (one-shot, latch $FFFF), medium (free-run, latch $0100), busy (free-run, latch $0002).
  from an a2kit checkout: python3 PATH/tests/hardware/timer_load_run.py --port /dev/ttyS0 --runs 30 --log DIR
"""
import argparse, collections, datetime, os, sys, time
sys.path.insert(0, os.path.join(os.getcwd(), "tools"))
import send
HERE = os.path.dirname(os.path.abspath(__file__))
COND = [("quiet", 0x00, 0xFF, 0xFF), ("medium", 0x40, 0x00, 0x01), ("busy", 0x40, 0x02, 0x00)]
ap = argparse.ArgumentParser(); ap.add_argument("--port", required=True); ap.add_argument("--runs", type=int, default=30)
ap.add_argument("--log", required=True); a = ap.parse_args()
os.makedirs(a.log, exist_ok=True); logf = open(os.path.join(a.log, "expt.log"), "a", buffering=1)
def log(m):
    line = "%s %s" % (datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S"), m); print(line, flush=True); logf.write(line + "\n")
code = open(os.path.join(HERE, "mbexp.bin"), "rb").read()
port = send.open_port(a.port, 115200)
tot = {c[0]: [0, 0, 0, collections.Counter()] for c in COND}     # reads, bad left, bad right, values
log("start: %d runs per condition, 131072 reads per run" % a.runs)
try:
    for k in range(a.runs):
        for name, acr, ll, lh in COND:
            s = send.Sender(port, retries=5)
            s.send_blob(bytes([acr, ll, lh]), 0x6440)
            s.send_blob(code, 0x6000)
            s.finish(0x6000)
            time.sleep(1.9)
            r = send.read_memory(port, 0x6400, 32, 5)
            if r[7] != 0xA5:
                log("%s run %d: didn't finish (flag %02X)" % (name, k + 1, r[7])); raise SystemExit(1)
            bl, br, nv = r[0] | r[1] << 8, r[2] | r[3] << 8, r[4]
            t = tot[name]; t[0] += 131072; t[1] += bl; t[2] += br; t[3].update(r[16:16 + nv])
            log("%-6s run %2d: bad left %d, right %d; values %s" % (name, k + 1, bl, br, bytes(r[16:16 + nv]).hex(" ") or "-"))
except (IOError, OSError) as e:
    log("receiver stopped answering: %s" % e)
log("summary:")
for name, *_ in COND:
    reads, bl, br, vals = tot[name]
    bad = bl + br
    log("  %-6s %8d reads, %5d bad (left %d, right %d) = 1 in %s; values: %s" % (
        name, reads, bad, bl, br, ("%d" % (reads // bad)) if bad else "-",
        ", ".join("%02X x%d" % (v, n) for v, n in vals.most_common(6)) or "-"))
