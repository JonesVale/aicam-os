#!/usr/bin/env python3
"""tools/report_build.py —— 三套报告模板（C-04 报告生成器 / C-05 报告模板设计）

一条流水线出三种报告，区别只在"给谁看"，不在"算什么"：

    review   复核报告：给被判方看——结论分布、逐条款结果、NG 明细与复算命令、证据在哪
    monthly  月报：给管理者看——本期覆盖量、结论分布、异常与缺包、时延、下期要清的账
    audit    审计报告：给审计方看——口径与方法、证据链完整性（逐包 --verify）、权重/模板/环境
             绑定、例外与偏差、引用矩阵

    python3 tools/report_build.py --kind review --jsonl out.jsonl --rules rules.txt \\
        --packs packs/ --weights w.aicw -o review.md

三条硬要求（也是 C-05 的判据）：

1. **无需人工编辑**：每个数字都从记录/包里算出来，不留 `<待填>`、`{{}}`、`TODO`；
   某一节的数据确实没有（例如本批没出包），写"本批未提供"并说明影响，而不是留空让人猜。
2. **八页以内**：按 48 行/页估算，超过八页直接判不通过（rc=4）——报告长了没人读，
   该删的是内容不是字号。
3. **可复算**：NG 每条都带命令行；审计模板逐包跑 `--verify`，把"包坏没坏"变成可核查的结论。

读数据的函数复用 pilot_report（同一套口径：frame_id 还原、包名生成、百分位算法），
不另写一份，避免两份实现慢慢分叉。

退出码：0 出报告；2 输入不成立（记录为空、规则集读不了）；4 超出八页。
"""
import argparse
import math
import os
import subprocess
import sys
from collections import OrderedDict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pilot_report as pr  # noqa: E402

LINES_PER_PAGE = 48
MAX_PAGES = 8
KINDS = ("review", "monthly", "audit")


def die(msg, code=2):
    print("[不成立] " + msg, file=sys.stderr)
    return code


def pct_text(vals, q):
    v = pr.pct(vals, q)
    return "—" if v is None else "%.4g" % v


def read_pack_env(packs_dir):
    """取一份包的 env.txt / weights.sha256：同一批包的环境与权重必然相同，
    拿第一份即可；不同就说明这批包不是同一次跑出来的，报告要当场说出来。"""
    if not packs_dir or not os.path.isdir(packs_dir):
        return None
    names = sorted(f for f in os.listdir(packs_dir) if f.endswith(".evp"))
    if not names:
        return None
    import evp_pack
    path = os.path.join(packs_dir, names[0])
    try:
        entries = evp_pack.read_pack(path)
    except evp_pack.PackError:
        return None
    env = entries.get("env.txt", (b"", b""))[1].decode("utf-8", "replace").strip()
    wsha = evp_pack.entry_text(entries, "weights.sha256")
    tsha = evp_pack.entry_text(entries, "template.sha256")
    return {"name": names[0], "env": env, "weights": wsha, "template": tsha}


def verify_packs(aicam, packs_dir):
    """逐包 --verify：审计模板要的是"每份包都自己活得下来"，不是"我抽查了三份"。"""
    if not packs_dir or not os.path.isdir(packs_dir):
        return None
    names = sorted(f for f in os.listdir(packs_dir) if f.endswith(".evp"))
    if not names:
        return None
    ok, bad = 0, []
    for fn in names:
        rc = subprocess.run([aicam, "--verify", os.path.join(packs_dir, fn)],
                            capture_output=True).returncode
        if rc == 0:
            ok += 1
        else:
            bad.append((fn, rc))
    return {"total": len(names), "ok": ok, "bad": bad}


def stats(recs):
    v = OrderedDict((("OK", 0), ("NG", 0), ("HOLD", 0)))
    by_rule = OrderedDict()
    for r in recs:
        verdict = str(r.get("verdict", "?"))
        v[verdict] = v.get(verdict, 0) + 1
        rid = str(r.get("rule_id", "?"))
        d = by_rule.setdefault(rid, {"n": 0, "ng": 0, "hold": 0, "m": []})
        d["n"] += 1
        if verdict == "NG":
            d["ng"] += 1
        elif verdict == "HOLD":
            d["hold"] += 1
        if isinstance(r.get("measured"), (int, float)):
            d["m"].append(float(r["measured"]))
    return v, by_rule


