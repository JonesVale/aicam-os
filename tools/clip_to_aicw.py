"""safetensors / CLIP state_dict → AICW 容器。

为什么不用 torch：只读文件头 + 裸字节就够，装 torch 会让"到底加载了什么"更难讲清。
自持一个最小读取器，格式在官方文档里有明确定义：

  [8 字节 header 长度 N][N 字节 JSON 头][数据区]
  JSON 形如 {"tensor_name": {"dtype":"F32","shape":[..],"data_offsets":[b,e]}, ...}

CLIP ViT 的名字映射（HF transformers 的键名）：
  vision_model.embeddings.class_embedding           → cls
  vision_model.embeddings.patch_embedding.weight     → patch.weight   [d,3,P,P] → [d,3·P·P]
  vision_model.embeddings.position_embedding.weight  → pos            [seq,d]
  vision_model.pre_layrnorm.{weight,bias}            → ln_pre.*       （注意官方键名里 layr 的拼写）
  vision_model.encoder.layers.{i}.layer_norm1.*      → blocks.{i}.ln1.*
  vision_model.encoder.layers.{i}.layer_norm2.*      → blocks.{i}.ln2.*
  ...self_attn.{q,k,v}_proj.{weight,bias}            → blocks.{i}.qkv.*（三份按行拼起来）
  ...self_attn.out_proj.{weight,bias}                → blocks.{i}.proj.*
  ...mlp.fc1.{weight,bias} / mlp.fc2.{weight,bias}   → blocks.{i}.fc1.* / fc2.*
  vision_model.post_layernorm.{weight,bias}          → ln_post.*

拼 QKV 的方向：q/k/v 的 weight 都是 [d_out][d_in]，直接按行 concat 得到 [3d][d]，
与 C 侧"一次 linear 出 3d"的口径一致；顺序必须 q,k,v，换了顺序不会报错但结果全错，
所以这里写死顺序并在测试里用可区分的数据验证。
"""
import json
import struct

import numpy as np

DTYPES = {
    "F32": (np.dtype("<f4"), 4),
    "F16": (np.dtype("<f2"), 2),
    "BF16": (np.dtype("<u2"), 2),
    "I64": (np.dtype("<i8"), 8),
}


