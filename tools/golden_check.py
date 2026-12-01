#!/usr/bin/env python3
"""tools/golden_check.py —— golden 集自验：结构、摘要、逐样例重算（C-02 + C-01 的闭环）

    python3 tools/golden_check.py golden/ [--aicam build/bin/aicam] [--cross]

做三遍检查，前两遍不跑判定，任何一项不成立立即停（退出码 3）：

1. **结构**：manifest.json 的 schema、每个样例的必填字段一个不缺（C-02）；
2. **摘要**：inputs/ 三份文件与 frames/ 每帧的 SHA-256 与 manifest 逐字符相等——
   改一张图、换一份权重、动一行规则，都会在这里被拦下；
3. **重算**：按 rules.txt 里该 rule_id 的度量/阈值/条款，用 --judge 重跑每一帧，
   与 expected 比 measured / limit / verdict / stage / clause / frame_hash / tensor_chain。
   全部相等才算这个 golden 集"仍然成立"（退出码 0）。

`--cross` 额外做一次交叉：把每帧再喂给 --replay（用该样例的包），确认"重算结果"与
"当时出包时的结论"也一致——两条通路（现场出包 / 事后重算）同时成立才叫可复现。

不做什么：不因为"差一点点"放过（measured 是 %.9g 定长文本，逐字符比，没有容差档）；
不自动修集（发现不符只点名，怎么改由人决定）。

退出码：0 全过；3 集结构/摘要不成立；4 有样例重算与期望不符；1 参数或 IO 问题。
"""
import argparse
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import evp_pack  # noqa: E402
import golden_build  # noqa: E402

# rule_id 不参加比较：--judge 是单条款通行，它给的是固定的 "R-template"，规则身份由
# clause/stage/limit 三项共同钉住（这三项都相同却换了规则，等于换了同一把尺子，没有意义）。
COMPARE = ("clause", "stage", "measured", "limit", "verdict",
           "frame_hash", "tensor_chain", "weight_sha256")


def load_manifest(root):
    path = os.path.join(root, "manifest.json")
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def parse_rules(path):
    """规则集 → {rule_id: {metric, threshold, clause, roi}}；注释与 standard 行跳过。"""
    rules = {}
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.split("#", 1)[0].strip()
            if not line or line.startswith("standard "):
                continue
            parts = line.split()
            if len(parts) < 5:
                raise ValueError("规则行字段不足：%s" % raw.rstrip())
            rule = {"metric": parts[1], "threshold": parts[2], "clause": parts[4],
                    "template": parts[3], "roi": ""}
            for extra in parts[5:]:
                if extra.startswith("roi="):
                    rule["roi"] = extra[4:]
            rules[parts[0]] = rule
    return rules


def check_structure(manifest):
    bad = []
    if manifest.get("schema") != golden_build.SCHEMA:
        bad.append("schema 不是 %s" % golden_build.SCHEMA)
    samples = manifest.get("samples") or []
    if not samples:
        bad.append("samples 为空")
    if manifest.get("count") != len(samples):
        bad.append("count=%s 与样例数 %d 不一致" % (manifest.get("count"), len(samples)))
    for key in ("weights", "template", "rules"):
        item = manifest.get("inputs", {}).get(key) or {}
        if not item.get("file") or len(item.get("sha256") or "") != 64:
            bad.append("inputs.%s 缺文件或摘要" % key)
    for s in samples:
        for k in golden_build.REQUIRED_SAMPLE:
            if golden_build.never(s.get(k)):
                bad.append("%s: 缺 %s" % (s.get("frame") or "?", k))
    return bad


def check_digests(root, manifest):
    bad = []
    for key, item in manifest.get("inputs", {}).items():
        p = os.path.join(root, item["file"])
        if not os.path.isfile(p):
            bad.append("缺输入文件 %s" % item["file"])
        elif evp_pack.sha256_file(p) != item["sha256"]:
            bad.append("%s 的 SHA-256 与 manifest 不符（集被改过）" % item["file"])
    for s in manifest["samples"]:
        p = os.path.join(root, s["frame"])
        if not os.path.isfile(p):
            bad.append("缺帧文件 %s" % s["frame"])
        elif evp_pack.sha256_file(p) != s["frame_sha256"]:
            bad.append("%s 的 SHA-256 与 manifest 不符" % s["frame"])
    return bad


