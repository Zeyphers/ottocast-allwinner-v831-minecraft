#!/usr/bin/env python3
"""Repeatable benchmark + stress test suite for irongingot on Allwinner V831."""
import argparse, json, re, socket, struct, subprocess, sys, threading, time, uuid, zlib

HOST = "127.0.0.1"
PORT = 25565
PROTO = 772

def varint(n):
    out = bytearray()
    n &= 0xFFFFFFFF
    while True:
        b = n & 0x7F
        n >>= 7
        out.append(b | (0x80 if n else 0))
        if not n:
            return bytes(out)

def recv_exact(s, n):
    buf = bytearray()
    while len(buf) < n:
        c = s.recv(n - len(buf))
        if not c:
            raise EOFError("closed")
        buf.extend(c)
    return bytes(buf)

def read_varint(s):
    res = shift = 0
    while True:
        b = recv_exact(s, 1)[0]
        res |= (b & 0x7F) << shift
        if not (b & 0x80):
            return res
        shift += 7

def buf_read_varint(data, off):
    res = shift = 0
    while True:
        b = data[off]; off += 1
        res |= (b & 0x7F) << shift
        if not (b & 0x80):
            return res, off
        shift += 7

def mc_str(s):
    b = s.encode("utf-8")
    return varint(len(b)) + b

def pack_pos(x, y, z):
    return ((x & 0x3FFFFFF) << 38) | ((z & 0x3FFFFFF) << 12) | (y & 0xFFF)

def send_pkt(s, pid, payload, threshold=-1):
    body = varint(pid) + payload
    if threshold >= 0:
        if len(body) >= threshold:
            comp = zlib.compress(body)
            inner = varint(len(body)) + comp
        else:
            inner = varint(0) + body
        s.sendall(varint(len(inner)) + inner)
    else:
        s.sendall(varint(len(body)) + body)

def recv_pkt(s, threshold=-1):
    plen = read_varint(s)
    raw = recv_exact(s, plen)
    wire_bytes = plen
    if threshold >= 0:
        dlen, off = buf_read_varint(raw, 0)
        body = zlib.decompress(raw[off:]) if dlen > 0 else raw[off:]
    else:
        body = raw
    pid, off = buf_read_varint(body, 0)
    return pid, body[off:], wire_bytes

def extract_chat_text(raw):
    if len(raw) >= 3 and raw[0] == 0x0A:
        idx = raw.find(b"\x08\x00\x04text")
        if idx != -1 and idx + 9 <= len(raw):
            ln = struct.unpack_from(">H", raw, idx + 7)[0]
            return raw[idx + 9 : idx + 9 + ln].decode("utf-8", errors="replace")
    # Remove § (0xC2 0xA7) + code byte before falling back
    cleaned = re.sub(rb"\xc2\xa7.", b"", raw)
    return re.sub(r"[^\x20-\x7e\n]", "", cleaned.decode("utf-8", errors="replace"))

def strip_mc_colors(s):
    return re.sub(r"\u00a7.", "", s)

def adb_stats():
    cmd = (
        "pid=$(pidof irongingot); "
        "if [ -n \"$pid\" ]; then "
        "grep -E 'VmSize|VmHWM|VmRSS|Threads' /proc/$pid/status; "
        "fi; "
        "echo '---MEM---'; "
        "grep -E 'MemTotal|MemFree|MemAvailable|Cached' /proc/meminfo; "
        "echo '---STAT---'; "
        "ls -l /mnt/UDISK/mc/world.json 2>/dev/null | awk '{print \"WORLD_BYTES=\" $5}'; "
        "df -k /mnt/UDISK | tail -n 1 | awk '{print \"UDISK_USED_KB=\" $3 \" UDISK_AVAIL_KB=\" $4}'"
    )
    out = subprocess.check_output(["adb", "shell", cmd], text=True, stderr=subprocess.DEVNULL)
    res = {}
    for line in out.splitlines():
        line = line.strip()
        for k in ("VmSize", "VmHWM", "VmRSS", "Threads", "MemTotal", "MemFree", "MemAvailable", "Cached"):
            if line.startswith(k + ":"):
                res[k] = int(re.findall(r"\d+", line)[0])
        for m in re.finditer(r"(WORLD_BYTES|UDISK_USED_KB|UDISK_AVAIL_KB)=(\d+)", line):
            res[m.group(1)] = int(m.group(2))
    return res

