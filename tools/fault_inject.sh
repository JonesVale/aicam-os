#!/usr/bin/env bash
# tools/fault_inject.sh —— D-06 故障注入与恢复：八类现场故障，逐类注入、逐类自证
#
# 判据不是“程序没崩”，而是“坏条件撤除后，下一轮自己恢复，且没丢记录、没重判”。
# 每一类都按三步走：注入 → 观察（服务不退、日志留痕）→ 撤除 → 确认恢复与进度。
#
# 用法：
#   tools/fault_inject.sh [--aicam bin/aicam] [--rules etc/rules.txt] [--weights w.aicw]
#                         [--only F3] [--keep] [-v]
#
# 退出码：0 八类全通过；1 有类别未通过；2 参数或输入不成立。
#
# 八类故障：
#   F1 坏帧（截断图）        F2 收件目录消失        F3 权重容器损坏
#   F4 包目录被普通文件占位  F5 网关拒连            F6 网关回 500
#   F7 kill -9 遗留锁        F8 包目录失控（容量上限）
#
# 注：F2/F3/F4 用“路径消失 / 文件损坏 / 目录被普通文件占位”制造故障，不用 chmod。
# 这套工具常以 root 跑（容器、systemd），root 无视文件权限，chmod 造不出故障——
# 一个在 root 下永远通过的用例，等于没写。

set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)

AIC="$ROOT/build/bin/aicam"
RULES="$ROOT/test/data/rules_demo.txt"
WEIGHTS="$ROOT/test/data/clip_tiny.aicw"
ONLY=""
KEEP=0
VERB=0

while [ $# -gt 0 ]; do
  case "$1" in
    --aicam)   AIC="$2"; shift 2 ;;
    --rules)   RULES="$2"; shift 2 ;;
    --weights) WEIGHTS="$2"; shift 2 ;;
    --only)    ONLY="$2"; shift 2 ;;
    --keep)    KEEP=1; shift ;;
    -v|--verbose) VERB=1; shift ;;
    -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
    *) echo "未知参数: $1" >&2; exit 2 ;;
  esac
done

for f in "$AIC" "$RULES" "$WEIGHTS"; do
  [ -f "$f" ] || { echo "缺文件: $f" >&2; exit 2; }
done

TMP=$(mktemp -d /tmp/aicam-fault-XXXXXX)
PASS=0
FAIL=0
FAILED_LIST=""
BG_PID=""
SINK_PID=""
PORT=""

cleanup() {
  [ -n "$BG_PID" ] && kill -9 "$BG_PID" 2>/dev/null
  [ -n "$SINK_PID" ] && kill -9 "$SINK_PID" 2>/dev/null
  if [ -d "$TMP" ] && [ "$KEEP" -eq 0 ]; then
    chmod -R 755 "$TMP" 2>/dev/null
    rm -rf "$TMP"
  fi
}
trap cleanup EXIT INT TERM

ok()   { PASS=$((PASS + 1)); printf '  [OK]   %s\n' "$1"; }
bad()  { FAIL=$((FAIL + 1)); FAILED_LIST="$FAILED_LIST $2"; printf '  [FAIL] %s\n' "$1"; }
step() { [ "$VERB" -eq 1 ] && printf '         · %s\n' "$1"; return 0; }
want() { [ -z "$ONLY" ] || [ "$ONLY" = "$1" ]; }

reset_env() {
  chmod -R 755 "$TMP" 2>/dev/null
  rm -rf "$TMP/inbox" "$TMP/work" "$TMP/spool"
  mkdir -p "$TMP/inbox"
  cp "$ROOT/test/data/t420.jpg" "$ROOT/test/data/other.jpg" "$ROOT/test/data/t444.jpg" "$TMP/inbox/"
}

# 前台单轮；$1=日志名，其后为额外服务参数（后出现者覆盖先出现的，可换 inbox/weights）
run_once() {
  local name="$1"; shift
  timeout 40 bash "$HERE/aicam-serve.sh" --rules "$RULES" --weights "$WEIGHTS" \
      --inbox "$TMP/inbox" --work "$TMP/work" --once "$@" >"$TMP/$name.out" 2>&1
}

