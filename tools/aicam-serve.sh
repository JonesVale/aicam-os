#!/usr/bin/env bash
# tools/aicam-serve.sh —— D-03 服务化：把判定引擎按“常驻取件”的方式跑起来
#
# 它不重写判定逻辑：每个周期把“新出现的帧”编成一份清单，交给 aicam --batch 跑，
# 再把记录追加到汇总文件。这样服务化不会引入第二套判定实现，回归与复现的口径
# 仍然只有一套。
#
# 三条设计取舍，都是现场踩过或预见得到的坑：
#   1. 已处理清单落盘（seen.list）：进程重启不会重判同一帧，也不会漏判新帧；
#      只有“这一批真的产出了记录”才记账，失败批次的帧留给下一轮重试。
#   2. 批次失败不退出：单帧坏图、磁盘满、权重被换，都不能让守护进程死循环重启；
#      记一行日志、按退避睡一会儿，下一轮继续。
#   3. SIGTERM 在周期边界生效：正在跑的批次跑完再退，输出不留半行。
#
# 用法：
#   tools/aicam-serve.sh --rules R --weights W --inbox DIR --work DIR \
#       [--interval 1] [--pack-keep N] [--pack-max-mb N] \
#       [--push URL] [--spool DIR] [--once] [--duration SEC] [--aicam PATH]
#
# 退出码：0 正常退出（含收到 SIGTERM）；2 参数/环境不成立；3 已有实例在跑；
#         4 最近一轮批次失败（--once 模式下直接返回该语义）。
set -u

AIC=build/bin/aicam
RULES=
WEIGHTS=
INBOX=
WORK=
INTERVAL=1
KEEP=
MAXMB=
PUSH=
SPOOL=
ONCE=0
DURATION=0
BACKOFF=2
MAX_BACKOFF=60
PUSH_TMO=

usage() {
  printf '%s\n' \
    "用法：aicam-serve.sh --rules R --weights W --inbox DIR --work DIR" \
    "        [--interval 1] [--pack-keep N] [--pack-max-mb N]" \
    "        [--push URL] [--spool DIR] [--once] [--duration SEC]" \
    "        [--aicam PATH] [--backoff S] [--push-timeout-ms N]"
}

die() { printf 'aicam-serve: %s\n' "$1" >&2; exit "${2:-2}"; }

while [ $# -gt 0 ]; do
  case "$1" in
    --rules)        RULES=${2:-}; shift 2 ;;
    --weights)      WEIGHTS=${2:-}; shift 2 ;;
    --inbox)        INBOX=${2:-}; shift 2 ;;
    --work)         WORK=${2:-}; shift 2 ;;
    --interval)     INTERVAL=${2:-}; shift 2 ;;
    --pack-keep)    KEEP=${2:-}; shift 2 ;;
    --pack-max-mb)  MAXMB=${2:-}; shift 2 ;;
    --push)         PUSH=${2:-}; shift 2 ;;
    --spool)        SPOOL=${2:-}; shift 2 ;;
    --push-timeout-ms) PUSH_TMO=${2:-}; shift 2 ;;
    --aicam)        AIC=${2:-}; shift 2 ;;
    --backoff)      BACKOFF=${2:-}; shift 2 ;;
    --once)         ONCE=1; shift ;;
    --duration)     DURATION=${2:-}; shift 2 ;;
    -h|--help)      usage; exit 0 ;;
    *)              die "未知参数：$1" ;;
  esac
done

[ -n "$RULES" ]   || die "缺 --rules"
[ -n "$WEIGHTS" ] || die "缺 --weights"
[ -n "$INBOX" ]   || die "缺 --inbox"
[ -n "$WORK" ]    || die "缺 --work"
[ -x "$AIC" ]     || die "找不到可执行文件：$AIC（用 --aicam 指定）"
[ -f "$RULES" ]   || die "规则集不存在：$RULES"
[ -f "$WEIGHTS" ] || die "权重不存在：$WEIGHTS"
[ -d "$INBOX" ]   || die "收件目录不存在：$INBOX"

mkdir -p "$WORK" "$WORK/cycle" || die "工作目录不可写：$WORK"
# 包目录不在这里硬死：它的位置可能被别的文件占住（磁盘满、人工误建、旧版本残留），
# 那是运行时故障，该由每个周期去试、去记 cycle-fail，而不是让服务起不来。
mkdir -p "$WORK/packs" 2>/dev/null || true
[ -n "$SPOOL" ] || SPOOL="$WORK/spool"

