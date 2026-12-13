# ============================================================================
# libopus 1.5.2 —— 上游只读三方源码（public/third/opus），由 build.py 调 CMake 构建
# ============================================================================

OPUS_DIR := public/third/opus
OPUS_INC := -I$(OPUS_DIR)/include
OPUS_LIB := $(OUT)/opus/libopus.a

$(OPUS_LIB):
	@echo "$(OPUS_LIB) not found: run \"python3 build.py\" first" >&2; exit 1
