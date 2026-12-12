#import <Preferences/PSSpecifier.h>
#import "NTKRootListController.h"
#import "NTKDiagViewController.h"
#include "../ntk_shared.h"

@implementation NTKRootListController

- (NSArray *)specifiers {
    if (!_specifiers) {
        _specifiers = [self loadSpecifiersFromPlistName:@"Root" target:self];
    }
    return _specifiers;
}

// Настройки храним сами в обычном plist-файле — его читает демон (root).
- (id)readPreferenceValue:(PSSpecifier *)specifier {
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:@NTK_PREFS_PATH];
    NSString *key = [specifier propertyForKey:@"key"];
    id v = key ? d[key] : nil;
    return v ?: [specifier propertyForKey:@"default"];
}

- (void)setPreferenceValue:(id)value specifier:(PSSpecifier *)specifier {
    NSString *key = [specifier propertyForKey:@"key"];
    if (!key) return;
    NSMutableDictionary *d = [[NSDictionary dictionaryWithContentsOfFile:@NTK_PREFS_PATH] mutableCopy];
    if (!d) d = [NSMutableDictionary dictionary];
    if (value) d[key] = value; else [d removeObjectForKey:key];
    [d writeToFile:@NTK_PREFS_PATH atomically:YES];
}

- (id)getVersion:(PSSpecifier *)specifier {
    return @NTK_VERSION;
}

- (void)openDiagnostics {
    [self.navigationController pushViewController:[NTKDiagViewController new] animated:YES];
}

@end
