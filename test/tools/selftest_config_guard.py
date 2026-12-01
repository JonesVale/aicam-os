"""test/tools/selftest_config_guard.py —— 真实权重进门前的那道核对

形状对不上的模型能加载、能出数、结论全错且不报错——这比直接崩掉危险得多。
这里用一个 d=8 / 2 层 / patch=4 / 8×8 的合成权重，把 config 与权重的交叉核对
逐条钉住：该拒的必须拒，拒绝信息要指出是哪个字段。

用法：python3 test/tools/selftest_config_guard.py
"""

import json
import os
import struct
import subprocess
import sys
import tempfile

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.join(HERE, "..", "..", "tools")
sys.path.insert(0, TOOLS)

import clip_to_aicw  # noqa: E402

D, HEADS, LAYERS, P, IMG, MLP, EPS = 8, 2, 2, 4, 8, 12, 1e-5
SEQ = (IMG // P) ** 2 + 1

fails = []


def check(name, cond, detail=""):
    if cond:
        print("  [OK]   %s" % name)
    else:
        fails.append(name)
        print("  [FAIL] %s %s" % (name, detail))


def expect_error(name, fn, needle):
    try:
        fn()
    except Exception as exc:  # noqa: BLE001 —— 这里要的就是"任何异常都算拒绝"
        check(name, needle in str(exc), "拒绝原因: %s" % exc)
        return
    check(name, False, "应当被拒绝，但通过了")


def write_safetensors(path, tensors):
    header = {}
    blobs = []
    off = 0
    for name, arr in tensors.items():
        arr = np.ascontiguousarray(arr, dtype=np.float32)
        n = arr.nbytes
        header[name] = {"dtype": "F32", "shape": list(arr.shape), "data_offsets": [off, off + n]}
        blobs.append(arr.tobytes())
        off += n
    blob = b"".join(blobs)
    hjson = json.dumps(header).encode("utf-8")
    with open(path, "wb") as fh:
        fh.write(struct.pack("<Q", len(hjson)))
        fh.write(hjson)
        fh.write(blob)


def make_weights(seed=7):
    rng = np.random.default_rng(seed)
    sd = {
        "vision_model.embeddings.class_embedding": rng.normal(size=D),
        "vision_model.embeddings.patch_embedding.weight": rng.normal(size=(D, 3, P, P)),
        "vision_model.embeddings.position_embedding.weight": rng.normal(size=(SEQ, D)),
        "vision_model.pre_layrnorm.weight": np.ones(D),
        "vision_model.pre_layrnorm.bias": np.zeros(D),
        "vision_model.post_layernorm.weight": np.ones(D),
        "vision_model.post_layernorm.bias": np.zeros(D),
    }
    for i in range(LAYERS):
        b = "vision_model.encoder.layers.%d." % i
        for q in ("q", "k", "v"):
            sd[b + "self_attn.%s_proj.weight" % q] = rng.normal(size=(D, D))
            sd[b + "self_attn.%s_proj.bias" % q] = rng.normal(size=D)
        sd[b + "self_attn.out_proj.weight"] = rng.normal(size=(D, D))
        sd[b + "self_attn.out_proj.bias"] = rng.normal(size=D)
        for ln in ("layer_norm1", "layer_norm2"):
            sd[b + ln + ".weight"] = np.ones(D)
            sd[b + ln + ".bias"] = np.zeros(D)
        sd[b + "mlp.fc1.weight"] = rng.normal(size=(MLP, D))
        sd[b + "mlp.fc1.bias"] = rng.normal(size=MLP)
        sd[b + "mlp.fc2.weight"] = rng.normal(size=(D, MLP))
        sd[b + "mlp.fc2.bias"] = rng.normal(size=D)
    return sd


def good_config():
    return {
        "vision_config": {
            "hidden_size": D,
            "num_attention_heads": HEADS,
            "num_hidden_layers": LAYERS,
            "patch_size": P,
            "image_size": IMG,
            "num_channels": 3,
        }
    }


def main():
    tmp = tempfile.mkdtemp(prefix="aicam_cfg_")
    src = os.path.join(tmp, "model.safetensors")
    dst = os.path.join(tmp, "model.aicw")
    write_safetensors(src, make_weights())
    sd = clip_to_aicw.read_safetensors(src)

    print("--- 正向：config 与权重一致")
    size, entries = clip_to_aicw.convert(src, dst, config=good_config())
    check("转换产出容器", size > 0)
    cfg = dict(entries)["config"]
    check("config 条目由 config.json 决定 heads",
          [int(x) for x in cfg[:5]] == [P, D, HEADS, MLP, LAYERS], repr(cfg[:5]))
    check("图像尺寸与 patch 相符", int(cfg[5]) == IMG and int(cfg[6]) == IMG)

    print("--- 反向：任一字段不符都必须拒")
    cfg_bad = good_config()
    cfg_bad["vision_config"]["hidden_size"] = D * 2
    expect_error("hidden_size 不符", lambda: clip_to_aicw.convert(src, dst, config=cfg_bad),
                 "hidden_size")

    cfg_bad = good_config()
    cfg_bad["vision_config"]["num_attention_heads"] = 3
    expect_error("头数不能整除 d", lambda: clip_to_aicw.convert(src, dst, config=cfg_bad),
                 "整除")

    cfg_bad = good_config()
    cfg_bad["vision_config"]["num_hidden_layers"] = LAYERS + 1
    expect_error("层数不符", lambda: clip_to_aicw.convert(src, dst, config=cfg_bad), "层数")

    cfg_bad = good_config()
    cfg_bad["vision_config"]["patch_size"] = 2
    expect_error("patch_size 不符", lambda: clip_to_aicw.convert(src, dst, config=cfg_bad),
                 "patch_size")

    cfg_bad = good_config()
    cfg_bad["vision_config"]["image_size"] = IMG * 2
    expect_error("image_size 与位置编码不符",
                 lambda: clip_to_aicw.convert(src, dst, config=cfg_bad), "位置编码")

    cfg_bad = good_config()
    cfg_bad["vision_config"]["num_channels"] = 1
    expect_error("num_channels 不符", lambda: clip_to_aicw.convert(src, dst, config=cfg_bad),
                 "num_channels")

    cfg_bad = good_config()
    cfg_bad["vision_config"]["image_size"] = [IMG, IMG * 2]
    expect_error("非方形 image_size 暂不支持",
                 lambda: clip_to_aicw.convert(src, dst, config=cfg_bad), "非方形")

    print("--- 命令行与 config 冲突")
    cfg_path = os.path.join(tmp, "config.json")
    with open(cfg_path, "w", encoding="utf-8") as fh:
        json.dump(good_config(), fh)
    expect_error("--heads 与 config 冲突",
                 lambda: clip_to_aicw.convert(src, dst, heads=4, config=cfg_path), "冲突")

    print("--- CLI：--config 可用，冲突返回非零")
    ok = subprocess.run([sys.executable, os.path.join(TOOLS, "clip_to_aicw.py"), src, dst,
                         "--config", cfg_path], capture_output=True, text=True)
    check("CLI --config 成功", ok.returncode == 0, ok.stderr.strip()[-120:])

    bad = subprocess.run([sys.executable, os.path.join(TOOLS, "clip_to_aicw.py"), src, dst,
                          "--config", cfg_path, "--heads", "4"], capture_output=True, text=True)
    check("CLI 冲突返回非零", bad.returncode != 0, "rc=%d" % bad.returncode)

    miss = subprocess.run([sys.executable, os.path.join(TOOLS, "clip_to_aicw.py"), src, dst],
                          capture_output=True, text=True)
    check("CLI 既无 config 也无 heads 时报用法错误", miss.returncode != 0, "rc=%d" % miss.returncode)

    # 未给 config 时仍可按 --heads 走老路（兼容现有脚本）
    size2, _ = clip_to_aicw.convert(src, dst, heads=HEADS)
    check("--heads 老路径仍可用", size2 == size)

    print()
    if fails:
        print("selftest_config_guard: %d 项失败" % len(fails))
        return 1
    print("selftest_config_guard: all green")
    return 0


if __name__ == "__main__":
    sys.exit(main())
