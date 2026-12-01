/* common/base.h —— 全局基础类型与编译期断言
 * 设计约束：不依赖任何第三方头文件；不含任何动态分配；可同时用于 Linux 与 Windows 编译。
 */
#ifndef AICAM_BASE_H
#define AICAM_BASE_H

#include <stddef.h>
#include <stdint.h>

#define AICAM_ALIGN64 64u

/* 缓存行按 64 字节对齐，与 A-01 的内存布局约定一致 */
#define AICAM_CACHELINE AICAM_ALIGN64

/* 逐层指纹上限：patch embed + 最多 62 个 block + pooled。
 * 定成 64 而不是"按权重层数动态分配"，是因为它只是本进程里一块栈上数组，
 * 不随模型规模变；真遇到超过 62 层的塔，宁可不出轨迹，也不静默截断。 */
#define AICAM_TRACE_MAX 64

#if defined(__GNUC__)
#  define AICAM_INLINE static inline
#  define AICAM_LIKELY(x)   __builtin_expect(!!(x), 1)
#  define AICAM_UNLIKELY(x) __builtin_expect(!!(x), 0)
#  define AICAM_ALIGNED(n)  __attribute__((aligned(n)))
#  define AICAM_STATIC_ASSERT(name, cond) typedef char aicam_static_assert_##name[(cond) ? 1 : -1]
#else
#  define AICAM_INLINE static inline
#  define AICAM_LIKELY(x)   (x)
#  define AICAM_UNLIKELY(x) (x)
#  define AICAM_ALIGNED(n)
#  define AICAM_STATIC_ASSERT(name, cond) typedef char aicam_static_assert_##name[(cond) ? 1 : -1]
#endif

/* 目标平台标记：决定可用的确定性原语，不做功能降级 */
#if defined(__linux__)
#  define AICAM_PLATFORM_LINUX 1
#elif defined(_WIN32)
#  define AICAM_PLATFORM_WINDOWS 1
#else
#  error "仅支持 Linux 与 Windows 编译宿主；运行目标为 Linux x86-64"
#endif

#if defined(__x86_64__) || defined(_M_X64)
#  define AICAM_ARCH_X86_64 1
#endif

#endif /* AICAM_BASE_H */
