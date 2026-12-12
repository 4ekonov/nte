TARGET := iphone:clang:16.5:15.0
ARCHS = arm64 arm64e
THEOS_PACKAGE_SCHEME = rootless
NTK_VERSION ?= $(shell sed -n 's/^Version: *//p' ../control | head -1)

include $(THEOS)/makefiles/common.mk

BUNDLE_NAME = ntekeeperprefs
ntekeeperprefs_FILES = NTKRootListController.m NTKDiagViewController.m
ntekeeperprefs_FRAMEWORKS = UIKit
ntekeeperprefs_PRIVATE_FRAMEWORKS = Preferences
ntekeeperprefs_CFLAGS = -fobjc-arc -DNTK_VERSION=\"$(NTK_VERSION)\"
ntekeeperprefs_INSTALL_PATH = /Library/PreferenceBundles

include $(THEOS_MAKE_PATH)/bundle.mk
