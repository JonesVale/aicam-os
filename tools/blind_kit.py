#!/usr/bin/env python3
"""tools/blind_kit.py —— B-14 盲测材料包（由组织者生成，交给独立复核人）

盲测要测的不是"我们会不会跑命令"，而是**一个没参与开发的人，只拿到包和工具，
能不能独立重算出同一结论**。所以这里只做三件事：

  1) 用真权重、真模板、真帧造一批包（--judge 一条通路，不另写一套）；
  2) 把"答案"（判定记录里的结论与量值）单独收进 `_organizer/answer.json`，
     复核人的目录里**不放**答案——放了就不是盲测；
  3) 生成一页 `instructions.md`：只有怎么装、怎么验、怎么复现、把什么交回来，
     不解释原理、不给提示（提示会让人照着做，掩盖真实可用性）。

用法：
  python3 tools/blind_kit.py --out /tmp/kit \
      --weights test/data/clip_tiny.aicw --template test/data/clip_tiny_template.aicw \
      --rule "cosine 0.9 4.2.1" --frames test/data/other.jpg test/data/tgray.jpg
"""

import argparse
import json
import os
import shutil
import subprocess
import sys

AIC = "build/bin/aicam"


def run(argv):
    r = subprocess.run(argv, capture_output=True, text=True, encoding="utf-8", errors="strict")
    return r.returncode, r.stdout, r.stderr


INSTRUCTIONS = """# 盲测任务单（独立复核）

你手上是一个证据包目录 `packs/`、一份权重 `weights.aicw`、一份模板 `template.aicw`。
请**只按本单操作**，不要向组织者询问结论，也不要修改任何文件。

## 一、环境

- x86-64 Linux，glibc ≥ 2.31；`aicam` 可执行文件随包提供（`bin/aicam`）。
- 不需要联网，不需要 Python。

## 二、三步操作

1. 逐份校验包（不重算，只查完整性）：

       ./bin/aicam --verify packs/

   期望：每份一行 `OK`，末尾 `通过 N / 不通过 0`。

2. 逐份复现（重算前向并逐项比对）：

       ./bin/aicam --replay packs/<包名>.evp weights.aicw template.aicw

   期望：每份都以 `result         : 复现一致（9 项）` 结尾，退出码 0。

3. 把两份输出**原样**保存成一个文本文件 `replay.txt`（不要删行、不要改写），
   并在同目录写一个 `name.txt`，里面只有你的姓名（一行）。

## 三、交回什么

- `replay.txt`：第 2 步每份包的完整输出，按包名顺序拼接；
- `name.txt`：你的姓名；
- 如果任何一份包校验或复现没通过，**不要修改输出**，原样交回并在 `note.txt`
  里写清是哪一份、报了什么——失败本身是有效结果，掩盖失败才是无效结果。
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, help="材料包输出目录（不存在则创建）")
    ap.add_argument("--weights", default="test/data/clip_tiny.aicw")
    ap.add_argument("--template", default="test/data/clip_tiny_template.aicw")
    ap.add_argument("--rule", default="cosine 0.9 4.2.1", help="比较符 阈值 条款")
    ap.add_argument("--frames", nargs="+", required=True)
    ap.add_argument("--aicam", default=AIC)
    args = ap.parse_args()

    parts = args.rule.split()
    if len(parts) != 3:
        print("--rule 需要三段：<l2|cosine> <阈值> <条款>", file=sys.stderr)
        return 1

    out = args.out
    packs = os.path.join(out, "packs")
    bindir = os.path.join(out, "bin")
    org = os.path.join(out, "_organizer")
    for d in (packs, bindir, org):
        os.makedirs(d, exist_ok=True)

    shutil.copy2(args.aicam, os.path.join(bindir, "aicam"))
    os.chmod(os.path.join(bindir, "aicam"), 0o755)
    shutil.copy2(args.weights, os.path.join(out, "weights.aicw"))
    shutil.copy2(args.template, os.path.join(out, "template.aicw"))
    with open(os.path.join(out, "instructions.md"), "w", encoding="utf-8") as f:
        f.write(INSTRUCTIONS)

    answers = []
    for fr in args.frames:
        base = os.path.splitext(os.path.basename(fr))[0]
        evp = os.path.join(packs, base + ".evp")
        rc, so, se = run([args.aicam, "--judge", args.weights, args.template, fr,
                          parts[0], parts[1], parts[2], evp])
        if not os.path.exists(evp):
            print("造包失败：%s\n%s%s" % (fr, so, se), file=sys.stderr)
            return 2
        rec = None
        with open(evp, "rb") as f:
            data = f.read()
        # 从包里读 decision.json（结构见证据规范；这里只取结论与量值做答案）
        import struct
        cnt = struct.unpack("<I", data[12:16])[0]
        off = 64
        for _ in range(cnt):
            name = data[off:off + 32].split(b"\x00")[0].decode()
            ln = struct.unpack("<Q", data[off + 32:off + 40])[0]
            if name == "decision.json":
                rec = json.loads(data[off + 72:off + 72 + ln].decode("utf-8"))
            off += 32 + 8 + 32 + ln
        answers.append({
            "pack": base + ".evp",
            "frame": fr,
            "verdict": rec["verdict"] if rec else None,
            "measured": rec["measured"] if rec else None,
            "weight_sha256": rec.get("weight_sha256") if rec else None,
            "judge_rc": rc,
        })

    with open(os.path.join(org, "answer.json"), "w", encoding="utf-8") as f:
        json.dump({"rule": args.rule, "packs": answers}, f, ensure_ascii=False, indent=2)

    # 材料包清单：发出去之前先记下"发的是什么"。复核人交回后，组织者能证明
    # 这两份东西（发出去的包 / 交回的记录）出自同一批，而不是事后拼出来的。
    import hashlib
    files = []
    for root, dirs, names in os.walk(out):
        dirs[:] = [d for d in dirs if d != "_organizer"]
        for fn in names:
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, out).replace(os.sep, "/")
            h = hashlib.sha256()
            with open(full, "rb") as fh:
                for chunk in iter(lambda: fh.read(1 << 20), b""):
                    h.update(chunk)
            files.append({"path": rel, "bytes": os.path.getsize(full),
                          "sha256": h.hexdigest()})
    manifest = {"kind": "aicam.blind-kit/1", "rule": args.rule,
                "pack_count": len(answers), "files": files}
    with open(os.path.join(org, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)

    print("材料包：%s（%d 份包、%d 个文件）" % (out, len(answers), len(files)))
    print("答案只在这里：%s/answer.json（不要随材料一起发出去）" % org)
    print("清单只在这里：%s/manifest.json（发出去前留档，用来核对交回物" % org)
    return 0


if __name__ == "__main__":
    sys.exit(main())
