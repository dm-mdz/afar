# ============================================================================
# 服务层 af_audio 静态库 libaf_audio.a（ModID 26，系统声音 UDP AEAD 编码推流）
# ============================================================================

AF_AUDIO_SRC    := src/audio/af_audio_mod.c \
                   src/audio/af_audio_tx.c \
                   src/audio/af_audio_rx.c
AF_AUDIO_CFLAGS := -Isrc $(LIBDM_INC) $(AF_DIRECT_PROTO_INC) $(MBEDTLS_INC) $(OPUS_INC) $(DM_DEFS)
AF_AUDIO_LIB    := $(LIB)/libaf_audio.a
$(eval $(call static_lib,AF_AUDIO))
