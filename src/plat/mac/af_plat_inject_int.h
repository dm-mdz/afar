/**
 ******************************************************************************
 * @file    af_plat_inject_int.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 注入子模块内部诊断共享头（仅 src/plat/mac/ 使用，纯 C）。
 ******************************************************************************
 */
#ifndef AF_PLAT_INJECT_INT_H
#define AF_PLAT_INJECT_INT_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

void af_mac_inj_inc_key(void);
void af_mac_inj_note_fail(dm_in const char *pcOp);
void af_mac_inj_check_ax(void);

#ifdef __cplusplus
}
#endif

#endif /* AF_PLAT_INJECT_INT_H */
