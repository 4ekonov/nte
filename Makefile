TARGET := iphone:clang:16.5:15.0
ARCHS = arm64 arm64e
THEOS_PACKAGE_SCHEME = rootless

# Версию берём из control (workflow подставляет номер сборки перед make)
NTK_VERSION := $(shell sed -n 's/^Version: *//p' control | head -1)
export NTK_VERSION

include $(THEOS)/makefiles/common.mk

TOOL_NAME = ntekeeper
ntekeeper_FILES = main.c
ntekeeper_CFLAGS = -O2 -DNTK_VERSION=\"$(NTK_VERSION)\"
ntekeeper_FRAMEWORKS = CoreFoundation
ntekeeper_CODESIGN_FLAGS = -Sentitlements.plist
ntekeeper_INSTALL_PATH = /usr/libexec

SUBPROJECTS += tweak prefs

include $(THEOS_MAKE_PATH)/tool.mk
include $(THEOS_MAKE_PATH)/aggregate.mk
