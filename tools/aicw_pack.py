"""把一组 numpy 数组写成 AICW 权重容器（A-08 的容器格式）。

为什么单独做一个写入器：C 侧只读不写，容器格式必须由第三方（本脚本）能独立产出，
再用 C 侧的加载器读回来——两边独立实现，格式写错会在读的那一侧立刻暴露。

格式（与 src/kernel/weights.h 一致）：
  header 16 字节 : magic(u32=0x57434941) | version(u32=1) | count(u32) | reserved(u32)
  entry 72 字节 : name[32] | dtype(u32) | ndim(u32) | dim[4](u32) | offset(u64) | bytes(u64)
  payload       : 从 64 字节对齐处开始，offset 相对 payload 起点
"""
import struct

import numpy as np

MAGIC = 0x57434941
VERSION = 1
ENTRY = 72
DT_F32 = 0
DT_F16 = 1


def align64(n):
    return (n + 63) & ~63


def write_aicw(path, entries):
    """entries: [(name, np.ndarray)], 数组转成 f32 存（f16 需要时传 f16=True）"""
    count = len(entries)
    head = 16 + count * ENTRY
    payload_start = align64(head)

    table = bytearray()
    payload = bytearray()
    for name, arr in entries:
        a = np.ascontiguousarray(arr)
        assert a.dtype == np.float32, "只接收已转好的 float32"
        dt = DT_F32 if a.dtype == np.float32 else DT_F16
        data = a.tobytes()
        off = len(payload)
        payload += data
        dims = list(a.shape) + [0] * (4 - a.ndim)
        table += name.encode("ascii")[:31].ljust(32, b"\x00")
        table += struct.pack("<II", dt, a.ndim)
        table += struct.pack("<4I", *[d & 0xFFFFFFFF for d in dims])
        table += struct.pack("<QQ", off, len(data))

    out = bytearray()
    out += struct.pack("<IIII", MAGIC, VERSION, count, 0)
    out += table
    out += b"\x00" * (payload_start - len(out))
    out += payload
    with open(path, "wb") as f:
        f.write(out)
    return len(out)


def read_aicw(path):
    """读回来自查（写脚本的人不需要另写一份解析器，用同一份约定）"""
    b = open(path, "rb").read()
    magic, version, count, _ = struct.unpack("<IIII", b[:16])
    assert magic == MAGIC and version == VERSION
    payload_start = align64(16 + count * ENTRY)
    res = {}
    for i in range(count):
        p = 16 + i * ENTRY
        name = b[p:p + 32].split(b"\x00")[0].decode()
        dt, ndim = struct.unpack("<II", b[p + 32:p + 40])
        dims = struct.unpack("<4I", b[p + 40:p + 56])[:ndim]
        off, nbytes = struct.unpack("<QQ", b[p + 56:p + 72])
        raw = b[payload_start + off: payload_start + off + nbytes]
        arr = np.frombuffer(raw, dtype=np.float32 if dt == DT_F32 else np.float16).reshape(dims)
        res[name] = arr
    return res