class Bot:
    def __init__(self, name):
        self.name = name
        self.s = None
        self.lock = threading.Lock()
        self.threshold = -1
        self.chats = []
        self.limit_errors = 0
        self.chunks = 0
        self.chunk_bytes = 0
        self.first_chunk_t = None
        self.connect_t = None
        self.alive = True
        self.err = None
        self.x = 0.0
        self.y = 70.0
        self.z = 0.0
        self.seq = 1
        self.got_pos = False

    def send(self, pid, payload):
        with self.lock:
            send_pkt(self.s, pid, payload, self.threshold)

    def connect(self):
        self.connect_t = time.time()
        self.s = socket.create_connection((HOST, PORT), timeout=15)
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.send(0x00, varint(PROTO) + mc_str(HOST) + struct.pack(">H", PORT) + varint(2))
        u = uuid.uuid3(uuid.NAMESPACE_DNS, self.name).bytes
        self.send(0x00, mc_str(self.name) + u)
        while True:
            pid, body, _ = recv_pkt(self.s, self.threshold)
            if pid == 0x03:
                self.threshold, _ = buf_read_varint(body, 0)
            elif pid == 0x02:
                break
        login_ms = (time.time() - self.connect_t) * 1000.0
        self.send(0x03, b"")
        self.send(0x00, mc_str("en_us") + struct.pack(">bBbB", 8, 0, 1, 127) + varint(1) + b"\x00\x01\x00")
        while True:
            pid, body, _ = recv_pkt(self.s, self.threshold)
            if pid == 0x04:
                self.send(0x04, body)
            elif pid == 0x0E:
                self.send(0x07, varint(0))
            elif pid == 0x03:
                self.send(0x03, b"")
                break
        return login_ms

    def start_reader(self):
        t = threading.Thread(target=self._reader_loop, daemon=True)
        t.start()
        return t

    def _reader_loop(self):
        self.s.settimeout(1.0)
        while self.alive:
            try:
                pid, body, wbytes = recv_pkt(self.s, self.threshold)
            except socket.timeout:
                continue
            except Exception as e:
                self.err = str(e)
                self.alive = False
                break
            if pid == 0x27:
                self.chunks += 1
                self.chunk_bytes += wbytes
                if self.first_chunk_t is None:
                    self.first_chunk_t = (time.time() - self.connect_t) * 1000.0
            elif pid == 0x41:
                if len(body) >= 24:
                    tid, off = buf_read_varint(body, 0)
                    if off + 24 <= len(body):
                        self.x, self.y, self.z = struct.unpack_from(">ddd", body, off)
                        self.got_pos = True
                        try: self.send(0x00, varint(tid))
                        except Exception: pass
            elif pid == 0x72:
                txt = strip_mc_colors(extract_chat_text(body))
                self.chats.append(txt)
                if "Block changes limit exceeded" in txt:
                    self.limit_errors += 1
            elif pid in (0x2B, 0x26):
                try: self.send(0x1B, body)
                except Exception: pass

    def cmd(self, c):
        self.send(0x06, mc_str(c))

    def move_to(self, x, y, z):
        self.x, self.y, self.z = x, y, z
        self.send(0x1D, struct.pack(">dddB", x, y, z, 1))

    def dig(self, x, y, z):
        # Player Action 0x28: action=2 (finish digging), pos, face=1, seq
        self.seq += 1
        self.send(0x28, struct.pack(">BQB", 2, pack_pos(int(x), int(y), int(z)), 1) + varint(self.seq))

    def close(self):
        self.alive = False
        try: self.s.close()
        except Exception: pass

