#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""proto_ref.py — TCS 链路协议 Python 参考实现（任务书 §4.2 / §5.1 跨端字节级对照）

帧：AA 55 | Len | Payload | CRC8(poly 0x07)；Payload = MT | 方向位 | Seq | body；多字节小端。
消息：0x10 STATUS(19B) / 0x11 PARAM / 0x12 SET_PARAM / 0x13 GET_REGISTRY /
      0x14 REGISTRY_ENTRY / 0x15 CMD / 0x20 SNAPSHOT(40B) / 0x21 DELTA / 0x22 INFO / 0x90 ACK。

方向位（2026-11-25，R5-01；唯一说明在 protocol/tcs_proto.h 的「方向」一节）：
      Payload[0] 的 bit6 (0x40)：1 = 发送方是 ESP32（主控），0 = 发送方是 H743（屏）。
      frame(..., side="h743") 默认打屏方向（bit6=0，与旧线格式逐字节相同）；side="esp32" 打主控方向。
      CRC 覆盖 Len + Payload，按带方向位的字节算。decode 输出里注明发送方。
      方向表：0x11 只 ESP32→H743；0x12 只 H743→ESP32（屏写参数，等 ACK）；0x15 / 0x90 双向。

用法：
  python tools/proto_ref.py selftest                     # 独立向量自检
  python tools/proto_ref.py encode status --seq 1        # 打印 0x10 整帧 hex
  python tools/proto_ref.py encode set 1 30.5            # 0x12 帧
  python tools/proto_ref.py decode --hex AA55....        # 解码整帧
  python tools/proto_ref.py live COM8 230400             # WP7 回环：解码 H743 实时帧
  python tools/proto_ref.py live COM8 230400 --set 1 30.5  # 注入 0x12 并等 0x90 ACK
