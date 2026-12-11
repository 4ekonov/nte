TARGET := iphone:clang:16.5:15.0
ARCHS = arm64 arm64e
THEOS_PACKAGE_SCHEME = rootless

include $(THEOS)/makefiles/common.mk

TOOL_NAME = ntekeeper
ntekeeper_FILES = main.c
ntekeeper_CFLAGS = -O2
ntekeeper_FRAMEWORKS = CoreFoundation
ntekeeper_CODESIGN_FLAGS = -Sentitlements.plist
ntekeeper_INSTALL_PATH = /usr/libexec

include $(THEOS_MAKE_PATH)/tool.mk
