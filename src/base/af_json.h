/**
 * @file    af_json.h
 * @brief   基于 DM 内嵌 yyjson 0.13.0 的 SLUB 标签与敏感擦零辅助封装。
 */
#ifndef AF_JSON_H
#define AF_JSON_H

#include <dm/type.h>
#include <yyjson.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*af_json_free_hook_fn)(dm_in const void *pvBuf, dm_in size_t uLen);

const yyjson_alc *af_json_alc(void);
const yyjson_alc *af_json_alc_sensitive(void);
yyjson_doc *af_json_read(dm_in const char *pcText, dm_in size_t uLen, dm_in size_t uMax,
                         dm_out int *piErr);
yyjson_doc *af_json_read_sensitive(dm_in const char *pcText, dm_in size_t uLen, dm_in size_t uMax,
                                   dm_out int *piErr);
char *af_json_write_mut(dm_in const yyjson_mut_doc *pstDoc, dm_out size_t *puLen);
char *af_json_write_mut_sensitive(dm_in const yyjson_mut_doc *pstDoc, dm_out size_t *puLen);
void af_json_free_str(dm_io char *pcText);
void af_json_free_str_sensitive(dm_io char *pcText);
void af_json_set_test_free_hook(dm_in af_json_free_hook_fn pfHook);

#ifdef __cplusplus
}
#endif
#endif /* AF_JSON_H */
