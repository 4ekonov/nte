TARGET := iphone:clang:16.5:15.0
ARCHS = arm64 arm64e
THEOS_PACKAGE_SCHEME = rootless
NTK_VERSION ?= $(shell sed -n 's/^Version: *//p' ../control | head -1)

include $(THEOS)/makefiles/common.mk

TWEAK_NAME = ntekeepertweak
ntekeepertweak_FILES = Tweak.x
ntekeepertweak_CFLAGS = -fobjc-arc -DNTK_VERSION=\"$(NTK_VERSION)\"
ntekeepertweak_FRAMEWORKS = UIKit QuartzCore

include $(THEOS_MAKE_PATH)/tweak.mk
