# Makefile —— 构建入口（在仓库根目录执行 make）
#
# 目标平台是 Linux x86-64，构建在 WSL/Ubuntu 或任意 Linux 上完成；
# Windows 原生编译不作为支持路径（sched_setaffinity 等原语不可移植）。

BUILD   := build
OBJDIR  := $(BUILD)/obj
BINDIR  := $(BUILD)/bin

include build/flags.mk

CC      ?= cc

CORE_SRCS := $(filter-out src/main.c,$(wildcard src/*/*.c))
CORE_OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(CORE_SRCS))
MAIN_OBJ  := $(OBJDIR)/src/main.o
TEST_SRCS := $(wildcard test/unit/test_*.c)
TEST_BINS := $(patsubst test/unit/%.c,$(BINDIR)/%,$(TEST_SRCS))

.PHONY: all check clean help regress dist ledger platform

# 默认目标是 all（必须排在第一条规则位）：否则 make 会去跑下面那个 platform 门槛，
# 看起来"构建成功"但什么都没编。
all: platform $(BINDIR)/aicam

# X-06：动手编译之前先确认这台机器能跑这个引擎。不满足就现在说清楚（架构/指令集/glibc），
# 而不是编译到一半报 avx2 未定义，或者到客户机器上才 Exec format error。
platform:
	@bash tools/check_platform.sh --quiet

$(BINDIR)/aicam: $(CORE_OBJS) $(MAIN_OBJ) | $(BINDIR)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

# 需要 intrinsics 的目标单独加 ISA：内核层用 AVX2/FMA/F16C，其余保持基线，
# 这样"哪一层用了 SIMD"在构建规则里就是可见的，不靠读代码猜。
$(OBJDIR)/src/kernel/%.o: src/kernel/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_ISA) -MMD -MP -c -o $@ $<

$(BINDIR)/test_%: test/unit/test_%.c test/unit/wrap_alloc.c $(CORE_OBJS) | $(BINDIR)
	$(CC) $(CFLAGS) $(TESTLDFLAGS) -o $@ $^ $(LDLIBS)

$(BINDIR):
	@mkdir -p $(BINDIR)

check: $(TEST_BINS)
	@set -e; for t in $(TEST_BINS); do echo "--- $$t"; ./$$t; done
	@echo "check: all green"

# A-12 的提交门禁：单测 + 确定性 + 通路一致。真实权重到位后同一脚本再加
# "200 帧对参考实现"与"单帧 P95 ≤ 2.5s"两条，不另写一套。
regress: all
	@bash tools/regress.sh

# C-08：打离线包（C-06 的三步复现脚本在包里）。不需要客户给任何输入。
dist: all
	@python3 tools/dist_pack.py --out dist --version $(VERSION) --binary $(BINDIR)/aicam

# X-03：版本台账（提交 + 构建档 + 文件摘要 + 工具链，不含时间与主机名，可校验漂移）
ledger: all
	@python3 tools/version_ledger.py -o 版本台账.md

# 甲-4：周五节律（平台门槛 → 构建/单测 → 全量回归入台账 → 版本台账）
ritual: all
	@bash tools/friday_ritual.sh --no-commit $(RITUAL_ARGS)

# 甲-3 / C-09：交付预演回收（隔离目录走三步，出一页可归档报告）
rehearse: dist
	@python3 tools/rehearse_c09.py --out 预演回收-$(shell date +%Y%m%d).md

clean:
	rm -rf $(BUILD)/obj $(BUILD)/bin

help:
	@echo "make        -> build/bin/aicam"
	@echo "make check  -> build and run all unit tests"
	@echo "make regress-> gate: unit tests + determinism + evidence/round-trip suites"
	@echo "make dist   -> offline tarball in dist/ (self-verifying, three-step reproduce)"
	@echo "make ledger -> 版本台账.md（提交/构建档/文件摘要/工具链，可 --check 查漂移）"
	@echo "make ritual -> 周五节律：门槛→构建/单测→全量回归入台账→版本台账"
	@echo "make rehearse -> C-09 交付预演：隔离目录走三步，出预演回收报告"
	@echo "make platform -> 平台门槛（x86-64 + AVX2/FMA/F16C + glibc ≥ 2.28）"
	@echo "make clean  -> remove objects and binaries"

-include $(shell find $(OBJDIR) -name '*.d' 2>/dev/null)
