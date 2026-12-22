#!/usr/bin/env python3
"""Verify dimension-epoch chunk integrity, config-state isolation, creative inventory (0x37),
and gameplay-vs-chunk preemption latency on live irongingot V831."""
import os, select, socket, struct, sys, threading, time, uuid, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mc_bench import (HOST, PORT, PROTO, varint, mc_str, pack_pos, send_pkt, recv_pkt,
                      buf_read_varint, extract_chat_text)

def connect_and_login(name, hold_config_sec=0.0):
    s = socket.create_connection((HOST, PORT), timeout=10)
    s.settimeout(10)
    send_pkt(s, 0x00, varint(PROTO) + mc_str(HOST) + struct.pack(">H", PORT) + varint(2))
    send_pkt(s, 0x00, mc_str(name) + uuid.uuid3(uuid.NAMESPACE_DNS, name).bytes)
    thresh = -1
    while True:
        pid, body, _ = recv_pkt(s, thresh)
        if pid == 0x03:
            thresh, _ = buf_read_varint(body, 0)
        elif pid == 0x02:
            send_pkt(s, 0x03, b"", thresh)
            break
    send_pkt(s, 0x00, mc_str("en_US") + bytes([8, 0, 1, 0x7F, 1, 0, 1, 0]), thresh)
    config_leaks = []
    while True:
        pid, body, _ = recv_pkt(s, thresh)
        if pid == 0x0E:
            send_pkt(s, 0x07, varint(0), thresh)
        elif pid == 0x03:
            if hold_config_sec > 0:
                t_end = time.time() + hold_config_sec
                s.settimeout(0.25)
                while time.time() < t_end:
                    try:
                        p2, _, _ = recv_pkt(s, thresh)
                        if p2 not in (0x01, 0x03, 0x04, 0x07, 0x0D, 0x0E):
                            config_leaks.append(hex(p2))
                    except socket.timeout:
                        pass
                s.settimeout(10)
                return s, thresh, config_leaks
            send_pkt(s, 0x03, b"", thresh)
            return s, thresh, config_leaks

def validate_chunk_sections(body, expect_sections):
    off = 8  # x, z
    hm_cnt, off = buf_read_varint(body, off)
    for _ in range(hm_cnt):
        _, off = buf_read_varint(body, off)  # type
        lcnt, off = buf_read_varint(body, off)
        off += 8 * lcnt
    dlen, off = buf_read_varint(body, off)
    dend = off + dlen
    pos = off
    for sec in range(expect_sections):
        if pos + 2 > dend:
            return f"SHORT at sec {sec}/{expect_sections}: pos={pos} dend={dend}"
        pos += 2  # block count
        if pos >= dend:
            return f"SHORT block_bits at sec {sec}"
        bpe = body[pos]; pos += 1
        if bpe == 0:
            _, pos = buf_read_varint(body, pos)
        elif bpe <= 8:
            plen, pos = buf_read_varint(body, pos)
            for _ in range(plen):
                _, pos = buf_read_varint(body, pos)
            per_long = 64 // bpe
            nlongs = (4096 + per_long - 1) // per_long
            pos += nlongs * 8
        else:
            per_long = 64 // bpe
            nlongs = (4096 + per_long - 1) // per_long
            pos += nlongs * 8
        if pos >= dend:
            return f"SHORT biome_bits at sec {sec}"
        bbpe = body[pos]; pos += 1
        if bbpe == 0:
            _, pos = buf_read_varint(body, pos)
        elif bbpe <= 3:
            plen, pos = buf_read_varint(body, pos)
            for _ in range(plen):
                _, pos = buf_read_varint(body, pos)
            per_long = 64 // bbpe
            nlongs = (64 + per_long - 1) // per_long
            pos += nlongs * 8
        else:
            per_long = 64 // bbpe
            nlongs = (64 + per_long - 1) // per_long
            pos += nlongs * 8
    if pos != dend:
        return f"TRAIL after {expect_sections} secs: pos={pos} dend={dend} diff={dend-pos}"
    return None

