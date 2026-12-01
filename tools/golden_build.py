#!/usr/bin/env python3
"""tools/golden_build.py —— 把一批证据包做成 golden 集（一条命令出集，C-01）

golden 集不是"一堆图片"，而是**一套能自己重跑的验收样本**：帧、权重、模板、规则、期望结论
五件齐备，少一件就不是 golden 集而是截图。这个脚本从批次出的证据包反向组集：

    python3 tools/golden_build.py --packs packs/ --weights w.aicw --template t.aicw \\
        --rules rules.txt --out golden/ --name demo

做三件事（任何一件不成立就拒收，退出码 2，不做"半个集"）：

1. **绑定**：包里记的 template.sha256 / weights.sha256 必须与手上这两份文件的全文 SHA-256
   逐字符相等。不等于"可能同名不同版"——这种集跑出来的差异无法归因，直接拒。
2. **抽帧**：从每个包取 frame.jpg（原字节，不重编码）与 decision.json，落成
   frames/<包名去掉 .evp>.jpg + expected.jsonl（一行一个"帧×条款"的期望结论）。
3. **记账**：manifest.json 写 schema、集名、件数、四份输入（权重/模板/规则/帧）的 SHA-256
   与每个样例的全部期望字段，**不写时间、主机名、路径**——同一批包重复构建得到逐字节相同的
   manifest，golden 集本身就能进版本库并被对拍。

包内条目用 tools/evp_pack.py 统一解析（与 C 侧 AICEVPK v4 布局同源）。

退出码：0 出集成功；2 输入不成立（缺项/摘要不符/条目重复/包坏了）；1 参数或 IO 错误。
"""
import argparse
import json
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import evp_pack  # noqa: E402

SCHEMA = "aicam.golden/1"

# C-02 的"缺项直接拒收"清单：每个样例这些字段一个都不能空。
REQUIRED_SAMPLE = ("frame", "frame_sha256", "frame_id", "rule_id", "clause", "stage",
                   "measured", "limit", "verdict", "frame_hash", "tensor_chain",
                   "weight_sha256", "pack")


def die(msg, code=2):
    print("[拒收] " + msg)
    return code


def never(v):
    """缺项判定：只有 None / 空串算缺——measured=0、limit=0 都是合法值，别当空。"""
    return v is None or (isinstance(v, str) and v.strip() == "")