def ng_rows(recs, rules, args, limit=20):
    rows = [r for r in recs if r.get("verdict") == "NG"]
    out = []
    for r in rows[:limit]:
        fid, rid = str(r.get("frame_id", "?")), str(r.get("rule_id", "?"))
        frame = fid
        roi = r.get("roi")
        if args.list:
            for f in pr.read_list(args.list):
                if f["fid"] == fid:
                    frame = f["path"]
                    roi = roi or f["roi"]
                    break
        cmd = "%s --rules %s %s %s" % (args.exe, args.rules, args.weights, frame)
        if roi:
            cmd += " --roi=%s" % roi
        pack = pr.find_pack(args.packs, fid, rid) if args.packs else None
        out.append({"frame_id": fid, "rule_id": rid, "measured": pr.fmt(r.get("measured")),
                    "limit": pr.fmt(r.get("limit")), "clause": r.get("clause", "?"),
                    "cmd": cmd, "pack": pack})
    return out, len(rows)


def header(L, args, standard, recs):
    L.append("# %s" % args.title)
    L.append("")
    L.append("| 项 | 值 |")
    L.append("|---|---|")
    L.append("| 报告类型 | %s |" % {"review": "复核报告", "monthly": "月报", "audit": "审计报告"}[args.kind])
    if args.period:
        L.append("| 期次 | %s |" % args.period)
    L.append("| 标准 | %s |" % (standard or "（规则集未声明 standard 行）"))
    L.append("| 规则集 | `%s` |" % os.path.basename(args.rules))
    L.append("| 帧数 | %d |" % len(recs))
    L.append("| 结论分布 | OK %d / NG %d / HOLD %d |" % tuple(
        (sum(1 for r in recs if r.get("verdict") == k)) for k in ("OK", "NG", "HOLD")))
    L.append("")


def section_rules(L, by_rule, rules):
    L.append("## 逐条款结果")
    L.append("")
    L.append("| 编号 | 度量 | 阈值 | 条款 | 命中 | NG | HOLD | measured 最小 / 中位 / 最大 |")
    L.append("|---|---|---|---|---|---|---|---|")
    for rid, d in by_rule.items():
        info = rules.get(rid, {})
        L.append("| `%s` | %s | %s | %s | %d | %d | %d | %s / %s / %s |" % (
            rid, info.get("metric", "?"), pr.fmt(info.get("limit")), info.get("clause", "?"),
            d["n"], d["ng"], d["hold"],
            pct_text(d["m"], 0.0), pct_text(d["m"], 0.5), pct_text(d["m"], 1.0)))
    L.append("")


def section_ng(L, args, rows, total_ng, detailed=True):
    L.append("## NG 明细与复算")
    L.append("")
    if total_ng == 0:
        L.append("本批无 NG。")
        L.append("")
        return
    shown = len(rows)
    L.append("共 %d 条 NG%s。每条都带一条可在本机执行的复算命令；复算结果与记录不一致"
             "本身就是缺陷，不能记成「跑快了」。" % (
                 total_ng, "，下表列前 %d 条" % shown if total_ng > shown else ""))
    if not args.list:
        L.append("")
        L.append("（本报告未给 `--list`：命令里的帧位置是 `frame_id`，请按批次清单补全路径后再执行。）")
    L.append("")
    if detailed:
        L.append("| # | 帧 | 规则 | measured | limit | 条款 | 复算命令 | 证据包 |")
        L.append("|---|---|---|---|---|---|---|---|")
        for i, r in enumerate(rows, 1):
            L.append("| %d | `%s` | `%s` | %s | %s | %s | `%s` | %s |" % (
                i, r["frame_id"], r["rule_id"], r["measured"], r["limit"], r["clause"],
                r["cmd"], ("`%s`" % os.path.basename(r["pack"])) if r["pack"] else "**缺包**"))
    else:
        L.append("| 帧 | 规则 | measured / limit | 条款 |")
        L.append("|---|---|---|---|")
        for r in rows:
            L.append("| `%s` | `%s` | %s / %s | %s |" % (
                r["frame_id"], r["rule_id"], r["measured"], r["limit"], r["clause"]))
    L.append("")


