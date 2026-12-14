#!/usr/bin/env python3
"""Bench test rig for server.py (and optionally the ESP32-S3 over serial).

  pip install requests pyserial
  python test_rig.py                          # server tests
  python test_rig.py --server 192.168.1.100  # explicit host (port 5000)
  python test_rig.py --full                   # also /api/stream_audio (uses Gemini)
  python test_rig.py --serial COM5            # also drive the ESP32 (ask/chime/status)
  python test_rig.py --play                   # play fetched WAVs on this PC (Windows)

PASS/FAIL = real problems. WARN = missing optional feature (e.g. no second voice yet).
Exit code is non-zero if anything FAILed.
"""
import argparse
import io
import sys
import time
import wave

import requests

results = []


def log(kind, name, msg=""):
    results.append(kind)
    print(f"[{kind:4}] {name}" + (f" - {msg}" if msg else ""))


def check_wav(data, label):
    """Validate WAV bytes; return (ok, info string)."""
    try:
        with wave.open(io.BytesIO(data)) as w:
            rate, ch, width, frames = w.getframerate(), w.getnchannels(), w.getsampwidth(), w.getnframes()
        secs = frames / rate if rate else 0
        info = f"{rate} Hz, {ch}ch, {width * 8}-bit, {secs:.2f}s"
        if width != 2 or ch not in (1, 2) or secs <= 0:
            return False, f"unsupported/empty WAV ({info}); firmware needs 16-bit mono/stereo"
        return True, info
    except Exception as e:
        return False, f"not a valid WAV: {e}"


def fetch_wav(url, name, args):
    try:
        r = requests.get(url, timeout=15)
    except Exception as e:
        log("FAIL", name + " audio fetch", str(e))
        return
    if r.status_code != 200:
        log("FAIL", name + " audio fetch", f"HTTP {r.status_code}")
        return
    ok, info = check_wav(r.content, name)
    log("PASS" if ok else "FAIL", name + " audio", info)
    if ok and args.play:
        try:
            import winsound
            winsound.PlaySound(r.content, winsound.SND_MEMORY)
        except Exception as e:
            log("WARN", name + " play", f"--play needs Windows winsound ({e})")


def test_status(base):
    try:
        r = requests.get(f"{base}/api/status", timeout=5)
        j = r.json()
        good = r.status_code == 200 and j.get("status") == "online"
        log("PASS" if good else "FAIL", "/api/status", f"persona={j.get('persona')}")
        if good and not j.get("has_chime"):
            log("WARN", "chime", "server/static/chime.wav missing; /api/chime will 404")
        return good
    except Exception as e:
        log("FAIL", "/api/status", f"server unreachable: {e}")
        return False


def test_telemetry(base):
    try:
        r = requests.post(f"{base}/api/telemetry", json={"als": 1234, "muted": False}, timeout=5)
        ok = r.status_code == 200 and r.json().get("success") is True
        log("PASS" if ok else "FAIL", "/api/telemetry", f"HTTP {r.status_code}")
        # leave server state clean-ish: a plausible "bright room" value
        requests.post(f"{base}/api/telemetry", json={"als": 2000, "muted": False}, timeout=5)
    except Exception as e:
        log("FAIL", "/api/telemetry", str(e))


def test_ask(base, name, prompt, args, voice=None):
    body = {"prompt": prompt}
    if voice:
        body["voice"] = voice
    try:
        t = time.time()
        r = requests.post(f"{base}/api/ask", json=body, timeout=60)
        dt = time.time() - t
        j = r.json()
    except Exception as e:
        log("FAIL", f"/api/ask [{name}]", str(e))
        return
    if r.status_code != 200 or not j.get("reply_text"):
        log("FAIL", f"/api/ask [{name}]", f"HTTP {r.status_code} {j}")
        return
    log("PASS", f"/api/ask [{name}]", f'{dt:.1f}s led_state={j.get("led_state")} "{j["reply_text"][:70]}"')
    if voice and voice != "main":
        v = j.get("voice")
        if v == voice:
            log("PASS", f"voice={voice} honoured")
        else:
            log("WARN", f"voice={voice}", "server ignored it (no second voice implemented yet) - reply uses the main voice")
    if j.get("audio_url"):
        fetch_wav(j["audio_url"], f"ask[{name}]", args)
    else:
        log("FAIL", f"ask[{name}] audio_url", "missing (Piper failed?)")


