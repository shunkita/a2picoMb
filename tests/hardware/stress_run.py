"""Mockingboard (a2picoMb) bus write/read-back stress on a real Apple II, unattended.

Every --every seconds: upload mbstress.bin to $6000 with a new LFSR seed, run it through the
receiver (256 passes: AY registers 0-13 written and read back on both chips, plus the VIA T1
latch), read its results from $6400. Every --rom-every rounds, read $D000-$FFFF and compare it
with the ROM dumps. Read-back mismatches are counted and logged, not fatal. Stops at the first
failure (no answer, an unfinished run, a ROM byte off), grabs screen frames through the grabber, and leaves the Apple II as it is.

Runs through an a2kit receiver (https://github.com/arguingbananas/a2kit): from an a2kit checkout,
  python3 PATH/tests/hardware/stress_run.py --port /dev/ttyS0 --until 08:00 --log DIR [--rom-ref ROM.bin]
--rom-ref: the machine's $D000-$FFFF ROM image (12 KB); without it the ROM check is skipped.
Stop early: pkill -INT -f stress_run.py
"""
import argparse, datetime, os, random, subprocess, sys, time
sys.path.insert(0, os.path.join(os.getcwd(), "tools"))
import send

HERE = os.path.dirname(os.path.abspath(__file__))
CODE, RES, SEED = 0x6000, 0x6400, 0x6410


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", required=True)
    ap.add_argument("--until", default="08:00", help="local time to stop, HH:MM (next occurrence)")
    ap.add_argument("--every", type=float, default=60, help="seconds between rounds")
    ap.add_argument("--rom-every", type=int, default=15, help="rounds between ROM checks")
    ap.add_argument("--log", required=True, help="folder for the log and screen grabs")
    ap.add_argument("--rom-ref", help="$D000-$FFFF ROM image to compare with (skipped if not given)")
    a = ap.parse_args()
    os.makedirs(a.log, exist_ok=True)
    logf = open(os.path.join(a.log, "run.log"), "a", buffering=1)

    def log(msg):
        line = "%s %s" % (datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S"), msg)
        print(line, flush=True)
        logf.write(line + "\n")

    def grab(tag):
        pat = os.path.join(a.log, "%s-%%02d.png" % tag)
        subprocess.run(["timeout", "20", "ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "v4l2",
                        "-input_format", "yuyv422", "-video_size", "720x480", "-i", "/dev/video0", "-t", "6",
                        "-vf", "select='not(mod(n\\,10))'", "-vsync", "vfr", "-y", pat])
        log("screen grabbed: %s" % pat.replace("%02d", "NN"))

    hh, mm = map(int, a.until.split(":"))
    now = datetime.datetime.now()
    end = now.replace(hour=hh, minute=mm, second=0, microsecond=0)
    if end <= now:
        end += datetime.timedelta(days=1)
    code = open(os.path.join(HERE, "mbstress.bin"), "rb").read()
    rom_ref = open(a.rom_ref, "rb").read() if a.rom_ref else None
    port = send.open_port(a.port, 115200)
    log("start: mbstress %d bytes, a round every %.0f s, ROM check every %d rounds, until %s" % (
        len(code), a.every, a.rom_every, end.strftime("%Y-%m-%d %H:%M")))

    rounds = writes = bad_rounds = total_mism = 0
    per = {}
    failed = None
    try:
        while datetime.datetime.now() < end and not failed:
            t0 = time.time()
            rounds += 1
            seed = random.randint(1, 255)
            try:
                s = send.Sender(port, retries=5)
                s.send_blob(bytes([seed]), SEED)
                s.send_blob(code, CODE)
                if not s.finish(CODE):
                    log("round %d: no ACK for the run command (it may still have started)" % rounds)
                time.sleep(1.6)                     # the run takes about 1.06 s
                r = send.read_memory(port, RES, 8, 5)
            except (IOError, OSError) as e:
                failed = "round %d: the receiver stopped answering (%s)" % (rounds, e)
                break
            mism, chip, reg, wrote, got, passes, fin = r[0] | r[1] << 8, r[2], r[3], r[4], r[5], r[6], r[7]
            if fin != 0xA5 or passes != 0:
                failed = "round %d: the run didn't finish (flag %02X, passes %d)" % (rounds, fin, passes)
                break
            writes += 256 * 2 * (14 + 2)
            if mism:                                # counted, not fatal: the pattern is what we're after
                what = ("AY reg %d" % reg) if reg < 0x10 else ("T1 latch %s" % ("low", "high")[reg - 0x10])
                bad_rounds += 1
                total_mism += mism
                per[("left", "right")[chip & 1], what] = per.get((("left", "right")[chip & 1], what), 0) + 1
                log("round %d (seed %02X): %d mismatch(es); first: %s chip, %s, wrote %02X, read %02X" % (
                    rounds, seed, mism, ("left", "right")[chip & 1], what, wrote, got))
            if rom_ref and (rounds % a.rom_every == 0 or rounds == 1):
                try:
                    rom = send.read_memory(port, 0xD000, 12288, 5)
                except (IOError, OSError) as e:
                    failed = "round %d: ROM read failed (%s)" % (rounds, e)
                    break
                off = [i for i in range(len(rom)) if rom[i] != rom_ref[i]]
                if off:
                    failed = "round %d: %d ROM byte(s) differ, first at $%04X (%02X, want %02X)" % (
                        rounds, len(off), 0xD000 + off[0], rom[off[0]], rom_ref[off[0]])
                    break
                log("round %d; ROM matches; %d writes so far; %d mismatch(es) in %d round(s)" % (rounds, writes, total_mism, bad_rounds))
            elif rounds % 5 == 0:
                log("round %d; %d writes so far; %d mismatch(es) in %d round(s)" % (rounds, writes, total_mism, bad_rounds))
            time.sleep(max(0, a.every - (time.time() - t0)))
    except KeyboardInterrupt:
        log("interrupted")
    if failed:
        log("FAILED: " + failed)
        grab("fail")
        log("stopped at the first failure; the Apple II is left as it is")
    log("end: %d rounds, %d card writes, %d mismatch(es) in %d round(s)%s" % (rounds, writes, total_mism, bad_rounds, "; STOPPED EARLY" if failed else ""))
    for (side, what), n in sorted(per.items(), key=lambda kv: -kv[1]):
        log("  first mismatch of a round: %s chip, %s: %d round(s)" % (side, what, n))
    sys.exit(1 if failed else 0)


main()
