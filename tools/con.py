#!/usr/bin/env python3
"""Run shell commands on the dongle through the ESP32 UART bridge.
usage: con.py 'cmd1' ['cmd2' ...]      prints each command's output
       con.py --raw SECONDS            just print whatever arrives (e.g. a boot log)
"""
import sys, time, uuid, serial

PORT = "/dev/cu.usbmodem101"


def run(s, cmd, timeout=30):
    tag = uuid.uuid4().hex[:8]
    # echo the end marker split in two so the echoed command line never matches it
    s.write(f"{cmd}; echo __EN''D_{tag}__ $?\n".encode())
    buf, end = b"", f"__END_{tag}__".encode()
    t0 = time.time()
    while end not in buf:
        buf += s.read(s.in_waiting or 1)
        if time.time() - t0 > timeout:
            return buf.decode(errors="replace") + "\n[timeout]"
    out = buf.split(end)[0].decode(errors="replace")
    lines = out.splitlines()[1:]  # drop the echoed command
    return "\n".join(lines)


def main():
    s = serial.Serial(PORT, 115200, timeout=0.2)
    if sys.argv[1] == "--raw":
        t0 = time.time()
        while time.time() - t0 < float(sys.argv[2]):
            sys.stdout.write(s.read(4096).decode(errors="replace")); sys.stdout.flush()
        return
    s.write(b"\n"); time.sleep(0.5); s.reset_input_buffer()
    for cmd in sys.argv[1:]:
        print(f"### {cmd}\n{run(s, cmd)}\n", flush=True)


if __name__ == "__main__":
    main()
