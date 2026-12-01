# build/flags.mk —— 全项目唯一编译选项来源
#
# 三条硬纪律（改动此文件需在 README 的变更记录里说明理由）：
#   1. 不开 fast-math：它会重排浮点表达式并做乘加结合，直接打穿 1e-3 判据；
#   2. 关浮点收缩（-ffp-contract=off）：FMA 收缩会改变舍入次数；
#   3. 关自动向量化（-fno-tree-vectorize）：热点一律由 intrinsics 显式承担，
#      自动向量化会把循环内累加次序改掉而没有人察觉。

ISA     := -mavx2 -mfma -mf16c
OPT     := -O2 -g

WARN    := -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes

# B-06 环境指纹里的"构建标识"：写死在二进制里（不取时间、不取主机信息），
# 这样同一份二进制在客户现场报出的值必然与出货时相同。
BUILDID := O2 fp-contract=off

# 出货版本号：只用于离线包文件名与 QUICKSTART，不写进判定记录（记录里不带时间/版本，
# 版本由包名与文档编号承担，避免"同一份记录因为版本号变化而不可比"）。
VERSION := 3.0.0

CFLAGS  := -std=c11 $(OPT) $(WARN) \
           -fno-fast-math -ffp-contract=off -fno-strict-aliasing \
           -fno-tree-vectorize -fno-omit-frame-pointer \
           -DAICAM_BUILD_LEVEL='"$(BUILDID)"' \
           -D_GNU_SOURCE -Isrc

# 只有需要 intrinsics 的目标才加 ISA，避免基线代码在旧机器上非法指令
CFLAGS_ISA := $(CFLAGS) $(ISA)

LDFLAGS :=
LDLIBS  := -lm

# 零动态分配的观测手段：链接期替换 malloc 家族
TESTLDFLAGS := -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free
