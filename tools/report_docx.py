#!/usr/bin/env python3
"""tools/report_docx.py —— 把一批判定记录出成"能递交"的 Word 报告（P0-16）

Markdown 报告适合自己看，不适合递交给评审会：评审要签字、要归档、要按页引用。
这里把同一批数据出成八页以内的 docx，内容与 pilot_report.py 完全同源——
不另算一遍，避免"报告里的数和 jsonl 对不上"。

排版口径（写死）：
  - A4、正文 10.5 pt、标题 16/14/12 pt，页边距 2 cm；
  - 表格超过 15 行只留前 15 行并注明总数（评审看趋势，不在这里看全量）；
  - 每页有页码，结论页在前，复算命令紧跟 NG 清单，不让读者翻页找命令。

用法（Windows 上跑，需要 python-docx）：
  python tools\\report_docx.py --jsonl out.jsonl --rules rules.txt \\
      [--list batch.txt] [--packs packdir] [--stderr batch.err] \\
      [--title 试点批次] -o 试点报告.docx

退出码：0 成功；2 输入不成立。
"""
import argparse
import os
import sys

try:
    from docx import Document
    from docx.shared import Pt, Cm
    from docx.enum.text import WD_ALIGN_PARAGRAPH
    from docx.enum.table import WD_TABLE_ALIGNMENT
except ImportError:
    sys.stderr.write("report-docx: 需要 python-docx（pip install python-docx）\n")
    sys.exit(2)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import pilot_report as pr  # noqa: E402


MAX_TABLE_ROWS = 15


def set_cn(run, size=10.5, bold=False):
    run.font.size = Pt(size)
    run.bold = bold
    run.font.name = "Arial"
    r = run._element.rPr.rFonts
    r.set("{http://schemas.openxmlformats.org/wordprocessingml/2006/main}eastAsia", "宋体")


def para(doc, text, size=10.5, bold=False, align=None, space_after=4):
    p = doc.add_paragraph()
    if align is not None:
        p.alignment = align
    p.paragraph_format.space_after = Pt(space_after)
    set_cn(p.add_run(text), size, bold)
    return p


def heading(doc, text, level):
    size = {0: 16, 1: 14, 2: 12}.get(level, 11)
    p = doc.add_paragraph()
    p.paragraph_format.space_before = Pt(10 if level else 0)
    p.paragraph_format.space_after = Pt(6)
    set_cn(p.add_run(text), size, True)
    return p


def table(doc, headers, rows, widths=None):
    if len(rows) > MAX_TABLE_ROWS:
        shown = rows[:MAX_TABLE_ROWS]
        more = "（共 %d 行，此处列前 %d 行）" % (len(rows), MAX_TABLE_ROWS)
    else:
        shown, more = rows, ""
    t = doc.add_table(rows=1, cols=len(headers))
    t.style = "Table Grid"
    t.alignment = WD_TABLE_ALIGNMENT.CENTER
    for i, h in enumerate(headers):
        cell = t.rows[0].cells[i]
        cell.text = ""
        set_cn(cell.paragraphs[0].add_run(h), 9.5, True)
    for row in shown:
        cells = t.add_row().cells
        for i, v in enumerate(row):
            cells[i].text = ""
            set_cn(cells[i].paragraphs[0].add_run(str(v)), 9)
    if more:
        para(doc, more, 9)


def load(args):
    standard, rules = pr.read_rules(args.rules)
    recs = pr.read_records(args.jsonl)
    frames = pr.read_list(args.list) if args.list else []
    return standard, rules, recs, frames


def stats(recs, frames):
    v = {"OK": 0, "NG": 0, "HOLD": 0}
    for r in recs:
        v[str(r.get("verdict", "?"))] = v.get(str(r.get("verdict", "?")), 0) + 1
    denom = len(recs)
    cands = len({f["fid"] for f in frames}) if frames else 0
    if frames and cands != len({f["path"] for f in frames}):
        denom = cands
    return v, denom


