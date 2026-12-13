# AfarMicDriver — macOS user-mode CoreAudio AudioServerPlugIn (zero kext)
BUNDLE  := build/AfarMicDriver.driver
BIN     := $(BUNDLE)/Contents/MacOS/AfarMicDriver
PLIST   := $(BUNDLE)/Contents/Info.plist
HAL_DIR := /Library/Audio/Plug-Ins/HAL/AfarMicDriver.driver

.PHONY: all clean install uninstall

all: $(BIN) $(PLIST)

$(BIN): AfarMicDriver.c
	@mkdir -p $(dir $@)
	clang -std=c11 -O2 -Wall -Wextra -Werror -bundle \
	  -arch arm64 -arch x86_64 -mmacosx-version-min=13.0 \
	  -framework CoreAudio -framework CoreFoundation \
	  -o $@ AfarMicDriver.c

$(PLIST): Info.plist
	@mkdir -p $(dir $@)
	cp Info.plist $@

install: all
	sudo rm -rf $(HAL_DIR)
	sudo cp -R $(BUNDLE) $(HAL_DIR)
	sudo chown -R root:wheel $(HAL_DIR)
	sudo killall -9 coreaudiod || true

uninstall:
	sudo rm -rf $(HAL_DIR)
	sudo killall -9 coreaudiod || true

clean:
	rm -rf build