def judge_one(aicam, weights, tmpl, frame, rule):
    cmd = [aicam, "--judge", weights, tmpl, frame, rule["metric"], rule["threshold"],
           rule["clause"]]
    if rule["roi"]:
        cmd.append("--roi=" + rule["roi"])
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode not in (0, 20, 21):
        return None, "判定失败 rc=%d：%s" % (out.returncode, (out.stderr or out.stdout).strip())
    try:
        return json.loads(out.stdout.strip().splitlines()[-1]), ""
    except ValueError:
        return None, "判定输出不是 JSON"


_INPUTS = {}


def manifest_input(root, key):
    return _INPUTS[key]


def main():
    ap = argparse.ArgumentParser(description="golden 集自验")
    ap.add_argument("root", help="golden 集目录（含 manifest.json）")
    ap.add_argument("--aicam", default="build/bin/aicam")
    ap.add_argument("--cross", action="store_true", help="额外用 --replay 交叉一次")
    args = ap.parse_args()

    try:
        manifest = load_manifest(args.root)
    except (OSError, ValueError) as exc:
        print("[拒收] 读不到 manifest.json：%s" % exc)
        return 3
    for key in ("weights", "template", "rules"):
        item = manifest.get("inputs", {}).get(key) or {}
        if item.get("file"):
            _INPUTS[key] = item["file"]

    bad = check_structure(manifest)
    if bad:
        for b in bad[:12]:
            print("  - " + b)
        print("[拒收] golden 集结构不完整（%d 处）" % len(bad))
        return 3
    bad = check_digests(args.root, manifest)
    if bad:
        for b in bad[:12]:
            print("  - " + b)
        print("[拒收] 摘要不符（%d 处）：集被改动过，先查明再跑" % len(bad))
        return 3

    rules_path = os.path.join(args.root, _INPUTS["rules"])
    try:
        rules = parse_rules(rules_path)
    except (OSError, ValueError) as exc:
        print("[拒收] 规则集读不了：%s" % exc)
        return 3

    fails = 0
    for s in manifest["samples"]:
        rule = rules.get(s["rule_id"])
        if rule is None:
            print("  [FAIL] %s: 规则集里没有 %s" % (s["frame"], s["rule_id"]))
            fails += 1
            continue
        got, err = judge_one(args.aicam,
                             os.path.join(args.root, _INPUTS["weights"]),
                             os.path.join(args.root, _INPUTS["template"]),
                             os.path.join(args.root, s["frame"]), rule)
        if got is None:
            print("  [FAIL] %s: %s" % (s["frame"], err))
            fails += 1
            continue
        diffs = [k for k in COMPARE if str(got.get(k, "")) != str(s.get(k, ""))]
        if diffs:
            fails += 1
            print("  [FAIL] %s: %s 与期望不符" % (s["frame"], "/".join(diffs)))
            for k in diffs:
                print("         期望 %s / 实得 %s" % (s.get(k, ""), got.get(k, "")))
            continue
        if args.cross:
            pack = os.path.join(args.root, "packs", s["pack"])
            if os.path.isfile(pack):
                rc = subprocess.run([args.aicam, "--replay", pack,
                                     os.path.join(args.root, _INPUTS["weights"]),
                                     os.path.join(args.root, _INPUTS["template"])],
                                    capture_output=True, text=True).returncode
                if rc != 0:
                    fails += 1
                    print("  [FAIL] %s: --replay 交叉不通过 rc=%d" % (s["frame"], rc))
                    continue

    total = len(manifest["samples"])
    print("golden 集 : %s（%d 个样例），重算不一致 %d 个" % (manifest.get("name"), total, fails))
    if fails == 0:
        print("result    : 集成立（结构、摘要、重算三项全过）")
        return 0
    print("result    : 不成立，逐条见上")
    return 4


if __name__ == "__main__":
    sys.exit(main())
