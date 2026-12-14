#!/usr/bin/env python3
"""Host-side speaker test for the ESP32-S3 + MAX98357A bring-up firmware.

  pip install pyserial
  python test_speaker.py -p COM5 ping
  python test_speaker.py -p COM5 tone 440 1000 0.1
  python test_speaker.py -p COM5 sweep 100 4000 3000 0.1
  python test_speaker.py -p COM5 chime
  python test_speaker.py -p COM5 stop
  python test_speaker.py -p COM5 all      # ping + tone + sweep + chime
  python test_speaker.py -p COM5 shell    # interactive
"""
import argparse
import sys
import time

import serial


def read_until_done(ser, timeout):
    """Print lines until DONE/ERR or timeout. Returns True if no ERR seen."""
    ok, end = True, time.time() + timeout
    while time.time() < end:
        line = ser.readline().decode(errors="replace").strip()
        if not line:
            continue
        print(f"  < {line}")
        if line.startswith("ERR"):
            ok = False
            if "usage" in line or "must be" in line or "unknown" in line:
                break
        if line == "DONE":
            break
    return ok


def send(ser, cmd, wait_ms=0):
    print(f"> {cmd}")
    ser.write((cmd + "\n").encode())
    return read_until_done(ser, 2.0 + wait_ms / 1000.0)


def run_all(ser):
    results = [
        send(ser, "ping"),
        send(ser, "tone 440 1000 0.1", 1000),
        send(ser, "sweep 100 4000 3000 0.1", 3000),
        send(ser, "chime", 1300),
    ]
    print("PASS (no ERR; confirm by ear)" if all(results) else "FAIL: ERR seen")
    return all(results)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("-p", "--port", required=True, help="serial port, e.g. COM5 or /dev/ttyUSB0")
    ap.add_argument("-b", "--baud", type=int, default=115200)
    ap.add_argument("cmd", help="ping | tone | sweep | chime | stop | all | shell")
    ap.add_argument("args", nargs="*", help="command arguments")
    a = ap.parse_args()

    with serial.Serial(a.port, a.baud, timeout=0.5) as ser:
        # Opening the port can reset the ESP32 (DTR/RTS); wait for boot, show it.
        time.sleep(1.5)
        for line in ser.read_all().decode(errors="replace").splitlines():
            if line.strip():
                print(f"  < {line.strip()}")

        c = a.cmd.lower()
        if c == "all":
            sys.exit(0 if run_all(ser) else 1)
        if c == "shell":
            print("Type firmware commands, Ctrl-C to quit.")
            try:
                while True:
                    send(ser, input("spk> ").strip())
            except (KeyboardInterrupt, EOFError):
                print()
            return
        full = " ".join([c] + a.args)
        # Estimate playback time so we wait for DONE
        wait = 0
        try:
            if c == "tone":
                wait = int(float(a.args[1]))
            elif c == "sweep":
                wait = int(float(a.args[2]))
            elif c == "chime":
                wait = 1300
        except (IndexError, ValueError):
            pass
        sys.exit(0 if send(ser, full, wait) else 1)


if __name__ == "__main__":
    main()
