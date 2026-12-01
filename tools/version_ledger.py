#!/usr/bin/env python3
"""tools/version_ledger.py —— X-03 许可与版本台账

台账要能自己证明自己：内容只由「提交 + 构建档 + 文件摘要 + 工具链」算出来，不写时间、
不写机器名。因此「同一个提交重跑两次必须逐字节相同」，`--check` 才有意义——
台账与仓库不一致时，说明有人改了东西没记账。

用法：
  tools/version_ledger.py -o 版本台账.md            # 生成/覆盖
  tools/version_ledger.py --check 版本台账.md        # 校验现有台账是否与仓库一致
  tools/version_ledger.py --json                    # 机器可读
退出码：0 一致 / 生成成功；1 台账漂移；2 环境不成立（不在仓库里、缺二进制约）。
"""

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

THIRD_PARTY = [
    ("glibc（libc/libm）", "系统库", "动态链接，按客户发行版自带的版本；不静态打包"),
    ("无第三方源码", "—", "src/ 下全部自研；未引入任何第三方 C 库"),
    ("Python 工具", "标准库", "tools/*.py 只用标准库（json/zipfile/hashlib/struct/argparse 等）"),
    ("docx 生成脚本", "工程资产", "build_*.py 仅内部用于出文档，不进客户离线包"),
]


GIT_CANDIDATES = [
    "git",
    "/mnt/c/Program Files/Git/cmd/git.exe",   # WSL 里没有 git 时借 Windows 侧那一份
    "C:/Program Files/Git/cmd/git.exe",
]
_GIT = None


def git_bin():
    """找一份能用的 git。WSL 里通常没装 git，但能直接执行 Windows 侧的 git.exe。"""
    global _GIT
    if _GIT:
        return _GIT
    for cand in GIT_CANDIDATES:
        try:
            out = subprocess.run([cand, "--version"], capture_output=True, text=True, timeout=20)
        except (OSError, subprocess.SubprocessError):
            continue
        if out.returncode == 0:
            _GIT = cand
            return _GIT
    return ""


def run(cmd, cwd=ROOT, check=False):
    try:
        out = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError) as exc:
        if check:
            raise SystemExit("命令失败：%s（%s）" % (" ".join(cmd), exc))
        return ""
    if check and out.returncode != 0:
        raise SystemExit("命令失败：%s\n%s" % (" ".join(cmd), out.stderr.strip()))
    return out.stdout.strip()


def git(*args):
    g = git_bin()
    if not g:
        return ""
    return run([g] + list(args))


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def tree_digest(paths):
    """把一组文件的 (相对路径, 内容摘要) 按路径排序后合并求摘要：换行/时间不影响。"""
    rows = []
    for rel in sorted(paths):
        full = os.path.join(ROOT, rel)
        if os.path.isfile(full):
            rows.append("%s %s" % (rel, sha256_file(full)))
    return hashlib.sha256(("\n".join(rows) + "\n").encode("utf-8")).hexdigest(), len(rows)


def collect_sources():
    out = []
    for base in ("src", "tools", "test", "etc", "build"):
        for dirpath, dirnames, filenames in os.walk(os.path.join(ROOT, base)):
            # 构建产物不进源码摘要：它是被算出来的，跟着编译器版本漂
            dirnames[:] = [d for d in dirnames if not (base == "build" and d in ("obj", "bin"))]
            for name in filenames:
                if name.endswith((".o", ".d", ".a")):
                    continue
                full = os.path.join(dirpath, name)
                out.append(os.path.relpath(full, ROOT).replace(os.sep, "/"))
    for name in ("Makefile", "README.md"):
        if os.path.isfile(os.path.join(ROOT, name)):
            out.append(name)
    return out


def collect(require_clean=False):
    head = git("rev-parse", "HEAD")
    if not head:
        raise SystemExit("拿不到提交号（缺 git，且不在仓库里），台账无从谈起")
    branch = git("rev-parse", "--abbrev-ref", "HEAD")
    dirty = git("status", "--porcelain")
    count = git("rev-list", "--count", "HEAD")
    if require_clean and dirty.strip():
        raise SystemExit("工作区有未提交改动，台账不能用于交付：\n%s" % dirty.strip())

    bins = []
    bdir = os.path.join(ROOT, "build", "bin")
    if os.path.isdir(bdir):
        for name in sorted(os.listdir(bdir)):
            full = os.path.join(bdir, name)
            if os.path.isfile(full) and os.access(full, os.X_OK):
                bins.append({
                    "name": name,
                    "bytes": os.path.getsize(full),
                    "sha256": sha256_file(full),
                })
    if not bins:
        raise SystemExit("build/bin 里没有可执行文件，先 make")

    flags = os.path.join(ROOT, "build", "flags.mk")
    flags_sha = sha256_file(flags) if os.path.isfile(flags) else ""
    flags_text = ""
    if flags_sha:
        with open(flags, "r", encoding="utf-8") as fh:
            flags_text = fh.read()

    src_paths = collect_sources()
    src_sha, src_n = tree_digest(src_paths)

    cc_ver = run(["cc", "--version"]).splitlines()
    cc_ver = cc_ver[0] if cc_ver else "未知"
    glibc = run(["ldd", "--version"]).splitlines()
    glibc = (glibc[0] if glibc else "未知").strip()
    py_ver = run(["python3", "-V"]) or run(["python3", "--version"]) or "未知"

    # 构建档只记三项关键语义，避免把整份 flags.mk 抄进台账
    keys = {}
    for key in ("CFLAGS", "CFLAGS_ISA", "LDLIBS"):
        m = re.search(r"^%s\s*[:?]?=\s*(.*)$" % re.escape(key), flags_text, re.M)
        if m:
            keys[key] = m.group(1).strip()

    return {
        "commit": head,
        "commit_count": int(count) if count.isdigit() else 0,
        "branch": branch,
        "dirty": bool(dirty.strip()),
        "sources": {"count": src_n, "sha256": src_sha},
        "binaries": bins,
        "build_flags": keys,
        "build_flags_sha256": flags_sha,
        "toolchain": {"cc": cc_ver, "glibc": glibc, "python": py_ver},
        "third_party": THIRD_PARTY,
    }