def parse_dim(body, is_respawn=False):
    off = 0
    if not is_respawn:
        off += 4  # entity id
        off += 1  # hardcore
        dcnt, off = buf_read_varint(body, off)
        for _ in range(dcnt):
            l, off = buf_read_varint(body, off)
            off += l
        _, off = buf_read_varint(body, off)  # maxplayers
        _, off = buf_read_varint(body, off)  # view
        _, off = buf_read_varint(body, off)  # sim
        off += 3  # reduced debug, respawn screen, limited crafting
    dim_id, off = buf_read_varint(body, off)
    return dim_id

def main():
    print("=== 1. Dimension-Switch Chunk Integrity + Config-Leak Test ===")
    cfg_result = {}
    def cfg_holder():
        s, th, leaks = connect_and_login("CfgHold", hold_config_sec=8.0)
        cfg_result["leaks"] = leaks
        s.close()
    t_cfg = threading.Thread(target=cfg_holder, daemon=True)
    t_cfg.start()
    time.sleep(0.5)

    s, th, _ = connect_and_login("ReproA")
    send_pkt(s, 0x2B, b"", th)  # player loaded

    cur_dim = 0
    ok_chunks = 0
    bad_chunks = []
    respawns = 0
    chat_msgs = []
    spawns = []
    s.settimeout(5.0)

    def drain_for(dur):
        nonlocal cur_dim, ok_chunks, respawns
        end = time.time() + dur
        while True:
            rem = end - time.time()
            if rem <= 0:
                break
            r, _, _ = select.select([s], [], [], min(rem, 0.2))
            if not r:
                continue
            pid, body, _ = recv_pkt(s, th)
            if pid == 0x2B:
                cur_dim = parse_dim(body, is_respawn=False)
            elif pid == 0x4B:
                cur_dim = parse_dim(body, is_respawn=True)
                respawns += 1
                print(f"  RESPAWN -> dim={cur_dim} (expect {16 if cur_dim else 24} sections)")
            elif pid == 0x27:
                exp = 16 if cur_dim in (1, 2) else 24
                err = validate_chunk_sections(body, exp)
                if err:
                    bad_chunks.append((cur_dim, exp, err))
                    print(f"  BAD CHUNK (dim={cur_dim}, exp={exp}): {err}")
                else:
                    ok_chunks += 1
            elif pid == 0x72:
                msg = extract_chat_text(body)
                if msg:
                    chat_msgs.append(msg)
            elif pid == 0x01:
                spawns.append(time.time())
            elif pid == 0x26:
                send_pkt(s, 0x1B, body, th)  # keepalive

    drain_for(1.2)
    # 2 full Overworld -> Nether -> Kill -> Respawn Overworld cycles
    for cyc in range(2):
        print(f"  Cycle {cyc+1}: tp to Nether portal (221, 72, 471)")
        send_pkt(s, 0x06, mc_str("tp ReproA 221 72 471"), th)
        send_pkt(s, 0x1D, struct.pack(">dddB", 221.5, 72.0, 471.5, 1), th)
        drain_for(1.5)
        send_pkt(s, 0x06, mc_str("kill ReproA"), th)
        drain_for(0.6)
        send_pkt(s, 0x0B, varint(0), th)  # respawn
        drain_for(1.8)

    t_cfg.join(timeout=6.0)
    print(f"DIM_RESULT: respawns={respawns} ok_chunks={ok_chunks} bad_chunks={len(bad_chunks)}")
    print(f"CONFIG_LEAKS: {cfg_result.get('leaks', 'missing')}")

    print("=== 2. Creative Inventory (0x37) Test ===")
    chat_msgs.clear()
    spawns.clear()
    send_pkt(s, 0x06, mc_str("gamemode creative"), th)
    drain_for(0.5)
    # Set hotbar slot 0 (window slot 36) to 16x diamond_block (ID=93) with 0 components
    send_pkt(s, 0x37, struct.pack(">h", 36) + varint(16) + varint(93) + varint(0) + varint(0), th)
    # Set hotbar slot 1 (window slot 37) to 1x diamond_sword (ID=895) with a dummy trailing byte
    # (1 added component payload test — server skips remaining bytes cleanly)
    send_pkt(s, 0x37, struct.pack(">h", 37) + varint(1) + varint(895) + varint(1) + varint(0) + varint(3) + varint(42), th)
    # Drop 5x stone (ID=1) via slot=-1
    t_drop0 = time.time()
    send_pkt(s, 0x37, struct.pack(">h", -1) + varint(5) + varint(1) + varint(0) + varint(0), th)
    drop_lat_ms = None
    end = time.time() + 1.5
    while time.time() < end and drop_lat_ms is None:
        r, _, _ = select.select([s], [], [], 0.2)
        if not r:
            continue
        pid, body, _ = recv_pkt(s, th)
        if pid == 0x4B:
            cur_dim = parse_dim(body, is_respawn=True)
        elif pid == 0x01:
            drop_lat_ms = (time.time() - t_drop0) * 1000.0
        elif pid == 0x26:
            send_pkt(s, 0x1B, body, th)
    # Now /clear to confirm server really has those items in inventory (16 + 1 = 17 items)
    chat_msgs.clear()
    send_pkt(s, 0x06, mc_str("clear"), th)
    drain_for(0.5)
    print(f"CREATIVE_DROP_LAT_MS: {drop_lat_ms:.1f}" if drop_lat_ms is not None else "CREATIVE_DROP_LAT_MS: NONE")
    print(f"CLEAR_CHAT: {chat_msgs}")

    print("=== 3. Drop Latency Under Active Chunk Streaming ===")
    # Move into unvisited area to trigger active chunk streaming, then drop 1 item with Q (0x28 action=3)
    send_pkt(s, 0x37, struct.pack(">h", 36) + varint(8) + varint(93) + varint(0) + varint(0), th)
    send_pkt(s, 0x34, struct.pack(">h", 0), th)  # select hotbar 0
    send_pkt(s, 0x06, mc_str("tp ReproA 400 90 400"), th)
    send_pkt(s, 0x1D, struct.pack(">dddB", 400.5, 90.0, 400.5, 1), th)
    time.sleep(0.15)
    # Wait briefly to start chunk stream, then drop item and measure spawn_entity (0x01) RTT
    lats = []
    for _ in range(3):
        t0 = time.time()
        send_pkt(s, 0x28, bytes([3]) + struct.pack(">Q", pack_pos(0, 0, 0)) + bytes([0]) + varint(1), th)
        got = None
        chunks_during = 0
        deadline = time.time() + 2.0
        while time.time() < deadline and got is None:
            r, _, _ = select.select([s], [], [], 0.2)
            if not r:
                continue
            pid, body, _ = recv_pkt(s, th)
            if pid == 0x4B:
                cur_dim = parse_dim(body, is_respawn=True)
            elif pid == 0x01:
                got = (time.time() - t0) * 1000.0
            elif pid == 0x27:
                chunks_during += 1
            elif pid == 0x26:
                send_pkt(s, 0x1B, body, th)
        lats.append((round(got, 1) if got is not None else None, chunks_during))
    print(f"STREAM_DROP_LATENCIES (ms, chunks_before_spawn): {lats}")

    send_pkt(s, 0x06, mc_str("gamemode survival"), th)
    drain_for(0.2)
    s.close()

    ok = (len(bad_chunks) == 0 and cfg_result.get("leaks") == [] and drop_lat_ms is not None)
    print(f"OVERALL: {'PASS' if ok else 'FAIL'}")
    sys.exit(0 if ok else 1)

if __name__ == "__main__":
    main()