"""
import math
import struct
import sys


def crc8(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


MT_STATUS, MT_PARAM, MT_SET_PARAM, MT_GET_REG, MT_REG_ENTRY, MT_CMD, MT_ACK = \
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x90
MT_SNAPSHOT, MT_DELTA, MT_INFO = 0x20, 0x21, 0x22

DIR_ESP32 = 0x40          # 消息号字节的 bit6：1 = 发送方是 ESP32（主控）
DIR_MASK = 0xBF


def frame(mt: int, seq: int, body: bytes, side: str = "h743") -> bytes:
    """组整帧。side = "h743"（屏方向，bit6=0）或 "esp32"（主控方向，bit6=1）。"""
    mt_wire = (mt & DIR_MASK) | (DIR_ESP32 if side == "esp32" else 0)
    payload = bytes([mt_wire, seq]) + body
    return b"\xAA\x55" + bytes([len(payload)]) + payload + bytes([crc8(bytes([len(payload)]) + payload)])


def sender_of(mt_wire: int) -> str:
    return "ESP32>H743" if mt_wire & DIR_ESP32 else "H743>ESP32"


def parse_frame_stream() -> "callable":
    """返回 feed(b)->(mt, seq, body, None) 生成器工厂"""
    state = {"buf": bytearray()}

    def feed(b: int):
        state["buf"].append(b)
        while True:
            buf = state["buf"]
            if len(buf) < 3:
                return None
            if buf[0] != 0xAA or buf[1] != 0x55:
                buf.pop(0)
                continue
            ln = buf[2]
            if len(buf) < 3 + ln + 1:
                return None
            body = bytes(buf[3:3 + ln])
            c = buf[3 + ln]
            del buf[:3 + ln + 1]
            if crc8(bytes([ln]) + body) == c:
                return (body[0], body[1], body[2:] if ln > 2 else b"")
            # CRC 错丢弃继续同步
    return feed


# ====== 载荷 ======
def enc_status(ver=1, seq=0, tc1=25.0, tc2=25.0, body=36.5, tec1=0, tec2=0,
               fan=0, mode=0, alarm=0, online=0, rfu=0) -> bytes:
    b = struct.pack("<BIhhh BBBB HBB", ver, seq, int(round(tc1 * 10)),
                    int(round(tc2 * 10)), int(round(body * 10)),
                    tec1, tec2, fan, mode, alarm, online, rfu)
    assert len(b) == 19, len(b)
    return b


def dec_status(b: bytes) -> dict:
    ver, seq, tc1, tc2, body, tec1, tec2, fan, mode, alarm, online, rfu = \
        struct.unpack("<BIhhh BBBB HBB", b[:19])
    return dict(ver=ver, seq=seq, tc1=tc1 / 10, tc2=tc2 / 10, body=body / 10,
                tec1=tec1, tec2=tec2, fan=fan, mode=mode, alarm=alarm,
                online=online, rfu=rfu)


def enc_param(pid: int, typ: int, value) -> bytes:
    if typ == 0:
        v = struct.unpack("<I", struct.pack("<f", float(value)))[0]
    else:
        v = int(value)
    return struct.pack("<HBI", pid, typ, v)


def dec_param(b: bytes):
    pid, typ, v = struct.unpack("<HBI", b[:7])
    if typ == 0:
        v = struct.unpack("<f", struct.pack("<I", v))[0]
    return pid, typ, v


def dec_reg_entry(b: bytes) -> dict:
    count, idx, pid, typ, flags = struct.unpack_from("<BBHBB", b, 0)
    mn, mx, st = struct.unpack_from("<fff", b, 7)
    o = 19
    kl = b[o]; o += 1
    key = b[o:o + kl].decode("utf-8"); o += kl
    nl = b[o]; o += 1
    name = b[o:o + nl].decode("utf-8"); o += nl
    ul = b[o]; o += 1
    unit = b[o:o + ul].decode("utf-8")
    return dict(count=count, idx=idx, id=pid, type=typ, flags=flags,
                min=mn, max=mx, step=st, key=key, name=name, unit=unit)


# ====== R2：0x20 SNAPSHOT（40B）/0x21 DELTA（变长位图）======
D_TC1_SET, D_TC2_SET, D_TEC, D_FAN, D_MODE, D_ALARM, D_BODY, D_BADGE =     1 << 0, 1 << 1, 1 << 2, 1 << 3, 1 << 4, 1 << 5, 1 << 6, 1 << 7
# m1"模式"页（2026-11-26，TCS_PROTO_VER 2）：mask 高 8 位里的两位
D_TEC_DIR, D_ELEC = 1 << 8, 1 << 9
# WP-PUMP（2026-12-07）：mask bit10，1B 泵状态（与 0x20 偏移 39 的 pump 字节同构）
D_PUMP = 1 << 10
# WP-ZONE（2026-12-09）：mask bit11 = 16B 四个分区体温（float），bit12 = 阀字节 + 分区标志
D_ZONE, D_VALVE = 1 << 11, 1 << 12
TEC_DIR_PAUSE, TEC_DIR_COOL, TEC_DIR_HEAT, TEC_DIR_EXT = 0, 1, 2, 3
ELEC_V_UNKNOWN, ELEC_I_UNKNOWN = -32768, 0xFFFF     # 0x8000 / 0xFFFF


def enc_snapshot(ver=4, seq=0, ms=0, tc1_act=0.0, tc2_act=0.0, body=0.0,
                 tc1_set=0.0, tc2_set=0.0, tec1=0, tec2=0, fan=0, mode=0,
                 alarm=0, online=0, fresh_ms=0xFFFF, badge=0, pump=0, rfu=None,
                 tec_dir=0, tec1_v=ELEC_V_UNKNOWN, tec1_i=ELEC_I_UNKNOWN,
                 tec2_v=ELEC_V_UNKNOWN, tec2_i=ELEC_I_UNKNOWN,
                 tec_cmd=0, tec_act=0, tec_known=0,
                 zone=(0.0, 0.0, 0.0, 0.0), valve=0, zflags=0) -> bytes:
    """0x20 载荷（70B，TCS_PROTO_VER 4；52B = ver 3）。偏移 39（原 rfu）起复用为 WP-PUMP 泵状态字节。
    偏移 40 起的 9B（m1"模式"页）：tec_dir（低半字节第一路、高半字节第二路）、
    tec1_v（i16，0.01 V，制热为负）、tec1_i（u16，0.01 A）、tec2_v、tec2_i。
    偏移 49 起的 3B（S 线 i3，P1-09 / X03-F-08 收口）：tec_cmd 命令意图、tec_act 模块回显、
    tec_known 开关状态是否可信（各 bit0=tec1 bit1=tec2；known=0 的那一路界面显示"未知"，不是"已关"）。
    偏移 52 起的 18B（WP-ZONE，2026-12-09）：四个分区体温（float，腋下 / 前胸 / 后背 / 手臂的模拟值）、
    阀字节（低 4 位泵1 的分区 0..3、高 4 位泵2 的）、分区标志（bit0 = 体温是模拟值）。"""
    if rfu is not None:
        pump = rfu
    b = struct.pack("<BIIfffff BBBBHBHBB", ver, seq, ms,
                    tc1_act, tc2_act, body, tc1_set, tc2_set,
                    tec1, tec2, fan, mode, alarm, online, fresh_ms, badge, pump & 0xFF)
    assert len(b) == 40, len(b)
    # 电压 / 电流是定点原值（0.01 V / 0.01 A）；超出定点范围按"未知"（与 C 的 tcs_elec_pack_* 同口径：
    # |V| ≤ 32000（320 V）、I ≤ 60000（600 A））
    if not (-32000 <= tec1_v <= 32000): tec1_v = ELEC_V_UNKNOWN
    if not (-32000 <= tec2_v <= 32000): tec2_v = ELEC_V_UNKNOWN
    if not (0 <= tec1_i <= 60000): tec1_i = ELEC_I_UNKNOWN
    if not (0 <= tec2_i <= 60000): tec2_i = ELEC_I_UNKNOWN
    b += struct.pack("<BhHhH", tec_dir & 0xFF, tec1_v, tec1_i, tec2_v, tec2_i)
    assert len(b) == 49, len(b)
    b += struct.pack("<BBB", tec_cmd & 0xFF, tec_act & 0xFF, tec_known & 0xFF)
    assert len(b) == 52, len(b)
    b += struct.pack("<4fBB", zone[0], zone[1], zone[2], zone[3], valve & 0xFF, zflags & 0xFF)
    assert len(b) == 70, len(b)
    return b


def dec_snapshot(b: bytes) -> dict:
    (ver, seq, ms, tc1_act, tc2_act, body, tc1_set, tc2_set,
     tec1, tec2, fan, mode, alarm, online, fresh_ms, badge, pump) =         struct.unpack("<BIIfffff BBBBHBHBB", b[:40])
    d = dict(ver=ver, seq=seq, ms=ms, tc1_act=tc1_act, tc2_act=tc2_act,
             body=body, tc1_set=tc1_set, tc2_set=tc2_set, tec1=tec1,
             tec2=tec2, fan=fan, mode=mode, alarm=alarm, online=online,
             fresh_ms=fresh_ms, badge=badge, pump=pump, rfu=pump)
    if len(b) >= 49:
        # m1"模式"页追加段：tec_dir + 两路电压（i16）/ 电流（u16），单位 0.01
        (tec_dir, tec1_v, tec1_i, tec2_v, tec2_i) = struct.unpack_from("<BhHhH", b, 40)
        d.update(tec_dir=tec_dir, tec1_v=tec1_v, tec1_i=tec1_i, tec2_v=tec2_v, tec2_i=tec2_i)
    if len(b) >= 52:
        # S 线 i3（TCS_PROTO_VER 3）：命令意图 / 模块回显 / 开关状态是否可信
        tec_cmd, tec_act, tec_known = struct.unpack_from("<BBB", b, 49)
        d.update(tec_cmd=tec_cmd, tec_act=tec_act, tec_known=tec_known)
    if len(b) >= 70:
        # WP-ZONE（TCS_PROTO_VER 4）：分区体温 + 阀 + 标志
        z = struct.unpack_from("<4f", b, 52)
        d.update(zone=list(z), valve=b[68], zflags=b[69])
    return d


def enc_delta(mask: int, d: dict) -> bytes:
    b = struct.pack("<H", mask)
    if mask & D_TC1_SET: b += struct.pack("<f", d["tc1_set"])
    if mask & D_TC2_SET: b += struct.pack("<f", d["tc2_set"])
    if mask & D_TEC:     b += struct.pack("<B", d["tec"])
    if mask & D_FAN:     b += struct.pack("<B", d["fan"])
    if mask & D_MODE:    b += struct.pack("<B", d["mode"])
    if mask & D_ALARM:   b += struct.pack("<H", d["alarm"])
    if mask & D_BODY:    b += struct.pack("<f", d["body"])
    if mask & D_BADGE:   b += struct.pack("<B", d["badge"])
    if mask & D_TEC_DIR: b += struct.pack("<B", d["tec_dir"])
    if mask & D_ELEC:    b += struct.pack("<hHhH", d["tec1_v"], d["tec1_i"], d["tec2_v"], d["tec2_i"])
    if mask & D_PUMP:    b += struct.pack("<B", d["pump"])
    if mask & D_ZONE:    b += struct.pack("<4f", *d["zone"])
    if mask & D_VALVE:   b += struct.pack("<BB", d["valve"], d.get("zflags", 0))
    return b


def dec_delta(b: bytes):
    (mask,) = struct.unpack_from("<H", b, 0)
    o = 2
    d = {}
    if mask & D_TC1_SET: d["tc1_set"] = struct.unpack_from("<f", b, o)[0]; o += 4
    if mask & D_TC2_SET: d["tc2_set"] = struct.unpack_from("<f", b, o)[0]; o += 4
    if mask & D_TEC:     d["tec"] = b[o]; o += 1
    if mask & D_FAN:     d["fan"] = b[o]; o += 1
    if mask & D_MODE:    d["mode"] = b[o]; o += 1
    if mask & D_ALARM:   d["alarm"] = struct.unpack_from("<H", b, o)[0]; o += 2
    if mask & D_BODY:    d["body"] = struct.unpack_from("<f", b, o)[0]; o += 4
    if mask & D_BADGE:   d["badge"] = b[o]; o += 1
    if mask & D_TEC_DIR: d["tec_dir"] = b[o]; o += 1
    if mask & D_ELEC:
        d["tec1_v"], d["tec1_i"], d["tec2_v"], d["tec2_i"] = struct.unpack_from("<hHhH", b, o); o += 8
    if mask & D_PUMP:    d["pump"] = b[o]; o += 1
    if mask & D_ZONE:
        d["zone"] = list(struct.unpack_from("<4f", b, o)); o += 16
    if mask & D_VALVE:
        d["valve"], d["zflags"] = b[o], b[o + 1]; o += 2
    return mask, d


def describe(mt_wire, seq, body) -> str:
    # 方向位只用来注明发送方；消息号按去掉方向位解释（与两端 comm 层交上去的一致）
    mt = mt_wire & DIR_MASK
    if mt == MT_STATUS:
        s = dec_status(body)
        return (f"STATUS seq={s['seq']} tc1={s['tc1']} tc2={s['tc2']} body={s['body']} "
                f"tec={s['tec1']}/{s['tec2']} fan={s['fan']} mode={s['mode']} "
                f"alarm=0x{s['alarm']:04x} online=0x{s['online']:02x}")
    if mt == MT_PARAM:
        pid, typ, v = dec_param(body)
        return f"PARAM id=0x{pid:02x} type={typ} value={v}"
    if mt == MT_SET_PARAM:
        pid, typ, v = dec_param(body)
        return f"SET_PARAM id=0x{pid:02x} type={typ} value={v}"
    if mt == MT_GET_REG:
        return "GET_REGISTRY"
    if mt == MT_REG_ENTRY:
        e = dec_reg_entry(body)
        return (f"REG[{e['idx']+1}/{e['count']}] id=0x{e['id']:02x} key={e['key']} "
                f"name={e['name']} [{e['min']},{e['max']}/{e['step']}] flags=0x{e['flags']:02x}")
    if mt == MT_CMD:
        return f"CMD c={body[0]}"
    if mt == 0x20:
        s = dec_snapshot(body)
        return (f"SNAP seq={s['seq']} ms={s['ms']} tc1={s['tc1_act']} tc2={s['tc2_act']} "
                f"body={s['body']} set={s['tc1_set']}/{s['tc2_set']} "
                f"tec={s['tec1']}/{s['tec2']} fan={s['fan']} mode={s['mode']} "
                f"alarm=0x{s['alarm']:04x} online=0x{s['online']:02x} "
                f"fresh={s['fresh_ms']}ms badge={s['badge']}")
    if mt == 0x21:
        mask, d = dec_delta(body)
        return f"DELTA mask=0x{mask:04x} {d}"
    if mt == MT_INFO:
        return f"INFO {body.decode('utf-8', 'replace')}"
    if mt == MT_ACK:
        acked_seq, acked_mt, status = body[0], body[1], body[2]
        ret = struct.unpack("<f", body[3:7])[0]
        return (f"ACK acked_seq={acked_seq} mt=0x{acked_mt & DIR_MASK:02x} "
                f"status={status} ret={ret}")
    return f"MT=0x{mt:02x} len={len(body)} {body.hex()}"


# ====== CLI ======
def cmd_selftest():
    fails = 0
    if crc8(b"123456789") != 0xF4:
        fails += 1
        print("FAIL crc vector")
    s = enc_status(seq=0x01020304, tc1=28.5, tc2=30.0, body=36.8, tec1=1, fan=1,
                   mode=1, alarm=0x0004, online=0x03, rfu=0xAA)
    expect = bytes.fromhex("0104030201" + "1d01" + "2c01" + "7001" + "01000101" + "0400" + "03aa")
    if s != expect:
        fails += 1
        print(f"FAIL status hex: {s.hex()}")
    d = dec_status(s)
    if not (d["tc1"] == 28.5 and d["body"] == 36.8 and d["alarm"] == 4):
        fails += 1
        print("FAIL status roundtrip")
    # 与 C 头文件一致性：0x12 帧
    f = frame(MT_SET_PARAM, 7, enc_param(1, 0, 30.5))
    if f[0] != 0xAA or crc8(f[2:3 + f[2]]) != f[-1]:
        fails += 1
        print("FAIL frame crc")
    # 负温度
    neg = enc_status(tc1=-5.5)
    if neg[5:7] != bytes.fromhex("c9ff"):
        fails += 1
        print("FAIL negative i16")
    # 方向位（R5-01）：屏方向与旧线格式逐字节相同；主控方向 bit6=1，CRC 按带方向位的字节算；
    # 两端 comm.c 出队时打的正是这一位——对照向量与 esp32/tests/test_link_dir.c 的 [I] 阶段一致。
    if frame(MT_SET_PARAM, 7, enc_param(1, 0, 30.5))[3] != 0x12:
        fails += 1
        print("FAIL h743 frame must carry bit6=0")
    fe = frame(MT_SNAPSHOT, 0x15, enc_snapshot(), side="esp32")
    if fe[3] != 0x60 or crc8(fe[2:3 + fe[2]]) != fe[-1]:
        fails += 1
        print("FAIL esp32 frame must carry bit6=1 with matching crc")
    feed = parse_frame_stream()
    got = [feed(b) for b in fe]
    got = [g for g in got if g]
    if not (len(got) == 1 and got[0][0] == 0x60 and got[0][1] == 0x15 and sender_of(got[0][0]) == "ESP32>H743"):
        fails += 1
        print("FAIL esp32 frame decode")
    # 被确认消息号按去掉方向位解释
    if "mt=0x12" not in describe(0x90, 1, bytes([7, 0x12, 0]) + struct.pack("<f", 30.5)):
        fails += 1
        print("FAIL acked mt strip")
    # m1"模式"页（2026-11-26，TCS_PROTO_VER 2）：快照末尾 9B 与增量的两个新 mask 位。
    # 与两端 C 用例（esp32/tests/test_tcs_proto.c、project_tcs/tests/test_proto_m1.c）同一组字节。
    sn = enc_snapshot(seq=0x11223344, ms=0x00AABBCC, tc1_act=22.5, tc2_act=23.5, body=36.8,
                      tc1_set=25.0, tc2_set=30.0, tec2=1, fan=1, alarm=3, online=3,
                      fresh_ms=1234, badge=1,
                      tec_dir=0x21, tec1_v=-823, tec1_i=310, tec2_i=ELEC_I_UNKNOWN,
                      tec_cmd=0x02, tec_act=0x01, tec_known=0x02)
    if sn[:40] != enc_snapshot(seq=0x11223344, ms=0x00AABBCC, tc1_act=22.5, tc2_act=23.5,
                               body=36.8, tc1_set=25.0, tc2_set=30.0, tec2=1, fan=1,
                               alarm=3, online=3, fresh_ms=1234, badge=1)[:40] or len(sn) != 70:
        fails += 1
        print("FAIL snapshot (m1): first 40 bytes must be unchanged, total 70")
    if sn[40:49] != bytes.fromhex("21" + "c9fc" + "3601" + "0080" + "ffff"):
        fails += 1
        print(f"FAIL snapshot tail (m1): {sn[40:49].hex()}")
    # S 线 i3（TCS_PROTO_VER 3）：末尾 3B。与两端 C 用例同一组字节。
    if sn[49:52] != bytes.fromhex("02" + "01" + "02"):
        fails += 1
        print(f"FAIL snapshot tail (i3: tec_cmd / tec_act / tec_known): {sn[49:52].hex()}")
    ds = dec_snapshot(sn)
    if not (ds["tec_dir"] == 0x21 and ds["tec1_v"] == -823 and ds["tec1_i"] == 310
            and ds["tec2_v"] == ELEC_V_UNKNOWN and ds["tec2_i"] == ELEC_I_UNKNOWN):
        fails += 1
        print("FAIL snapshot tail roundtrip (m1)")
    if enc_snapshot(tec1_v=1e9)[41:43] != b"\x00\x80" or enc_snapshot(tec2_i=-1)[47:49] != b"\xff\xff":
        fails += 1
        print("FAIL out-of-range electrical values must encode as unknown")
    if not (ds.get("tec_cmd") == 0x02 and ds.get("tec_act") == 0x01 and ds.get("tec_known") == 0x02):
        fails += 1
        print("FAIL snapshot tail (i3) roundtrip")
    if enc_snapshot()[49:52] != b"\x00\x00\x00" or enc_snapshot(tec_cmd=0x102, tec_known=0x103)[49:52] != b"\x02\x00\x03":
        fails += 1
        print("FAIL snapshot tail (i3): defaults 0, each byte masked to 8 bits")
    e = dict(tec_dir=0x21, tec1_v=-823, tec1_i=310, tec2_v=ELEC_V_UNKNOWN, tec2_i=ELEC_I_UNKNOWN)
    dl = enc_delta(D_TEC_DIR | D_ELEC, e)
    if dl != bytes.fromhex("0003" + "21" + "c9fc3601" + "0080ffff"):
        fails += 1
        print(f"FAIL delta (m1) bytes: {dl.hex()}")
    mask, d = dec_delta(dl)
    if not (mask == 0x0300 and d == e):
        fails += 1
        print("FAIL delta (m1) roundtrip")
    low = enc_delta(D_FAN | D_BADGE | D_TEC_DIR, dict(fan=1, badge=2, tec_dir=0x30))
    # mask = D_FAN(0x08) | D_BADGE(0x80) | D_TEC_DIR(0x100) = 0x0188；字段顺序：fan、badge，然后才是 tec_dir
    if low != bytes.fromhex("8801" + "01" + "02" + "30"):
        fails += 1
        print(f"FAIL delta (m1) field order: {low.hex()}")
    # WP-PUMP（2026-12-07）：0x20 偏移 39 泵字节与 0x21 的 D_PUMP（bit10，排在 bit9 之后）
    sp = enc_snapshot(pump=0x99)
    if len(sp) != 70 or sp[39] != 0x99 or dec_snapshot(sp)["pump"] != 0x99:
        fails += 1
        print(f"FAIL snapshot (pump@39): len={len(sp)} b39={sp[39]:#x}")
    dp = enc_delta(D_FAN | D_PUMP, dict(fan=1, pump=0x67))
    if dp != bytes.fromhex("0804" + "01" + "67") or dec_delta(dp) != (0x0408, dict(fan=1, pump=0x67)):
        fails += 1
        print(f"FAIL delta (pump): {dp.hex()}")
    dp2 = enc_delta(D_BADGE | D_ELEC | D_PUMP,
                    dict(badge=1, tec1_v=-823, tec1_i=310, tec2_v=0, tec2_i=0, pump=0x59))
    if len(dp2) != 12 or dp2[-1] != 0x59 or dec_delta(dp2)[1]["pump"] != 0x59:
        fails += 1
        print(f"FAIL delta (pump after elec): {dp2.hex()}")
    # WP-ZONE（TCS_PROTO_VER 4）：末尾 18B 与 0x21 的 bit11 / bit12。与两端 C 用例同一组字节。
    # 线上是 float32：38.1 / 35.4 不能被单精度精确表示，解出来按 ±0.01 比（字节本身在上面逐字节比过了）。
    def near(a, b):
        return len(a) == 4 and all(abs(x - y) < 0.01 for x, y in zip(a, b))
    zt = [36.5, 38.1, 35.4, 42.0]
    sz = enc_snapshot(zone=zt, valve=0x81, zflags=1)
    if len(sz) != 70 or sz[:52] != enc_snapshot()[:52] or sz[52:] != bytes.fromhex(
            "00001242" + "66661842" + "9a990d42" + "00002842" + "8101"):
        fails += 1
        print(f"FAIL snapshot tail (WP-ZONE: zone / valve / zflags): {sz[52:].hex()}")
    dz = dec_snapshot(sz)
    if not (near(dz.get("zone"), zt) and dz.get("valve") == 0x81 and dz.get("zflags") == 1):
        fails += 1
        print("FAIL snapshot tail (WP-ZONE) roundtrip")
    if enc_snapshot(valve=0x181, zflags=0x102)[68:70] != b"\x81\x02":
        fails += 1
        print("FAIL snapshot tail (WP-ZONE): valve / flags masked to 8 bits")
    zd = dict(pump=0x59, zone=zt, valve=0x18, zflags=1)
    dzl = enc_delta(D_PUMP | D_ZONE | D_VALVE, zd)
    dm, dd = dec_delta(dzl)
    if dzl != bytes.fromhex("001c" + "59" + "00001242" + "66661842" + "9a990d42" + "00002842" + "1801") \
            or dm != 0x1C00 or dd.get("pump") != 0x59 or not near(dd.get("zone"), zt) \
            or dd.get("valve") != 0x18 or dd.get("zflags") != 1:
        fails += 1
        print(f"FAIL delta (WP-ZONE: zone after pump, valve last): {dzl.hex()}")
    print("proto_ref selftest:", "OK" if fails == 0 else f"{fails} FAILS")
    return fails


def cmd_live(port, baud, set_args):
    import serial
    ser = serial.Serial(port, baud, timeout=0.2)
    print(f"[ref] live on {port}@{baud}, Ctrl+C 退出")
    feed = parse_frame_stream()
    if set_args:
        pid, val = set_args
        f = frame(MT_SET_PARAM, 1, enc_param(pid, 0, val))
        ser.write(f)
        print(f"[ref] sent SET_PARAM id=0x{pid:02x} v={val}")
    try:
        while True:
            data = ser.read(512)
            for byte in data:
                r = feed(byte)
                if r:
                    print("[ref]", sender_of(r[0]), describe(*r))
    except KeyboardInterrupt:
        pass
    finally:
        ser.close()


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    cmd = sys.argv[1]
    if cmd == "selftest":
        return cmd_selftest()
    if cmd == "encode":
        sub = sys.argv[2]
        if sub == "status":
            print(frame(MT_STATUS, int(sys.argv[sys.argv.index("--seq") + 1]) if "--seq" in sys.argv else 1,
                        enc_status()).hex().upper())
        elif sub == "set":
            print(frame(MT_SET_PARAM, 1, enc_param(int(sys.argv[3], 0), 0, float(sys.argv[4]))).hex().upper())
        return 0
    if cmd == "decode":
        raw = bytes.fromhex(sys.argv[sys.argv.index("--hex") + 1])
        feed = parse_frame_stream()
        for byte in raw:
            r = feed(byte)
            if r:
                print(sender_of(r[0]), describe(*r))
        return 0
    if cmd == "live":
        set_args = None
        if "--set" in sys.argv:
            i = sys.argv.index("--set")
            set_args = (int(sys.argv[i + 1], 0), float(sys.argv[i + 2]))
        cmd_live(sys.argv[2], int(sys.argv[3]), set_args)
        return 0
    print(__doc__)
    return 1


if __name__ == "__main__":
    sys.exit(main())