def test_interrupt(base, args):
    """Force the second voice to interrupt a reply and validate the payload."""
    try:
        r = requests.post(f"{base}/api/ask", json={
            "prompt": "Explain in a few sentences how a microcontroller talks to a speaker.",
            "interrupt": True}, timeout=90)
        j = r.json()
    except Exception as e:
        log("FAIL", "interrupt", str(e))
        return
    it = j.get("interrupt")
    if not it:
        log("WARN", "interrupt", "none returned (reply too short, or second voice not loaded)")
        return
    ok = it.get("audio_url") and it.get("cut_ms", 0) > 0 and it.get("text")
    log("PASS" if ok else "FAIL", "interrupt payload", f'cut at {it.get("cut_ms")} ms: "{it.get("text", "")[:70]}"')
    if ok:
        fetch_wav(it["audio_url"], "interrupt", args)


def test_chime(base, args):
    try:
        r = requests.get(f"{base}/api/chime", timeout=5)
    except Exception as e:
        log("FAIL", "/api/chime", str(e))
        return
    if r.status_code == 404:
        log("WARN", "/api/chime", "404: put chime.wav in static/")
        return
    j = r.json()
    ok = r.status_code == 200 and j.get("led_state") == "alt_chime"
    log("PASS" if ok else "FAIL", "/api/chime", f"led_state={j.get('led_state')}")
    if j.get("audio_url"):
        fetch_wav(j["audio_url"], "chime", args)


def test_wake_silence(base):
    pcm = b"\x00\x00" * 32000  # 2 s of silence @16 kHz
    try:
        r = requests.post(f"{base}/api/wake_check", data=pcm,
                          headers={"Content-Type": "application/octet-stream"}, timeout=30)
        j = r.json()
        ok = r.status_code == 200 and j.get("wake") is False
        log("PASS" if ok else "FAIL", "/api/wake_check (silence -> no wake)", f"HTTP {r.status_code} {j}")
    except Exception as e:
        log("FAIL", "/api/wake_check", str(e))


def test_stream_audio(base, args):
    pcm = b"\x00\x00" * 16000  # 1 s of silence; exercises the PCM -> Gemini -> Piper path
    try:
        r = requests.post(f"{base}/api/stream_audio", data=pcm,
                          headers={"Content-Type": "application/octet-stream"}, timeout=90)
        j = r.json()
    except Exception as e:
        log("FAIL", "/api/stream_audio", str(e))
        return
    ok = r.status_code == 200 and j.get("audio_url")
    log("PASS" if ok else "FAIL", "/api/stream_audio", f'HTTP {r.status_code} led_state={j.get("led_state")}')
    if ok:
        fetch_wav(j["audio_url"], "stream_audio", args)


def test_serial(port, baud):
    try:
        import serial
    except ImportError:
        log("FAIL", "serial", "pip install pyserial")
        return
    try:
        ser = serial.Serial(port, baud, timeout=0.5)
    except Exception as e:
        log("FAIL", f"serial {port}", str(e))
        return
    with ser:
        time.sleep(1.5)
        ser.read_all()

        def run(cmd, wait, expect):
            ser.write((cmd + "\n").encode())
            lines, end = [], time.time() + wait
            while time.time() < end:
                ln = ser.readline().decode(errors="replace").strip()
                if ln:
                    print(f"        < {ln}")
                    lines.append(ln)
                    if ln == "DONE" or ln.startswith("ERR"):
                        break
            bad = any(l.startswith("ERR") for l in lines)
            good = any(l.startswith(expect) for l in lines) and not bad
            log("PASS" if good else "FAIL", f"esp32 '{cmd}'")

        run("status", 5, "OK status")
        run("chime", 20, "DONE")
        run("ask Say hello in one short sentence.", 60, "DONE")
        log("INFO", "esp32", "LED/speaker results need eyes and ears: blue ring = main voice, amber = chime")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--server", default="127.0.0.1", help="server host or host:port (default 127.0.0.1)")
    ap.add_argument("--full", action="store_true", help="also test /api/stream_audio (calls Gemini)")
    ap.add_argument("--serial", metavar="PORT", help="also test the ESP32 over this serial port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--play", action="store_true", help="play fetched WAVs on this PC (Windows)")
    args = ap.parse_args()

    host = args.server if ":" in args.server else args.server + ":5000"
    base = "http://" + host
    print(f"Testing {base}\n")

    if test_status(base):
        test_telemetry(base)
        test_ask(base, "main", "Say hello and tell me your name in one short sentence.", args)
        test_ask(base, "alt", "Say a short, dry, sarcastic line about testing.", args, voice="alt")
        test_interrupt(base, args)
        test_chime(base, args)
        test_wake_silence(base)
        if args.full:
            test_stream_audio(base, args)
    else:
        print("Server not reachable - skipping the rest of the server tests.")
    if args.serial:
        test_serial(args.serial, args.baud)

    fails, warns = results.count("FAIL"), results.count("WARN")
    print(f"\n{results.count('PASS')} passed, {fails} failed, {warns} warnings")
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