def parse_tps(chats):
    res = {}
    for c in chats:
        m = re.search(r"TPS 1s/5s:\s*([\d.]+)/([\d.]+)\s*\|\s*MSPT avg/max:\s*([\d.]+)/([\d.]+)", c)
        if m:
            res["tps1"] = float(m.group(1))
            res["tps5"] = float(m.group(2))
            res["mspt_avg"] = float(m.group(3))
            res["mspt_max"] = float(m.group(4))
        m2 = re.search(r"Saved world\.json \(([\d.]+) KB\) in ([\d.]+) ms", c)
        if m2:
            res["save_kb"] = float(m2.group(1))
            res["save_ms"] = float(m2.group(2))
        m3 = re.search(r"Blocks:\s*(\d+(?:/\d+)?)", c)
        if m3:
            res["blocks"] = m3.group(1)
    return res

def run_suite(label, block_edits=160, roam_sec=5.0, stress_bots=4, stress_sec=8.0, skip_blocks=False):
    print(f"\n==================== BENCH: {label} ====================")
    results = {"label": label}
    sys_before = adb_stats()
    results["rss_before_kb"] = sys_before.get("VmRSS", 0)
    results["free_before_kb"] = sys_before.get("MemAvailable", sys_before.get("MemFree", 0))

    # 1. Login & Initial Chunk Burst
    b = Bot("BenchBot1")
    login_ms = b.connect()
    b.start_reader()
    t_join = time.time()
    time.sleep(3.0)
    results["threshold"] = b.threshold
    results["login_ms"] = round(login_ms, 1)
    results["first_chunk_ms"] = round(b.first_chunk_t or -1, 1)
    results["init_chunks_3s"] = b.chunks
    results["init_chunk_kb"] = round(b.chunk_bytes / 1024.0, 1)

    b.chats.clear()
    b.cmd("tps")
    time.sleep(0.8)
    results["idle_tps"] = parse_tps(b.chats)

    # 2. Block Change Limit Test (break `block_edits` distinct surface blocks)
    if not skip_blocks:
        bx, by, bz = int(b.x), int(b.y) - 1, int(b.z)
        b.chats.clear()
        b.limit_errors = 0
        t_blk = time.time()
        for i in range(block_edits):
            dx = (i % 16) - 8
            dz = (i // 16) - 4
            # Use y=40..42 underground stone guaranteed non-air & non-base? Just dig y=1..60?
            # Dig a flat 16xN sheet at y=30 (solid stone, definitely differs from base terrain!).
            b.dig(bx + dx, 30 + (i // 160), bz + dz)
            if (i + 1) % 20 == 0:
                time.sleep(0.05)
        time.sleep(1.0)
        blk_ms = (time.time() - t_blk) * 1000.0
        b.cmd("tps")
        time.sleep(0.8)
        results["block_edits_sent"] = block_edits
        results["block_edit_ms"] = round(blk_ms, 1)
        results["block_limit_errors"] = b.limit_errors
        results["post_edit_tps"] = parse_tps(b.chats)

    # 3. Single-Bot Fast Roaming (Chunk Gen + Compression Throughput)
    c0, bytes0 = b.chunks, b.chunk_bytes
    t_roam = time.time()
    step = 0
    while time.time() - t_roam < roam_sec:
        step += 1
        # Jump 1 chunk (16 blocks) every 0.25s => 4 chunks/sec forward flight
        b.move_to(b.x + 16.0, 90.0, b.z)
        time.sleep(0.25)
    dt_roam = time.time() - t_roam
    roam_chunks = b.chunks - c0
    roam_kb = (b.chunk_bytes - bytes0) / 1024.0
    b.chats.clear()
    b.cmd("tps")
    time.sleep(0.8)
    results["roam_chunks"] = roam_chunks
    results["roam_chunks_per_s"] = round(roam_chunks / dt_roam, 2)
    results["roam_kb_per_s"] = round(roam_kb / dt_roam, 1)
    results["roam_tps"] = parse_tps(b.chats)
    b.close()

    # 4. Multi-Bot Concurrent Stress Test
    bots = []
    t_s0 = time.time()
    for i in range(stress_bots):
        sb = Bot(f"StressBot{i+1}")
        try:
            sb.connect()
            sb.start_reader()
            bots.append(sb)
        except Exception as e:
            print(f"  ! {sb.name} connect failed: {e}")
    time.sleep(1.5)

    t_stress = time.time()
    step = 0
    while time.time() - t_stress < stress_sec:
        step += 1
        for i, sb in enumerate(bots):
            if not sb.alive: continue
            sb.move_to(
                sb.x + (4.0 if i % 2 == 0 else -4.0),
                90.0,
                sb.z + (4.0 if (step + i) % 2 == 0 else -4.0),
            )
        time.sleep(0.2)

    bots[0].chats.clear()
    bots[0].cmd("tps")
    bots[0].cmd("save")
    t_wait = time.time()
    while time.time() - t_wait < 4.0:
        time.sleep(0.25)
        st = parse_tps(bots[0].chats)
        if "tps1" in st and "save_ms" in st:
            break
    stress_tps = parse_tps(bots[0].chats)
    alive = sum(1 for sb in bots if sb.alive)
    total_chunks = sum(sb.chunks for sb in bots)
    total_kb = sum(sb.chunk_bytes for sb in bots) / 1024.0
    total_limit_errs = sum(sb.limit_errors for sb in bots)
    sys_after = adb_stats()

    for sb in bots:
        sb.close()

    results["stress_alive"] = f"{alive}/{stress_bots}"
    results["stress_chunks"] = total_chunks
    results["stress_kb"] = round(total_kb, 1)
    results["stress_limit_errors"] = total_limit_errs
    results["stress_tps"] = stress_tps
    results["rss_after_kb"] = sys_after.get("VmRSS", 0)
    results["hwm_kb"] = sys_after.get("VmHWM", 0)
    results["free_after_kb"] = sys_after.get("MemAvailable", sys_after.get("MemFree", 0))
    results["threads"] = sys_after.get("Threads", 0)
    results["world_bytes"] = sys_after.get("WORLD_BYTES", 0)

    print(f"  Login: {results['login_ms']} ms | Threshold: {results['threshold']} | 1st chunk: {results['first_chunk_ms']} ms | Init 3s: {results['init_chunks_3s']} chunks ({results['init_chunk_kb']} KB)")
    print(f"  Idle TPS: {results['idle_tps']}")
    if not skip_blocks:
        print(f"  Block edits ({block_edits}): {results['block_edit_ms']} ms | limit_errors={results['block_limit_errors']} | TPS={results['post_edit_tps']}")
    print(f"  Roam ({roam_sec:.0f}s): {roam_chunks} chunks ({results['roam_chunks_per_s']}/s, {results['roam_kb_per_s']} KB/s) | TPS={results['roam_tps']}")
    print(f"  Stress ({stress_bots} bots, {stress_sec:.0f}s): alive={results['stress_alive']} | chunks={total_chunks} ({total_kb:.1f} KB) | limit_errs={total_limit_errs} | TPS={stress_tps}")
    print(f"  RAM: RSS {results['rss_before_kb']/1024:.1f}->{results['rss_after_kb']/1024:.1f} MB | HWM {results['hwm_kb']/1024:.1f} MB | Free {results['free_after_kb']/1024:.1f} MB | Threads={results['threads']} | world.json={results['world_bytes']} B")
    return results

if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--label", default="run")
    p.add_argument("--edits", type=int, default=160)
    p.add_argument("--roam", type=float, default=5.0)
    p.add_argument("--bots", type=int, default=4)
    p.add_argument("--stress", type=float, default=8.0)
    p.add_argument("--skip-blocks", action="store_true")
    p.add_argument("--out", default="")
    args = p.parse_args()
    r = run_suite(args.label, args.edits, args.roam, args.bots, args.stress, args.skip_blocks)
    if args.out:
        with open(args.out, "a") as f:
            f.write(json.dumps(r) + "\n")
