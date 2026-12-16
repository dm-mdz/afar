/**
 ******************************************************************************
 * @file    af_ipad_layout.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端纯 C 双屏布局归一化、32pt 磁吸与四向快摆核心接口。
 *          零 UIKit/libdm 依赖，供 iPad 原生 HUD 与 test_ipad_core.c 双端共用。
 ******************************************************************************
 */

#ifndef AF_IPAD_LAYOUT_H
#define AF_IPAD_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_IPAD_LAYOUT_MAX         8u
#define AF_IPAD_LAYOUT_SNAP_PT     32
#define AF_IPAD_LAYOUT_MIN_OVERLAP 80

typedef enum af_ipad_disp_role
{
  AF_IPAD_LROLE_PHYSICAL = 0,
  AF_IPAD_LROLE_BUILTIN,
  AF_IPAD_LROLE_IPAD
} af_ipad_disp_role_t;

typedef struct af_ipad_layout_item
{
  char acKey[64];
  char acName[65];
  af_ipad_disp_role_t eRole;
  int32_t i32X;
  int32_t i32Y;
  uint32_t u32W;
  uint32_t u32H;
  bool bMain;
} af_ipad_layout_item_t;

typedef struct af_ipad_snap_guide
{
  bool bHasGuideX;
  int32_t i32GuideX;
  bool bHasGuideY;
  int32_t i32GuideY;
} af_ipad_snap_guide_t;

/* 纯 C 几何归一化（与 Mac af_disp_layout_normalize() 1:1 逐点等价，成功返 0、非法返 -1） */
int af_ipad_layout_normalize(af_ipad_layout_item_t *pastItems, uint32_t u32Count,
                             const char *pcAnchorKey);

/* 拖拽实时 32pt 磁吸贴边（可选输出对齐参考线坐标供画布绘制虚线，成功返 0、非法返 -1） */
int af_ipad_layout_snap(af_ipad_layout_item_t *pastItems, uint32_t u32Count, uint32_t u32DragIdx,
                        af_ipad_snap_guide_t *pstGuide);

/* 四向快捷摆放（pcSide: "left" | "right" | "top" | "bottom"，half-up 居中后主屏归零） */
int af_ipad_layout_quick_place(af_ipad_layout_item_t *pastItems, uint32_t u32Count,
                               uint32_t u32TargetIdx, const char *pcSide);

#ifdef __cplusplus
}
#endif

#endif /* AF_IPAD_LAYOUT_H */
