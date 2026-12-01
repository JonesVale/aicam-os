"""Read AICEVPK evidence packs (v4) without the C tool: entries + decision JSON.

Keep this in one place so the golden-set tools don't each re-invent the header layout.
"""
import hashlib
import json
import struct

MAGIC = b"AICEVPK\x00"
VERSION = 1          # 包头 version 字段（与 src/evidence/pack.h 的 "version = 1" 一致）
HDR = 64
ENTRY_FIXED = 32 + 8 + 32


class PackError(Exception):
    pass


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def read_pack(path):
    with open(path, "rb") as f:
        b = f.read()
    if len(b) < HDR or b[:8] != MAGIC:
        raise PackError("%s: 不是 AICEVPK 证据包" % path)
    version = struct.unpack("<I", b[8:12])[0]
    if version != VERSION:
        raise PackError("%s: 包头 version=%d，本工具只认 %d" % (path, version, VERSION))
    count = struct.unpack("<I", b[12:16])[0]
    off = HDR
    entries = {}
    for _ in range(count):
        if off + ENTRY_FIXED > len(b):
            raise PackError("%s: 条目头越界" % path)
        name = b[off:off + 32].split(b"\x00")[0].decode("utf-8", "replace")
        ln = struct.unpack("<Q", b[off + 32:off + 40])[0]
        sha = b[off + 40:off + 72]
        if off + ENTRY_FIXED + ln > len(b):
            raise PackError("%s: 条目 %s 数据越界" % (path, name))
        data = b[off + ENTRY_FIXED:off + ENTRY_FIXED + ln]
        if hashlib.sha256(data).digest() != sha:
            raise PackError("%s: 条目 %s 的摘要与数据不符（包被改过）" % (path, name))
        entries[name] = (sha, data)
        off += ENTRY_FIXED + ln
    return entries


def decision_of(entries, path):
    if "decision.json" not in entries:
        raise PackError("%s: 缺 decision.json" % path)
    data = entries["decision.json"][1]
    try:
        # 记录是定长字段拼出来的单行 JSON，末尾无 NUL；按条目长度切片后直接解析。
        return json.loads(data.decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise PackError("%s: decision.json 解析失败（%s）" % (path, exc))


def entry_sha_hex(entries, name):
    """条目**头部**存的可校验和（数据本身的 SHA-256），一般用于完整性判断。"""
    if name not in entries:
        return ""
    return entries[name][0].hex()


def entry_text(entries, name, limit=64):
    """条目**内容**当文本读（`template.sha256` / `weights.sha256` 条目里放的是 64 位 hex 串）。"""
    if name not in entries:
        return ""
    data = entries[name][1]
    if len(data) < limit:
        return ""
    return data[:limit].decode("ascii", "replace")


def read_aicw(path):
    """AICW 容器 → {tensor 名: 原始字节}（只取 payload，不解 dtype）。

    与 src/kernel/weights.h 的布局一致：header 16 + entry 72*n，payload 从 64 字节对齐处起。
    """
    with open(path, "rb") as f:
        b = f.read()
    if len(b) < 16:
        raise PackError("%s: 太短，不是 AICW" % path)
    magic, version, count, _ = struct.unpack("<IIII", b[:16])
    if magic != 0x57434941:
        raise PackError("%s: AICW magic 不对" % path)
    if version != 1:
        raise PackError("%s: AICW version=%d，本工具只认 1" % (path, version))
    off = 16
    base = (16 + count * 72 + 63) & ~63
    out = {}
    for _ in range(count):
        if off + 72 > len(b):
            raise PackError("%s: 条目表越界" % path)
        name = b[off:off + 32].split(b"\x00")[0].decode("ascii", "replace")
        o, n = struct.unpack("<QQ", b[off + 56:off + 72])
        if base + o + n > len(b):
            raise PackError("%s: %s 的 payload 越界" % (path, name))
        out[name] = b[base + o:base + o + n]
        off += 72
    return out


def template_feature_sha(path):
    """模板容器里那份特征向量的 SHA-256（证据包里 template.sha256 就是这个口径）。

    注意：这不是**文件**的 SHA-256。包里存的是"拿来比的那份特征"，所以复核时换模板要
    换的是特征，容器外壳（对齐、条目表）不参与——这个区别是 C-01 组集时最容易搞错的一处。
    """
    tensors = read_aicw(path)
    if "template" not in tensors:
        raise PackError("%s: 容器里没有 template 张量，不是模板" % path)
    return hashlib.sha256(tensors["template"]).hexdigest()
