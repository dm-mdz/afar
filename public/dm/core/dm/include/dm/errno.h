/**
 ******************************************************************************
 * @file    errno.h
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm 框架错误码数值定义（独立区间，避免与 libuv / POSIX 冲突）。
 ******************************************************************************
 */
#ifndef DM_ERRNO_H
#define DM_ERRNO_H

#include <errno.h> /* 系统 errno(与 libuv 相同的集成方式) */

/*
 * dm 错误码数值定义 —— 与 libuv 的 uv/errno.h 对应。
 *
 * 本文件只定义 DM__xxx 数值宏;错误码清单(DM_ERRNO_MAP)、枚举 dm_errno_et、
 * 字符串查询 dm_errno_str 定义在 dm.h(与 libuv 在 uv.h 中定义它们一致)。
 *
 * libuv 当前错误码范围:POSIX 约 [-133,-1](系统 errno 的负值),
 * Windows 约 [-4096,-3000](硬编码)。dm 预留 [-100000,…] 区间,
 * 位于 libuv 范围之外,与其未来扩展绝不冲突。
 */
#define DM_OK 0 /* 成功（与 DM_SUCCESS 等价） */
#define DM_ERRNO_BASE (-100000)

#define DM__FAILD (DM_ERRNO_BASE)                     /* 一般失败 */
#define DM__INVALID (DM_ERRNO_BASE - 1)               /* 参数无效 */
#define DM__ALLOC (DM_ERRNO_BASE - 2)                 /* 内存分配失败 */
#define DM__NOT_FOUND (DM_ERRNO_BASE - 3)             /* 未找到 */
#define DM__EXISTS (DM_ERRNO_BASE - 4)                /* 已存在 */
#define DM__BUSY (DM_ERRNO_BASE - 5)                  /* 资源忙碌 */
#define DM__IO (DM_ERRNO_BASE - 6)                    /* IO 错误 */
#define DM__TIMEOUT (DM_ERRNO_BASE - 7)               /* 超时 */
#define DM__PERM (DM_ERRNO_BASE - 8)                  /* 权限不足 */
#define DM__RANGE (DM_ERRNO_BASE - 9)                 /* 数值越界 */
#define DM__OVERFLOW (DM_ERRNO_BASE - 10)             /* 缓冲区溢出或数据不足 */
#define DM__LINK_ERR_ARG (DM_ERRNO_BASE - 11)         /* 参数无效 */
#define DM__LINK_ERR_STATE (DM_ERRNO_BASE - 12)       /* 状态非法 */
#define DM__LINK_ERR_NO_BEFORE (DM_ERRNO_BASE - 13)   /* before 未注册 */
#define DM__LINK_ERR_NOT_FOUND (DM_ERRNO_BASE - 14)   /* 查表未命中 */
#define DM__LINK_ERR_REREGIST (DM_ERRNO_BASE - 15)    /* 重复注册 */
#define DM__LINK_ERR_WIRE (DM_ERRNO_BASE - 16)        /* 线协议帧格式错误 */
#define DM__UNSUPPORTED (DM_ERRNO_BASE - 17)          /* 不支持的操作或特性 */
#define DM__LINK_ERR_PROTO_FULL (DM_ERRNO_BASE - 18)  /* 传输协议注册表已满 */
#define DM__LINK_ERR_PROTO_UNREG (DM_ERRNO_BASE - 19) /* 传输协议未注册 */
#define DM__LINK_ERR_TLS (DM_ERRNO_BASE - 20)         /* TLS 配置或握手错误 */
#define DM__MOD_ERR_LOAD (DM_ERRNO_BASE - 21)         /* 动态库加载失败 */
#define DM__MOD_ERR_ABI (DM_ERRNO_BASE - 22)          /* 动态模块 ABI 版本不匹配 */
#define DM__MOD_ERR_INIT (DM_ERRNO_BASE - 23)         /* 动态模块初始化失败 */
#define DM__MOD_ERR_BUSY (DM_ERRNO_BASE - 24)         /* 动态模块排空中或槽位已满 */
#define DM__MOD_ERR_NOT_FOUND (DM_ERRNO_BASE - 25)    /* 动态模块未找到 */
#define DM__CANCELLED (DM_ERRNO_BASE - 26)            /* 操作被取消 */

/*
 * 外部可选扩展错误码中立预留区间：[-101999, -101000]（共 1000 槽，与核心 [-100999, -100000]
 * 隔离）。 核心头文件不感知具体扩展名称；各扩展模块在自身头文件按固定 16 槽步长映射具名常量。
 */
#define DM_ERR_EXT_BASE (DM_ERRNO_BASE - 1000) /* -101000：扩展错误码起点 */
#define DM_ERR_EXT_MIN (DM_ERRNO_BASE - 1999)  /* -101999：扩展错误码下界 */

#endif /* DM_ERRNO_H */
