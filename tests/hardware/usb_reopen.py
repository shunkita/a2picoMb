"""USB-DEV: open and close the card's audio stream over and over (shunkita/a2picoMb#13).

Each cycle opens a capture stream on the card, records --seconds, and closes it again. Opening
selects the streaming interface (SET_INTERFACE alt 1) and closing deselects it (alt 0): the
sequence that crashed Core 0 in #13 (a second alt 1 found the isochronous IN packet still armed
from the first one). Linux's snd-usb-audio does this a few times while it probes the card; this
test does it --cycles times.

Each cycle checks that the stream opens and delivers samples. With --port (an a2kit receiver,
https://github.com/arguingbananas/a2kit, on the Apple II), the Apple II also plays mbtone.bin
(make -C tests/hardware SLOT=n): a 440.9 Hz tone on the left AY and 659.1 Hz on the right. Each
cycle then also checks that both channels carry their tone.

The card can sit in any powered slot; without --port no Apple II program is needed. Stops at the
first failure and leaves the card as it is (the tones are turned off).

  pip install -r tests/hardware/requirements.txt
  python3 tests/hardware/usb_reopen.py [--cycles 1000] [--seconds 0.5]
  python3 PATH/tests/hardware/usb_reopen.py --port /dev/ttyS0     (from an a2kit checkout)

On Linux, nothing else may hold the card's capture device while it runs: PipeWire and PulseAudio
release it when idle, but a loopback or a recording keeps it open.
"""
import argparse, os, sys, threading, time

import numpy as np
import sounddevice as sd

HERE = os.path.dirname(os.path.abspath(__file__))
RATE = 48000
CODE, ON, OFF = 0x6000, 0x6000, 0x6003
TONES = (1023000 / (16 * 0x91), 1023000 / (16 * 0x61))   # left, right (mbtone.s)
SETTLE = 0.1          # seconds dropped from the start of each capture (the first samples of an open)
MIN_RMS = 200         # a channel quieter than this has no tone
TOLERANCE = 5.0       # Hz


def find_device(name):
    for i, d in enumerate(sd.query_devices()):
        if name in d["name"] and d["max_input_channels"] >= 2:
            return i, d["name"]
    print("FAIL no usable capture device with %r in its name. Either something else holds it, or the card\n"
          "has stopped answering USB requests (as in #13: on Linux the kernel's own probe opens and\n"
          "reopens the stream as soon as the card is plugged in). PortAudio sees:\n%s" % (name, sd.query_devices()))
    sys.exit(1)


def capture(dev, seconds):
    """One open/record/close. Returns (samples or None, error text or None)."""
    want = int(seconds * RATE)
    chunks, got, done = [], [0], threading.Event()

    def cb(data, frames, _time, _status):
        if got[0] < want:
            chunks.append(data.copy())
            got[0] += frames
            if got[0] >= want:
                done.set()
    try:
        with sd.InputStream(device=dev, channels=2, samplerate=RATE, dtype="int16", callback=cb):
            done.wait(seconds + 2.0)
    except sd.PortAudioError as e:
        return None, "the stream would not open or close: %s" % e
    if got[0] < want:
        return None, "the stream stopped delivering samples (%d of %d frames in %.1f s)" % (got[0], want, seconds + 2)
    return np.concatenate(chunks)[:want], None


def peak(ch):
    x = ch.astype(float) * np.hanning(len(ch))
    sp = np.abs(np.fft.rfft(x, 8 * len(x)))          # zero-padded for a finer peak
    return np.fft.rfftfreq(8 * len(x), 1 / RATE)[sp.argmax()]


def check_tones(x):
    x = x[int(SETTLE * RATE):]
    bad = []
    for c, want in enumerate(TONES):
        ch = x[:, c]
        rms = float(np.sqrt((ch.astype(float) ** 2).mean()))
        f = peak(ch)
        if rms < MIN_RMS or abs(f - want) > TOLERANCE:
            bad.append("%s %.1f Hz rms %.0f (want %.1f Hz)" % ("left" if c == 0 else "right", f, rms, want))
    return bad


def run_on_apple(port, addr, code=None):
    import send
    s = send.Sender(port, retries=5)
    if code:
        s.send_blob(code, CODE)
    s.finish(addr)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--device", default="A2PicoMb", help="part of the card's capture device name")
    ap.add_argument("--cycles", type=int, default=1000)
    ap.add_argument("--seconds", type=float, default=0.5, help="recorded per cycle")
    ap.add_argument("--gap", type=float, default=0.05, help="seconds between close and the next open")
    ap.add_argument("--port", help="a2kit receiver's serial port: play mbtone.bin and check the tones")
    a = ap.parse_args()

    dev, name = find_device(a.device)
    print("device %d: %s; %d cycles of %.2f s" % (dev, name, a.cycles, a.seconds))
    port = None
    if a.port:
        sys.path.insert(0, os.path.join(os.getcwd(), "tools"))
        import send
        code = open(os.path.join(HERE, "mbtone.bin"), "rb").read()
        port = send.open_port(a.port, 115200)
        run_on_apple(port, ON, code)
        print("Apple II: tones on (%.1f Hz left, %.1f Hz right)" % TONES)
        time.sleep(0.2)

    failed, t0 = None, time.time()
    try:
        for n in range(1, a.cycles + 1):
            x, err = capture(dev, a.seconds)
            if err:
                failed = "cycle %d: %s" % (n, err)
                break
            if port:
                bad = check_tones(x)
                if bad:
                    failed = "cycle %d: %s" % (n, "; ".join(bad))
                    break
            if n % 100 == 0:
                print("%d cycles OK (%.0f s)" % (n, time.time() - t0), flush=True)
            time.sleep(a.gap)
    except KeyboardInterrupt:
        failed = "stopped by hand after %d cycles" % (n - 1)
    finally:
        if port:
            try:
                run_on_apple(port, OFF)       # the Apple II side is unaffected by a USB failure
            except (IOError, OSError) as e:
                print("couldn't turn the tones off: %s" % e)
    if failed:
        print("FAIL " + failed)
        print("Left as it is. If the card is wedged, it no longer answers USB control requests: "
              "unplug it or reset it with the Apple II.")
        sys.exit(1)
    print("PASS: %d opens and closes in %.0f s%s" % (a.cycles, time.time() - t0,
                                                   ", both tones right every time" if port else ""))


main()