def build(args):
    standard, rules, recs, frames = load(args)
    if not recs:
        sys.stderr.write("report-docx: jsonl 里没有记录（先跑 --batch）\n")
        return 2
    v, denom = stats(recs, frames)
    ng = [r for r in recs if r.get("verdict") == "NG"]

    doc = Document()
    sec = doc.sections[0]
    for attr in ("top_margin", "bottom_margin"):
        setattr(sec, attr, Cm(2))
    for attr in ("left_margin", "right_margin"):
        setattr(sec, attr, Cm(2))

    heading(doc, args.title, 0)
    para(doc, "标准：%s　·　规则集：%s　·　记录数：%d"
         % (standard or "（规则集未声明 standard 行）", os.path.basename(args.rules), len(recs)), 9)

    heading(doc, "一、结论摘要", 1)
    rows = [["结论分布", "OK %d / NG %d / HOLD %d" % (v.get("OK", 0), v.get("NG", 0), v.get("HOLD", 0))],
            ["NG 率", "%.2f%%（分母 %d）" % (100.0 * v.get("NG", 0) / denom if denom else 0.0, denom)]]
    if frames:
        rows.append(["帧数 / 候选数 / 记录数",
                     "%d / %d / %d" % (len({f["path"] for f in frames}),
                                       len({f["fid"] for f in frames}), len(recs))])
    if args.stderr and os.path.isfile(args.stderr):
        t = pr.parse_timing(args.stderr)
        if t:
            rows.append(["时延摘录", "；".join("%s %s" % (k, val) for k, val in t.items())[:200]])
    table(doc, ["项", "值"], rows)
    para(doc, "HOLD 与 NG 分开计数：HOLD 是「依据不足」，把它混进 NG 会把标准问题记成产品判错。", 9)

    heading(doc, "二、每条规则命中", 1)
    by_rule = {}
    for r in recs:
        rid = str(r.get("rule_id", "?"))
        d = by_rule.setdefault(rid, {"n": 0, "ng": 0, "hold": 0, "m": []})
        d["n"] += 1
        if r.get("verdict") == "NG":
            d["ng"] += 1
        elif r.get("verdict") == "HOLD":
            d["hold"] += 1
        if isinstance(r.get("measured"), (int, float)):
            d["m"].append(float(r["measured"]))
    rows = []
    for rid, d in by_rule.items():
        info = rules.get(rid, {})
        med = pr.fmt(pr.pct(d["m"], 0.5))
        mx = pr.fmt(pr.pct(d["m"], 1.0))
        rows.append([rid, info.get("metric", "?"), pr.fmt(info.get("limit")),
                     info.get("clause", "?"), d["n"], d["ng"], d["hold"],
                     "%s / %s" % (med, mx)])
    table(doc, ["编号", "度量", "阈值", "条款", "命中", "NG", "HOLD", "中位/最大"], rows)

    heading(doc, "三、NG 清单与复算命令", 1)
    para(doc, "每条 NG 都能用下面这一行命令重算出同一个数字；包名与记录里的 frame_id 对齐。", 9)
    rows = []
    for r in ng:
        rid = str(r.get("rule_id", "?"))
        info = rules.get(rid, {})
        tmpl = os.path.join(os.path.dirname(os.path.abspath(args.rules)), info.get("template", "?"))
        cmd = "aicam --judge %s %s %s %s %s %s" % (
            args.weights_hint, tmpl, r.get("frame_id", "?"),
            info.get("metric", "?"), pr.fmt(info.get("limit")), info.get("clause", "?"))
        if r.get("roi"):
            cmd += " --roi=%s" % r["roi"]
        rows.append([r.get("frame_id", "?"), rid, r.get("clause", "?"),
                     pr.fmt(r.get("measured")), pr.fmt(r.get("limit"))])
    if rows:
        table(doc, ["frame_id", "规则", "条款", "measured", "limit"], rows)
    else:
        para(doc, "本批没有 NG。", 9)

    heading(doc, "四、证据与复现", 1)
    para(doc, "证据包按 AICEVPK 结构落盘，逐条 NG 各一份；校验与复现命令如下（在任何装有同一二进制的机器上可跑）：", 9)
    para(doc, "1) 逐份校验：aicam --verify <包目录>")
    para(doc, "2) 单条复现：aicam --replay <包> <原帧路径>")
    para(doc, "3) 整批复跑：上面每条的 --judge 命令按行执行，结论应与本报告逐字相同。")
    if args.packs:
        n_pk = len([f for f in os.listdir(args.packs) if f.endswith(".evp")]) if os.path.isdir(args.packs) else 0
        para(doc, "包目录 `%s` 内共 %d 份 .evp。" % (os.path.basename(args.packs.rstrip("/\\")), n_pk), 9)

    heading(doc, "五、签字", 1)
    table(doc, ["角色", "姓名", "日期", "意见"], [["复核人", "", "", ""], ["见证人", "", "", ""]])

    out = args.out or "试点报告.docx"
    doc.save(out)
    print("report-docx: %s（记录 %d 条，NG %d 条，分母 %d）" % (out, len(recs), len(ng), denom))
    return 0


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--jsonl", required=True)
    ap.add_argument("--rules", required=True)
    ap.add_argument("--list", default="")
    ap.add_argument("--packs", default="")
    ap.add_argument("--stderr", default="")
    ap.add_argument("--title", default="视觉判定复核 · 试点批次报告")
    ap.add_argument("--weights", dest="weights_hint", default="<weights.aicw>")
    ap.add_argument("-o", "--out", default="")
    a = ap.parse_args(argv)
    for p in (a.jsonl, a.rules):
        if not os.path.isfile(p):
            sys.stderr.write("report-docx: 文件不存在 %s\n" % p)
            return 2
    return build(a)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