LOG="$WORK/serve.log"
SEEN="$WORK/seen.list"
ALL="$WORK/decisions.jsonl"

# 单实例：用 mkdir 的原子性做锁，避免“重启时新旧进程同时消费”。
# 但锁目录也会被硬死留下：kill -9、OOM、断电都不会执行收尾。这种遗留锁如果一律当
# “已有实例”，现场就是“服务再也起不来，只能手工删目录”——所以按 pid 探一次活。
LOCK="$WORK/serve.lock"
STALE_PID=""
if ! mkdir "$LOCK" 2>/dev/null; then
  OLD_PID=$(cat "$LOCK/pid" 2>/dev/null)
  if [ -n "$OLD_PID" ] && ! kill -0 "$OLD_PID" 2>/dev/null; then
    rm -rf "$LOCK"
    if mkdir "$LOCK" 2>/dev/null; then
      STALE_PID="$OLD_PID"
    else
      die "锁目录无法回收（$LOCK）" 3
    fi
  else
    die "已有实例在运行（pid ${OLD_PID:-未知}；确认无进程后再手工删除 $LOCK）" 3
  fi
fi
PID_FILE="$LOCK/pid"
printf '%s\n' "$$" >"$PID_FILE"

STOP=0
on_term() { STOP=1; }
trap on_term TERM INT

log() {
  printf '%s %s\n' "$(date '+%Y-%m-%dT%H:%M:%S%z')" "$1" >>"$LOG"
}

touch "$SEEN" "$ALL"
log "start pid=$$ inbox=$INBOX work=$WORK interval=${INTERVAL}s keep=${KEEP:-none} maxmb=${MAXMB:-none} push=${PUSH:-off}"
if [ -n "$STALE_PID" ]; then
  log "stale-lock pid=$STALE_PID（进程已不在，锁由本实例接管）"
fi

START_TS=$(date +%s)
FAILED_CYCLES=0
BATCHES=0
FRAMES=0
LAST_RC=0