run_bg() {
  bash "$HERE/aicam-serve.sh" --rules "$RULES" --weights "$WEIGHTS" \
      --inbox "$TMP/inbox" --work "$TMP/work" --interval 1 >"$TMP/bg.out" 2>&1 &
  BG_PID=$!
  sleep 1
}

stop_bg() {
  [ -n "$BG_PID" ] || return 0
  kill -TERM "$BG_PID" 2>/dev/null
  for _ in 1 2 3 4 5 6 7 8 9 10; do
    kill -0 "$BG_PID" 2>/dev/null || break
    sleep 0.5
  done
  kill -9 "$BG_PID" 2>/dev/null
  wait "$BG_PID" 2>/dev/null
  BG_PID=""
}

recs() { cat "$TMP/work/decisions.jsonl" 2>/dev/null | wc -l | tr -d ' '; }
has_log() { grep -q "$1" "$TMP/work/serve.log" 2>/dev/null; }
last_cycle() { grep ' cycle ' "$TMP/work/serve.log" 2>/dev/null | tail -1; }
skip_of() { printf '%s' "$1" | sed -n 's/.* skip=\([0-9]*\).*/\1/p'; }

start_sink() {
  python3 "$HERE/http_sink.py" --port 0 --status "${2:-200}" --count 999 --out "$1" \
      >"$TMP/sink.log" 2>&1 &
  SINK_PID=$!
  PORT=""
  for _ in 1 2 3 4 5 6 7 8 9 10 11 12; do
    PORT=$(sed -n 's/^READY \([0-9]*\).*/\1/p' "$TMP/sink.log" 2>/dev/null | head -1)
    [ -n "$PORT" ] && return 0
    sleep 0.3
  done
  return 1
}

stop_sink() {
  [ -n "$SINK_PID" ] || return 0
  kill "$SINK_PID" 2>/dev/null
  wait "$SINK_PID" 2>/dev/null
  SINK_PID=""
}

# ------------------------------------------------------------------ F1 坏帧
f1() {
  reset_env
  head -c 400 "$ROOT/test/data/t420.jpg" >"$TMP/inbox/zz_truncated.jpg"
  run_once f1
  local rc=$? n skip
  n=$(recs)
  skip=$(skip_of "$(last_cycle)")
  if [ "$rc" -eq 0 ] && [ "${n:-0}" -ge 6 ] && [ "${skip:-0}" -ge 1 ]; then
    ok "F1 坏帧：截断图被跳过（skip=$skip），其余 3 帧 × 2 条款 = 6 条记录照常产出"
    step "日志：$(last_cycle)"
  else
    bad "F1 坏帧未按预期降级（rc=$rc 记录=${n:-0} skip=${skip:-0}）" F1
  fi
}

# ------------------------------------------------------------------ F2 收件目录消失
# 服务启动时就校验 inbox 存在，所以“目录消失”必须在运行中制造：起服务、把目录挪走、
# 等一轮失败、再挪回来。这才是现场的样子（NFS 抖动、产线软件重启会短暂掉目录）。
f2() {
  reset_env
  run_bg
  sleep 1
  mv "$TMP/inbox" "$TMP/inbox_off"
  sleep 2
  mv "$TMP/inbox_off" "$TMP/inbox"
  cp "$ROOT/test/data/t420.jpg" "$TMP/inbox/back.jpg"
  sleep 2
  stop_bg
  local n rc_last
  n=$(recs)
  rc_last=$(printf '%s' "$(last_cycle)" | sed -n 's/.* rc=\([0-9]*\).*/\1/p')
  if [ "${n:-0}" -ge 6 ] && [ "${rc_last:-9}" != "2" ] && has_log 'cycle-warn inbox-missing'; then
    ok "F2 收件目录消失又回来：中间轮留 cycle-warn inbox-missing 不退，目录恢复后自动续判（末轮 rc=$rc_last，共 $n 条）"
  else
    bad "F2 收件目录抖动恢复不符（记录=${n:-0} 末轮 rc=${rc_last:-?} 或未留痕）" F2
  fi
}