def render(d):
    L = []
    L.append("# AICam-OS 版本台账\n")
    L.append("本文件由 `tools/version_ledger.py` 生成，内容只由提交、构建档与文件摘要决定；"
             "不含时间与主机名，因此同一提交重跑逐字节相同。改动本文任一字段都应当先改仓库。\n")
    L.append("## 1　版本身份\n")
    L.append("| 项 | 值 |\n| --- | --- |")
    L.append("| 提交 | `%s` |" % d["commit"])
    L.append("| 分支 / 提交数 | `%s` / %d |" % (d["branch"], d["commit_count"]))
    L.append("| 源码树摘要 | `%s`（%d 个文件） |" % (d["sources"]["sha256"], d["sources"]["count"]))
    L.append("| 构建档摘要 | `%s` |" % (d["build_flags_sha256"] or "缺 build/flags.mk"))
    L.append("")
    L.append("## 2　构建档（决定数能否复现的那三行）\n")
    L.append("| 变量 | 取值 |\n| --- | --- |")
    for k, v in d["build_flags"].items():
        L.append("| `%s` | `%s` |" % (k, v.replace("|", "\\|")))
    L.append("")
    L.append("## 3　工具链\n")
    L.append("| 项 | 值 |\n| --- | --- |")
    L.append("| C 编译器 | %s |" % d["toolchain"]["cc"].replace("|", "/"))
    L.append("| libc | %s |" % d["toolchain"]["glibc"])
    L.append("| Python（工具侧） | %s |" % d["toolchain"]["python"])
    L.append("")
    L.append("## 4　二进制品\n")
    L.append("| 文件 | 字节 | SHA-256 |\n| --- | --- | --- |")
    for b in d["binaries"]:
        L.append("| `%s` | %d | `%s` |" % (b["name"], b["bytes"], b["sha256"]))
    L.append("")
    L.append("## 5　第三方与许可\n")
    L.append("| 依赖 | 类别 | 说明 |\n| --- | --- | --- |")
    for name, kind, note in d["third_party"]:
        L.append("| %s | %s | %s |" % (name, kind, note))
    L.append("")
    L.append("交付口径：客户包只含 `bin/`、`etc/`、`tools/`、`docs/`、`golden/`、`SHA256SUMS`；"
             "不含源码与内部生成脚本。源码与文档的版权归我方，客户获得使用权；"
             "glibc 按 LGPL 以动态链接方式使用，不静态打包。\n")
    L.append("## 6　核对方式\n")
    L.append("```sh\nmake ledger          # 重新生成，与仓库当前状态对齐\n"
             "python3 tools/version_ledger.py --check 版本台账.md   # 不一致即 rc=1\n"
             "python3 tools/version_ledger.py --require-clean       # 工作区不干净即拒绝交付\n```\n"
             "台账只认提交：工作区是否干净不写进内容（否则一提交就对不上），由 `--require-clean` 在发版时判。\n")
    return "\n".join(L) + "\n"


def main(argv):
    ap = argparse.ArgumentParser(description="生成/校验版本台账")
    ap.add_argument("-o", "--out", default="版本台账.md")
    ap.add_argument("--check", help="核对现有台账是否与仓库一致")
    ap.add_argument("--json", action="store_true", help="输出 JSON 而不是 Markdown")
    ap.add_argument("--require-clean", action="store_true", help="工作区有改动即拒绝（发版用）")
    args = ap.parse_args(argv)

    data = collect(require_clean=args.require_clean)
    text = render(data) if not args.json else json.dumps(data, ensure_ascii=False, indent=2) + "\n"

    if args.check:
        old = os.path.join(ROOT, args.check)
        if not os.path.isfile(old):
            sys.stderr.write("version-ledger: 台账不存在：%s\n" % args.check)
            return 1
        with open(old, "r", encoding="utf-8") as fh:
            if fh.read() == text:
                sys.stderr.write("version-ledger: 台账与仓库一致（%s）\n" % d_short(data["commit"]))
                return 0
            sys.stderr.write("version-ledger: 台账已漂移（%s）——先 make ledger 再提交\n"
                             % args.check)
            return 1

    out = args.out if os.path.isabs(args.out) else os.path.join(ROOT, args.out)
    with open(out, "w", encoding="utf-8") as fh:
        fh.write(text)
    sys.stderr.write("version-ledger: 写入 %s（%s，%d 个二进制）\n"
                     % (out, d_short(data["commit"]), len(data["binaries"])))
    return 0


def d_short(commit):
    return commit[:7]


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
