#!/usr/bin/env bash
# tools/regress.sh —— 数值一致回归（A-12）
#
# 能自动跑的部分：
#   1) 单元测试全绿（make check）；
#   2) 同一批帧跑两遍，判定记录逐字节相同（确定性）；
#   3) 单帧路径 --rules 与批量路径 --batch 对同一帧给出同一份记录（通路一致）；
#   4) 真实权重入口：safetensors→AICW 转换与 C 侧对拍、config 交叉核对；
#   5) 对拍引擎：同包一致、只改阈值时归因到规则；
#   5b–5t) ROI、规则自带 ROI、组数上限、规则包、批次包、轻包、目录校验、对账、GEMM 基准、
#          权重/环境/耗时进包（B-05/B-06/B-07）、包目录滚动（B-08）、盲测工具面（B-14）、
#          批对批对拍（C-03）、golden 组集与自验（C-01/C-02）、三套报告（C-04/C-05）、
#          离线包三步复现（C-08/C-06）、推送出口与补投（D-01）、服务化与长稳观察（D-03/D-05）；
#   6) 纪律门禁：判定路径不读时间/环境/随机源、浮点语义未被关掉、指令集只在 kernel；
#   7) 试点报告：一批记录能生成可评审报告，且报告里的复算命令真的跑得出来；
#   8) 浸泡：同一进程重复整批，内存增量在阈值内（A-12 第三条门禁的短版）。
#
# 还差的两条要等真实权重：200 帧结论与参考实现完全一致、单帧 P95 ≤ 2.5s。
# 这两个门槛的结构已经在这里（打印 P50/P95、留出 ref 对比的位置），
# 权重到位后同一个脚本即成为提交门禁，不需要另写一套。
#
set -u
cd "$(dirname "$0")/.." || exit 9

AIC=build/bin/aicam
W=test/data/clip_tiny.aicw
RULES=test/data/rules_demo.txt
LIST=test/data/batch_demo.txt
TMP=$(mktemp -d)
fail=0

ok()   { printf '  [OK]   %s\n' "$1"; }
bad()  { printf '  [FAIL] %s\n' "$1"; fail=$((fail + 1)); }

echo "--- 1) 单元测试"
if make check >"$TMP/check.log" 2>&1; then
  ok "make check 全绿（$(grep -c 'checks, 0 failed' "$TMP/check.log") 个测试二进制）"
else
  bad "make check 失败，见 $TMP/check.log"
fi

echo "--- 2) 确定性：同一批跑两遍"
"$AIC" --batch "$RULES" "$W" "$LIST" "$TMP/a.jsonl" 2>"$TMP/a.err"
rc_a=$?
"$AIC" --batch "$RULES" "$W" "$LIST" "$TMP/b.jsonl" 2>"$TMP/b.err"
if cmp -s "$TMP/a.jsonl" "$TMP/b.jsonl"; then
  ok "两次判定记录逐字节相同（$(wc -l < "$TMP/a.jsonl") 行）"
else
  bad "两次判定记录不一致"
fi
if [ "$rc_a" -eq 20 ]; then
  ok "有 NG 时退出码为 20（与 --judge 口径一致）"
else
  bad "退出码异常：$rc_a（期望 20）"
fi

echo "--- 3) 通路一致：单帧 --rules vs 批量 --batch"
"$AIC" --rules "$RULES" "$W" test/data/t420.jpg >"$TMP/single.jsonl" 2>/dev/null \
  || bad "--rules 单帧调用失败"
head -2 "$TMP/a.jsonl" >"$TMP/batch_first.jsonl"
if cmp -s "$TMP/single.jsonl" "$TMP/batch_first.jsonl"; then
  ok "同一帧的单帧记录与批次首帧记录逐字节相同"
else
  bad "单帧与批次记录不一致（同一条管线却给出两份记录，说明有隐藏状态）"
fi

echo "--- 4) 真实权重入口：转换器与 config 核对"
if command -v python3 >/dev/null 2>&1; then
  if python3 test/tools/selftest_clip_convert.py >"$TMP/convert.log" 2>&1; then
    ok "CLIP→AICW 与 C 侧前向对拍通过（$(grep -o 'max|diff|=[0-9.e+-]*' "$TMP/convert.log" | tail -1)）"
  else
    bad "CLIP→AICW 自测失败，见 $TMP/convert.log"
  fi
  if python3 test/tools/selftest_config_guard.py >"$TMP/cfg.log" 2>&1; then
    ok "config.json 与权重交叉核对通过（该拒的都拒了）"
  else
    bad "config 核对自测失败，见 $TMP/cfg.log"
  fi
else
  echo "  [SKIP] 无 python3，跳过权重入口自测"
fi

echo "--- 5) 对拍：同包一致 vs 改阈值后归因到规则"
"$AIC" --judge "$W" test/data/clip_tiny_template.aicw test/data/other.jpg cosine 0.9 4.2 \
  "$TMP/p1.evp" >/dev/null 2>&1
"$AIC" --judge "$W" test/data/clip_tiny_template.aicw test/data/other.jpg cosine 0.00004 4.2 \
  "$TMP/p2.evp" >/dev/null 2>&1
"$AIC" --diff "$TMP/p1.evp" "$TMP/p1.evp" >"$TMP/d1.txt" 2>&1
if [ $? -eq 0 ] && grep -q "逐项一致" "$TMP/d1.txt"; then
  ok "同一个包对拍自己：逐项一致、退出码 0"
else
  bad "自比对未通过，见 $TMP/d1.txt"
fi
"$AIC" --diff "$TMP/p1.evp" "$TMP/p2.evp" >"$TMP/d2.txt" 2>&1
rc_d=$?
if [ "$rc_d" -eq 31 ] && grep -q "规则（阈值/条款）" "$TMP/d2.txt"; then
  ok "只改阈值：归因到「规则」阶段、退出码 31"
else
  bad "归因失败或退出码异常：$rc_d，见 $TMP/d2.txt"
fi

echo "--- 5b) ROI：全帧等价整帧、半帧归因到采集/裁切"
"$AIC" --judge "$W" test/data/clip_tiny_template.aicw test/data/other.jpg cosine 0.9 4.2 \
  "$TMP/r_full.evp" --roi=0,0,1,1 >/dev/null 2>&1
if "$AIC" --diff "$TMP/p1.evp" "$TMP/r_full.evp" >"$TMP/r_full.txt" 2>&1 \
   && grep -q "逐项一致" "$TMP/r_full.txt"; then
  ok "全帧 ROI 与不加 ROI 逐项一致（同一帧不该有两种身份）"
else
  bad "全帧 ROI 与无 ROI 不一致，见 $TMP/r_full.txt"
fi
"$AIC" --judge "$W" test/data/clip_tiny_template.aicw test/data/other.jpg cosine 0.9 4.2 \
  "$TMP/r_half.evp" --roi=0,0,0.5,1 >/dev/null 2>&1
"$AIC" --diff "$TMP/p1.evp" "$TMP/r_half.evp" >"$TMP/r_half.txt" 2>&1
rc_r=$?
if [ "$rc_r" -eq 31 ] && grep -q "采集/裁切" "$TMP/r_half.txt"; then
  ok "只改 ROI：归因到「采集/裁切」阶段（不去查模型）"
else
  bad "ROI 归因失败或退出码异常：$rc_r，见 $TMP/r_half.txt"
fi
"$AIC" --judge "$W" test/data/clip_tiny_template.aicw test/data/other.jpg cosine 0.9 4.2 \
  --roi=0.5,0.5,0.6,0.4 >"$TMP/r_bad.txt" 2>&1
if [ $? -eq 1 ]; then
  ok "越界 ROI 被拒（不静默裁成别的区域）"
else
  bad "越界 ROI 未被拒绝，见 $TMP/r_bad.txt"
fi

echo "--- 5c) 规则自带 ROI：单帧与批次同口径，且量值随区域变"
RR=test/data/rules_roi_demo.txt
"$AIC" --rules "$RR" "$W" test/data/other.jpg >"$TMP/rr_single.jsonl" 2>"$TMP/rr.err"
"$AIC" --batch "$RR" "$W" test/data/roi_one.txt "$TMP/rr_batch.jsonl" >/dev/null 2>&1
if cmp -s "$TMP/rr_single.jsonl" "$TMP/rr_batch.jsonl"; then
  ok "带 ROI 的规则：单帧 --rules 与 --batch 记录逐字节相同"
else
  bad "带 ROI 的规则：单帧与批次记录不一致"
fi
if grep -q '"roi":"0,0,0.5,1"' "$TMP/rr_single.jsonl" \
   && grep -q '"rule_id":"R-4.3.1-full"' "$TMP/rr_single.jsonl"; then
  ok "记录里带上了该条款的区域（整帧条目则不写 roi）"
else
  bad "ROI 未被写入判定记录，见 $TMP/rr_single.jsonl"
fi
# 同区域的两条必须给出同一量值（共用一次前向），不同区域的量值必须不同
"$AIC" --rules "$RR" "$W" test/data/other.jpg >"$TMP/rr2.jsonl" 2>/dev/null
python3 - "$TMP/rr2.jsonl" <<'PY' 2>"$TMP/rrchk.err"
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1], encoding="utf-8") if l.strip()]
by = {r["rule_id"]: r["measured"] for r in rows}
ok = True
if by.get("R-4.3.2-left") != by.get("R-4.3.3-left2"):
    print("同区域两条量值不同"); ok = False
if by.get("R-4.3.1-full") == by.get("R-4.3.2-left"):
    print("不同区域量值相同"); ok = False
sys.exit(0 if ok else 1)
PY
if [ $? -eq 0 ]; then
  ok "同区域共用一次前向、不同区域量值不同"
else
  bad "规则 ROI 的量值关系不对，见 $TMP/rrchk.err"
fi

echo "--- 5d) ROI 组数上限：先拒绝，不留半份输出"
mkdir -p "$TMP/cap"
cp test/data/clip_tiny_template.aicw "$TMP/cap/"
python3 - "$TMP/cap/r.txt" <<'PY'
import sys
lines = ["standard CAP"]
for i in range(9):
    lines.append("R-%d l2 0.002000 clip_tiny_template.aicw 4.3.%d roi=0,0,%.3f,1" % (i, i, 0.1 + i * 0.02))
open(sys.argv[1], "w", encoding="utf-8").write("\n".join(lines) + "\n")
PY
if "$AIC" --rules "$TMP/cap/r.txt" "$W" test/data/other.jpg >"$TMP/cap/out.jsonl" 2>"$TMP/cap/err.txt"; then
  rc=0
else
  rc=$?
fi
if [ "$rc" -eq 1 ] && [ ! -s "$TMP/cap/out.jsonl" ] && grep -q "不同 ROI" "$TMP/cap/err.txt"; then
  ok "9 个不同 ROI 被当场拒绝（rc=1，无半份输出）"
else
  bad "ROI 组数上限没拦住（rc=$rc），见 $TMP/cap/err.txt"
fi

echo "--- 5e) 规则模式出证据包：每条条款一份，能验能复现"
mkdir -p "$TMP/pk"
if "$AIC" --rules "$RR" "$W" test/data/other.jpg "$TMP/pk" >"$TMP/pk.jsonl" 2>"$TMP/pk.err"; then
  pk_rc=0
else
  pk_rc=$?