# 新帧 = 收件目录里的图片，减去已处理清单里的名字。
# 用 while read 而非数组拼接：帧数多时命令行长度会炸，清单文件更稳。
collect_new() {
  local out=$1
  local frames=$2
  : >"$out"
  : >"$frames"
  local f side ln
  for f in "$INBOX"/*.jpg "$INBOX"/*.jpeg "$INBOX"/*.JPG; do
    [ -f "$f" ] || continue
    if ! grep -Fxq "$f" "$SEEN"; then
      printf '%s\n' "$f" >>"$frames"
      # 候选旁车：检测器把多个候选框写到 <帧>.cand，一行一个 roi=/id= 后缀。
      # 没有旁车就按整帧判——两种情形共用同一条判定链路。
      side="$f.cand"
      if [ -f "$side" ]; then
        while IFS= read -r ln || [ -n "$ln" ]; do
          case "$ln" in
            ""|\#*) continue ;;
          esac
          printf '%s %s\n' "$f" "$ln" >>"$out"
        done <"$side"
      else
        printf '%s\n' "$f" >>"$out"
      fi
    fi
  done
}

cycle() {
  local list="$WORK/cycle/list.txt"
  local rec="$WORK/cycle/out.jsonl"
  local err="$WORK/cycle/err.txt"
  local n
  # 收件目录不在（挂载掉了、产线软件重启把目录删了）时不能静默空转：日志里必须留一行，
  # 否则现场看到的是“服务在跑、一直没记录”，却不知道该去查路径。
  if [ ! -d "$INBOX" ]; then
    log "cycle-warn inbox-missing path=$INBOX"
    return 1
  fi
  local flist="$WORK/cycle/frames.txt"
  collect_new "$list" "$flist"
  local nf
  nf=$(wc -l <"$flist" | tr -d ' ')
  n=$(wc -l <"$list" | tr -d ' ')
  if [ "$n" = "0" ]; then
    # 缓存里有积压就补投一次，避免“网关恢复了但没人补”
    if [ -n "$PUSH" ] && [ -s "$SPOOL/push-spool.jsonl" ]; then
      "$AIC" --spool-flush "$SPOOL" --push "$PUSH" >"$WORK/cycle/flush.out" 2>&1
      local frc=$?
      log "flush rc=$frc pending=$(cat "$SPOOL/push-spool.jsonl" 2>/dev/null | wc -l)"
    fi
    return 1
  fi

  local args=(--batch "$RULES" "$WEIGHTS" "$list" "$rec" "$WORK/packs" --skip-bad)
  # 每轮重试建包目录：位置被人占住时这一轮出不了包（rc=9 → cycle-fail），人一腾开
  # 下一轮就自动恢复，不需要重启服务。
  mkdir -p "$WORK/packs" 2>/dev/null || true
  [ -n "$KEEP" ]  && args+=(--pack-keep "$KEEP")
  [ -n "$MAXMB" ] && args+=(--pack-max-mb "$MAXMB")
  [ -n "$PUSH" ]  && args+=(--push "$PUSH" --spool "$SPOOL")
  [ -n "$PUSH_TMO" ] && args+=(--push-timeout-ms "$PUSH_TMO")

  "$AIC" "${args[@]}" >"$WORK/cycle/stdout.txt" 2>"$err"
  local rc=$?
  LAST_RC=$rc

  # 0/20/21 都算“这批跑完了”（20/21 是业务结论）；22 表示记录已全部产出但没送达，
  # 记录已在 spool 里，同样算处理完成——只是要在日志里留一个显眼的 spill 标记。
  case "$rc" in
    0|20|21|22)
      cat "$flist" >>"$SEEN"
      [ -s "$rec" ] && cat "$rec" >>"$ALL"
      FRAMES=$((FRAMES + nf))
      BATCHES=$((BATCHES + 1))
      FAILED_CYCLES=0
      local ng spill skip
      ng=$(grep -c '"verdict":"NG"' "$rec" 2>/dev/null)
      [ -n "$ng" ] || ng=0
      skip=$(grep -c '^skip frame=' "$err" 2>/dev/null)
      [ -n "$skip" ] || skip=0
      spill=0
      [ -n "$PUSH" ] && spill=$(cat "$SPOOL/push-spool.jsonl" 2>/dev/null | wc -l)
      log "cycle frames=$nf cands=$n rc=$rc ng=$ng skip=$skip total=$(wc -l <"$ALL" | tr -d ' ') spool=$spill"
      ;;
    1|7|8|9|10)
      FAILED_CYCLES=$((FAILED_CYCLES + 1))
      # D-04：坏帧不能让队列卡死。--skip-bad 已把单帧坏图跳过，这里把被跳过的帧记账，
      # 下一轮不再重复尝试（否则一张永久损坏的图会让服务每轮重跑同一批）。
      local nskip
      nskip=$(grep -c '^skip frame=' "$err" 2>/dev/null)
      [ -n "$nskip" ] || nskip=0
      if [ "$nskip" -gt 0 ]; then
        grep '^skip frame=' "$err" | sed 's/^skip frame=//; s/ reason=.*$//' >>"$SEEN"
        log "cycle-skip frames=$nskip reason=$(grep '^skip frame=' "$err" | head -1 | sed 's/.*reason=//')"
      fi
      log "cycle-fail frames=$nf cands=$n rc=$rc reason=$(tail -1 "$err" 2>/dev/null | tr -d '\r')"
      return 2
      ;;
    *)
      FAILED_CYCLES=$((FAILED_CYCLES + 1))
      log "cycle-error frames=$nf cands=$n rc=$rc reason=$(tail -1 "$err" 2>/dev/null | tr -d '\r')"
      return 2
      ;;
  esac
  return 0
}

while [ "$STOP" -eq 0 ]; do
  cycle
  case $? in
    0) sleep "$INTERVAL" ;;
    1) sleep "$INTERVAL" ;;
    2) BACKOFF_N=$((BACKOFF * (FAILED_CYCLES > 3 ? 3 : FAILED_CYCLES)))
       [ "$BACKOFF_N" -gt "$MAX_BACKOFF" ] && BACKOFF_N=$MAX_BACKOFF
       sleep "$BACKOFF_N" ;;
  esac
  [ "$ONCE" -eq 1 ] && break
  if [ "$DURATION" -gt 0 ]; then
    NOW=$(date +%s)
    [ $((NOW - START_TS)) -ge "$DURATION" ] && break
  fi
done

log "stop pid=$$ batches=$BATCHES frames=$FRAMES last_rc=$LAST_RC"
rm -f "$PID_FILE"
rmdir "$LOCK" 2>/dev/null

if [ "$ONCE" -eq 1 ] && [ "$LAST_RC" -ne 0 ] && [ "$LAST_RC" -ne 20 ] && [ "$LAST_RC" -ne 21 ] && [ "$LAST_RC" -ne 22 ]; then
  exit 4
fi
exit 0
