# ============================================================================
# 基础层 macOS 平台适配库 libaf_plat.a（ObjC，私有 API 严格收敛在 private/）
# ============================================================================

AF_PLAT_SRC     := src/plat/af_mac_touch_fsm.c $(wildcard src/plat/mac/*.m src/plat/mac/private/*.m)
AF_PLAT_CFLAGS  := -Isrc $(LIBDM_INC) $(AF_DIRECT_PROTO_INC) $(DM_DEFS)
AF_PLAT_LIB     := $(LIB)/libaf_plat.a
AF_PLAT_LDFLAGS := -framework Cocoa -framework CoreGraphics -framework CoreFoundation \
                   -framework IOKit -framework IOBluetooth -framework CoreBluetooth \
                   -framework OpenDirectory -framework Security -framework WebKit \
                   -framework UserNotifications -framework ScreenCaptureKit \
                   -framework VideoToolbox -framework CoreMedia -framework CoreVideo \
                   -framework AudioToolbox -framework CoreAudio -framework ApplicationServices \
                   -framework ImageIO -framework Carbon
$(eval $(call static_lib,AF_PLAT))
