#!/usr/bin/env python3
"""tools/dist_pack.py —— 打离线安装包（C-08）+ 干净机器三步跑通（C-06）

    python3 tools/dist_pack.py --out dist --version 3.0.0

产物是一个自足的 tar.gz，解包后**不需要外网、不需要 Python 环境变量**就能验完整条链：

    tar xzf aicam-os-3.0.0-linux-x86_64.tar.gz
    cd aicam-os-3.0.0 && ./reproduce.sh          # 三步：校验摘要 → 自检 → golden 自验

包里放什么、为什么：

| 内容 | 理由 |
|---|---|
| `bin/aicam` | 单二进制、只依赖 libm；`ldd` 不含 libstdc++/libgomp |
| `data/` | 两帧、权重、模板、规则集、批次清单——够跑通两条通路 |
| `golden/` | 由本次打包时现跑出的记录组集（帧/权重/模板/规则/期望结论五件绑定） |
| `tools/` | `golden_check.py`+`evp_pack.py`（只依赖标准库），解包即能自验 |
| `SHA256SUMS` | 每个文件的全文摘要，`sha256sum -c` 一行验完 |
| `QUICKSTART.md` | 三步怎么跑、每步失败说明什么、不用做什么 |

两条纪律：

1. **可重复构建（除实测耗时外）**：成员顺序固定、mtime 固定为 0、uid/gid 归零、gzip 头不带时间。
   两次打包，除 `golden/packs/*.evp` 里的 `timing.txt`（当次实测的五段耗时）以外逐字节相同——
   这是**故意**的：耗时是测量值，把它"标准化"成常量等于伪造证据。要核对整包，用同一次构建的摘要。
2. **不带构建垃圾**：只挑白名单里的文件，不 tar 整个仓库（`.git`、`build/obj`、`__pycache__`
   都不进包）；打包时若发现白名单文件缺失，直接失败，不生成"看着能用"的包。

运行前提：Linux x86-64、内核支持 AVX2/FMA/F16C、`python3`（≥3.6，仅自验脚本用，判定本身不用）。
不需要 root、不需要外网、不需要 pip。

退出码：0 打包成功；2 输入缺失或打包失败；1 参数问题。
"""
import argparse
import gzip
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TMP_EPOCH = 0

DATA_FILES = ("clip_tiny.aicw", "clip_tiny_template.aicw", "t420.jpg", "t444.jpg",
              "tgray.jpg", "todd.jpg", "other.jpg", "rules_demo.txt", "batch_demo.txt")
TOOL_FILES = ("golden_check.py", "evp_pack.py", "golden_build.py")

QUICKSTART = """# AICam-OS 离线包 · 三步跑通

解包后在本目录执行：

```sh
./reproduce.sh
```

三步各做什么、失败意味着什么：

1. **校验摘要**：`sha256sum -c SHA256SUMS`。失败=包在传输中坏了或被改过，**不要继续**，
   重新取包；这一条比任何自检都先。
2. **自检**：`bin/aicam --selftest` 与 `bin/aicam --verify golden/packs`。
   失败=这台机器的指令集/内核不满足（先看 `/proc/cpuinfo` 有没有 avx2/fma/f16c），
   或包本身不成立（--verify 会点名哪一份、哪个条目）。
3. **golden 自验**：`tools/golden_check.py golden --aicam bin/aicam`。
   失败=重算结果与期望结论不符，先看它点名的那一项（`measured`/`verdict`/`weights.sha256`）；
   **这一步不过，这一批结论就不能交给对方复核**。

不需要做的：不需要联网、不需要 pip、不需要 root；解包目录可读即可运行。
`golden/` 里的期望结论是打包时现跑的，不是手写的——你看到的每个数字都能自己重算。

包内 `golden/packs/*.evp` 的 `timing.txt` 是**打包当次的实测耗时**，所以两次打包的整包摘要
不会相同（除它以外逐字节一致）。要核对整包，请以同一次构建打印的摘要为准。
"""

REPRODUCE = """#!/usr/bin/env bash
# 三步跑通（C-06）：校验摘要 → 自检 → golden 自验。任何一步失败即停，不覆盖失败。
set -eu
cd "$(dirname "$0")"

echo "[1/3] 校验包内摘要"
sha256sum -c SHA256SUMS --quiet

echo "[2/3] 自检：指令集门槛与包结构"
./bin/aicam --selftest >/dev/null
./bin/aicam --verify golden/packs >/dev/null

echo "[3/3] golden 自验：重算结果必须与期望逐项相同"
python3 tools/golden_check.py golden --aicam ./bin/aicam

echo "三步全过：这份包在这台机器上可复现。"
"""