def main():
    ap = argparse.ArgumentParser(description="从证据包组 golden 集")
    ap.add_argument("--packs", required=True, help="证据包目录（*.evp）")
    ap.add_argument("--weights", required=True)
    ap.add_argument("--template", required=True)
    ap.add_argument("--rules", required=True)
    ap.add_argument("--out", required=True, help="输出目录（已存在则先清空 frames/）")
    ap.add_argument("--name", default="", help="集名，默认取 --out 的目录名")
    args = ap.parse_args()

    if not os.path.isdir(args.packs):
        return die("包目录打不开：%s" % args.packs, 1)
    packs = sorted(f for f in os.listdir(args.packs) if f.endswith(".evp"))
    if not packs:
        return die("包目录里没有 .evp：%s" % args.packs, 1)
    for path in (args.weights, args.template, args.rules):
        if not os.path.isfile(path):
            return die("输入不存在：%s" % path, 1)

    w_sha = evp_pack.sha256_file(args.weights)
    t_sha = evp_pack.sha256_file(args.template)
    # 包里 template.sha256 记的是"特征向量"的摘要，不是容器文件的摘要；两把尺子都要记，
    # 否则复核时看到两个不同的值会以为模板换了。
    try:
        t_feat = evp_pack.template_feature_sha(args.template)
    except evp_pack.PackError as exc:
        return die(str(exc), 1)
    r_sha = evp_pack.sha256_file(args.rules)
    name = args.name or os.path.basename(os.path.abspath(args.out)) or "golden"

    frames_dir = os.path.join(args.out, "frames")
    inputs_dir = os.path.join(args.out, "inputs")
    packs_dir = os.path.join(args.out, "packs")
    for d in (frames_dir, inputs_dir, packs_dir):
        if os.path.isdir(d):
            shutil.rmtree(d)
        os.makedirs(d)

    samples = []
    problems = []
    seen = set()
    for fn in packs:
        path = os.path.join(args.packs, fn)
        try:
            entries = evp_pack.read_pack(path)
            dec = evp_pack.decision_of(entries, path)
        except evp_pack.PackError as exc:
            problems.append(str(exc))
            continue
        # 1) 绑定：包内摘要 vs 手上文件（全 64 位 hex 逐字符比，不做前缀比较）
        if evp_pack.entry_text(entries, "template.sha256") not in ("", t_feat):
            problems.append("%s: 包内 template.sha256 与 %s 的特征摘要不符（模板版本不同，不能进同一集）"
                            % (fn, args.template))
            continue
        if evp_pack.entry_text(entries, "weights.sha256") not in ("", w_sha):
            problems.append("%s: 包内 weights.sha256 与 %s 不符（权重版本不同，不能进同一集）"
                            % (fn, args.weights))
            continue
        if "frame.jpg" not in entries:
            problems.append("%s: 包里没有 frame.jpg（轻包要先 --replay 补帧再组集）" % fn)
            continue
        key = (dec.get("frame_id", ""), dec.get("rule_id", ""))
        if key in seen:
            problems.append("%s: 与前面的包同帧同条款（%s / %s），集里不允许重复样例"
                            % (fn, key[0], key[1]))
            continue
        seen.add(key)

        stem = fn[:-4]
        frame_name = stem + ".jpg"
        frame_path = os.path.join(frames_dir, frame_name)
        with open(frame_path, "wb") as f:
            f.write(entries["frame.jpg"][1])
        # 包本身也随集带走：--cross 要用它和重算结果交叉一次，客户手里也才有"当时那份包"。
        shutil.copyfile(path, os.path.join(packs_dir, fn))

        sample = {
            "frame": "frames/" + frame_name,
            "frame_sha256": evp_pack.sha256_file(frame_path),
            "frame_id": dec.get("frame_id", ""),
            "rule_id": dec.get("rule_id", ""),
            "clause": dec.get("clause", ""),
            "stage": dec.get("stage", ""),
            "measured": dec.get("measured", ""),
            "limit": dec.get("limit", ""),
            "verdict": dec.get("verdict", ""),
            "frame_hash": dec.get("frame_hash", ""),
            "tensor_chain": dec.get("tensor_chain", ""),
            "weight_sha256": dec.get("weight_sha256", ""),
            "pack": fn,
        }
        # 2) 记录本身也要与手上权重对得上：记录里没写指纹的老包，golden 集不许漏这一项
        if sample["weight_sha256"] not in ("", w_sha):
            problems.append("%s: decision.weight_sha256 与 %s 不符" % (fn, args.weights))
            continue
        samples.append(sample)

    if problems:
        for p in problems[:12]:
            print("  - " + p)
        if len(problems) > 12:
            print("  - ……另有 %d 条" % (len(problems) - 12))
        return die("有 %d 份包不能进集，整集作废（不允许挑剩下的凑一集）" % len(problems))

    # 3) 缺项检查（C-02）：一个空字段都不放过，逐条点名是哪个样例的哪个字段
    empty_fields = []
    for s in samples:
        for k in REQUIRED_SAMPLE:
            if never(s[k]):
                empty_fields.append("%s: 缺 %s" % (s["frame"], k))
    if empty_fields:
        for e in empty_fields[:12]:
            print("  - " + e)
        return die("样例字段不全，拒收（%d 处空缺）" % len(empty_fields))

    shutil.copyfile(args.weights, os.path.join(inputs_dir, "weights.aicw"))
    shutil.copyfile(args.template, os.path.join(inputs_dir, "template.aicw"))
    shutil.copyfile(args.rules, os.path.join(inputs_dir, "rules.txt"))

    manifest = {
        "schema": SCHEMA,
        "name": name,
        "count": len(samples),
        "inputs": {
            "weights": {"file": "inputs/weights.aicw", "sha256": w_sha},
            "template": {"file": "inputs/template.aicw", "sha256": t_sha,
                         "feature_sha256": t_feat},
            "rules": {"file": "inputs/rules.txt", "sha256": r_sha},
        },
        "samples": samples,
    }
    with open(os.path.join(args.out, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2, sort_keys=True)
        f.write("\n")
    with open(os.path.join(args.out, "expected.jsonl"), "w", encoding="utf-8") as f:
        for s in samples:
            f.write(json.dumps({k: s[k] for k in REQUIRED_SAMPLE if k != "pack"},
                               ensure_ascii=False, sort_keys=True) + "\n")

    print("golden 集 : %s（%d 个样例）" % (name, len(samples)))
    print("weights   : %s…" % w_sha[:16])
    print("template  : 文件 %s… / 特征 %s…" % (t_sha[:16], t_feat[:16]))
    print("rules     : %s…" % r_sha[:16])
    print("输出      : %s（manifest.json + frames/ + inputs/ + packs/ + expected.jsonl）" % args.out)
    print("自验      : python3 tools/golden_check.py %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