# ------------------------------------------------------------------ F3 权重容器损坏
f3() {
  reset_env
  head -c 300 "$WEIGHTS" >"$TMP/bad.aicw"
  run_once f3 --weights "$TMP/bad.aicw"
  local rc1=$? base rc2 n
  base=$(recs)
  run_once f3b
  rc2=$?
  n=$(recs)
  if [ "$rc1" -ne 0 ] && [ "$rc2" -eq 0 ] && [ "${n:-0}" -ge 6 ] \
     && { has_log 'cycle-fail' || has_log 'cycle-error'; }; then
    ok "F3 权重容器损坏：当轮失败但不退（rc=$rc1，基线 ${base:-0} 条），换回完好权重后 rc=0、出 6 条"
  else
    bad "F3 权重损坏恢复不符（rc=$rc1/$rc2 记录 ${base:-0}→${n:-0}）" F3
  fi
}

# ------------------------------------------------------------------ F4 包目录被普通文件占位
f4() {
  reset_env
  mkdir -p "$TMP/work"
  : >"$TMP/work/packs"            # 包目录的位置被同名普通文件占住
  cp "$ROOT/test/data/tgray.jpg" "$TMP/inbox/ng.jpg"
  run_once f4 --pack-keep 5
  local rc1=$?
  rm -f "$TMP/work/packs"
  run_once f4b --pack-keep 5
  local rc2=$? np
  np=$(ls "$TMP/work/packs" 2>/dev/null | wc -l | tr -d ' ')
  if [ "$rc1" -ne 0 ] && [ "$rc2" -eq 0 ] && [ "${np:-0}" -ge 1 ] \
     && { has_log 'cycle-fail' || has_log 'cycle-error'; }; then
    ok "F4 包目录被占位：出包失败当轮记 cycle-fail 不退（rc=$rc1），腾出位置后补出 $np 份 NG 包"
  else
    bad "F4 包目录故障恢复不符（rc=$rc1/$rc2 份数=${np:-0}）" F4
  fi
}

# ------------------------------------------------------------------ F5 网关拒连
f5() {
  reset_env
  run_once f5 --push http://127.0.0.1:9/ingest --push-timeout-ms 500
  local rc1=$? n sp1 rc2 sp2 got
  n=$(recs)
  sp1=$(cat "$TMP/work/spool/push-spool.jsonl" 2>/dev/null | wc -l | tr -d ' ')
  start_sink "$TMP/got5.jsonl" 200 || { bad "F5 接收端未起来，无法验证补投" F5; return; }
  "$AIC" --spool-flush "$TMP/work/spool" --push "http://127.0.0.1:$PORT/ingest" \
      --push-timeout-ms 1000 >>"$TMP/f5.out" 2>&1
  rc2=$?
  sp2=$(cat "$TMP/work/spool/push-spool.jsonl" 2>/dev/null | wc -l | tr -d ' ')
  sleep 0.3
  got=$(cat "$TMP/got5.jsonl" 2>/dev/null | wc -l | tr -d ' ')
  stop_sink
  if [ "$rc1" -eq 0 ] && [ "${n:-0}" -ge 6 ] && [ "${sp1:-0}" -ge 6 ] \
     && [ "$rc2" -eq 0 ] && [ "${sp2:-1}" = "0" ] && [ "${got:-0}" -eq "${sp1:-0}" ]; then
    ok "F5 网关拒连：$sp1 条进缓存、记录照常落盘（rc=$rc1），网关起来后补投全数送达（$got 条，缓存清空）"
  else
    bad "F5 网关拒连恢复不符（rc=$rc1/$rc2 记录 ${n:-0} 缓存 $sp1→${sp2:-?} 送达 ${got:-0}）" F5
  fi
}

