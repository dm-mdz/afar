/**
 * @file    af_viewer_plat.h
 * @brief   afar-viewer 三端原生平台薄壳统一抽象契约（Apache-2.0，零 OS 头，零 dm.h）。
 *          SPDX-License-Identifier: Apache-2.0
 */
#ifndef AF_VIEWER_PLAT_H
#define AF_VIEWER_PLAT_H

#include "client/af_client.h"
#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef af_cli_hit_rect_st af_vw_hit_rect_st;

typedef struct af_vw_codec_probe
{
  char acBackend[32]; /* "d3d11va" | "videotoolbox" | "vaapi" | "nvdec" */
  char acDisplay[32]; /* "dxgi_dcomp" | "metal_layer" | "egl_gtk4" */
  bool_t bHevc420;
  bool_t bHevc444;
  bool_t bWebViewReady;
  char acWebViewVer[48];
} af_vw_codec_probe_st;

typedef struct af_vw_app_cfg
{
  const char *pcUiDir;                /* 顶层 ui/ 资源目录（开发环境相对路径或安装目录 share/ui） */
  const char *pcDataDir;              /* 与 afar-agent 共享的数据目录（读 tls-cert.der 与写 clients.json） */
  const char *pcDeviceName;           /* 本机主机名 */
  void (*pfOnAllWindowsClosed)(void); /* 控台与串流窗全部关闭时通知 main_viewer 退出进程 */
} af_vw_app_cfg_st;

/* 平台壳必实现 8 项生命周期与工具函数（由 viewer/{win,mac,linux}/ 各自提供唯一实现） */
int af_vw_plat_init(dm_in const af_vw_app_cfg_st *pstCfg, dm_out af_cli_plat_ops_st *pstOpsOut);
int af_vw_plat_run_loop(void);
void af_vw_plat_request_quit(void);
void af_vw_plat_quit(void); /* 显式真退入口：关闭热常驻拦截、销毁控台/串流窗与 WebView 并退出 UI 主循环 */
void af_vw_plat_note_wake_tick(dm_in uint64 u64TickMs); /* 记录跨进程唤醒时间戳（ms）供 DFX 计算 ipc_ms */
void af_vw_plat_fini(void);

void af_vw_plat_show_console(void); /* 打开或置顶主控台 WebView 窗口 */
void af_vw_plat_set_hud_hit_rects(dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt);
void af_vw_plat_set_hotkey_inhibit(dm_in bool_t bEnable);
void af_vw_plat_probe_codec(dm_out af_vw_codec_probe_st *pstOut);

/* 共享默认数据目录与主机名解析（复用系统环境变量/标准路径，不依赖被控 af_plat） */
int af_vw_plat_default_paths(dm_out char *pcDataDir, dm_in size_t uDataCap,
                             dm_out char *pcUiDir, dm_in size_t uUiCap);
int af_vw_plat_hostname(dm_out char *pcOut, dm_in size_t uCap);

#ifdef __cplusplus
}
#endif

#endif /* AF_VIEWER_PLAT_H */