def read_safetensors(path):
    with open(path, "rb") as f:
        raw = f.read()
    n = struct.unpack("<Q", raw[:8])[0]
    header = json.loads(raw[8:8 + n].decode("utf-8"))
    base = 8 + n
    out = {}
    for name, info in header.items():
        if name == "__metadata__":
            continue
        dt, size = DTYPES[info["dtype"]]
        b, e = info["data_offsets"]
        if e - b != int(np.prod(info["shape"])) * size:
            raise ValueError("%s: offsets 与 shape 不符" % name)
        buf = np.frombuffer(raw, dtype=dt, count=(e - b) // size, offset=base + b)
        if info["dtype"] == "BF16":
            # bf16 = 高 16 位截断的 f32
            arr = (buf.astype(np.uint32) << 16).view(np.float32)
        else:
            arr = buf.astype(np.float32 if dt.itemsize == 4 else np.float16)
        out[name] = arr.reshape(info["shape"])
    return out


def _need(d, key):
    if key not in d:
        raise KeyError("缺少键: %s" % key)
    return d[key]


def clip_vit_to_entries(sd, prefix="vision_model.", heads=None, image_size=None, eps=1e-5):
    """把 CLIP 的 vision_model 权重映射成容器条目（canonical 名字）。"""
    emb = prefix + "embeddings."
    cls = _need(sd, emb + "class_embedding").reshape(-1)
    patch = _need(sd, emb + "patch_embedding.weight")
    d = cls.shape[0]
    if patch.shape[0] != d:
        raise ValueError("patch_embedding 的通道维与 class_embedding 不一致: %r vs %d"
                         % (patch.shape, d))
    p = patch.shape[2]
    if patch.shape != (d, 3, p, p):
        raise ValueError("patch_embedding 形状应为 [d,3,P,P]，实际 %r" % (patch.shape,))
    pos = _need(sd, emb + "position_embedding.weight")
    seq = pos.shape[0]

    # 层号从键里收集，按数字排序（不能按字符串排：10 会排到 2 前面）
    enc = prefix + "encoder.layers."
    layers = sorted({int(k[len(enc):].split(".")[0]) for k in sd if k.startswith(enc)})
    if not layers or layers != list(range(len(layers))):
        raise ValueError("encoder 层号不连续: %r" % (layers,))

    mlp = _need(sd, "%s%d.mlp.fc1.weight" % (enc, 0)).shape[0]
    if heads is None:
        # 不做"猜一个"：头数不进权重，猜错不报错但结果错，所以要求显式给
        raise ValueError("heads 必须显式给出（头数无法从权重形状推断）")
    if image_size is None:
        tokens = seq - 1
        g = int(round(tokens ** 0.5))
        if g * g != tokens:
            raise ValueError("位置编码的 token 数不是平方数，需要显式 --image-size")
        image_size = g * p

    entries = [("config", np.array([p, d, heads, mlp, len(layers), image_size, image_size, eps],
                                   dtype=np.float32))]
    entries.append(("cls", cls.astype(np.float32)))
    entries.append(("patch.weight", patch.reshape(d, -1).astype(np.float32)))
    entries.append(("patch.bias", np.zeros(d, dtype=np.float32)))
    entries.append(("pos", pos.astype(np.float32)))
    entries.append(("ln_pre.weight", _need(sd, prefix + "pre_layrnorm.weight").astype(np.float32)))
    entries.append(("ln_pre.bias", _need(sd, prefix + "pre_layrnorm.bias").astype(np.float32)))
    entries.append(("ln_post.weight", _need(sd, prefix + "post_layernorm.weight").astype(np.float32)))
    entries.append(("ln_post.bias", _need(sd, prefix + "post_layernorm.bias").astype(np.float32)))

    for i in layers:
        b = "%s%d." % (enc, i)
        q = _need(sd, b + "self_attn.q_proj.weight")
        k = _need(sd, b + "self_attn.k_proj.weight")
        v = _need(sd, b + "self_attn.v_proj.weight")
        qb = _need(sd, b + "self_attn.q_proj.bias")
        kb = _need(sd, b + "self_attn.k_proj.bias")
        vb = _need(sd, b + "self_attn.v_proj.bias")
        entries.append(("blocks.%d.qkv.weight" % i,
                        np.concatenate([q, k, v], axis=0).astype(np.float32)))
        entries.append(("blocks.%d.qkv.bias" % i,
                        np.concatenate([qb, kb, vb], axis=0).astype(np.float32)))
        entries.append(("blocks.%d.proj.weight" % i,
                        _need(sd, b + "self_attn.out_proj.weight").astype(np.float32)))
        entries.append(("blocks.%d.proj.bias" % i,
                        _need(sd, b + "self_attn.out_proj.bias").astype(np.float32)))
        entries.append(("blocks.%d.ln1.weight" % i,
                        _need(sd, b + "layer_norm1.weight").astype(np.float32)))
        entries.append(("blocks.%d.ln1.bias" % i,
                        _need(sd, b + "layer_norm1.bias").astype(np.float32)))
        entries.append(("blocks.%d.ln2.weight" % i,
                        _need(sd, b + "layer_norm2.weight").astype(np.float32)))
        entries.append(("blocks.%d.ln2.bias" % i,
                        _need(sd, b + "layer_norm2.bias").astype(np.float32)))
        entries.append(("blocks.%d.fc1.weight" % i,
                        _need(sd, b + "mlp.fc1.weight").astype(np.float32)))
        entries.append(("blocks.%d.fc1.bias" % i,
                        _need(sd, b + "mlp.fc1.bias").astype(np.float32)))
        entries.append(("blocks.%d.fc2.weight" % i,
                        _need(sd, b + "mlp.fc2.weight").astype(np.float32)))
        entries.append(("blocks.%d.fc2.bias" % i,
                        _need(sd, b + "mlp.fc2.bias").astype(np.float32)))
    return entries


def _normalize_config(cfg):
    """把 HF 的 CLIPConfig（vision_config 嵌套）或裸 vision_config 统一成扁平字段。"""
    v = cfg.get("vision_config", cfg)
    out = {
        "hidden_size": v.get("hidden_size"),
        "num_attention_heads": v.get("num_attention_heads"),
        "num_hidden_layers": v.get("num_hidden_layers"),
        "patch_size": v.get("patch_size"),
        "image_size": v.get("image_size"),
        "num_channels": v.get("num_channels", 3),
    }
    for k in ("hidden_size", "num_attention_heads", "num_hidden_layers", "patch_size", "image_size"):
        if out[k] is None:
            raise ValueError("config 缺少 vision_config.%s" % k)
    return out


def read_hf_config(path):
    """读 HF 的 config.json，取 vision 那一层。

    头数不在权重里，只在 config 里；人工敲 --heads 敲错不会报错，只会让注意力
    的切分悄悄错位。所以宁可从 config 读，再用权重形状反向核对。
    """
    with open(path, encoding="utf-8") as fh:
        return _normalize_config(json.load(fh))


def _square_image(cfg_image):
    if isinstance(cfg_image, (list, tuple)):
        if len(cfg_image) != 2:
            raise ValueError("image_size 应是整数或 [h,w]，实际 %r" % (cfg_image,))
        if cfg_image[0] != cfg_image[1]:
            # C 侧结构里有 h/w 两个字段，但转换器与模板、证据口径都按方形验证过，
            # 未验证的组合不放进"能跑"的范围。
            raise ValueError("暂不支持非方形 image_size: %r" % (cfg_image,))
        return int(cfg_image[0])
    return int(cfg_image)


def check_against_config(sd, cfg, prefix="vision_model."):
    """用 config 核对权重，再用权重核对 config——两边任一不符都报错。

    这是真实权重进门前最值得做的一件事：形状对不上的模型能加载、能出数、
    结论全错且不报错，比直接崩掉危险得多。
    """
    emb = prefix + "embeddings."
    d = _need(sd, emb + "class_embedding").reshape(-1).shape[0]
    patch = _need(sd, emb + "patch_embedding.weight")
    if cfg["hidden_size"] != d:
        raise ValueError("config hidden_size=%d 与权重 d=%d 不一致" % (cfg["hidden_size"], d))
    if patch.shape[1] != cfg["num_channels"]:
        raise ValueError("patch_embedding 通道维=%d 与 config num_channels=%d 不一致"
                         % (patch.shape[1], cfg["num_channels"]))
    if patch.shape[2] != cfg["patch_size"]:
        raise ValueError("patch_embedding 的 P=%d 与 config patch_size=%d 不一致"
                         % (patch.shape[2], cfg["patch_size"]))
    heads = int(cfg["num_attention_heads"])
    if heads <= 0 or d % heads != 0:
        raise ValueError("num_attention_heads=%d 不能整除 d=%d" % (heads, d))
    enc = prefix + "encoder.layers."
    layers = sorted({int(k[len(enc):].split(".")[0]) for k in sd if k.startswith(enc)})
    if len(layers) != cfg["num_hidden_layers"]:
        raise ValueError("config num_hidden_layers=%d 与权重层数=%d 不一致"
                         % (cfg["num_hidden_layers"], len(layers)))
    img = _square_image(cfg["image_size"])
    if img % patch.shape[2] != 0:
        raise ValueError("image_size=%d 不能被 patch_size=%d 整除" % (img, patch.shape[2]))
    seq = _need(sd, emb + "position_embedding.weight").shape[0]
    if seq != (img // patch.shape[2]) ** 2 + 1:
        raise ValueError("位置编码 token 数=%d 与 image_size/patch 推出的 %d 不一致"
                         % (seq, (img // patch.shape[2]) ** 2 + 1))
    return heads, img


def convert(src, dst, heads=None, image_size=None, prefix="vision_model.", config=None):
    import aicw_pack

    sd = read_safetensors(src)
    if config is not None:
        cfg = read_hf_config(config) if isinstance(config, str) else _normalize_config(config)
        cfg_heads, cfg_img = check_against_config(sd, cfg, prefix)
        if heads is not None and heads != cfg_heads:
            raise ValueError("命令行 --heads=%d 与 config 的 %d 冲突" % (heads, cfg_heads))
        if image_size is not None and image_size != cfg_img:
            raise ValueError("命令行 --image-size=%d 与 config 的 %d 冲突" % (image_size, cfg_img))
        heads = cfg_heads
        image_size = cfg_img
    entries = clip_vit_to_entries(sd, prefix=prefix, heads=heads, image_size=image_size)
    size = aicw_pack.write_aicw(dst, entries)
    return size, entries


if __name__ == "__main__":
    import argparse

    ap = argparse.ArgumentParser(description="safetensors(CLIP ViT) → AICW")
    ap.add_argument("src")
    ap.add_argument("dst")
    ap.add_argument("--heads", type=int, default=None,
                    help="注意力头数；给了 --config 时从 config 读，且与之冲突即报错")
    ap.add_argument("--config", default=None, help="HF 的 config.json；推荐给，可自动核对形状")
    ap.add_argument("--image-size", type=int, default=None, help="默认按位置编码 token 数推断")
    ap.add_argument("--prefix", default="vision_model.")
    a = ap.parse_args()
    if a.heads is None and a.config is None:
        ap.error("需要 --config（推荐）或 --heads")
    size, entries = convert(a.src, a.dst, a.heads, a.image_size, a.prefix, a.config)
    cfg_entry = dict(entries)["config"]
    vals = [int(x) for x in cfg_entry[:7]]
    print("wrote %s: %d bytes, %d entries" % (a.dst, size, len(entries)))
    print("config      : patch=%d d=%d heads=%d mlp=%d layers=%d size=%dx%d" % tuple(vals))

