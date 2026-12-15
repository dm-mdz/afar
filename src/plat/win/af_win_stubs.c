/**
 ******************************************************************************
 * @file    af_win_stubs.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Windows 宿主能力位与 Mac 专属能力安全空桩（随航/蓝牙/钥匙串/OD）。
 ******************************************************************************
 */

#include <dm.h>
#include "plat/af_plat.h"

#include <string.h>

const char *af_plat_host_os(void)
{
  return "windows";
}

bool_t af_plat_has_sidecar(void)
{
  return DM_FALSE;
}

bool_t af_plat_has_bt_keyboard(void)
{
  return DM_FALSE;
}

uint32 af_plat_user_id(void)
{
  return 0u;
}

int af_plat_disp_set_hidpi_unmirrored(uint32 u32DispId, uint32 u32W, uint32 u32H)
{
  (void)u32DispId;
  (void)u32W;
  (void)u32H;
  return DM_UNSUPPORTED;
}

bool_t af_plat_disp_can_manage(dm_in const af_disp_info_st *pstDisp)
{
  (void)pstDisp;
  return DM_FALSE;
}

int af_plat_disp_set_exact_mode(dm_in uint32 u32DispId, dm_in const af_disp_mode_st *pstWant)
{
  (void)u32DispId;
  (void)pstWant;
  return DM_UNSUPPORTED;
}

int af_plat_disp_add_hidpi(dm_in const af_disp_info_st *pstDisp, dm_in uint32 u32W,
                           dm_in uint32 u32H, dm_in af_hidpi_install_cb pfDone)
{
  (void)pstDisp;
  (void)u32W;
  (void)u32H;
  (void)pfDone;
  return DM_UNSUPPORTED;
}

void af_plat_disp_refresh_names_on_main(void)
{
}

int af_plat_sc_check_signatures(void)
{
  return DM_SUCCESS;
}

uint32 af_plat_sc_list(af_sc_device_st *pastOut, uint32 u32Cap)
{
  (void)pastOut;
  (void)u32Cap;
  return 0u;
}

int af_plat_sc_connect(const char *pcName, char *pcErr, size_t uErrCap)
{
  (void)pcName;
  if ((NULL != pcErr) && (uErrCap > 0u))
  {
    pcErr[0] = '\0';
  }
  return DM_UNSUPPORTED;
}

int af_plat_sc_disconnect(const char *pcName, char *pcErr, size_t uErrCap)
{
  (void)pcName;
  if ((NULL != pcErr) && (uErrCap > 0u))
  {
    pcErr[0] = '\0';
  }
  return DM_UNSUPPORTED;
}

af_bt_auth_et af_plat_bt_auth(void)
{
  return AF_BT_AUTH_RESTRICTED;
}

uint32 af_plat_bt_paired(af_bt_device_st *pastOut, uint32 u32Cap)
{
  (void)pastOut;
  (void)u32Cap;
  return 0u;
}

bool_t af_plat_bt_is_connected(const char *pcAddr)
{
  (void)pcAddr;
  return DM_FALSE;
}

int af_plat_bt_connect(const char *pcAddr)
{
  (void)pcAddr;
  return DM_UNSUPPORTED;
}

int af_plat_bt_disconnect(const char *pcAddr)
{
  (void)pcAddr;
  return DM_UNSUPPORTED;
}

int af_plat_bt_pair_search(uint uiCbLinkID)
{
  (void)uiCbLinkID;
  return DM_UNSUPPORTED;
}

int af_plat_bt_pair_start(const char *pcAddr, uint uiCbLinkID)
{
  (void)pcAddr;
  (void)uiCbLinkID;
  return DM_UNSUPPORTED;
}

void af_plat_bt_pair_cancel(void)
{
}

int af_plat_od_verify(const char *pcUser, const char *pcPass)
{
  (void)pcUser;
  (void)pcPass;
  return -2;
}

bool_t af_plat_is_screen_locked(void)
{
  return DM_FALSE;
}

int af_plat_unlock_session(dm_in const char *pcPassword)
{
  (void)pcPassword;
  return DM_UNSUPPORTED;
}

bool_t af_plat_keychain_has_legacy_pw(void)
{
  return DM_FALSE;
}

void af_plat_keychain_del_legacy_pw(void)
{
}

void af_plat_request_screen_capture(void)
{
}

void af_plat_request_accessibility(void)
{
}

void af_plat_set_clip_hook(dm_in af_plat_clip_png_fn pfFn)
{
  (void)pfFn;
}