fi
n_evp=$(ls -1 "$TMP/pk"/*.evp 2>/dev/null | wc -l)
if [ "$pk_rc" -eq 20 ] && [ "$n_evp" -eq 3 ]; then
  ok "3 条条款各出一份证据包（rc=20 与记录结论一致）"
else
  bad "证据包数或退出码不对（rc=$pk_rc，包数 $n_evp）"
fi
bad_pk=0
for p in "$TMP/pk"/*.evp; do
  "$AIC" --verify "$p" >/dev/null 2>&1 || bad_pk=$((bad_pk + 1))
done
if [ "$bad_pk" -eq 0 ]; then
  ok "每份包都通过离线校验（逐条摘要 + manifest）"
else
  bad "$bad_pk 份包没通过离线校验"
fi
first_pk=$(ls -1 "$TMP/pk"/*.evp 2>/dev/null | head -1)
if [ -n "$first_pk" ] && "$AIC" --replay "$first_pk" "$W" test/data/clip_tiny_template.aicw \
     >"$TMP/pk_rep.txt" 2>&1; then
  if grep -q "\[OK\] measured" "$TMP/pk_rep.txt"; then
    ok "从包里重算的 measured 与记录一致（换人、换机器可复核这条条款）"
  else
    bad "重算与记录不一致，见 $TMP/pk_rep.txt"
  fi
else
  bad "证据包复现失败，见 $TMP/pk_rep.txt"
fi

echo "--- 5f) 批次只对 NG 出包：包数与 NG 记录数一致，且都能验"
mkdir -p "$TMP/bpk"
if "$AIC" --batch "$RULES" "$W" "$LIST" "$TMP/bpk.jsonl" "$TMP/bpk" >/dev/null 2>"$TMP/bpk.err"; then
  bpk_rc=0
else
  bpk_rc=$?
fi
ng_n=$(grep -o '"verdict":"NG"' "$TMP/bpk.jsonl" | wc -l)
evp_n=$(ls -1 "$TMP/bpk"/*.evp 2>/dev/null | wc -l)
if [ "$bpk_rc" -eq 20 ] && [ "$ng_n" -gt 0 ] && [ "$ng_n" -eq "$evp_n" ]; then
  ok "NG 记录 $ng_n 条 = 证据包 $evp_n 份（不给 OK 帧白写包）"
else
  bad "包数与 NG 不符（rc=$bpk_rc，NG $ng_n，包 $evp_n）"
fi
bad_bpk=0
for p in "$TMP/bpk"/*.evp; do
  "$AIC" --verify "$p" >/dev/null 2>&1 || bad_bpk=$((bad_bpk + 1))
done
if [ "$bad_bpk" -eq 0 ]; then
  ok "批次出的包全部通过离线校验"
else
  bad "$bad_bpk 份批次包没通过校验"
fi

echo "--- 5g) 轻包（--pack-light）：能验、不能重跑前向，且明说"
"$AIC" --judge "$W" test/data/clip_tiny_template.aicw test/data/other.jpg l2 0.002 4.3 \
  "$TMP/light.evp" --pack-light >/dev/null 2>&1
"$AIC" --judge "$W" test/data/clip_tiny_template.aicw test/data/other.jpg l2 0.002 4.3 \
  "$TMP/full.evp" >/dev/null 2>&1
l_sz=$(wc -c <"$TMP/light.evp")
f_sz=$(wc -c <"$TMP/full.evp")
if [ "$l_sz" -lt "$f_sz" ] && "$AIC" --verify "$TMP/light.evp" >/dev/null 2>&1; then
  ok "轻包比全包小（$l_sz vs $f_sz 字节）且能通过离线校验"
else
  bad "轻包体积或校验不达标（$l_sz vs $f_sz）"
fi
"$AIC" --replay "$TMP/light.evp" "$W" test/data/clip_tiny_template.aicw >"$TMP/lrep.txt" 2>&1
if [ $? -eq 32 ] && grep -q "不能重跑前向" "$TMP/lrep.txt"; then
  ok "轻包被拒于重跑前向（rc=32，并说明原因）"
else
  bad "轻包复现行为不对，见 $TMP/lrep.txt"
fi
if "$AIC" --diff "$TMP/light.evp" "$TMP/light.evp" >"$TMP/ldiff.txt" 2>&1 \
   && grep -q "frame.sha256" "$TMP/ldiff.txt"; then
  ok "两个轻包按 frame.sha256 对拍（不是当它坏了）"
else
  bad "轻包对拍失败，见 $TMP/ldiff.txt"
fi
if ! "$AIC" --diff "$TMP/light.evp" "$TMP/full.evp" >"$TMP/mix.txt" 2>&1 \
   && grep -q "不是同一种包" "$TMP/mix.txt"; then
  ok "轻包与全包混比被点明拒绝（而不是报一句格式错）"
else
  bad "轻包/全包混比提示不对，见 $TMP/mix.txt"
fi
# 轻包 + 现场原帧：核对帧摘要后可以重算；拿错帧必须拒
if "$AIC" --replay "$TMP/light.evp" "$W" test/data/clip_tiny_template.aicw \
     test/data/other.jpg >"$TMP/lrep2.txt" 2>&1 \
   && grep -q "\[OK\] measured" "$TMP/lrep2.txt"; then
  ok "轻包 + 原帧可复现（先过 frame.sha256 核对，再重算前向）"
else
  bad "轻包 + 原帧复现失败，见 $TMP/lrep2.txt"
fi
if ! "$AIC" --replay "$TMP/light.evp" "$W" test/data/clip_tiny_template.aicw \
     test/data/tgray.jpg >"$TMP/lrep3.txt" 2>&1 \
   && grep -q "不是这条记录判过的那一帧" "$TMP/lrep3.txt"; then
  ok "拿错帧被拒（rc=33：宁可不复现，也不给出误导性不一致）"
else
  bad "拿错帧没被拦住，见 $TMP/lrep3.txt"
fi

echo "--- 5h) 递交形态：一个目录里的包逐份通过并汇总（--verify <dir>）"
mkdir -p "$TMP/pdir"
cp "$TMP/full.evp" "$TMP/pdir/one-full.evp"
cp "$TMP/light.evp" "$TMP/pdir/two-light.evp"
if "$AIC" --verify "$TMP/pdir" >"$TMP/vdir.txt" 2>&1 \
   && grep -q "全包 1 / 轻包 1" "$TMP/vdir.txt"; then
  ok "目录校验：逐份通过，且分得清全包与轻包"
else
  bad "目录校验未通过或轻/全分类不对，见 $TMP/vdir.txt"
fi
# 混进一份坏包：只报那一份坏，不许把好包一起判坏，也不许整目录一句"失败"了事
printf 'XX' >"$TMP/pdir/broken.evp"
if ! "$AIC" --verify "$TMP/pdir" >"$TMP/vdir2.txt" 2>&1 \
   && grep -q "BAD            : broken.evp" "$TMP/vdir2.txt" \
   && grep -q "通过 2 / 不通过 1" "$TMP/vdir2.txt"; then
  ok "坏包被单独点名，其余两份仍判通过（不整体连坐）"
else
  bad "坏包定位或汇总不对，见 $TMP/vdir2.txt"
fi

echo "--- 5i) 对账：两份记录 → 分歧清单、分歧率、缺记录（reconcile.py）"
if command -v python3 >/dev/null 2>&1; then
  # 由我们自己的记录造一份"对方结论"：翻一条 NG→OK、删一条、多一条，
  # 三种情况一起验——分歧要进清单、缺记录要单独列出、缺记录不得算进分歧率
  python3 - "$TMP/a.jsonl" "$TMP/theirs.jsonl" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1], encoding="utf-8") if l.strip()]
out = []
flipped = dropped = False
for r in rows:
    if not flipped and r.get("verdict") == "NG":
        r = dict(r, verdict="OK")
        flipped = True
        out.append(r)
        continue
    if not dropped and r.get("verdict") == "OK":
        dropped = True
        continue
    out.append(r)
out.append({"frame_id": "ghost.jpg", "rule_id": "R-4.2.2-l2", "verdict": "OK"})
with open(sys.argv[2], "w", encoding="utf-8") as f:
    for r in out:
        f.write(json.dumps(r, ensure_ascii=False) + "\n")
PY
  python3 tools/reconcile.py --ours "$TMP/a.jsonl" --theirs "$TMP/theirs.jsonl" \
    -o "$TMP/recon.md" --csv "$TMP/recon.csv" >"$TMP/recon.log" 2>&1
  recon_rc=$?
  if [ "$recon_rc" -eq 2 ] && grep -q "我们 NG / 对方 OK" "$TMP/recon.md" \
     && grep -q "只有我们有记录：1 条" "$TMP/recon.md" \
     && grep -q "只有对方有结论：1 条" "$TMP/recon.md"; then
    ok "对账返回 2；分歧进清单、两类缺记录分开列，且未混进分歧率"
  else
    bad "对账结果不对（rc=$recon_rc），见 $TMP/recon.md / $TMP/recon.log"
  fi
  if [ "$(wc -l < "$TMP/recon.csv")" -eq 2 ] && grep -q "我们 NG / 对方 OK" "$TMP/recon.csv"; then
    ok "分歧清单 CSV 只有表头 + 1 行真分歧（缺记录不混进台账）"
  else
    bad "分歧 CSV 行数不对，见 $TMP/recon.csv"
  fi
  # 第三方多数只给"帧"一个结论：必须按口径聚合（任一 NG 即整帧 NG），不能报"同一帧出现多次"
  printf 'frame_id,verdict\ntgray.jpg,OK\nother.jpg,NG\n' >"$TMP/frame.csv"
  python3 tools/reconcile.py --ours "$TMP/a.jsonl" --theirs "$TMP/frame.csv" \
    -o "$TMP/recon2.md" >"$TMP/recon2.log" 2>&1
  recon2_rc=$?
  if [ "$recon2_rc" -eq 2 ] && grep -q "按帧配对" "$TMP/recon2.md" \
     && grep -q "我们 NG / 对方 OK" "$TMP/recon2.md"; then
    ok "按帧对账：多条条款先聚合成整帧结论（tgray 一条 NG 即整帧 NG）"
  else
    bad "按帧对账的聚合口径不对（rc=$recon2_rc），见 $TMP/recon2.md / $TMP/recon2.log"
  fi
  # 分歧行必须挂得上证据包，而且挂出来的命令要真能跑（这是"每条分歧都能复核"的最低要求）
  python3 tools/reconcile.py --ours "$TMP/a.jsonl" --theirs "$TMP/theirs.jsonl" \
    --packs "$TMP/bpk" --rules "$RULES" --frames "$LIST" --weights "$W" \
    -o "$TMP/recon3.md" >"$TMP/recon3.log" 2>&1
  rcmd=$(grep -o 'build/bin/aicam --replay [^|`]*' "$TMP/recon3.md" 2>/dev/null | head -1 | sed 's/ *$//')
  if [ -n "$rcmd" ] && $rcmd >"$TMP/rc3.txt" 2>&1 && grep -q "\[OK\] measured" "$TMP/rc3.txt"; then
    ok "分歧行挂证据包，且给出的 --replay 命令可直接执行、量值一致"
  else
    bad "分歧行的证据包或复现命令不可用：$rcmd"
  fi
  # 包不全时必须点名，而不是悄悄少一列
  mkdir -p "$TMP/nopacks"
  python3 tools/reconcile.py --ours "$TMP/a.jsonl" --theirs "$TMP/theirs.jsonl" \
    --packs "$TMP/nopacks" -o "$TMP/recon4.md" >"$TMP/recon4.log" 2>&1
  if grep -q "条分歧没有对应证据包" "$TMP/recon4.md" && grep -q "缺包" "$TMP/recon4.md"; then
    ok "缺包被点名（不让分歧行只留结论、没有证据）"
  else
    bad "缺包没有被点名，见 $TMP/recon4.md"
  fi
else
  echo "  [SKIP] 无 python3，跳过对账"
fi

echo "--- 5j) AVX2 GEMM 基准：先逐位一致、再比耗时（A-09 判据后半句）"
if "$AIC" --bench-gemm 128 256 512 10 >"$TMP/bench.txt" 2>&1 \
   && grep -q "bit_identical  : yes" "$TMP/bench.txt"; then
  sp=$(grep -o 'speedup        : [0-9.]*x' "$TMP/bench.txt" | head -1 | awk '{print $3}')
  ok "AVX2 与参考实现逐字节相同，实测加速 ${sp:-?}（本机数字，不作跨机承诺）"
else
  bad "GEMM 基准不通过（结果不同或 AVX2 不可用），见 $TMP/bench.txt"
fi

echo "--- 5k) 包里钉住权重、环境与分段耗时（B-05/B-06/B-07）"
"$AIC" --judge "$W" test/data/clip_tiny_template.aicw test/data/other.jpg l2 0.002 4.3 \
  "$TMP/b8.evp" >/dev/null 2>&1
if python3 - "$TMP/b8.evp" <<'PY' 2>"$TMP/b8chk.log"
import struct, sys
b = open(sys.argv[1], "rb").read()
cnt = struct.unpack("<I", b[12:16])[0]
names, js = [], b""
off = 64
for _ in range(cnt):
    name = b[off:off+32].split(b"\x00")[0].decode()
    ln = struct.unpack("<Q", b[off+32:off+40])[0]
    names.append(name)
    if name == "decision.json":
        js = b[off+72:off+72+ln]
    off += 32 + 8 + 32 + ln
need = {"weights.sha256", "env.txt", "timing.txt"}
ok = need <= set(names) and b'"weight_sha256":"' in js
env = timing = b""
off = 64
for _ in range(cnt):
    name = b[off:off+32].split(b"\x00")[0].decode()
    ln = struct.unpack("<Q", b[off+32:off+40])[0]
    data = b[off+72:off+72+ln]
    if name == "env.txt":
        env = data
    if name == "timing.txt":
        timing = data
    off += 32 + 8 + 32 + ln
ok = ok and b"microcode" in env and b"compiler" in env
# 环境块不许带时间/主机名：一条带时间的记录等于自己宣告"这包换机器就复现不了"
ok = ok and b"2026" not in env and b"hostname" not in env
ok = ok and b"forward" in timing and b"decode" in timing
print("names:", " ".join(names))
print("ok" if ok else "bad")
sys.exit(0 if ok else 1)
PY
then
  ok "包内 8 条目齐（含 weights.sha256 / env.txt / timing.txt），记录带权重指纹"
else
  bad "包内条目或记录字段不对，见 $TMP/b8chk.log"
fi
if "$AIC" --replay "$TMP/b8.evp" "$W" test/data/clip_tiny_template.aicw >"$TMP/b8rep.txt" 2>&1 \
   && grep -q "\[OK\] weights.sha256" "$TMP/b8rep.txt" \
   && grep -q "\[OK\] decision.weight" "$TMP/b8rep.txt"; then
  ok "复现逐项比对到权重（包内条目与记录字段两项都真的比过）"
else
  bad "复现没有比对权重（加了一项检查却少一行报告，等于没比），见 $TMP/b8rep.txt"
fi
if python3 - "$W" "$TMP/w_perturbed.aicw" <<'PY' 2>"$TMP/wper.log"
import sys
sys.path.insert(0, "tools")
import numpy as np
import aicw_pack as ap
w = ap.read_aicw(sys.argv[1])
entries = []
for name, arr in w.items():
    a = np.array(arr, dtype=np.float32, copy=True)
    if name == "blocks.1.fc2.weight":
        a.flat[0] += 1e-3
    entries.append((name, a))
ap.write_aicw(sys.argv[2], entries)
PY
then
  "$AIC" --replay "$TMP/b8.evp" "$TMP/w_perturbed.aicw" test/data/clip_tiny_template.aicw \
    >"$TMP/b8rep2.txt" 2>&1
  rc_w=$?
  if [ "$rc_w" -ne 0 ] && grep -q "\[差异\] weights.sha256" "$TMP/b8rep2.txt"; then
    ok "换了一份权重（只多 1e-3）：复现当场点名 weights.sha256 不符（rc=$rc_w）"
  else
    bad "换权重未被权重指纹拦住（rc=$rc_w），见 $TMP/b8rep2.txt"
  fi
else
  echo "  [SKIP] numpy 不可用，跳过权重扰动用例"
fi
if "$AIC" --fingerprint "$W" >"$TMP/fp.txt" 2>&1 && grep -q "weight_sha256" "$TMP/fp.txt" \
   && grep -q "microcode" "$TMP/fp.txt"; then
  ok "--fingerprint 同时给出环境块与权重指纹（装机时一条命令就能留底）"
else
  bad "--fingerprint 输出缺字段，见 $TMP/fp.txt"
fi

echo "--- 5l) 包目录滚动：只删旧的 *.evp，别的文件一个不碰（B-08）"
mkdir -p "$TMP/rot"
for i in 1 2 3 4 5 6; do printf 'xxxx' >"$TMP/rot/f$i.evp"; done
printf 'keep\n' >"$TMP/rot/note.txt"
if "$AIC" --pack-prune "$TMP/rot" --pack-keep 2 >"$TMP/rot.txt" 2>&1 \
   && grep -q "removed        : 4 份" "$TMP/rot.txt" \
   && [ "$(ls -1 "$TMP/rot"/*.evp | wc -l)" -eq 2 ] && [ -f "$TMP/rot/note.txt" ]; then
  ok "keep=2 删掉最旧 4 份，非 evp 文件保留（不拿别人的文件当垃圾）"
else
  bad "滚动策略不对，见 $TMP/rot.txt"
fi
if ! "$AIC" --pack-prune "$TMP/rot" >"$TMP/rot2.txt" 2>&1 && grep -q "没有给上限" "$TMP/rot2.txt"; then
  ok "不给上限就拒绝（不做没上限的删除）"
else
  bad "无上限时未拒绝，见 $TMP/rot2.txt"
fi
mkdir -p "$TMP/rotb"
if "$AIC" --batch "$RULES" "$W" "$LIST" "$TMP/rotb.jsonl" "$TMP/rotb" --pack-keep 1 \
     >"$TMP/rotb.out" 2>&1; then
  rb_rc=0
else
  rb_rc=$?
fi
ng_rb=$(grep -o '"verdict":"NG"' "$TMP/rotb.jsonl" | wc -l)
pk_rb=$(ls -1 "$TMP/rotb"/*.evp 2>/dev/null | wc -l)
if [ "$rb_rc" -eq 20 ] && [ "$ng_rb" -gt 1 ] && [ "$pk_rb" -eq 1 ] \
   && grep -q "packs_rotated" "$TMP/rotb.out"; then
  ok "批次 NG ${ng_rb} 条只留 1 份包，并自报删除份数（长跑不会把盘写满）"
else
  bad "批次滚动不对（rc=$rb_rc，NG $ng_rb，包 $pk_rb），见 $TMP/rotb.out"
fi

echo "--- 5m) 盲测材料与核验（B-14 的工具面）：造包→三人各自复现→核验"
if command -v python3 >/dev/null 2>&1; then
  mkdir -p "$TMP/blind/kit"
  if python3 tools/blind_kit.py --out "$TMP/blind/kit" --weights "$W" \
       --template test/data/clip_tiny_template.aicw --rule "cosine 0.9 4.2.1" \
       --frames test/data/other.jpg test/data/tgray.jpg test/data/t420.jpg \
       >"$TMP/blind/kit.log" 2>&1 && [ "$(ls -1 "$TMP/blind/kit/packs"/*.evp | wc -l)" -eq 3 ]; then
    ok "盲测材料包生成（3 份包 + 权重 + 模板 + 任务单，答案单独放）"
  else
    bad "盲测材料包生成失败，见 $TMP/blind/kit.log"
  fi
  # 发出去之前先留档：清单里每个文件的 sha256 必须与实物一致，答案不得出现在材料里
  if python3 - "$TMP/blind/kit" <<'PY'
import hashlib, json, os, sys
kit = sys.argv[1]
m = json.load(open(os.path.join(kit, "_organizer", "manifest.json"), encoding="utf-8"))
bad = []
for f in m["files"]:
    p = os.path.join(kit, f["path"])
    if not os.path.isfile(p):
        bad.append("缺文件 " + f["path"]); continue
    h = hashlib.sha256(open(p, "rb").read()).hexdigest()
    if h != f["sha256"]:
        bad.append("摘要不符 " + f["path"])
if m.get("pack_count") != 3:
    bad.append("包数不符")
if os.path.exists(os.path.join(kit, "answer.json")):
    bad.append("答案漏进了材料目录")
raise SystemExit(1 if bad else 0)
PY
  then
    ok "材料包清单可核（逐个 sha256 与实物一致、答案只在 _organizer）"
  else
    bad "材料包清单核不上（有人改过或答案漏进材料）"
  fi
  # 用三个不同姓名各跑一遍（模拟三人操作，验的是"记录能被核验"这条路，不是真人）
  for who in ZhangA LiB WangC; do
    d="$TMP/blind/reports/$who"
    mkdir -p "$d"
    printf '%s\n' "$who" >"$d/name.txt"
    "$AIC" --verify "$TMP/blind/kit/packs" >"$d/replay.txt" 2>&1
    for p in "$TMP/blind/kit/packs"/*.evp; do
      "$AIC" --replay "$p" "$TMP/blind/kit/weights.aicw" \
        "$TMP/blind/kit/template.aicw" >>"$d/replay.txt" 2>&1
    done
  done
  if python3 tools/blind_check.py --kit "$TMP/blind/kit" --reports "$TMP/blind/reports" \
       >"$TMP/blind/chk.txt" 2>&1; then
    ok "三份独立记录全部通过核验（覆盖 3/3 份包、逐项一致）"
  else
    bad "盲测核验未通过，见 $TMP/blind/chk.txt"
  fi
  # 少一个人 / 有人出现差异：必须判不通过，不能"两人都说可以就算过"
  sed -i '0,/\[OK\] measured/s//[差异] measured/' "$TMP/blind/reports/LiB/replay.txt"
  rm -rf "$TMP/blind/reports/WangC"
  if ! python3 tools/blind_check.py --kit "$TMP/blind/kit" --reports "$TMP/blind/reports" \
       >"$TMP/blind/chk2.txt" 2>&1 && grep -q "独立姓名不足" "$TMP/blind/chk2.txt"; then
    ok "缺人 + 出现差异被同时点名（不做凑够三份文件就算过）"
  else
    bad "缺人或差异未被拦住，见 $TMP/blind/chk2.txt"
  fi
else
  echo "  [SKIP] 无 python3，跳过盲测工具面"
fi

echo "--- 5n) 批对批对拍（C-03）：目录按包名配对，差异归因、缺包点名"
mkdir -p "$TMP/c3/A" "$TMP/c3/C"
cp test/data/clip_tiny_template.aicw "$TMP/c3/"
for f in test/data/tgray.jpg test/data/t420.jpg; do
  "$AIC" --rules "$RULES" "$W" "$f" "$TMP/c3/A" >/dev/null 2>&1
done
sed 's/cosine 0.900000/cosine 0.500000/' "$RULES" >"$TMP/c3/r2.txt"
for f in test/data/tgray.jpg test/data/t420.jpg; do
  "$AIC" --rules "$TMP/c3/r2.txt" "$W" "$f" "$TMP/c3/C" >/dev/null 2>&1
done
if "$AIC" --diff "$TMP/c3/A" "$TMP/c3/A" >"$TMP/c3/same.txt" 2>&1 \
   && grep -q "两批逐对一致" "$TMP/c3/same.txt"; then
  ok "同一批对拍自己：逐对一致、退出码 0（配对键是包名，不靠序号）"
else
  bad "批对批自比对未通过，见 $TMP/c3/same.txt"
fi
"$AIC" --diff "$TMP/c3/A" "$TMP/c3/C" >"$TMP/c3/diff.txt" 2>&1
c3_rc=$?
if [ "$c3_rc" -eq 31 ] && grep -q "差异 2" "$TMP/c3/diff.txt" \
   && grep -q "规则（阈值/条款）" "$TMP/c3/diff.txt"; then
  ok "只改阈值：2 对归因到「规则」阶段（不是笼统报一句不一致）"
else
  bad "批对批归因失败或退出码异常：$c3_rc，见 $TMP/c3/diff.txt"
fi
rm -f "$TMP/c3/C/tgray.jpg-R-4.2.2-l2.evp"
"$AIC" --diff "$TMP/c3/A" "$TMP/c3/C" >"$TMP/c3/miss.txt" 2>&1
c3_rc2=$?
if [ "$c3_rc2" -eq 31 ] && grep -q "只在 A 有" "$TMP/c3/miss.txt" \
   && grep -q "缺 1" "$TMP/c3/miss.txt"; then
  ok "少一份包被点名（缺包算不一致，不悄悄跳过）"
else
  bad "缺包未被点名，见 $TMP/c3/miss.txt"
fi

echo "--- 5o) golden 集（C-01 组集 / C-02 缺项拒收 / 自验闭环）"
mkdir -p "$TMP/g/packs"
for f in test/data/tgray.jpg test/data/t420.jpg; do
  "$AIC" --rules "$RULES" "$W" "$f" "$TMP/g/packs" >/dev/null 2>&1
done
if python3 tools/golden_build.py --packs "$TMP/g/packs" --weights "$W" \
     --template test/data/clip_tiny_template.aicw --rules "$RULES" \
     --out "$TMP/g/set" --name regress >"$TMP/g/build.log" 2>&1 \
   && python3 tools/golden_check.py "$TMP/g/set" --cross >"$TMP/g/check.log" 2>&1; then
  ok "一条命令出集，集自验通过（结构 + 摘要 + 4 个样例重算 + 包交叉）"
else
  bad "golden 组集或自验失败，见 $TMP/g/build.log / $TMP/g/check.log"
fi
printf 'x' >>"$TMP/g/set/frames/t420.jpg-R-4.2.1-char.jpg"
python3 tools/golden_check.py "$TMP/g/set" >"$TMP/g/tamper.log" 2>&1
g_rc=$?
if [ "$g_rc" -eq 3 ] && grep -q "摘要不符" "$TMP/g/tamper.log"; then
  ok "帧被改一个字节：摘要对不上，拒收（不是先重算出一堆差异）"
else
  bad "改帧未被摘要拦下（rc=$g_rc），见 $TMP/g/tamper.log"
fi
cp -r "$TMP/g/set" "$TMP/g/set2"
python3 - "$TMP/g/set2/manifest.json" <<'PY'
import json, sys
p = sys.argv[1]
m = json.load(open(p))
del m["samples"][0]["tensor_chain"]
json.dump(m, open(p, "w"), ensure_ascii=False)
PY
python3 tools/golden_check.py "$TMP/g/set2" >"$TMP/g/miss.log" 2>&1
g_rc=$?
if [ "$g_rc" -eq 3 ] && grep -q "缺 tensor_chain" "$TMP/g/miss.log"; then
  ok "样例缺 metadata 字段：点名拒收（缺项不靠重算发现）"
else
  bad "缺项未被拒收（rc=$g_rc），见 $TMP/g/miss.log"
fi

echo "--- 5p) 三套报告模板（C-04/C-05）：无需人工编辑、八页以内、证据与复算可查"
mkdir -p "$TMP/rbpacks"
"$AIC" --batch "$RULES" "$W" test/data/batch_demo.txt "$TMP/rb.jsonl" "$TMP/rbpacks" \
  >/dev/null 2>&1
for kind in review monthly audit; do
  if python3 tools/report_build.py --kind "$kind" --jsonl "$TMP/rb.jsonl" \
       --rules "$RULES" --list test/data/batch_demo.txt --packs "$TMP/rbpacks" \
       --weights "$W" --period 2026-11 -o "$TMP/rb-$kind.md" >"$TMP/rb-$kind.log" 2>&1 \
     && [ "$(wc -l <"$TMP/rb-$kind.md")" -le 384 ] \
     && ! grep -qE 'TODO|待填|\{\{|\}\}' "$TMP/rb-$kind.md"; then
    ok "$kind 模板出报告：$(wc -l <"$TMP/rb-$kind.md") 行、无占位符、八页以内"
  else
    bad "$kind 模板不合格，见 $TMP/rb-$kind.md / $TMP/rb-$kind.log"
  fi
done
if grep -q "逐包校验" "$TMP/rb-review.md" && grep -q "逐包 \`--verify\`" "$TMP/rb-audit.md" \
   && grep -q "权重指纹" "$TMP/rb-audit.md"; then
  ok "复核模板挂证据链、审计模板逐包 --verify 并钉权重/模板指纹"
else
  bad "报告模板缺证据链小节"
fi
python3 tools/report_build.py --kind review --jsonl "$TMP/rb.jsonl" --rules "$RULES" \
  --list test/data/batch_demo.txt --packs "$TMP/rbpacks" --weights "$W" \
  --max-pages 1 -o "$TMP/rb-cap.md" >"$TMP/rb-cap.log" 2>&1
rb_rc=$?
if [ "$rb_rc" -eq 4 ] && grep -q "判据是 1 页以内" "$TMP/rb-cap.log"; then
  ok "页数判据可被执行：限 1 页时直接判不通过（rc=4），不靠人眼看"
else
  bad "页数判据未生效（rc=$rb_rc），见 $TMP/rb-cap.log"
fi

echo "--- 5q) 离线安装包（C-08）+ 干净目录三步跑通（C-06）"
rm -rf "$TMP/dist1" "$TMP/dist2" "$TMP/clean"
python3 tools/dist_pack.py --out "$TMP/dist1" --version 3.0.0 --binary "$AIC" \
  >"$TMP/dist1.log" 2>&1
d1_rc=$?
python3 tools/dist_pack.py --out "$TMP/dist2" --version 3.0.0 --binary "$AIC" \
  >/dev/null 2>&1
tgz1=$(ls "$TMP/dist1"/*.tar.gz 2>/dev/null | head -1)
tgz2=$(ls "$TMP/dist2"/*.tar.gz 2>/dev/null | head -1)
mkdir -p "$TMP/clean" "$TMP/clean2"
if [ "$d1_rc" -eq 0 ] && [ -n "$tgz1" ] && [ -n "$tgz2" ] \
   && tar xzf "$tgz1" -C "$TMP/clean" && tar xzf "$tgz2" -C "$TMP/clean2"; then
  ok "离线包可打出：$(basename "$tgz1")（$(du -k "$tgz1" | cut -f1) KB）"
else
  bad "离线包打不出来，见 $TMP/dist1.log"
fi
pkgdir=$(ls -d "$TMP/clean"/aicam-os-3.0.0-* 2>/dev/null | head -1)
pkgdir2=$(ls -d "$TMP/clean2"/aicam-os-3.0.0-* 2>/dev/null | head -1)
if [ -n "$pkgdir" ] && [ -n "$pkgdir2" ] \
   && diff -r -x packs -x SHA256SUMS "$pkgdir" "$pkgdir2" >/dev/null 2>&1; then
  ok "两次打包除包内实测耗时及其摘要行（packs / SHA256SUMS）外逐字节相同"
else
  bad "两次打包出现了耗时以外的差异（打包不可重复）"
fi
if [ -n "$pkgdir" ] && ( cd "$pkgdir" && ./reproduce.sh >"$TMP/reproduce.log" 2>&1 ); then
  ok "解包到空目录、./reproduce.sh 三步全过（摘要校验 → 自检 → golden 自验）"
else
  bad "三步复现没跑通，见 $TMP/reproduce.log"
fi
if [ -n "$pkgdir" ] && ( cd "$pkgdir" && printf 'x' >>data/t420.jpg \
     && ! sha256sum -c SHA256SUMS --quiet >/dev/null 2>&1 ); then
  ok "改坏一个数据文件：第一步摘要校验即拦下（不进入重算）"
else
  bad "坏包未被摘要校验拦下"
fi
# C-09 预演：不只要"能跑"，还要能把这次走查写成可归档的一页报告。
if [ -n "$tgz1" ]; then
  python3 tools/rehearse_c09.py --dist "$tgz1" --out "$TMP/c09.md" \
    >"$TMP/c09.log" 2>&1
  c09_rc=$?
  if [ "$c09_rc" -eq 0 ] && grep -q '可交付' "$TMP/c09.md" \
     && grep -q '反向：改一字节被摘要拦下 | 通过' "$TMP/c09.md"; then
    ok "C-09 预演回收：隔离目录走完三步并出报告（含反向证据）"
  else
    bad "C-09 预演未按预期（rc=$c09_rc）"
    sed 's/^/         /' "$TMP/c09.log" | tail -4
  fi
  printf 'not a tarball' >"$TMP/bad.tgz"
  python3 tools/rehearse_c09.py --dist "$TMP/bad.tgz" --out "$TMP/c09bad.md" \
    >/dev/null 2>&1
  if [ $? -eq 1 ]; then
    ok "坏包交给预演脚本：rc=1 且不产出\"可交付\"结论"
  else
    bad "坏包没有被拦下"
  fi
fi

echo "--- 5r) 推送出口（D-01）：送达 / 非 2xx / 断线缓存 / 补投"
# 这一节的判据不是"进程没报错"，而是"接收端真的收到了那条记录"：
# 断线时记录必须原样留在缓存里，恢复后补投的内容必须与首次逐字节相同。
SINK=tools/http_sink.py
rm -rf "$TMP/spool" "$TMP/s1.jsonl" "$TMP/judge.jsonl"
mkdir -p "$TMP/spool"
python3 "$SINK" --port 0 --count 1 --out "$TMP/s1.jsonl" >"$TMP/sink1.log" 2>&1 &
sink_pid=$!
for i in $(seq 1 100); do
  grep -q '^READY' "$TMP/sink1.log" 2>/dev/null && break
  sleep 0.05
done
sport=$(grep '^READY' "$TMP/sink1.log" | awk '{print $2}')
if [ -n "$sport" ]; then
  $AIC --judge "$W" test/data/clip_tiny_template.aicw test/data/t420.jpg cosine 0.9 4.2.1 \
    --push "http://127.0.0.1:$sport/ingest" --spool "$TMP/spool" \
    >"$TMP/judge.jsonl" 2>"$TMP/judge.err"
  jrc=$?
  wait "$sink_pid" 2>/dev/null
else
  jrc=99
fi
if [ "$jrc" -eq 0 ] && grep -q '^push           : 提交 1 条 / 缓存 0 条' "$TMP/judge.jsonl"; then
  ok "在线投递：记录送达接收端，汇总报「提交 1 条 / 缓存 0 条」，rc=0"
else
  bad "在线投递未按预期送达（rc=$jrc）：$(grep '^push' "$TMP/judge.jsonl")"
fi
if python3 - "$TMP/s1.jsonl" "$TMP/judge.jsonl" >/dev/null 2>&1 <<'PY'
import json, sys
got = [json.loads(l) for l in open(sys.argv[1], encoding="utf-8")]
rec = [l.rstrip("\n") for l in open(sys.argv[2], encoding="utf-8") if l.startswith("{")]
sys.exit(0 if len(got) == 1 and got[0]["body"] == rec[-1]
         and (got[0]["ctype"] or "").startswith("application/json") else 1)
PY
then
  ok "接收端拿到的正文与 stdout 记录逐字节一致（含 Content-Type）"
else
  bad "接收端正文与记录不一致"
fi

# 断线：接收端口不存在 → 必须 rc=22 且记录进缓存，stdout 记录照常产出
rm -f "$TMP/spool/push-spool.jsonl"
$AIC --judge "$W" test/data/clip_tiny_template.aicw test/data/t420.jpg cosine 0.9 4.2.1 \
  --push "http://127.0.0.1:9/ingest" --spool "$TMP/spool" --push-timeout-ms 300 \
  >"$TMP/judge2.jsonl" 2>"$TMP/judge2.err"
drc=$?
if [ "$drc" -eq 22 ] && [ "$(wc -l <"$TMP/spool/push-spool.jsonl" 2>/dev/null)" = "1" ]; then
  ok "断线：rc=22、记录原样进缓存（结论不被投递失败改写）"
else
  bad "断线行为不符（rc=$drc，缓存 $(wc -l <"$TMP/spool/push-spool.jsonl" 2>/dev/null || echo 缺) 行）"
fi
if grep -q '"verdict"' "$TMP/judge2.jsonl"; then
  ok "断线时 stdout 记录仍完整产出（缓存是补充，不是替代）"
else
  bad "断线时记录没产出"
fi

# 非 2xx：连上了也不算送达
python3 "$SINK" --port 0 --count 1 --status 500 --out "$TMP/s2.jsonl" >"$TMP/sink2.log" 2>&1 &
sink2=$!
for i in $(seq 1 100); do
  grep -q '^READY' "$TMP/sink2.log" 2>/dev/null && break
  sleep 0.05
done
s2=$(grep '^READY' "$TMP/sink2.log" | awk '{print $2}')
rm -f "$TMP/spool/push-spool.jsonl"
$AIC --judge "$W" test/data/clip_tiny_template.aicw test/data/t420.jpg cosine 0.9 4.2.1 \
  --push "http://127.0.0.1:$s2/ingest" --spool "$TMP/spool" >"$TMP/judge3.jsonl" 2>/dev/null
nrc=$?
wait "$sink2" 2>/dev/null
if [ "$nrc" -eq 22 ] && [ "$(wc -l <"$TMP/spool/push-spool.jsonl" 2>/dev/null)" = "1" ]; then
  ok "接收端回 500：判未送达（rc=22）并进缓存，不把「连上了」当成功"
else
  bad "非 2xx 未被判失败（rc=$nrc）"
fi

# 补投：只把成功的行移出，缓存清空后文件消失
python3 "$SINK" --port 0 --count 1 --out "$TMP/s3.jsonl" >"$TMP/sink3.log" 2>&1 &
sink3=$!
for i in $(seq 1 100); do
  grep -q '^READY' "$TMP/sink3.log" 2>/dev/null && break
  sleep 0.05
done
s3=$(grep '^READY' "$TMP/sink3.log" | awk '{print $2}')
$AIC --spool-flush "$TMP/spool" --push "http://127.0.0.1:$s3/ingest" \
  >"$TMP/flush.log" 2>"$TMP/flush.err"
frc=$?
wait "$sink3" 2>/dev/null
if [ "$frc" -eq 0 ] && grep -q '^sent           : 1 条' "$TMP/flush.log" \
   && [ ! -f "$TMP/spool/push-spool.jsonl" ]; then
  ok "补投：1 条送达、缓存文件清空、rc=0"
else
  bad "补投未清空缓存（rc=$frc）"
fi
if python3 - "$TMP/s3.jsonl" "$TMP/judge2.jsonl" >/dev/null 2>&1 <<'PY'
import json, sys
got = [json.loads(l) for l in open(sys.argv[1], encoding="utf-8")]
rec = [l.rstrip("\n") for l in open(sys.argv[2], encoding="utf-8") if l.startswith("{")]
sys.exit(0 if len(got) == 1 and got[0]["body"] == rec[-1] else 1)
PY
then
  ok "补投内容与断线当时的记录逐字节相同（没有重算、没有改写）"
else
  bad "补投内容与原始记录不一致"
fi

# 批次通路：一个批次 10 条记录必须投 10 条（不是每帧 1 条）
python3 "$SINK" --port 0 --count 10 --out "$TMP/s4.jsonl" >"$TMP/sink4.log" 2>&1 &
sink4=$!
for i in $(seq 1 100); do
  grep -q '^READY' "$TMP/sink4.log" 2>/dev/null && break
  sleep 0.05
done
s4=$(grep '^READY' "$TMP/sink4.log" | awk '{print $2}')
$AIC --batch "$RULES" "$W" "$LIST" /dev/null --push "http://127.0.0.1:$s4/ingest" \
  --spool "$TMP/spool" >"$TMP/batch_push.out" 2>"$TMP/batch_push.err"
brc=$?
wait "$sink4" 2>/dev/null
nbody=$(grep -c . "$TMP/s4.jsonl" 2>/dev/null || echo 0)
if grep -q '^push           : 提交 10 条 / 缓存 0 条' "$TMP/batch_push.out" && [ "$nbody" = "10" ]; then
  ok "批次通路：10 条记录逐条送达（按帧×条款的粒度，不是每帧一条）"
else
  bad "批次通路投递条数不符（收到 $nbody 条，rc=$brc）：$(grep '^push' "$TMP/batch_push.out")"
fi

echo "--- 5s) 服务化（D-03）：常驻取件、已处理清单、单实例锁、SIGTERM 收尾"
# 服务化最容易出的三类事故都在这儿钉住：重启后重判（记录翻倍）、两个实例抢同一目录、
# 停机时把半批输出留在文件里。
SRV=tools/aicam-serve.sh
rm -rf "$TMP/srv"
mkdir -p "$TMP/srv/inbox"
cp test/data/t420.jpg test/data/tgray.jpg "$TMP/srv/inbox/"
bash "$SRV" --rules "$RULES" --weights "$W" --inbox "$TMP/srv/inbox" --work "$TMP/srv/work" \
  --once >"$TMP/srv1.log" 2>&1
s1=$?
srec=$(wc -l <"$TMP/srv/work/decisions.jsonl" 2>/dev/null || echo 0)
spk=$(ls "$TMP/srv/work/packs" 2>/dev/null | wc -l)
if [ "$s1" -eq 0 ] && [ "$srec" = "4" ] && [ "$spk" = "1" ]; then
  ok "首批：2 帧 × 2 条款 = 4 条记录、1 份 NG 包（rc=0）"
else
  bad "首批处理不符（rc=$s1，记录 $srec 条，包 $spk 份）"
fi
if grep -q '^[0-9T:+-]* cycle frames=2 cands=2 rc=20 ng=1' "$TMP/srv/work/serve.log"; then
  ok "每轮一行运行日志（帧数/rc/NG 数/累计记录/缓存深度）"
else
  bad "运行日志缺 cycle 行"
fi

bash "$SRV" --rules "$RULES" --weights "$W" --inbox "$TMP/srv/inbox" --work "$TMP/srv/work" \
  --once >"$TMP/srv2.log" 2>&1
s2=$?
srec2=$(wc -l <"$TMP/srv/work/decisions.jsonl" 2>/dev/null || echo 0)
if [ "$s2" -eq 0 ] && [ "$srec2" = "4" ]; then
  ok "重启不重判：第二遍没有新帧，记录仍是 4 条（已处理清单落盘生效）"
else
  bad "重判或清单未生效（rc=$s2，记录 $srec2 条）"
fi

# 单实例：第一个实例还在跑时，第二个必须当场退出，不许抢目录
bash "$SRV" --rules "$RULES" --weights "$W" --inbox "$TMP/srv/inbox" --work "$TMP/srv/work2" \
  --duration 6 --interval 1 >"$TMP/srv3.log" 2>&1 &
spid=$!
for i in $(seq 1 60); do
  [ -f "$TMP/srv/work2/serve.lock/pid" ] && break
  sleep 0.05
done
bash "$SRV" --rules "$RULES" --weights "$W" --inbox "$TMP/srv/inbox" --work "$TMP/srv/work2" \
  --once >"$TMP/srv4.log" 2>&1
lock_rc=$?
# 常驻期间补一帧：服务必须在下一轮自己捡到，而不是等重启
cp test/data/other.jpg "$TMP/srv/inbox/"
sleep 2
kill -TERM "$spid" 2>/dev/null
wait "$spid" 2>/dev/null
term_rc=$?
srec3=$(wc -l <"$TMP/srv/work2/decisions.jsonl" 2>/dev/null || echo 0)
if [ "$lock_rc" -eq 3 ]; then
  ok "单实例锁：第二个实例 rc=3 当场退出（不会两个进程抢同一目录）"
else
  bad "单实例锁失效（第二个实例 rc=$lock_rc）"
fi
if [ "$term_rc" -eq 0 ] && [ "$srec3" -ge 4 ] && [ ! -d "$TMP/srv/work2/serve.lock" ]; then
  ok "常驻运行：中途补帧被下一轮捡到（记录 $srec3 条），SIGTERM 在周期边界退出 rc=0 并释放锁"
else
  bad "常驻/停机不符（rc=$term_rc，记录 $srec3 条，锁残留 $(ls -d "$TMP/srv/work2/serve.lock" 2>/dev/null | wc -l)）"
fi
if grep -q '^[0-9T:+-]* stop pid=' "$TMP/srv/work2/serve.log"; then
  ok "停机写 stop 行（批次数/帧数/末轮 rc 可核对）"
else
  bad "停机日志缺 stop 行"
fi

echo "--- 5t) 长稳观察（D-05 短版）：进程活着 / 不停摆 / 停机后当场判失败"
LR=tools/longrun.sh
rm -rf "$TMP/lr"
mkdir -p "$TMP/lr/inbox"
cp test/data/t420.jpg "$TMP/lr/inbox/"
bash "$SRV" --rules "$RULES" --weights "$W" --inbox "$TMP/lr/inbox" --work "$TMP/lr/work" \
  --duration 12 --interval 1 >"$TMP/lr.srv.log" 2>&1 &
lrpid=$!
for i in $(seq 1 60); do
  [ -f "$TMP/lr/work/serve.lock/pid" ] && break
  sleep 0.05
done
bash "$LR" --work "$TMP/lr/work" --inbox "$TMP/lr/inbox" --seconds 4 --interval 2 \
  >"$TMP/lr1.log" 2>&1
lr1=$?
cp test/data/other.jpg "$TMP/lr/inbox/"
bash "$LR" --work "$TMP/lr/work" --inbox "$TMP/lr/inbox" --seconds 4 --interval 2 \
  >"$TMP/lr2.log" 2>&1
lr2=$?
if [ "$lr1" -eq 0 ] && [ "$lr2" -eq 0 ] && grep -q '失败批次 0' "$TMP/lr2.log" \
   && ! grep -q '\[FAIL\]' "$TMP/lr1.log" "$TMP/lr2.log"; then
  ok "服务在跑时：观察器不报异常，且中途补帧被统计（不留“假正常”）"
else
  bad "长稳观察误报或漏报（rc=$lr1/$lr2）"
fi
kill -TERM "$lrpid" 2>/dev/null
wait "$lrpid" 2>/dev/null
bash "$LR" --work "$TMP/lr/work" --inbox "$TMP/lr/inbox" --seconds 2 --interval 1 \
  >"$TMP/lr3.log" 2>&1
lr3=$?
if [ "$lr3" -eq 1 ] && grep -q '服务已不在运行' "$TMP/lr3.log"; then
  ok "服务停掉后：观察器立刻判失败（rc=1），不等跑满时长"
else
  bad "停机未被观察器发现（rc=$lr3）"
fi

echo "--- 5u) 降级策略（D-04）：坏帧不阻塞后续帧，全跳过不报成功"
# 一条坏图不该让 1000 帧的批次停在半路，也不该让服务每轮重跑同一批。
rm -rf "$TMP/d4"
mkdir -p "$TMP/d4/packs"
head -c 500 test/data/t420.jpg >"$TMP/d4/bad.jpg"
printf '%s\n%s\n%s\n' "$PWD/test/data/t420.jpg" "$TMP/d4/bad.jpg" "$PWD/test/data/other.jpg" \
  >"$TMP/d4/list.txt"
$AIC --batch "$RULES" "$W" "$TMP/d4/list.txt" "$TMP/d4/strict.jsonl" "$TMP/d4/packs" \
  >"$TMP/d4/strict.out" 2>"$TMP/d4/strict.err"
d4s=$?
d4sn=$(wc -l <"$TMP/d4/strict.jsonl" 2>/dev/null || echo 0)
if [ "$d4s" -eq 7 ] && [ "$d4sn" = "2" ]; then
  ok "默认口径：坏帧当场中止（rc=7），已产出的 2 条记录留在文件里"
else
  bad "默认口径不符（rc=$d4s，记录 $d4sn 条）"
fi
$AIC --batch "$RULES" "$W" "$TMP/d4/list.txt" "$TMP/d4/soft.jsonl" "$TMP/d4/packs" --skip-bad \
  >"$TMP/d4/soft.out" 2>"$TMP/d4/soft.err"
d4f=$?
d4fn=$(wc -l <"$TMP/d4/soft.jsonl" 2>/dev/null || echo 0)
if [ "$d4f" -eq 20 ] && [ "$d4fn" = "4" ] && grep -q '^skipped        : 1 帧' "$TMP/d4/soft.err"; then
  ok "--skip-bad：坏帧跳过（1 帧），后面 2 帧 × 2 条款照常出 4 条结论（rc=20）"
else
  bad "--skip-bad 未按预期降级（rc=$d4f，记录 $d4fn 条）"
fi
printf '%s\n' "$TMP/d4/bad.jpg" >"$TMP/d4/allbad.txt"
$AIC --batch "$RULES" "$W" "$TMP/d4/allbad.txt" "$TMP/d4/none.jsonl" --skip-bad \
  >"$TMP/d4/none.out" 2>"$TMP/d4/none.err"
d4a=$?
if [ "$d4a" -eq 7 ] && grep -q '没有产生任何结论' "$TMP/d4/none.err"; then
  ok "全跳过不等于成功：rc=7 并明说“没有产生任何结论”（0 条记录不会被读成“无 NG”）"
else
  bad "全跳过语义不符（rc=$d4a）"
fi

# 服务侧：坏帧被记账后不再重试，队列不被一张坏图卡住
rm -rf "$TMP/d4srv"
mkdir -p "$TMP/d4srv/inbox"
cp test/data/t420.jpg test/data/other.jpg "$TMP/d4srv/inbox/"
head -c 500 test/data/t420.jpg >"$TMP/d4srv/inbox/zz_bad.jpg"
bash "$SRV" --rules "$RULES" --weights "$W" --inbox "$TMP/d4srv/inbox" --work "$TMP/d4srv/work" \
  --once >"$TMP/d4srv/one.log" 2>&1
d4r1=$?
grep -q '/zz_bad.jpg' "$TMP/d4srv/work/seen.list" 2>/dev/null
d4seen=$?
bash "$SRV" --rules "$RULES" --weights "$W" --inbox "$TMP/d4srv/inbox" --work "$TMP/d4srv/work" \
  --once >"$TMP/d4srv/two.log" 2>&1
d4r2=$?
if [ "$d4r1" -eq 0 ] && [ "$d4seen" -eq 0 ] && [ "$d4r2" -eq 0 ] \
   && [ "$(wc -l <"$TMP/d4srv/work/decisions.jsonl")" = "4" ]; then
  ok "服务里坏帧进已处理清单（不重复重试），好帧照常出 4 条记录"
else
  bad "服务降级不符（rc=$d4r1/$d4r2，坏帧入清单=$d4seen）"
fi

echo "--- 5v) 故障注入与恢复（D-06）：八类故障逐类自证"
FI=tools/fault_inject.sh
bash $FI >"$TMP/fi.log" 2>&1
firc=$?
if [ "$firc" -eq 0 ] && grep -q '通过 8 类，未通过 0 类' "$TMP/fi.log"; then
  ok "八类故障（坏帧/目录消失/权重损坏/包目录占位/网关拒连/网关 500/遗留锁/包失控）全部自恢复"
else
  bad "故障注入未全过（rc=$firc）：$(grep -F '[FAIL]' "$TMP/fi.log" | head -3 | tr '\n' ' ')"
fi
bash $FI --weights /nonexistent.aicw >"$TMP/fi2.log" 2>&1
firc2=$?
if [ "$firc2" -eq 2 ] && grep -q '缺文件' "$TMP/fi2.log"; then
  ok "故障注入自己也要会失败：权重不存在时 rc=2，不假装跑完八类"
else
  bad "故障注入缺参时未拒绝（rc=$firc2）"
fi

echo "--- 5w) 字段映射对接（D-02）：换客户只换映射表"
FM=tools/field_map.py
FMMAP=etc/field_map.demo.json
mkdir -p "$TMP/fm"
$AIC --batch "$RULES" "$W" "$LIST" "$TMP/fm/in.jsonl" >/dev/null 2>&1
python3 $FM --map $FMMAP --in "$TMP/fm/in.jsonl" --out "$TMP/fm/out.jsonl" >"$TMP/fm/conv.log" 2>&1
fmrc=$?
if [ "$fmrc" -eq 0 ] && [ "$(wc -l <"$TMP/fm/out.jsonl")" = "10" ] \
   && grep -q '"result": "PASS"' "$TMP/fm/out.jsonl" \
   && grep -q '"itemCode": "R-4.2.2-l2"' "$TMP/fm/out.jsonl" \
   && grep -q '"measuredValue": 0' "$TMP/fm/out.jsonl" \
   && grep -q '"imageName": "t420.jpg"' "$TMP/fm/out.jsonl"; then
  ok "正常转换：10 条记录改名为 MES 口径（result 取值 PASS/FAIL，measuredValue 原值不重排）"
else
  bad "正常转换不符（rc=$fmrc，条数 $(wc -l <"$TMP/fm/out.jsonl")）"
fi
python3 - "$TMP/fm/in.jsonl" "$TMP/fm/bad.jsonl" <<'PY'
import json, sys
rows = [json.loads(l) for l in open(sys.argv[1], encoding="utf-8")]
for r in rows[:2]:
    r.pop("measured", None)
with open(sys.argv[2], "w", encoding="utf-8") as fh:
    for r in rows:
        fh.write(json.dumps(r, ensure_ascii=False) + "\n")
PY
python3 $FM --map $FMMAP --in "$TMP/fm/bad.jsonl" --out "$TMP/fm/strict.jsonl" --strict >"$TMP/fm/strict.log" 2>&1
fmrc2=$?
if [ "$fmrc2" -eq 3 ] && [ "$(wc -l <"$TMP/fm/strict.jsonl")" = "8" ] \
   && grep -q '缺必填目标字段 measuredValue' "$TMP/fm/strict.log"; then
  ok "缺字段：--strict 下 rc=3、点名缺哪个字段，只写通过的 8 条（不猜）"
else
  bad "严格校验不符（rc=$fmrc2 条数 $(wc -l <"$TMP/fm/strict.jsonl")）"
fi
python3 $FM --map $FMMAP --in "$TMP/fm/bad.jsonl" --out "$TMP/fm/lenient.jsonl" >"$TMP/fm/lenient.log" 2>&1
fmrc3=$?
if [ "$fmrc3" -eq 0 ] && [ "$(wc -l <"$TMP/fm/lenient.jsonl")" = "10" ] \
   && grep -q '未出现在记录里' "$TMP/fm/lenient.log"; then
  ok "非严格：照样 10 条全出，但把缺失字段写进 stderr（不悄悄丢）"
else
  bad "非严格口径不符（rc=$fmrc3 条数 $(wc -l <"$TMP/fm/lenient.jsonl")）"
fi
printf '{"version":2}' >"$TMP/fm/badmap.json"
python3 $FM --map "$TMP/fm/badmap.json" --in "$TMP/fm/in.jsonl" --check >"$TMP/fm/badmap.log" 2>&1
fmrc4=$?
if [ "$fmrc4" -eq 2 ] && grep -q 'version 必须是 1' "$TMP/fm/badmap.log"; then
  ok "映射表不成立时当场拒绝（version≠1 → rc=2），不猜着转"
else
  bad "坏映射表未拒绝（rc=$fmrc4）"
fi

echo "--- 5x) 许可与版本台账（X-03）：台账能自证、能查出漂移"
VL=tools/version_ledger.py
python3 $VL -o "$TMP/ledger.md" >"$TMP/vl.log" 2>&1
vlrc=$?
head_sha=$(git rev-parse HEAD 2>/dev/null || true)
head_sha=$(git rev-parse HEAD 2>/dev/null)
[ -n "$head_sha" ] || head_sha=$(/mnt/c/Program\ Files/Git/cmd/git.exe rev-parse HEAD 2>/dev/null)
if [ "$vlrc" -eq 0 ] && [ -n "$head_sha" ] && grep -q "$head_sha" "$TMP/ledger.md" \
   && grep -q 'aicam-aicam\|`aicam`' "$TMP/ledger.md"; then
  ok "台账生成：绑定提交 ${head_sha:0:7}，列出二进制品摘要与构建档"
else
  bad "台账生成不符（rc=$vlrc，提交 ${head_sha:0:7}）"
fi
python3 $VL -o "$TMP/ledger2.md" >/dev/null 2>&1
if cmp -s "$TMP/ledger.md" "$TMP/ledger2.md" && [ -s "$TMP/ledger.md" ]; then
  ok "重复生成逐字节相同：台账没有时间、主机名这类会漂的字段"
else
  bad "台账不确定（两次生成不一致）"
fi
sha_bin=$(sha256sum build/bin/aicam | cut -d' ' -f1)
if grep -q "$sha_bin" "$TMP/ledger.md"; then
  ok "台账里的二进制摘要是真的（与 sha256sum build/bin/aicam 一致）"
else
  bad "台账二进制摘要与实测不符"
fi
cp "$TMP/ledger.md" "$TMP/ledger_tamper.md"
printf '篡改一行\n' >>"$TMP/ledger_tamper.md"
python3 $VL --check "$TMP/ledger_tamper.md" >"$TMP/vl2.log" 2>&1
vlrc2=$?
if [ "$vlrc2" -eq 1 ] && grep -q '漂移' "$TMP/vl2.log"; then
  ok "台账被改一行即判漂移（--check rc=1），不会带着旧台账发版"
else
  bad "台账漂移检测失效（rc=$vlrc2）"
fi
: >"tools/.ledger_probe.tmp"
python3 $VL --require-clean -o "$TMP/ledger3.md" >"$TMP/vl3.log" 2>&1
vlrc3=$?
rm -f tools/.ledger_probe.tmp
if [ "$vlrc3" -ne 0 ] && grep -q '未提交改动' "$TMP/vl3.log"; then
  ok "工作区有未提交改动时拒绝出交付台账（--require-clean）"
else
  bad "未提交改动未被拦住（rc=$vlrc3）"
fi

echo "--- 5y) 机器矩阵门槛（X-06）：跑不动的机器要现在就说"
CP=tools/check_platform.sh
bash $CP >"$TMP/cp.log" 2>&1
cprc=$?
if [ "$cprc" -eq 0 ] && grep -q '通过' "$TMP/cp.log" && grep -q 'x86_64' "$TMP/cp.log"; then
  ok "当前机器通过门槛（x86-64 + AVX2/FMA/F16C + glibc 达标），摘要可直接贴进机器矩阵"
else
  bad "当前机器未通过平台门槛（rc=$cprc）"
fi
bash $CP --simulate-arch armv7l --simulate-flags "neon" >"$TMP/cpa.log" 2>&1
cpra=$?
if [ "$cpra" -eq 3 ] && grep -q '不是 x86-64' "$TMP/cpa.log"; then
  ok "ARMv7 被明确拒绝（rc=3 并说明不在本期范围），不是等客户机器上 Exec format error"
else
  bad "ARM 模拟未被拒绝（rc=$cpra）"
fi
bash $CP --simulate-flags "avx2 sse4_1" >"$TMP/cpf.log" 2>&1
cprf=$?
if [ "$cprf" -eq 3 ] && grep -q '缺 fma' "$TMP/cpf.log"; then
  ok "缺 FMA 的机器被拒（rc=3）：判定内核与 f16 权重都要它，不能到运行时才崩"
else
  bad "缺 FMA 未被拒绝（rc=$cprf）"
fi

echo "--- 5z) 回归台账（X-02 / X-01）：把一次回归压成一行，别让它随日志一起消失"
RL=tools/regress_log.py
RLD="$TMP/rl"
mkdir -p "$RLD"
printf '[OK] 一\n[OK] 二\n' >"$RLD/pass.log"
python3 $RL --log "$RLD/pass.log" --ledger "$RLD/l.md" --date 2026-11-30 >/dev/null 2>&1
rlrc=$?
row=$(tail -n 1 "$RLD/l.md" 2>/dev/null)
case "$row" in
  "| 2026-11-30 |"*'| 2 | 2 | 0 |'*) rl_ok=1 ;;
  *) rl_ok=0 ;;
esac
if [ "$rlrc" -eq 0 ] && [ "$rl_ok" -eq 1 ]; then
  ok "台账按日期/提交/项数/失败数追加一行（同提交可有多行，正是\"何时开始不稳\"的线索）"
else
  bad "台账追加不符（rc=$rlrc，行=$row）"
fi
printf '[OK] a\n[FAIL] 5d 某失败项\n[OK] b\n' >"$RLD/fail.log"
python3 $RL --log "$RLD/fail.log" --ledger "$RLD/l.md" >/dev/null 2>&1
row2=$(tail -n 1 "$RLD/l.md")
if printf '%s' "$row2" | grep -q '5d 某失败项' && printf '%s' "$row2" | grep -q '| 2 | 1 |'; then
  ok "失败项被点名写入（失败不会被压成一个数字）"
else
  bad "失败项未写入（行=$row2）"
fi
: >"$RLD/empty.log"
python3 $RL --log "$RLD/empty.log" --ledger "$RLD/l.md" >/dev/null 2>&1
if [ $? -eq 2 ]; then
  ok "空日志/非回归输出被拒（rc=2）：不会把\"没跑\"记成\"0 失败\""
else
  bad "空日志未被拒"
fi
printf '随便一段文字\n' >"$RLD/plain.md"
python3 $RL --log "$RLD/fail.log" --ledger "$RLD/plain.md" >/dev/null 2>&1
if [ $? -eq 3 ]; then
  ok "目标不是台账格式时拒绝追加（rc=3）：台账不与日志混堆"
else
  bad "非台账格式未被拒"
fi

echo "--- 6) 纪律门禁：判定路径纯净 / 浮点语义 / 指令集边界"
if bash tools/check_purity.sh >"$TMP/purity.log" 2>&1; then
  ok "三条硬纪律在代码树里成立（$(grep -c '\[OK\]' "$TMP/purity.log") 项检查）"
else
  bad "纪律门禁未通过，见 $TMP/purity.log"
  sed 's/^/         /' "$TMP/purity.log"
fi

echo "--- 7) 试点报告：一批记录 → 可评审报告（含复算命令与证据包）"
if command -v python3 >/dev/null 2>&1; then
  if python3 tools/pilot_report.py --jsonl "$TMP/bpk.jsonl" --rules "$RULES" --list "$LIST" \
      --stderr "$TMP/a.err" --weights "$W" --packs "$TMP/bpk" --title "回归演示批次" \
      -o "$TMP/report.md" >"$TMP/rep.log" 2>&1 \
      && grep -q "NG 清单与复算命令" "$TMP/report.md" \
      && grep -q "结论分布" "$TMP/report.md" \
      && grep -q "证据包复现" "$TMP/report.md"; then
    ok "报告生成通过（$(wc -l < "$TMP/report.md") 行，NG 行挂证据包）"
  else
    bad "报告生成失败，见 $TMP/rep.log"
  fi
  # 报告里给出的复算命令必须真的能跑，而且结论要和批次记录一致——
  # 一条打不开的命令比不给命令更糟：它让评审以为"能复现"。
  cmdline=$(grep -o 'build/bin/aicam --rules [^|`]*' "$TMP/report.md" 2>/dev/null | head -1 | sed 's/ *$//')
  if [ -z "$cmdline" ] || [ ! -x build/bin/aicam ]; then
    echo "  [SKIP] 本批无 NG，或命令提取失败，跳过复算命令实测"
  else
    out=$($cmdline 2>/dev/null)
    if printf '%s' "$out" | grep -q '"verdict":"NG"'; then
      ok "报告里的复算命令可直接执行，结论与批次记录一致"
    else
      bad "报告里的复算命令跑不出 NG，报告与批次记录不一致：$cmdline"
    fi
  fi
  # 报告里给出的 --replay 命令也必须打不开就报，否则"包可复核"只是句口号
  replay=$(grep -o 'build/bin/aicam --replay [^|`]*' "$TMP/report.md" 2>/dev/null | head -1 | sed 's/ *$//')
  if [ -z "$replay" ]; then
    echo "  [SKIP] 报告里没有 --replay 命令，跳过"
  else
    if $replay >"$TMP/rep2.txt" 2>&1 && grep -q "\[OK\] measured" "$TMP/rep2.txt"; then
      ok "报告里的 --replay 命令可直接执行，重算量值与记录一致"
    else
      bad "报告里的 --replay 命令跑不通或量值不一致：$replay"
    fi
  fi
else
  echo "  [SKIP] 无 python3，跳过报告"
fi

echo "--- 实测数字（clip_tiny 小模型，仅证明机器；不代表真模型时延）"
grep -E "per-frame|scale" "$TMP/a.err" | sed 's/^/  /'

echo "--- 8) 浸泡：同一进程重复整批，内存增量在阈值内（A-12 第三条门禁的短版）"
# 只跑几十轮，证明"重复整批不会累积增长"。8 小时那条要按客户帧率折成轮数在客户机上跑，
# 但判据是同一个：拿第一轮当基线，峰值涨过 4MB 就算漏。
$AIC --soak "$RULES" "$W" test/data/batch_demo.txt 30 >"$TMP/soak.out" 2>"$TMP/soak.err"
soak_rc=$?
if grep -q '^rss            : 未超限' "$TMP/soak.err"; then
  ok "浸泡 30 轮×5 帧：驻留集增量未超 4MB（rc=$soak_rc，NG 结论照常返回）"
  grep -E '^rounds|^rss' "$TMP/soak.err" | sed 's/^/  /'
else
  bad "浸泡未通过或读不到驻留集："
  sed 's/^/         /' "$TMP/soak.err" | tail -4
fi
# 浸泡不落盘：多轮重复不能把同一帧写成多份记录，否则报告会把覆盖率算重
if grep -q '"frame_id"' "$TMP/soak.out"; then
  bad "浸泡模式把逐帧记录打印出来了（重复轮次会被误当成复核结果）"
else
  ok "浸泡不落盘、不打印逐帧记录"
fi

echo "--- 9) 候选框清单（甲-2）：外部检测器给框，逐候选出结论"
# 客户现场的检测头还没接上，但"给框—裁切—判定—出包"这条链路可以先吃清单里的框：
# 同一帧可以有多个候选，每个候选都要有独立结论、独立证据包，且全帧候选必须与不带框的
# 那一行逐位一致——否则"加了框"这件事本身就在改结论。
CD="$TMP/cand"
mkdir -p "$CD"
cp test/data/t420.jpg "$CD/f.jpg"
cp test/data/clip_tiny_template.aicw "$CD/"
sed 's/0.002000/0.000200/' "$RULES" >"$CD/rules.txt"
cat >"$CD/c.txt" <<'CEOF'
f.jpg
f.jpg roi=0,0,1,1 id=full
f.jpg roi=0.25,0.25,0.5,0.5 id=mid
CEOF
rm -rf "$CD/packs"
$AIC --batch "$CD/rules.txt" "$W" "$CD/c.txt" "$CD/out.jsonl" "$CD/packs" \
    >/dev/null 2>"$CD/err.txt"
cand_rc=$?
n_cand=$(wc -l <"$CD/out.jsonl" 2>/dev/null || echo 0)
if [ "$n_cand" -eq 6 ] && grep -q '"frame_id":"f.jpg#mid"' "$CD/out.jsonl" \
   && grep -q '"frame_id":"f.jpg#full"' "$CD/out.jsonl"; then
  ok "三个候选×两条规则出 6 条记录，候选标识写进 frame_id（$n_cand 条）"
else
  bad "候选清单记录数/标识不符（rc=$cand_rc，$n_cand 条）"
  sed 's/^/         /' "$CD/err.txt" | tail -3
fi
if grep -q '"roi":"0.25,0.25,0.5,0.5"' "$CD/out.jsonl"; then
  ok "半帧候选把自己的框写进记录（roi 字段），报告能指回是哪一块"
else
  bad "候选框没有写进记录"
fi
# 全帧候选 vs 不带框的那一行：同一条规则、同一个量值
m_plain=$(grep '"frame_id":"f.jpg"' "$CD/out.jsonl" | grep 'R-4.2.1-char' | head -1 | sed 's/.*"measured":\([^,]*\).*/\1/')
m_full=$(grep '"frame_id":"f.jpg#full"' "$CD/out.jsonl" | grep 'R-4.2.1-char' | head -1 | sed 's/.*"measured":\([^,]*\).*/\1/')
if [ -n "$m_plain" ] && [ "$m_plain" = "$m_full" ]; then
  ok "全帧候选与无框行的量值逐位一致（measured=$m_plain）"
else
  bad "全帧候选改了结论：无框=$m_plain 全帧候选=$m_full"
fi
if ls "$CD/packs" 2>/dev/null | grep -q 'f.jpg_mid-R-4.2.2-l2.evp'; then
  ok "包目录不存在时自动建，且包名带候选 id（同帧两候选不会互相覆盖）"
else
  bad "候选包未生成或包名未带 id：$(ls "$CD/packs" 2>/dev/null | tr '\n' ' ')"
fi
if $AIC --verify "$CD/packs" >"$CD/ver.txt" 2>&1 && grep -q 'result         : OK' "$CD/ver.txt"; then
  ok "候选产生的证据包能过 --verify（与整帧包同一套校验）"
else
  bad "候选证据包未通过 --verify"
fi
printf 'f.jpg roi=0.1,0.2\n' >"$CD/bad.txt"
$AIC --batch "$CD/rules.txt" "$W" "$CD/bad.txt" >/dev/null 2>"$CD/bad.err"
if [ $? -eq 1 ] && grep -q '批次清单无效' "$CD/bad.err"; then
  ok "框写含糊（少给一个数）整份拒绝（rc=1）：不裁一块「大概对」的图"
else
  bad "含糊的候选框没有被拒（$(tail -1 "$CD/bad.err")）"
fi
printf 'f.jpg roi=0.1,0.2,0.3,0.4 extra=1\n' >"$CD/unk.txt"
$AIC --batch "$CD/rules.txt" "$W" "$CD/unk.txt" >/dev/null 2>"$CD/unk.err"
if [ $? -eq 1 ] && grep -q '批次清单无效' "$CD/unk.err"; then
  ok "认不出的后缀整份拒绝（rc=1）：不静默忽略半个字段"
else
  bad "未知后缀没有被拒"
fi

# 报告的"复算命令"必须对候选也成立：命令里不带 --roi 就会重算整帧，
# 表里写着 measured=0.00033，命令跑出来却是 0——比不给命令更误导。
if command -v python3 >/dev/null 2>&1; then
  python3 tools/pilot_report.py --jsonl "$CD/out.jsonl" --rules "$CD/rules.txt" \
      --list "$CD/c.txt" --packs "$CD/packs" --weights "$W" --title "候选批" \
      -o "$CD/rep.md" >"$CD/rep.log" 2>&1
  rep_rc=$?
  if [ "$rep_rc" -eq 0 ] && grep -q '| 候选数 | 3 |' "$CD/rep.md" \
     && grep -q '| 帧数 | 1 |' "$CD/rep.md" \
     && grep -q 'NG 率（按候选数） | 33.33%' "$CD/rep.md"; then
    ok "报告按候选计数：帧 1 / 候选 3，NG 率以候选为分母（不是拿记录数冲淡）"
  else
    bad "候选批报告计数不符（rc=$rep_rc）"
    sed 's/^/         /' "$CD/rep.md" | head -10
  fi
  cmd=$(grep -o '`build/bin/aicam --rules [^`]*`' "$CD/rep.md" | head -1 | tr -d '`')
  case "$cmd" in
    *--roi=0.25,0.25,0.5,0.5*) roi_in_cmd=1 ;;
    *) roi_in_cmd=0 ;;
  esac
  if [ "$roi_in_cmd" -eq 1 ]; then
    ok "候选 NG 行的复算命令带上了框（--roi），不重算整帧"
  else
    bad "候选 NG 行的复算命令没有框：$cmd"
  fi
  rc_cmd=99
  if [ -n "$cmd" ]; then
    $cmd >/dev/null 2>&1
    rc_cmd=$?
  fi
  if [ "$rc_cmd" -eq 20 ]; then
    ok "复算命令直接执行后重算出 NG（rc=20），与表内结论一致"
  else
    bad "复算命令跑不出 NG（rc=$rc_cmd）：$cmd"
  fi
  # 规则模式也要认命令行 --roi（否则报告给出的命令是"看起来能跑"的假证）
  $AIC --rules "$CD/rules.txt" "$W" "$CD/f.jpg" --roi=0.25,0.25,0.5,0.5 \
      >"$CD/roi.json" 2>/dev/null
  m_rules=$(grep 'R-4.2.2-l2' "$CD/roi.json" | sed 's/.*"measured":\([^,]*\).*/\1/')
  m_cand=$(grep '"frame_id":"f.jpg#mid"' "$CD/out.jsonl" | grep 'R-4.2.2-l2' | head -1 | sed 's/.*"measured":\([^,]*\).*/\1/')
  if [ -n "$m_rules" ] && [ "$m_rules" = "$m_cand" ] && grep -q '"roi":"0.25,0.25,0.5,0.5"' "$CD/roi.json"; then
    ok "规则模式认命令行 --roi，量值与候选记录逐位相同（$m_rules）"
  else
    bad "规则模式 --roi 未生效或量值不符（rules=$m_rules cand=$m_cand）"
  fi
  # 三套报告（评审/月报/审计）也得能吃候选批：报告里的复算命令不带框，
  # 就是把"这块 NG"写成"整帧 NG"，评审照着跑会对不上。
  python3 tools/report_build.py --kind review --jsonl "$CD/out.jsonl" --rules "$CD/rules.txt" \
      --list "$CD/c.txt" --packs "$CD/packs" --weights "$W" --title "候选批评审" \
      -o "$CD/rev.md" >"$CD/rev.log" 2>&1
  rev_rc=$?
  if [ "$rev_rc" -eq 0 ] && grep -q -- '--roi=0.25,0.25,0.5,0.5' "$CD/rev.md" \
     && grep -q 'f.jpg#mid' "$CD/rev.md"; then
    ok "评审报告能出候选批，行内带候选标识与复算框"
  else
    bad "评审报告在候选批上失败（rc=$rev_rc）"
    sed 's/^/         /' "$CD/rev.log" | tail -4
  fi
  # 服务化要能吃"帧 + 旁车候选清单"：检测器写 a.jpg.cand，服务照旧一轮跑完；
  # 已处理清单必须按帧名记，不能把带后缀的行写进去——否则这张图每轮都会被重判。
  sd="$TMP/svc"
  mkdir -p "$sd/in" "$sd/work"
  cp test/data/t420.jpg "$sd/in/a.jpg"
  cp test/data/t444.jpg "$sd/in/b.jpg"
  printf 'roi=0,0,1,1 id=full\nroi=0.25,0.25,0.5,0.5 id=mid\n' >"$sd/in/a.jpg.cand"
  cp "$CD/rules.txt" "$sd/rules.txt"
  cp test/data/clip_tiny_template.aicw "$sd/"
  bash tools/aicam-serve.sh --rules "$sd/rules.txt" --weights "$W" \
      --inbox "$sd/in" --work "$sd/work" --once >/dev/null 2>&1
  svc_rc=$?
  n_rec=$(grep -c "" "$sd/work/decisions.jsonl" 2>/dev/null)
  if [ "$svc_rc" -eq 0 ] && [ "$n_rec" -eq 6 ] \
     && grep -q 'a.jpg#mid' "$sd/work/decisions.jsonl" \
     && [ "$(grep -c "" "$sd/work/seen.list")" -eq 2 ]; then
    ok "服务一轮吃下 2 帧 3 候选、出 6 条记录；已处理清单按帧名记（不会是 3 行带后缀）"
  else
    bad "服务候选旁车未按预期（rc=$svc_rc 记录=$n_rec seen=$(wc -l <"$sd/work/seen.list" 2>/dev/null)）"
    grep -E 'cycle' "$sd/work/serve.log" | tail -2
  fi

  # A-12 第二条硬门槛要能量：P95 计时器先钉口径（含进程启动、取帧、前向、写记录）。
  # 用小权重只验"量得出来且能判失败"，门槛值等真实权重再定。
  lat_out=$(python3 tools/latency_p95.py --rules "$CD/rules.txt" --weights "$W" \
      --frames test/data/t420.jpg,test/data/t444.jpg --repeat 3 --warmup 1 \
      --threshold-ms 2500 2>&1)
  lat_rc=$?
  if [ "$lat_rc" -eq 0 ] && printf '%s' "$lat_out" | grep -q 'P50=' \
     && printf '%s' "$lat_out" | grep -q 'verdict: PASS'; then
    ok "P95 计时器出 P50/P95/max 且判 PASS"
  else
    bad "P95 计时器未按预期（rc=$lat_rc）"
    printf '%s\n' "$lat_out" | sed 's/^/         /'
  fi
  python3 tools/latency_p95.py --rules "$CD/rules.txt" --weights "$W" \
      --frames test/data/t420.jpg --repeat 2 --warmup 0 --threshold-ms 0.1 \
      >/dev/null 2>&1
  lat_bad=$?
  if [ "$lat_bad" -eq 1 ]; then
    ok "门槛收紧到 0.1ms 时判 FAIL（rc=1，门禁不会永远绿的）"
  else
    bad "超门槛没有判失败（rc=$lat_bad）"
  fi

  # R-09 容量表：判定单线程、靠多进程扩。这里只验"量得出来、表能读、参数能挡"，
  # 具体容量随机器与权重变，不在回归里断言数值。
  python3 tools/capacity_probe.py --rules "$CD/rules.txt" --weights "$W" \
      --frames test/data/t420.jpg --total 24 --workers 1,2 \
      --out "$TMP/cap.md" >"$TMP/cap.log" 2>&1
  cap_rc=$?
  if [ "$cap_rc" -eq 0 ] && grep -q '吞吐 (帧/秒)' "$TMP/cap.md" \
     && grep -q '拐点' "$TMP/cap.md"; then
    ok "容量表出档位、吞吐与拐点结论"
  else
    bad "容量表未按预期（rc=$cap_rc）"
    sed 's/^/         /' "$TMP/cap.log" | tail -4
  fi
  python3 tools/capacity_probe.py --rules "$CD/rules.txt" --weights "$W" \
      --frames test/data/t420.jpg --total 0 --out "$TMP/cap2.md" >/dev/null 2>&1
  if [ $? -eq 2 ]; then
    ok "总帧数小于帧集合时直接拒（rc=2，不给出误导性的吞吐）"
  else
    bad "容量表参数校验失效"
  fi

  # 场景脚手架：三套模板都要能生成；演示值填完后必须真能被 --rules 读并出结论
  sc="$TMP/scene"
  rm -rf "$sc"; mkdir -p "$sc"
  sc_ok=1
  for s2 in ocr assembly color; do
    python3 tools/scenario_init.py --scene "$s2" --out "$sc/$s2" >/dev/null 2>&1 || sc_ok=0
    [ -f "$sc/$s2/rules.tpl" ] && [ -f "$sc/$s2/quota.md" ] \
      && [ -f "$sc/$s2/field_map.json" ] || sc_ok=0
  done
  if [ "$sc_ok" -eq 1 ]; then
    ok "三套场景脚手架齐备（规则模板/配额表/字段映射各一份）"
  else
    bad "场景脚手架缺件"
  fi
  python3 tools/scenario_init.py --scene ocr --out "$sc/ocr_demo" --demo \
      --weights "$(dirname "$CD/rules.txt")/clip_tiny_template.aicw" >/dev/null 2>&1
  mkdir -p "$sc/packs"
  "$AIC" --rules "$sc/ocr_demo/rules.txt" "$W" test/data/t420.jpg "$sc/packs" \
      >"$sc/run.log" 2>&1
  sc_rc=$?
  if [ "$sc_rc" -eq 0 ] && [ "$(grep -c 'aicam.decision' "$sc/run.log")" -eq 2 ] \
     && [ "$(ls -1 "$sc/packs"/*.evp 2>/dev/null | wc -l)" -eq 2 ]; then
    ok "演示值填完即能被 --rules 读：2 条条款各出 1 条记录与 1 份包"
  else
    bad "场景模板填完跑不通（rc=$sc_rc）"
    sed 's/^/         /' "$sc/run.log" | tail -4
  fi

  # 验收 A4 的工具侧：随机抽包可复述（固定种子）、逐份离线复现、坏了就判不过
  au="$TMP/audit"
  rm -rf "$au"; mkdir -p "$au/packs"
  sed 's/0.002000/0.000000001/' test/data/rules_demo.txt >"$au/rules.txt"
  cp test/data/clip_tiny_template.aicw "$au/"
  printf '%s\n%s\n' "$(pwd)/test/data/t420.jpg" "$(pwd)/test/data/t444.jpg" >"$au/list.txt"
  "$AIC" --batch "$au/rules.txt" "$W" "$au/list.txt" "$au/dec.jsonl" "$au/packs" \
      >/dev/null 2>&1
  n_au=$(ls -1 "$au/packs"/*.evp 2>/dev/null | wc -l)
  python3 tools/evp_audit.py --packs "$au/packs" --weights "$W" \
      --template "$au/clip_tiny_template.aicw" --sample 3 --seed 7       --out "$au/a1.md" >"$au/a1.log" 2>&1
  au_rc=$?
  if [ "$au_rc" -eq 0 ] && [ "$n_au" -ge 1 ] && grep -q '抽查全过' "$au/a1.md"; then
    ok "随机抽查：$n_au 份包里抽 3 份，逐份复现九项一致"
  else
    bad "抽查工具未按预期（rc=$au_rc 包=$n_au）"
    sed 's/^/         /' "$au/a1.log" | tail -3
  fi
  first_pack=$(ls -1 "$au/packs"/*.evp | head -1)
  printf '\x00' >>"$first_pack"
  python3 tools/evp_audit.py --packs "$au/packs" --weights "$W" \
      --template "$au/clip_tiny_template.aicw" --sample 3 --seed 7       --out "$au/a2.md" >/dev/null 2>&1
  if [ $? -eq 1 ] && grep -q '抽查不通过' "$au/a2.md"; then
    ok "包里多一个字节：整目录校验即点名，抽查结论为不通过（rc=1）"
  else
    bad "坏包没有被抽查判出来"
  fi

  # 评审问答：按帧号答"为什么 NG / 差多少 / 证据在哪"，并当场复现
  ex_pack=$(ls -1 "$CD"/packs/*mid* 2>/dev/null | head -1)
  if [ -n "$ex_pack" ]; then
    python3 tools/explain.py --jsonl "$CD/out.jsonl" --rules "$CD/rules.txt" \
        --packs "$CD/packs" --frame 'f.jpg#mid' --weights "$W" \
        --template "$CD/clip_tiny_template.aicw" -o "$TMP/why.md" >/dev/null 2>&1
    ex_rc=$?
    if [ "$ex_rc" -eq 0 ] && grep -q '已越过阈值' "$TMP/why.md" \
       && grep -q '复现一致（9 项）' "$TMP/why.md"; then
      ok "按帧号答疑：给出余量、包路径，并当场复现九项一致"
    else
      bad "答疑工具未按预期（rc=$ex_rc）"
      sed 's/^/         /' "$TMP/why.md" 2>/dev/null | tail -6
    fi
    # 候选包的复现必须按记录里的 roi 裁同一块区域；不裁会落在 features 首处差异
    "$AIC" --replay "$ex_pack" "$W" "$CD/clip_tiny_template.aicw" >"$TMP/replay_mid.log" 2>&1
    if [ $? -eq 0 ] && grep -q '复现一致（9 项）' "$TMP/replay_mid.log"; then
      ok "带 roi 的证据包能独立复现（复现按记录里的框重算）"
    else
      bad "带 roi 的证据包复现不一致（复现没按记录里的框裁区域）"
      grep -E 'result|差异' "$TMP/replay_mid.log" | tail -3
    fi
  fi

  # 甲-2c：检测器原样输出（COCO/YOLO）转旁车。重点不是"能转"，是两种口径算出同一组框。
  dc="$TMP/detc"
  rm -rf "$dc"; mkdir -p "$dc/frames" "$dc/y"
  cp test/data/t420.jpg test/data/t444.jpg "$dc/frames/"
  cat >"$dc/coco.json" <<'EOF'
{"images":[{"id":1,"file_name":"t420.jpg","width":800,"height":600},
           {"id":2,"file_name":"t444.jpg","width":800,"height":600}],
 "annotations":[{"image_id":1,"bbox":[200,150,400,300],"category_id":1},
                {"image_id":1,"bbox":[0,0,800,600],"category_id":2},
                {"image_id":2,"bbox":[900,0,100,100],"category_id":3}]}
EOF
  python3 tools/det_to_cand.py --format coco --det "$dc/coco.json" --images "$dc/frames" \
      --out "$dc/frames" >"$dc/coco.log" 2>&1
  dc_rc=$?
  if [ "$dc_rc" -eq 1 ] && [ -f "$dc/frames/t420.jpg.cand" ] \
     && [ "$(wc -l <"$dc/frames/t420.jpg.cand")" -eq 2 ] \
     && [ ! -f "$dc/frames/t444.jpg.cand" ]; then
    ok "COCO→旁车：2 框成文、越界框整帧跳过（rc=1，不静默裁剪）"
  else
    bad "COCO 转换不符（rc=$dc_rc）"
    sed 's/^/         /' "$dc/coco.log" | tail -4
  fi
  # 同一组框换 YOLO 归一化表述，换算结果必须逐字相同
  printf '0 0.5 0.5 0.5 0.5\n1 0.5 0.5 1 1\n' >"$dc/y/t420.txt"
  python3 tools/det_to_cand.py --format yolo --det "$dc/y" --images "$dc/frames" \
      --width 800 --height 600 --out "$dc/yout" >"$dc/yolo.log" 2>&1
  if cmp -s <(sed 's/ id=.*//' "$dc/frames/t420.jpg.cand") \
            <(sed 's/ id=.*//' "$dc/yout/t420.jpg.cand"); then
    ok "YOLO 归一化与 COCO 像素两种口径的 roi 逐字相同（id 由各自类别命名，允许不同）"
  else
    bad "两种检测口径换算不一致（同一框不该得出两个旁车文件）"
  fi
  mkdir -p "$dc/work"
  cp "$CD/rules.txt" "$dc/rules.txt"
  cp test/data/clip_tiny_template.aicw "$dc/"
  bash tools/aicam-serve.sh --rules "$dc/rules.txt" --weights "$W" \
      --inbox "$dc/frames" --work "$dc/work" --once >/dev/null 2>&1
  dc_srv=$?
  n_dc=$(grep -c "" "$dc/work/decisions.jsonl" 2>/dev/null)
  if [ "$dc_srv" -eq 0 ] && [ "$n_dc" -eq 6 ] \
     && grep -q 't420.jpg#1_1' "$dc/work/decisions.jsonl"; then
    ok "转换产物直接进服务：2 帧 3 候选 → 6 条记录（id 落到 frame_id）"
  else
    bad "转换产物进服务不符（rc=$dc_srv 记录=$n_dc）"
  fi
else
  echo "  [SKIP] 无 python3，跳过候选批报告"
fi

# 真实尺寸帧：1216x2160 的 BMP（2.6MB/张）走完整链路
# 这三条锁住两个只有在真帧上才暴露的容量缺陷：
#   ① 包体不能切在证据区（不跨帧释放 → 第 4 张就装不下）
#   ② 复现的解码 arena 不能借证据区（7.9MB RGB 直接 no memory budget）
if command -v python3 >/dev/null 2>&1; then
  bd="$TMP/bigframe"
  mkdir -p "$bd/packs" "$bd/frames"
  python3 - "$bd/frames" <<'PY'
import struct, sys, os
d = sys.argv[1]
w, h = 1216, 2160
row = w
pad = (4 - row % 4) % 4
stride = row + pad
body = bytearray()
for y in range(h):
    line = bytes(((x * 7 + y * 3) % 251) for x in range(w))
    body += line + b"\x00" * pad
hdr = b"BM" + struct.pack("<IHHI", 14 + 40 + 1024, 0, 0, 14 + 40 + 1024)
info = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 8, 0, len(body), 2835, 2835, 256, 0)
pal = bytes()
for i in range(256):
    pal += bytes((i, i, i, 0))