# ------------------------------------------------------------------ F6 网关回 500
f6() {
  reset_env
  start_sink "$TMP/got6.jsonl" 500 || { bad "F6 接收端未起来" F6; return; }
  run_once f6 --push "http://127.0.0.1:$PORT/ingest" --push-timeout-ms 1000
  local rc1=$? n sp1 rc2 sp2
  n=$(recs)
  sp1=$(cat "$TMP/work/spool/push-spool.jsonl" 2>/dev/null | wc -l | tr -d ' ')
  stop_sink
  start_sink "$TMP/got6b.jsonl" 200 || { bad "F6 二次接收端未起来" F6; return; }
  "$AIC" --spool-flush "$TMP/work/spool" --push "http://127.0.0.1:$PORT/ingest" \
      --push-timeout-ms 1000 >>"$TMP/f6.out" 2>&1
  rc2=$?
  sp2=$(cat "$TMP/work/spool/push-spool.jsonl" 2>/dev/null | wc -l | tr -d ' ')
  stop_sink
  if [ "$rc1" -eq 0 ] && [ "${n:-0}" -ge 6 ] && [ "${sp1:-0}" -ge 6 ] \
     && [ "$rc2" -eq 0 ] && [ "${sp2:-1}" = "0" ]; then
    ok "F6 网关回 500：不把“连上了”当送达（$sp1 条进缓存、记录照常），换回 200 后补投成功并清空"
  else
    bad "F6 网关 500 恢复不符（rc=$rc1/$rc2 记录 ${n:-0} 缓存 $sp1→${sp2:-?}）" F6
  fi
}

# ------------------------------------------------------------------ F7 kill -9 遗留锁
f7() {
  reset_env
  run_once f7 >/dev/null 2>&1
  local base rc now
  base=$(recs)
  run_bg
  kill -9 "$BG_PID" 2>/dev/null
  wait "$BG_PID" 2>/dev/null
  BG_PID=""
  [ -d "$TMP/work/serve.lock" ] || mkdir -p "$TMP/work/serve.lock"
  cp "$ROOT/test/data/t420.jpg" "$TMP/inbox/late.jpg"
  run_once f7b
  rc=$?
  now=$(recs)
  if [ "$rc" -eq 0 ] && [ "${now:-0}" -gt "${base:-0}" ] && has_log 'stale-lock'; then
    ok "F7 kill -9 遗留锁：pid 探活判为遗留并自动接管（stale-lock），新帧继续判（$base → $now 条）"
  else
    bad "F7 遗留锁未接管（rc=$rc 记录 $base→${now:-0}）" F7
  fi
}

# ------------------------------------------------------------------ F8 包目录失控
f8() {
  reset_env
  local i np rc
  for i in 1 2 3 4 5; do cp "$ROOT/test/data/tgray.jpg" "$TMP/inbox/g$i.jpg"; done
  run_once f8 --pack-keep 2
  rc=$?
  np=$(ls "$TMP/work/packs" 2>/dev/null | wc -l | tr -d ' ')
  if [ "$rc" -eq 0 ] && [ "${np:-99}" -le 2 ] && [ "${np:-0}" -ge 1 ]; then
    ok "F8 包目录失控：一夜 5 帧全 NG，--pack-keep 2 下仍只剩 $np 份包，磁盘不会被写满"
  else
    bad "F8 包滚动未生效（rc=$rc 份数=${np:-?}）" F8
  fi
}

echo "故障注入与恢复（D-06）：八类故障，逐类注入、逐类自证"
echo "  临时目录 $TMP"
echo

for id in F1 F2 F3 F4 F5 F6 F7 F8; do
  want "$id" || continue
  fn=$(printf '%s' "$id" | tr 'A-Z' 'a-z')
  "$fn"
done

echo
printf '  通过 %d 类，未通过 %d 类%s\n' "$PASS" "$FAIL" "${FAILED_LIST:+（失败：$FAILED_LIST）}"
[ "$FAIL" -eq 0 ]