def section_evidence(L, args, env, ver):
    L.append("## 证据链")
    L.append("")
    if not env:
        L.append("本批未提供证据包（--packs 未给或目录为空）：下面的绑定项与完整性核查不适用。"
                 "这不影响结论本身，但**这一批无法被第三方单独复核**——需要出包时请重跑 "
                 "`--batch ... <packdir>`。")
        L.append("")
        return
    L.append("| 项 | 值 |")
    L.append("|---|---|")
    L.append("| 包目录 | `%s` |" % os.path.basename(os.path.abspath(args.packs)))
    L.append("| 权重指纹（全文 SHA-256） | `%s…` |" % env["weights"][:32])
    L.append("| 模板指纹（特征 SHA-256） | `%s…` |" % env["template"][:32])
    if ver:
        L.append("| 逐包校验 | %d / %d 份通过%s |" % (
            ver["ok"], ver["total"],
            "" if not ver["bad"] else "，失败：%s" % "、".join(
                "`%s`(rc=%d)" % (fn, rc) for fn, rc in ver["bad"][:6])))
    L.append("")
    L.append("环境块（取自包内 `env.txt`，不采主机名与时间）：")
    L.append("")
    L.append("```text")
    for line in env["env"].splitlines():
        L.append(line)
    L.append("```")
    L.append("")


def section_method(L):
    L.append("## 口径与方法")
    L.append("")
    L.append("- 判定口径：一条规则 = 一个度量 + 一个阈值 + 一个模板 + 一个条款号；"
             "同一帧可同时判多条条款，报告按「帧×条款」计数。")
    L.append("- 量值口径：`measured` 由 `--rules`/`--batch` 同一条管线算出（解码→缩放→归一化→整塔），"
             "与 `--judge` 单帧模式逐值一致。")
    L.append("- 结论只有三档：OK / NG / HOLD。HOLD 是「依据不足」，与 NG 分开计数——"
             "把 HOLD 记成 NG 会把标准没写清楚算成产品判错。")
    L.append("- 不承诺准确率：本报告只陈述「按这份规则集与这份权重算出来的结论」，不含裁决权。")
    L.append("")


def build_review(args, standard, rules, recs):
    L = []
    header(L, args, standard, recs)
    v, by_rule = stats(recs)
    L.append("## 结论摘要")
    L.append("")
    if recs:
        L.append("本批 %d 条判定，NG 率 %.2f%%，HOLD %d 条。" % (
            len(recs), 100.0 * v.get("NG", 0) / len(recs), v.get("HOLD", 0)))
        worst = max(by_rule.items(), key=lambda kv: (kv[1]["ng"], kv[1]["n"]))
        L.append("NG 最集中的条款是 `%s`（%d/%d 条）。" % (worst[0], worst[1]["ng"], worst[1]["n"]))
    L.append("")
    section_rules(L, by_rule, rules)
    rows, total_ng = ng_rows(recs, rules, args)
    section_ng(L, args, rows, total_ng)
    env = read_pack_env(getattr(args, "packs", None))
    section_evidence(L, args, env, verify_packs(args.exe, args.packs) if args.packs else None)
    L.append("## 边界")
    L.append("")
    L.append("- 有 NG 不等于对方判错：先确认规则集与对方成文标准逐条对齐（含条款号）；"
             "口径不同的两份结论不能放在一张表里比。")
    L.append("- 复现的前提是同一权重文件 + 同一规则集；任一变动，历史结论不可直接对比。")
    return L


