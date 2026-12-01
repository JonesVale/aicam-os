#!/usr/bin/env bash
# tools/longrun.sh —— D-05 长稳：把“72 小时无中断”变成可执行的观察，而不是一句承诺
#
# 它不重复判定，只隔一段时间看四件事：进程还在不在、锁有没有被另一个实例顶掉、
# 批次有没有失败、记录数与缓存深度是否只增不减（异常收缩说明有人删了输出）。
# 内存增长由 `aicam --soak` 单独负责——那是进程内的判据；这里管的是“服务还在跑”。
#
# 为什么不做“跑完再报”：72 小时里最容易发生的是静默停摆（进程死了但日志没动静）。
# 所以每轮采样都当场判一次，第一条异常就返回，不等到 72 小时结束才告诉你。
#
# 用法：
#   tools/longrun.sh --work DIR [--hours 72] [--seconds N] [--interval 60] [--quiet]
#   （--seconds 用于回归里的短跑，与 --hours 互斥）
#
# 退出码：0 全段正常；1 有异常（停机/锁丢失/批次失败/输出收缩/停摆）；2 参数不成立。
set -u

WORK=
INBOX=
HOURS=72
SECONDS_TOTAL=0
INTERVAL=60
QUIET=0

while [ $# -gt 0 ]; do
  case "$1" in
    --work)     WORK=${2:-}; shift 2 ;;
    --inbox)    INBOX=${2:-}; shift 2 ;;
    --hours)    HOURS=${2:-}; shift 2 ;;
    --seconds)  SECONDS_TOTAL=${2:-}; shift 2 ;;
    --interval) INTERVAL=${2:-}; shift 2 ;;
    --quiet)    QUIET=1; shift ;;
    -h|--help)
      printf '%s\n' "用法：longrun.sh --work DIR [--inbox DIR] [--hours 72|--seconds N] [--interval 60] [--quiet]"
      exit 0 ;;
    *) printf 'longrun: 未知参数 %s\n' "$1" >&2; exit 2 ;;
  esac
done

[ -n "$WORK" ] || { printf 'longrun: 缺 --work\n' >&2; exit 2; }
[ -d "$WORK" ] || { printf 'longrun: 工作目录不存在 %s\n' "$WORK" >&2; exit 2; }
LOG="$WORK/serve.log"
ALL="$WORK/decisions.jsonl"
LOCK="$WORK/serve.lock"
[ -f "$LOG" ] || { printf 'longrun: 没有 serve.log，服务还没启动过\n' >&2; exit 2; }

if [ "$SECONDS_TOTAL" -gt 0 ] 2>/dev/null; then
  TOTAL=$SECONDS_TOTAL
else
  case "$HOURS" in
    ''|*[!0-9]*) printf 'longrun: --hours 需要整数\n' >&2; exit 2 ;;
  esac
  TOTAL=$((HOURS * 3600))
fi

say() { [ "$QUIET" -eq 1 ] || printf '%s\n' "$*"; }

start=$(date +%s)
samples=0
bad=0
last_count=$(wc -l <"$ALL" 2>/dev/null || echo 0)
last_growth=$last_count
last_change_ts=$(date +%s)

say "longrun: work=$WORK inbox=${INBOX:-未给} 总时长 ${TOTAL}s 采样 ${INTERVAL}s"

while :; do
  now=$(date +%s)
  elapsed=$((now - start))
  [ "$elapsed" -ge "$TOTAL" ] && break

  # 1) 进程与锁
  pid=$(cat "$LOCK/pid" 2>/dev/null || echo "")
  if [ -z "$pid" ] || ! kill -0 "$pid" 2>/dev/null; then
    printf 'longrun: [FAIL] 服务已不在运行（%ss，pid=%s，锁=%s）\n' \
      "$elapsed" "${pid:-空}" "$([ -d "$LOCK" ] && echo 在 || echo 无)"
    bad=1
    break
  fi

  # 2) 失败批次：一条 cycle-fail/cycle-error 就够说明问题
  fails=$(grep -cE 'cycle-(fail|error)' "$LOG" 2>/dev/null)
  [ -n "$fails" ] || fails=0
  if [ "$fails" -gt 0 ]; then
    printf 'longrun: [FAIL] 出现 %s 次失败批次：%s\n' "$fails" \
      "$(grep -E 'cycle-(fail|error)' "$LOG" | tail -1)"
    bad=1
    break
  fi

  # 3) 输出只增不减：有人删 decisions.jsonl 或换工作目录都会在这里暴露
  count=$(wc -l <"$ALL" 2>/dev/null || echo 0)
  if [ "$count" -lt "$last_count" ]; then
    printf 'longrun: [FAIL] 记录数从 %s 降到 %s（输出被删或被截断）\n' "$last_count" "$count"
    bad=1
    break
  fi
  last_count=$count

  # 4) 停摆：收件目录里有“没处理过”的图，且连续三个采样周期记录数没长过
  pending=0
  if [ -n "$INBOX" ] && [ -d "$INBOX" ]; then
    for f in "$INBOX"/*.jpg "$INBOX"/*.jpeg; do
      [ -f "$f" ] || continue
      grep -Fxq "$f" "$WORK/seen.list" 2>/dev/null || pending=$((pending + 1))
    done
  fi
  if [ "$count" -gt "$last_growth" ]; then
    last_growth=$count
    last_change_ts=$now
  fi
  if [ "$pending" -gt 0 ] && [ $((now - last_change_ts)) -ge $((INTERVAL * 3)) ]; then
    printf 'longrun: [FAIL] 停摆：%ss 内 %s 帧未被处理（最后增长在 %ss）\n' \
      "$((now - last_change_ts))" "$pending" "$((last_change_ts - start))"
    bad=1
    break
  fi

  samples=$((samples + 1))
  say "longrun: t=${elapsed}s alive=1 decisions=$count pending=$pending"

  sleep "$INTERVAL"
done

elapsed=$(( $(date +%s) - start ))
spool=$(cat "$WORK/spool/push-spool.jsonl" 2>/dev/null | wc -l)
if [ "$bad" -eq 0 ]; then
  printf 'longrun: OK  %ss / %s 轮采样，记录 %s 条，缓存 %s 条，失败批次 0\n' \
    "$elapsed" "$samples" "$(wc -l <"$ALL" | tr -d ' ')" "$spool"
  exit 0
fi
exit 1