def die(msg, code=2):
    print("[打包失败] " + msg, file=sys.stderr)
    return code


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def build_golden(binary, workdir, weights, template, rules, frames):
    """用刚打好的二进制现跑两帧出包，再组集：包的来源就是这份二进制本身。"""
    packs = os.path.join(workdir, "packs")
    os.makedirs(packs)
    for f in frames:
        rc = subprocess.run([binary, "--rules", rules, weights, f, packs],
                            capture_output=True).returncode
        if rc not in (0, 20, 21):
            raise RuntimeError("出包失败：%s（rc=%d）" % (f, rc))
    golden = os.path.join(workdir, "golden")
    rc = subprocess.run([sys.executable, os.path.join(HERE, "golden_build.py"),
                         "--packs", packs, "--weights", weights, "--template", template,
                         "--rules", rules, "--out", golden, "--name", "offline"],
                        capture_output=True, text=True)
    if rc.returncode != 0:
        raise RuntimeError("组集失败：%s" % rc.stdout.strip())


def main():
    ap = argparse.ArgumentParser(description="打离线安装包")
    ap.add_argument("--out", default="dist")
    ap.add_argument("--version", default="3.0.0")
    ap.add_argument("--binary", default=os.path.join(ROOT, "build/bin/aicam"))
    args = ap.parse_args()

    if not os.path.isfile(args.binary):
        return die("二进制不存在：%s（先 make）" % args.binary, 1)
    data_dir = os.path.join(ROOT, "test/data")
    missing = [f for f in DATA_FILES if not os.path.isfile(os.path.join(data_dir, f))]
    if missing:
        return die("数据文件缺失：%s" % "、".join(missing))
    tools_missing = [f for f in TOOL_FILES if not os.path.isfile(os.path.join(HERE, f))]
    if tools_missing:
        return die("工具脚本缺失：%s" % "、".join(tools_missing))

    name = "aicam-os-%s-linux-x86_64" % args.version
    os.makedirs(args.out, exist_ok=True)

    work = tempfile.mkdtemp(prefix="aicam-dist-")
    try:
        stage = os.path.join(work, name)
        for sub in ("bin", "data", "tools"):
            os.makedirs(os.path.join(stage, sub))
        shutil.copyfile(args.binary, os.path.join(stage, "bin/aicam"))
        os.chmod(os.path.join(stage, "bin/aicam"), 0o755)
        for f in DATA_FILES:
            shutil.copyfile(os.path.join(data_dir, f), os.path.join(stage, "data", f))
        for f in TOOL_FILES:
            shutil.copyfile(os.path.join(HERE, f), os.path.join(stage, "tools", f))
        try:
            build_golden(os.path.join(stage, "bin/aicam"), work,
                         os.path.join(stage, "data/clip_tiny.aicw"),
                         os.path.join(stage, "data/clip_tiny_template.aicw"),
                         os.path.join(stage, "data/rules_demo.txt"),
                         [os.path.join(stage, "data/t420.jpg"),
                          os.path.join(stage, "data/tgray.jpg")])
        except RuntimeError as exc:
            return die(str(exc))
        shutil.move(os.path.join(work, "golden"), os.path.join(stage, "golden"))

        with open(os.path.join(stage, "QUICKSTART.md"), "w", encoding="utf-8") as f:
            f.write(QUICKSTART)
        script = os.path.join(stage, "reproduce.sh")
        with open(script, "w", encoding="utf-8") as f:
            f.write(REPRODUCE)
        os.chmod(script, 0o755)

        # 摘要清单：相对路径、按路径排序，sha256sum -c 直接可用
        sums = []
        for dirpath, dirnames, filenames in os.walk(stage):
            dirnames.sort()
            for fn in sorted(filenames):
                if fn == "SHA256SUMS":
                    continue
                full = os.path.join(dirpath, fn)
                rel = os.path.relpath(full, stage)
                sums.append("%s  %s" % (sha256_file(full), rel))
        with open(os.path.join(stage, "SHA256SUMS"), "w", encoding="utf-8") as f:
            f.write("\n".join(sums) + "\n")

        out_path = os.path.join(args.out, name + ".tar.gz")
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w", format=tarfile.GNU_FORMAT) as tar:
            for dirpath, dirnames, filenames in os.walk(stage):
                dirnames.sort()
                for fn in sorted(filenames) + ["."]:
                    full = os.path.join(dirpath, fn)
                    if fn == ".":
                        if dirpath == stage:
                            continue
                        full = dirpath
                    elif not os.path.isfile(full):
                        continue
                    rel = os.path.relpath(full, work)
                    info = tar.gettarinfo(full, arcname=rel)
                    info.mtime = TMP_EPOCH
                    info.uid = info.gid = 0
                    info.uname = info.gname = ""
                    if os.path.isfile(full):
                        with open(full, "rb") as fp:
                            tar.addfile(info, fp)
                    else:
                        tar.addfile(info)
        with open(out_path, "wb") as f:
            with gzip.GzipFile(fileobj=f, mode="wb", mtime=TMP_EPOCH, compresslevel=9) as gz:
                gz.write(buf.getvalue())

        size = os.path.getsize(out_path)
        print("离线包 : %s（%.1f KB，%d 个文件）" % (out_path, size / 1024.0, len(sums)))
        print("整包摘要: %s" % sha256_file(out_path))
        print("三步复现: tar xzf %s && cd %s && ./reproduce.sh" %
              (os.path.basename(out_path), name))
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
