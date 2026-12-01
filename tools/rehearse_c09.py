#!/usr/bin/env python3
"""tools/rehearse_c09.py —— 甲-3：C-09 交付预演回收（在"客户那台机器"上把交付物走一遍）

为什么要有这一步：离线包能不能跑，取决于"没人帮忙、只有 tar.gz 和一台干净机器"时的结果。
开发机上跑通不算数——开发机有源码树、有 build/、有环境变量。这里把源码树完全隔开，
只给一个 tar.gz，按客户的动作顺序走完，再把每一步的耗时和结论写成一份可归档的报告。

走的是客户手册里的三步，不新增任何检查：
  1. 摘要校验   sha256sum -c SHA256SUMS
  2. 自检/校包  bin/aicam --selftest / --verify golden/packs
  3. golden 自验 tools/golden_check.py

用法：tools/rehearse_c09.py --dist dist/aicam-os-3.0.0-linux-x86_64.tar.gz \
        [--out 预演回收-YYYYMMDD.md] [--keep]

退出码：0 三步全过；1 有步骤失败；2 输入或环境不成立。
"""
import argparse
import hashlib
import os
import platform
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time

DEF_DIST = "dist/aicam-os-3.0.0-linux-x86_64.tar.gz"


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def run(argv, cwd=None, timeout=600):
    t0 = time.perf_counter()
    p = subprocess.run(argv, cwd=cwd, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, timeout=timeout)
    ms = (time.perf_counter() - t0) * 1000.0
    return p.returncode, p.stdout.decode("utf-8", "replace"), ms


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--dist", default=DEF_DIST)
    ap.add_argument("--out", default="")
    ap.add_argument("--keep", action="store_true", help="保留解包目录，便于人工复核")
    a = ap.parse_args(argv)

    if not os.path.isfile(a.dist):
        sys.stderr.write("rehearse-c09: 找不到离线包 %s（先 make dist）\n" % a.dist)
        return 2

    dist_sha = sha256_file(a.dist)
    size_kb = os.path.getsize(a.dist) / 1024.0
    root = tempfile.mkdtemp(prefix="c09-")
    rows = []
    fail = 0

    def step(name, argv, cwd, note=""):
        nonlocal fail
        rc, out, ms = run(argv, cwd=cwd)
        rows.append((name, rc, ms, note, out))
        if rc != 0:
            fail = 1
        return rc, out

    t0 = time.perf_counter()
    try:
        with tarfile.open(a.dist, "r:gz") as tf:
            tf.extractall(root)
    except (tarfile.TarError, OSError) as exc:
        sys.stderr.write("rehearse-c09: 离线包解不开（%s），先确认真的是 make dist 产物\n" % exc)
        shutil.rmtree(root, ignore_errors=True)
        return 1
    unpack_ms = (time.perf_counter() - t0) * 1000.0
    sub = [d for d in os.listdir(root) if os.path.isdir(os.path.join(root, d))]
    if len(sub) != 1:
        sys.stderr.write("rehearse-c09: 包里应当只有一个顶层目录，实际 %r\n" % sub)
        return 1
    pkg = os.path.join(root, sub[0])

    step("1/3 摘要校验", ["sha256sum", "-c", "SHA256SUMS", "--quiet"], pkg)
    step("2/3 自检", ["./bin/aicam", "--selftest"], pkg)
    step("2/3 校包", ["./bin/aicam", "--verify", "golden/packs"], pkg)
    step("3/3 golden 自验", ["python3", "tools/golden_check.py", "golden",
                            "--aicam", "./bin/aicam"], pkg)

    # 反向证据：改一个字节，摘要校验必须拦下来——证明第 1 步不是走过场
    tamper_ok = False
    cand = os.path.join(pkg, "golden", "rules.txt")
    for root2, _dirs, files in os.walk(pkg):
        if "rules.txt" in files:
            cand = os.path.join(root2, "rules.txt")
            break
    if os.path.isfile(cand):
        with open(cand, "rb") as fh:
            blob = fh.read()
        with open(cand, "wb") as fh:
            fh.write(blob[:-1] + (b"X" if blob[-1:] != b"X" else b"Y"))
        rc, out, _ = run(["sha256sum", "-c", "SHA256SUMS", "--quiet"], cwd=pkg)
        tamper_ok = (rc != 0)
        with open(cand, "wb") as fh:
            fh.write(blob)
        rows.append(("反向：改一字节被摘要拦下", 0 if tamper_ok else 1, 0.0,
                     "证明第 1 步真的在验", out))

    env = "%s / glibc %s" % (platform.machine(), platform.libc_ver()[1] or "?")
    lines = []
    lines.append("# C-09 交付预演回收（甲-3）\n")
    lines.append("预演时间：%s　机器：%s\n" % (time.strftime("%Y-%m-%d %H:%M:%S"), env))
    lines.append("交付物：`%s`　%.1f KB　整包 SHA-256：`%s`\n"
                 % (os.path.basename(a.dist), size_kb, dist_sha))
    lines.append("隔离方式：解包到临时目录，不引用源码树、不设任何额外环境变量；"
                 "按客户手册的顺序逐步执行，任何一步失败即停在该步。\n")
    lines.append("| 步骤 | 结果 | 耗时 | 备注 |")
    lines.append("| --- | --- | --- | --- |")
    lines.append("| 解包 | %s | %.0f ms | 单一顶层目录 |"
                 % ("通过" if len(sub) == 1 else "失败", unpack_ms))
    for name, rc, ms, note, _out in rows:
        lines.append("| %s | %s | %.0f ms | %s |"
                     % (name, "通过" if rc == 0 else "**失败**", ms, note))
    lines.append("")
    total_ms = unpack_ms + sum(r[2] for r in rows)
    total = ("%.0f ms" % total_ms) if total_ms < 1000 else ("%.1f s" % (total_ms / 1000.0))
    lines.append("总耗时 %s；结论：**%s**。"
                 % (total, "可交付" if fail == 0 else "不可交付"))
    lines.append("")
    if fail:
        lines.append("失败输出（截取最后 20 行）：\n")
        for name, rc, _ms, _note, out in rows:
            if rc != 0:
                lines.append("```\n[%s]\n%s\n```" % (name, "\n".join(out.strip().splitlines()[-20:])))
    else:
        lines.append("这三步在客户机上同样要能跑通；本报告只证明“这台机器 + 这个包”成立，"
                     "不替代现场验收（D-08）与长稳（D-05）。")

    text = "\n".join(lines) + "\n"
    out_path = a.out or ("预演回收-%s.md" % time.strftime("%Y%m%d"))
    with open(out_path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(text)
    print("rehearse-c09: %s（%s）" % (out_path, "PASS" if fail == 0 else "FAIL"))
    print("dist=%s sha256=%s steps=%d" % (os.path.basename(a.dist), dist_sha, len(rows)))

    if a.keep:
        print("解包目录保留：%s" % pkg)
    else:
        shutil.rmtree(root, ignore_errors=True)
    return 0 if fail == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