for k in range(6):
    open(os.path.join(d, "big%02d.bmp" % k), "wb").write(hdr + info + pal + body)
PY
  cp test/data/clip_tiny_template.aicw "$bd/"
  printf 'C-1 l2 0.002000 clip_tiny_template.aicw 4.2.2\n' > "$bd/rules.txt"
  ls "$bd/frames"/*.bmp > "$bd/list.txt"
  "$AIC" --batch "$bd/rules.txt" "$W" "$bd/list.txt" "$bd/dec.jsonl" "$bd/packs" \
      >"$bd/batch.log" 2>&1
  b_rc=$?
  n_pack=$(ls "$bd/packs" 2>/dev/null | grep -c '\.evp$')
  big_pack=$(ls -S "$bd/packs"/*.evp 2>/dev/null | head -1)
  big_sz=$(stat -c %s "$big_pack" 2>/dev/null || echo 0)
  if [ "$b_rc" -eq 20 ] && [ "$n_pack" -eq 6 ] && [ "$big_sz" -gt 2600000 ]; then
    ok "真尺寸帧（1216x2160 BMP）连出 6 份包：包体不占证据区、不跨帧累积"
  else
    bad "真尺寸帧出包不符（rc=$b_rc 包=$n_pack 最大包=$big_sz 字节）"
  fi
  "$AIC" --verify "$big_pack" >/dev/null 2>&1
  if [ $? -eq 0 ]; then
    ok "2.6MB 的真尺寸包自校验通过"
  else
    bad "真尺寸包自校验不通过（$big_pack）"
  fi
  "$AIC" --replay "$big_pack" "$W" test/data/clip_tiny_template.aicw >"$bd/replay.log" 2>&1
  r_rc=$?
  if [ "$r_rc" -eq 0 ] && grep -q '复现一致' "$bd/replay.log"; then
    ok "真尺寸包能独立复现（解码走帧区，不再借证据区）"
  else
    bad "真尺寸包复现失败（rc=$r_rc）"
  fi
else
  echo "  [SKIP] 无 python3，跳过大帧容量用例"
fi

echo
if [ "$fail" -eq 0 ]; then
  echo "regress: all green"
  rm -rf "$TMP"
  exit 0
fi
echo "regress: $fail 项失败（临时目录 $TMP 保留）"
exit 1
