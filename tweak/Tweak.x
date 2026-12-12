// ntekeepertweak — подгружается в приложения на UIKit, но работает ТОЛЬКО если
// приложение — то, которое демон определил как игру (по хэшу имени .app). Делает две вещи (оба по настройкам из «Настроек»):
//   1) снижает масштаб рендера (contentScaleFactor у Metal-вью) -> меньше памяти и нагрузка на GPU;
//   2) ограничивает FPS у CADisplayLink.
// Настройки приходят от демона через Darwin-notify state (песочница игры не мешает).

#import <UIKit/UIKit.h>
#import <QuartzCore/QuartzCore.h>
#include <notify.h>
#include <time.h>
#include "../ntk_shared.h"

static int  gCfgTok   = 0;
static int  gHelloTok = 0;
static int  gScaled   = 0;      // сколько раз масштаб реально применён
static BOOL gInViewHook = NO;   // защита от двойного применения (view -> layer)

static void ntkReadConfig(CGFloat *scale, int *fps) {
    *scale = 1.0; *fps = 0;
    uint64_t st = 0;
    if (gCfgTok && notify_get_state(gCfgTok, &st) == NOTIFY_STATUS_OK && (st & 1ULL)) {
        int pm = (int)((st >> 8) & 0xFFFF);
        if (pm >= 300 && pm <= 1000) *scale = pm / 1000.0;
        *fps = (int)((st >> 24) & 0xFF);
    }
}

static void ntkHello(CGFloat scale, int fps) {
    if (!gHelloTok) return;
    uint64_t st = ((uint64_t)(uint32_t)time(NULL) << 32)
                | ((uint64_t)(gScaled > 255 ? 255 : gScaled) << 24)
                | ((uint64_t)(fps & 0xFF) << 16)
                | (uint64_t)((int)(scale * 1000) & 0xFFFF);
    notify_set_state(gHelloTok, st);
    notify_post(NTK_NOTIFY_HELLO);
}

static CGFloat ntkScaled(CGFloat s) {
    CGFloat k; int fps;
    ntkReadConfig(&k, &fps);
    if (k >= 0.999) return s;
    CGFloat ns = s * k;
    if (ns < 1.0) ns = 1.0;
    gScaled++;
    ntkHello(k, fps);
    return ns;
}

%group NTEGame

%hook UIView
- (void)setContentScaleFactor:(CGFloat)scale {
    if ([self.layer isKindOfClass:[CAMetalLayer class]]) {
        scale = ntkScaled(scale);
        gInViewHook = YES;
        %orig(scale);
        gInViewHook = NO;
        return;
    }
    %orig(scale);
}
%end

// запасной путь: игра выставляет масштаб прямо у слоя, минуя UIView
%hook CAMetalLayer
- (void)setContentsScale:(CGFloat)scale {
    if (!gInViewHook) scale = ntkScaled(scale);
    %orig(scale);
}
%end

%hook CADisplayLink
- (void)setPreferredFramesPerSecond:(NSInteger)fps {
    CGFloat k; int cap;
    ntkReadConfig(&k, &cap);
    if (cap > 0 && (fps == 0 || fps > cap)) fps = cap;
    %orig(fps);
}

- (void)setPreferredFrameRateRange:(CAFrameRateRange)range {
    CGFloat k; int cap;
    ntkReadConfig(&k, &cap);
    if (cap > 0) {
        if (range.maximum > cap) range.maximum = cap;
        if (range.preferred == 0 || range.preferred > cap) range.preferred = cap;
        if (range.minimum > range.maximum) range.minimum = range.maximum;
    }
    %orig(range);
}
%end

%end

%ctor {
    @autoreleasepool {
        // Имя игры (хэш папки .app) публикует демон — чужие приложения не трогаем.
        int tok = 0;
        notify_register_check(NTK_NOTIFY_CONFIG, &tok);
        uint64_t st = 0;
        if (!tok || notify_get_state(tok, &st) != NOTIFY_STATUS_OK || !(st & 1ULL)) return;
        uint32_t expected = (uint32_t)(st >> 32);
        NSString *app = [[[NSBundle mainBundle] bundlePath] lastPathComponent];
        if (expected == 0 || ntk_fnv1a(app.UTF8String) != expected) return;
        gCfgTok = tok;
        notify_register_check(NTK_NOTIFY_HELLO, &gHelloTok);
        CGFloat k; int fps;
        ntkReadConfig(&k, &fps);
        ntkHello(k, fps);
        %init(NTEGame);
    }
}
