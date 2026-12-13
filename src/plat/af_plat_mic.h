/**
 ******************************************************************************
 * @file    af_plat_mic.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   主机虚拟麦克风平台原语契约（AF-015 上行 48kHz S16LE PCM 写入，纯 C，<= 5 参）。
 ******************************************************************************
 */
#ifndef AF_PLAT_MIC_H
#define AF_PLAT_MIC_H

#include <dm/type.h>

#ifdef __cplusplus
extern "C"
{
#endif

bool_t af_plat_mic_available(void);
int af_plat_mic_open(dm_in uint32 u32SampleRate, dm_in uint8 u8Channels);
int af_plat_mic_write(dm_in const int16 *pi16Pcm, dm_in uint32 u32Frames);
void af_plat_mic_close(void);
bool_t af_plat_mic_name_is_virtual(dm_in const char *pcName);

#ifdef __cplusplus
}
#endif

#endif /* AF_PLAT_MIC_H */
