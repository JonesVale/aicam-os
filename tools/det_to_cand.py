#!/usr/bin/env python3
"""tools/det_to_cand.py —— 把检测器输出转成旁车候选清单（<帧>.cand）

解决的问题：客户手上的检测器不会按我们的格式吐候选框。常见三种输出（YOLO txt、
COCO json、VOC xml）都是像素或归一化混着来，直接喂给判定链路会得到"框对不上图"的
静默错误——量值看着正常，判的却是别一块区域。

这个工具只做三件事，且全部可复算：
  1. 读检测结果，按帧分组；
  2. 换算成归一化 `x,y,w,h`（像素输入需给 --width/--height；
     COCO/VOC 自带尺寸就从文件里取）；
  3. 写 `<帧>.cand`，一行一个 `roi=... [id=...]`。

三条边界（写死，不给开关）：
  - 框超出画面直接报错并跳过该帧，不静默裁剪——裁过的框会让"框内"与"框外"都失真；
  - 面积为零或负的框视为坏框，跳过并计入报告；
  - 输出只写 roi/id，不写类别与得分：判定链路不按类别分流，得分阈值应在检测器侧定。

用法：
  tools/det_to_cand.py --format coco --det det.json --images frames/ --out frames/
  tools/det_to_cand.py --format yolo --det labels/ --images frames/ --out frames/
  tools/det_to_cand.py --format voc --det xmls/ --images frames/ --out frames/
  tools/det_to_cand.py --format csv --det boxes.csv --out frames/ [--id-col 0]

退出码：0 全部转换；1 有帧被跳过（坏框/越界）；2 输入或参数不成立。
"""
import argparse
import csv
import json
import os
import sys
import xml.etree.ElementTree as ET


def die(msg, code=2):
    sys.stderr.write("det-to-cand: %s\n" % msg)
    sys.exit(code)


def norm_xywh(x, y, w, h, W, H):
    if w <= 0 or h <= 0:
        raise ValueError("空框")
    x2, y2 = x + w, y + h
    if x < 0 or y < 0 or x2 > W or y2 > H:
        raise ValueError("越界 (%.1f,%.1f,%.1f,%.1f) vs %dx%d" % (x, y, x2, y2, W, H))
    return (x / W, y / H, w / W, h / H)


def fmt(v):
    return ("%.6f" % v).rstrip("0").rstrip(".") or "0"


def parse_coco(path, images_dir):
    with open(path, encoding="utf-8") as fh:
        data = json.load(fh)
    by_id = {im["id"]: im for im in data.get("images", [])}
    out = {}
    for an in data.get("annotations", []):
        im = by_id.get(an.get("image_id"))
        if not im:
            continue
        name = os.path.basename(im["file_name"])
        if images_dir and not os.path.isfile(os.path.join(images_dir, name)):
            continue
        try:
            roi = norm_xywh(an["bbox"][0], an["bbox"][1], an["bbox"][2], an["bbox"][3],
                            im["width"], im["height"])
        except ValueError as exc:
            out.setdefault(name, []).append(("BAD", str(exc)))
            continue
        out.setdefault(name, []).append(("OK", roi, str(an.get("category_id", "c"))))
    return out


def parse_yolo(path, images_dir, W, H, names):
    out = {}
    for root, _dirs, files in os.walk(path):
        for fn in files:
            if not fn.endswith(".txt"):
                continue
            stem = os.path.splitext(fn)[0]
            img = find_image(stem, images_dir)
            if not img:
                continue
            lines = []
            with open(os.path.join(root, fn), encoding="utf-8") as fh:
                for ln in fh:
                    parts = ln.split()
                    if len(parts) < 5:
                        continue
                    cls = int(float(parts[0]))
                    cx, cy, bw, bh = [float(v) for v in parts[1:5]]
                    X = (cx - bw / 2) * W
                    Y = (cy - bh / 2) * H
                    try:
                        roi = norm_xywh(X, Y, bw * W, bh * H, W, H)
                    except ValueError as exc:
                        lines.append(("BAD", str(exc)))
                        continue
                    label = names.get(cls, "c%d" % cls) if names else "c%d" % cls
                    lines.append(("OK", roi, label))
            if lines:
                out[os.path.basename(img)] = lines
    return out


def find_image(stem, images_dir):
    for ext in (".jpg", ".jpeg", ".png", ".JPG", ".JPEG"):
        p = os.path.join(images_dir, stem + ext)
        if os.path.isfile(p):
            return p
    return None