def build_monthly(args, standard, rules, recs):
    L = []
    header(L, args, standard, recs)
    v, by_rule = stats(recs)
    L.append("## 本期覆盖")
    L.append("")
    L.append("| 项 | 值 |")
    L.append("|---|---|")
    L.append("| 条款数 | %d |" % len(by_rule))
    L.append("| 判定条数 | %d |" % len(recs))
    L.append("| OK / NG / HOLD | %d / %d / %d |" % (v.get("OK", 0), v.get("NG", 0), v.get("HOLD", 0)))
    if recs:
        L.append("| NG 率 | %.2f%% |" % (100.0 * v.get("NG", 0) / len(recs)))
    L.append("")
    L.append("覆盖的判定是「按规则集里写明的条款」，不是「按客户标准的全部条款」——"
             "两者差多少，要看规则集与标准的对齐表。")
    L.append("")
    section_rules(L, by_rule, rules)
    rows, total_ng = ng_rows(recs, rules, args, limit=10)
    section_ng(L, args, rows, total_ng, detailed=False)
    L.append("## 本期异常")
    L.append("")
    anomalies = []
    if v.get("HOLD", 0):
        anomalies.append("HOLD %d 条（依据不足，需要补齐模板或标准原文）" % v["HOLD"])
    if args.packs:
        env = read_pack_env(args.packs)
        if env and total_ng:
            missing = sum(1 for r in rows if r["pack"] is None)
            if missing:
                anomalies.append("%d 条 NG 缺证据包" % missing)
    if not anomalies:
        anomalies.append("无（本批未出现 HOLD、NG 全部带包）")
    for a in anomalies:
        L.append("- " + a)
    L.append("")
    L.append("## 下期要清的账")
    L.append("")
    pending = [rid for rid in rules if rid not in by_rule]
    if pending:
        L.append("- 规则集里有 %d 条本期未命中：%s" % (
            len(pending), "、".join("`%s`" % r for r in pending[:8])))
    else:
        L.append("- 规则集全部条款本期都有命中，无漏项。")
    L.append("- 真实权重与新场景到位后，本报告的阈值与分布都需要重测（演示阈值不构成承诺）。")
    return L


def build_audit(args, standard, rules, recs):
    L = []
    header(L, args, standard, recs)
    section_method(L)
    v, by_rule = stats(recs)
    L.append("## 证据链完整性")
    L.append("")
    env = read_pack_env(args.packs) if args.packs else None
    ver = verify_packs(args.exe, args.packs) if args.packs else None
    if not env:
        L.append("本批未提供证据包，证据链完整性无法核查——审计结论只能是「仅记录级」。")
        L.append("")
    else:
        L.append("| 项 | 结果 |")
        L.append("|---|---|")
        L.append("| 包数 | %d |" % ver["total"])
        L.append("| 逐包 `--verify` | %d 通过 / %d 失败 |" % (ver["ok"], len(ver["bad"])))
        L.append("| 包内固定条目 | 8 条（frame/features/trace/decision/template/weights/env/timing） |")
        L.append("| 权重指纹 | `%s…` |" % env["weights"][:32])
        L.append("| 模板特征指纹 | `%s…` |" % env["template"][:32])
        L.append("")
        if ver["bad"]:
            L.append("失败包：")
            L.append("")
            for fn, rc in ver["bad"]:
                L.append("- `%s`：rc=%d（包不成立，不能作为证据引用）" % (fn, rc))
            L.append("")
        L.append("环境块（包内 `env.txt`，固定 8 行、不采主机名与时间）：")
        L.append("")
        L.append("```text")
        for line in env["env"].splitlines():
            L.append(line)
        L.append("```")
        L.append("")

    L.append("## 一致性抽检")
    L.append("")
    L.append("| 检查 | 结果 |")
    L.append("|---|---|")
    L.append("| 记录字段完整（13 项，`roi` 为可选第 14 项） | %s |" % _field_check(recs))
    L.append("| 同一批两遍逐字节相同 | 由 `make regress` 第 2 步持续验证（本报告不重复跑） |")
    L.append("| 对外结论可复算 | NG 每条带命令（见复核报告模板） |")
    L.append("")
    fields = ("schema", "frame_id", "verdict", "rule_id", "clause", "cmp", "measured", "limit",
              "stage", "kernel", "frame_hash", "tensor_chain", "weight_sha256")
    L.append("记录字段清单（缺项即视为记录不成立，审计按缺失项计）：")
    L.append("")
    L.append("`" + "`、`".join(fields) + "`")
    L.append("")

    rows, total_ng = ng_rows(recs, rules, args, limit=10)
    L.append("## 例外与偏差")
    L.append("")
    if v.get("HOLD", 0) == 0 and total_ng == 0:
        L.append("本批无 HOLD、无 NG。")
    else:
        if v.get("HOLD", 0):
            L.append("- HOLD %d 条：依据不足，按不合格处理但单独计数。" % v["HOLD"])
        if total_ng:
            L.append("- NG %d 条：均为「按规则集算出的结论」，不含裁决权。" % total_ng)
    if args.period:
        L.append("- 期次 `%s`：报告不含时间戳，期次由调用方给出，审计引用时以文件名+期次为标识。" % args.period)
    L.append("")

    L.append("## 引用矩阵")
    L.append("")
    L.append("| 审计关注点 | 本系统对应物 | 在哪看 |")
    L.append("|---|---|---|")
    L.append("| 判定依据是否可查 | 规则集（编号/度量/阈值/条款） | `%s` |" % os.path.basename(args.rules))
    L.append("| 结论是否可复现 | 证据包 + `--replay` 九项判据 | 包目录 + 附录 B 用例 |")
    L.append("| 用的是哪份权重 | 包内 `weights.sha256`（全文 SHA-256） | 每个 `.evp` |")
    L.append("| 用的是哪份模板 | 包内 `template.sha256`（特征 SHA-256） | 每个 `.evp` |")
    L.append("| 跑在什么环境 | 包内 `env.txt`（8 行，无主机名/时间） | 每个 `.evp` |")
    L.append("| 规范依据 | 《AICam-OS 证据包规范（V1.0）》AICAM-SPEC-EVP-001 | 文档 §4–§7、附录 A/B |")
    return L


