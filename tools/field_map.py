#!/usr/bin/env python3
"""tools/field_map.py —— D-02 字段映射对接

判定记录是我方的口径（`frame_id` / `verdict` / `rule_id` …），客户的 MES/QMS 有它自己的
字段名和取值表（`result` / `PASS|FAIL` …）。这层转换放在这里，而不是塞进 C 侧：
换一家客户就是换一份映射表，判定与证据不动，回归口径也不动。

三条原则：

1. **只改名字和取值，不改数**。`measured` 原样搬过去，不四舍五入、不重新格式化——
   现场系统拿它跟自己报表比，差一位小数就是一次扯皮。
2. **缺字段必须报出来**。力气不该花在“猜字段”，`--strict` 下缺必填字段直接 rc=3，
   并把是第几条、缺哪个字段点出来。
3. **没映射的字段默认丢弃、但要说一声**。悄悄丢字段，是联调后期最难查的一类问题。

用法：
  tools/field_map.py --map etc/field_map.demo.json --in out.jsonl --out mes.jsonl
  tools/field_map.py --map m.json --in out.jsonl --check
  tools/field_map.py --map m.json --in out.jsonl --out mes.jsonl --strict --report 联调记录.md

退出码：0 全部转换成功；2 参数/映射表不成立；3 --strict 下存在缺字段或未知字段。
"""

import argparse
import json
import os
import sys

ERR_ARG = 2
ERR_STRICT = 3


def die(msg, code=ERR_ARG):
    sys.stderr.write("field-map: %s\n" % msg)
    raise SystemExit(code)


def load_map(path):
    try:
        with open(path, "r", encoding="utf-8") as fh:
            m = json.load(fh)
    except FileNotFoundError:
        die("映射表不存在：%s" % path)
    except json.JSONDecodeError as exc:
        die("映射表不是合法 JSON：%s（第 %d 行第 %d 列）" % (path, exc.lineno, exc.colno))
    if not isinstance(m, dict):
        die("映射表顶层必须是对象")
    if m.get("version") != 1:
        die("映射表 version 必须是 1（当前为 %r）" % m.get("version"))
    fields = m.get("fields")
    if not isinstance(fields, dict) or not fields:
        die("映射表缺 fields（要给出 源字段→目标字段）")
    for src, dst in fields.items():
        if not isinstance(dst, str) or not dst:
            die("fields.%s 的目标名必须是非空字符串" % src)
    verdict_map = m.get("verdict_map", {})
    if not isinstance(verdict_map, dict):
        die("verdict_map 必须是对象")
    const = m.get("const", {})
    if not isinstance(const, dict):
        die("const 必须是对象")
    drop = m.get("drop", [])
    if not isinstance(drop, list):
        die("drop 必须是数组")
    required = m.get("required", [])
    if not isinstance(required, list):
        die("required 必须是数组（写目标字段名）")
    optional = m.get("optional", [])
    if not isinstance(optional, list):
        die("optional 必须是数组（缺失时不算问题）")
    return m


def convert(rec, m, problems):
    fields = m["fields"]
    verdict_map = m.get("verdict_map", {})
    const = m.get("const", {})
    drop = set(m.get("drop", []))
    optional = set(m.get("optional", []))
    out = {}
    dropped = []
    for src, dst in fields.items():
        if src not in rec:
            if src not in optional:
                dropped.append(src)
            continue
        val = rec[src]
        if src == "verdict" and isinstance(val, str):
            val = verdict_map.get(val, val)
        out[dst] = val
    for k, v in const.items():
        out[k] = v
    for k in rec:
        if k in fields or k in drop:
            continue
        problems.append("未知字段 %s（未在 fields/drop 中声明）" % k)
    for req in m.get("required", []):
        if req not in out:
            problems.append("缺必填目标字段 %s" % req)
    return out, dropped


def main(argv):
    ap = argparse.ArgumentParser(add_help=True, description="判定记录 → 客户字段")
    ap.add_argument("--map", required=True, help="映射表 JSON")
    ap.add_argument("--in", dest="inp", required=True, help="判定记录 JSONL")
    ap.add_argument("--out", dest="out", help="输出 JSONL（--check 时可省）")
    ap.add_argument("--check", action="store_true", help="只校验，不写文件")
    ap.add_argument("--strict", action="store_true", help="未知字段/缺必填字段即失败（rc=3）")
    ap.add_argument("--report", help="把本次联调摘要追加到该 markdown 文件")
    args = ap.parse_args(argv)

    m = load_map(args.map)
    if not args.check and not args.out:
        die("给了 --in 就要给 --out，或者用 --check 只校验")

    n_in = 0
    n_bad = 0
    dropped_any = []
    first_line = ""
    warnings = []

    out_fh = None
    if not args.check:
        out_dir = os.path.dirname(os.path.abspath(args.out))
        if not os.path.isdir(out_dir):
            die("输出目录不存在：%s" % out_dir)
        out_fh = open(args.out, "w", encoding="utf-8")

    try:
        with open(args.inp, "r", encoding="utf-8") as fh:
            for lineno, line in enumerate(fh, 1):
                line = line.strip()
                if not line:
                    continue
                n_in += 1
                try:
                    rec = json.loads(line)
                except json.JSONDecodeError as exc:
                    die("第 %d 条记录不是合法 JSON（%s）" % (n_in, exc.msg))
                if not isinstance(rec, dict):
                    die("第 %d 条记录不是对象" % n_in)
                problems = []
                out, dropped = convert(rec, m, problems)
                for d in dropped:
                    if d not in dropped_any:
                        dropped_any.append(d)
                first_line = first_line or json.dumps(out, ensure_ascii=False)
                if problems:
                    n_bad += 1
                    msg = "第 %d 条：%s" % (n_in, "；".join(problems))
                    warnings.append(msg)
                    if args.strict:
                        sys.stderr.write("field-map: %s\n" % msg)
                        continue
                if out_fh is not None:
                    out_fh.write(json.dumps(out, ensure_ascii=False) + "\n")
    finally:
        if out_fh is not None:
            out_fh.close()

    if dropped_any:
        sys.stderr.write("field-map: 以下源字段未出现在记录里（映射表里声明了、记录里没有）：%s\n"
                         % "、".join(dropped_any))
    if args.strict and n_bad:
        sys.stderr.write("field-map: %d / %d 条记录未通过严格校验\n" % (n_bad, n_in))
        return ERR_STRICT

    if args.report:
        with open(args.report, "a", encoding="utf-8") as fh:
            fh.write("\n### 联调记录（%s）\n\n" % os.path.basename(args.map))
            fh.write("| 项 | 值 |\n| --- | --- |\n")
            fh.write("| 映射表 | `%s`（%s） |\n" % (args.map, m.get("name", "未命名")))
            fh.write("| 输入 / 输出条数 | %d / %d |\n" % (n_in, n_in - (n_bad if args.strict else 0)))
            fh.write("| 映射字段数 | %d（另固定值 %d） |\n" % (len(m["fields"]), len(m.get("const", {}))));
            fh.write("| 严格校验 | %s（不通过 %d 条） |\n" % ("开" if args.strict else "关", n_bad))
            fh.write("| 样例行 | `%s` |\n" % first_line)
            if warnings:
                fh.write("| 待客户确认 | %s |\n" % "；".join(warnings[:5]))

    sys.stderr.write("field-map: %d 条输入，%d 条通过严格校验，%d 条有字段问题\n"
                     % (n_in, n_in - n_bad, n_bad))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