def parse_voc(path, images_dir):
    out = {}
    for root, _dirs, files in os.walk(path):
        for fn in files:
            if not fn.endswith(".xml"):
                continue
            try:
                tree = ET.parse(os.path.join(root, fn)).getroot()
            except ET.ParseError:
                continue
            fnode = tree.find("filename")
            size = tree.find("size")
            if fnode is None or size is None:
                continue
            name = os.path.basename(fnode.text.strip())
            if images_dir and not os.path.isfile(os.path.join(images_dir, name)):
                continue
            W = int(float(size.findtext("width", "0")))
            H = int(float(size.findtext("height", "0")))
            if W <= 0 or H <= 0:
                continue
            rows = []
            for ob in tree.findall("object"):
                bb = ob.find("bndbox")
                if bb is None:
                    continue
                x1 = float(bb.findtext("xmin")); y1 = float(bb.findtext("ymin"))
                x2 = float(bb.findtext("xmax")); y2 = float(bb.findtext("ymax"))
                try:
                    roi = norm_xywh(x1, y1, x2 - x1, y2 - y1, W, H)
                except ValueError as exc:
                    rows.append(("BAD", str(exc)))
                    continue
                rows.append(("OK", roi, ob.findtext("name", "obj")))
            if rows:
                out[name] = rows
    return out


def parse_csv(path, images_dir, id_col):
    out = {}
    with open(path, encoding="utf-8", newline="") as fh:
        rd = csv.DictReader(fh)
        if rd.fieldnames and "image" in rd.fieldnames:
            for r in rd:
                name = os.path.basename(r["image"])
                W = int(float(r.get("width") or 0)); H = int(float(r.get("height") or 0))
                if W <= 0 or H <= 0:
                    continue
                try:
                    roi = norm_xywh(float(r["x"]), float(r["y"]), float(r["w"]), float(r["h"]), W, H)
                except (ValueError, KeyError) as exc:
                    out.setdefault(name, []).append(("BAD", str(exc)))
                    continue
                out.setdefault(name, []).append(("OK", roi, r.get("id", "b")))
        else:
            fh.seek(0)
            rd2 = csv.reader(fh)
            for r in rd2:
                if len(r) < 5:
                    continue
                name = os.path.basename(r[0])
                W = int(float(r[5])) if len(r) > 5 else 0
                H = int(float(r[6])) if len(r) > 6 else 0
                if W <= 0 or H <= 0:
                    continue
                try:
                    roi = norm_xywh(float(r[1]), float(r[2]), float(r[3]), float(r[4]), W, H)
                except ValueError as exc:
                    out.setdefault(name, []).append(("BAD", str(exc)))
                    continue
                out.setdefault(name, []).append(("OK", roi, r[id_col] if len(r) > id_col else "b"))
    return out


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--format", required=True, choices=["coco", "yolo", "voc", "csv"])
    ap.add_argument("--det", required=True, help="检测结果（文件或目录）")
    ap.add_argument("--images", default="", help="帧目录，用来确认帧确实存在、并给 YOLO 取分辨率")
    ap.add_argument("--out", required=True, help="旁车文件写到这里（<帧>.cand）")
    ap.add_argument("--width", type=int, default=0)
    ap.add_argument("--height", type=int, default=0)
    ap.add_argument("--names", default="", help="YOLO 类别名，逗号分隔")
    ap.add_argument("--id-col", type=int, default=0, help="CSV 里做 id 的列（仅无表头 CSV）")
    ap.add_argument("--dry-run", action="store_true")
    a = ap.parse_args(argv)

    if not os.path.exists(a.det):
        die("检测结果不存在：%s" % a.det)

    names = {}
    if a.names:
        names = {i: n.strip() for i, n in enumerate(a.names.split(",")) if n.strip()}

    if a.format == "coco":
        res = parse_coco(a.det, a.images)
    elif a.format == "yolo":
        if a.width <= 0 or a.height <= 0:
            die("yolo 格式需要 --width/--height（每帧同尺寸），或用 --images 里同名的图自取尺寸")
        res = parse_yolo(a.det, a.images, a.width, a.height, names)
    elif a.format == "voc":
        res = parse_voc(a.det, a.images)
    else:
        res = parse_csv(a.det, a.images, a.id_col)

    if not res:
        die("没有可转换的帧（检查 --images 路径与文件名是否对得上）", 1)

    os.makedirs(a.out, exist_ok=True)
    written = skipped_frames = bad_boxes = 0
    for name, rows in sorted(res.items()):
        good = [r for r in rows if r[0] == "OK"]
        bad = [r for r in rows if r[0] == "BAD"]
        bad_boxes += len(bad)
        if bad or not good:
            skipped_frames += 1
            sys.stderr.write("跳过 %s：%s\n" % (name, bad[0][1] if bad else "没有有效框"))
            continue
        lines = []
        for i, (_k, roi, label) in enumerate(good, 1):
            lines.append("roi=%s id=%s_%d" % (",".join(fmt(v) for v in roi), label, i))
        path = os.path.join(a.out, name + ".cand")
        if not a.dry_run:
            with open(path, "w", encoding="utf-8", newline="\n") as fh:
                fh.write("\n".join(lines) + "\n")
        written += 1
        print("%s: %d 个候选" % (path, len(lines)))

    print("frames=%d written=%d skipped=%d bad_boxes=%d%s"
          % (len(res), written, skipped_frames, bad_boxes, " (dry-run)" if a.dry_run else ""))
    return 0 if skipped_frames == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