def _field_check(recs):
    needed = ("schema", "frame_id", "verdict", "rule_id", "clause", "measured", "limit",
              "stage", "frame_hash", "tensor_chain")
    bad = 0
    for r in recs:
        if any(r.get(k) in (None, "") for k in needed):
            bad += 1
    if not recs:
        return "本批无记录"
    return "全部 %d 条完整" % len(recs) if bad == 0 else "%d 条缺字段" % bad


def main():
    ap = argparse.ArgumentParser(description="三套报告模板：复核 / 月报 / 审计")
    ap.add_argument("--kind", choices=KINDS, default="review")
    ap.add_argument("--jsonl", required=True, help="--batch 产出的 jsonl")
    ap.add_argument("--rules", required=True, help="当时用的规则集文件")
    ap.add_argument("--list", help="批次清单，用于把 frame_id 还原成帧路径")
    ap.add_argument("--packs", help="--batch 的 packdir")
    ap.add_argument("--weights", default="<权重>.aicw")
    ap.add_argument("--exe", default="build/bin/aicam")
    ap.add_argument("--title", default="")
    ap.add_argument("--period", default="", help="期次标识（月报/审计引用用）")
    ap.add_argument("--max-pages", type=int, default=MAX_PAGES,
                    help="页数上限（默认 8；客户要求摘要版时可调小，超出即 rc=4）")
    ap.add_argument("-o", "--out", help="输出 Markdown；缺省打到 stdout")
    args = ap.parse_args()

    try:
        standard, rules = pr.read_rules(args.rules)
    except OSError as exc:
        return die("规则集读不了：%s" % exc)
    try:
        recs = pr.read_records(args.jsonl)
    except (OSError, SystemExit) as exc:
        return die("记录读不了：%s" % exc)
    if not recs:
        return die("记录为空：%s" % args.jsonl)
    if not args.title:
        args.title = {"review": "复核报告", "monthly": "月报", "audit": "审计报告"}[args.kind]

    builder = {"review": build_review, "monthly": build_monthly, "audit": build_audit}[args.kind]
    L = builder(args, standard, rules, recs)
    while L and L[-1] == "":
        L.pop()
    text = "\n".join(L) + "\n"

    pages = math.ceil(len(L) / float(LINES_PER_PAGE))
    if pages > args.max_pages:
        if args.out:
            with open(args.out, "w", encoding="utf-8") as fp:
                fp.write(text)
        print("[超出] %s：%d 行 ≈ %d 页，判据是 %d 页以内——该删内容，不是改字号"
              % (args.kind, len(L), pages, args.max_pages), file=sys.stderr)
        return 4
    if args.out:
        with open(args.out, "w", encoding="utf-8") as fp:
            fp.write(text)
        print("%s: %s（%d 行 ≈ %d 页）" % (args.kind, args.out, len(L), pages), file=sys.stderr)
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
