#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <CoreGraphics/CoreGraphics.h>
#import <IOSurface/IOSurface.h>
#import <AudioToolbox/AudioToolbox.h>
#include <unistd.h>
#include <mach/mach_time.h>
#include <vector>
#include <functional>
#include <atomic>
#include <thread>
#include "mac_window.h"
#include "win32.h"
#include "../host/audio/sink.h"
#include "../platform/os.h"

@interface DD2WindowDelegate : NSObject <NSWindowDelegate>
@property (nonatomic, assign) BOOL closed;
@end

@implementation DD2WindowDelegate
- (void)windowWillClose:(NSNotification *)notification {
    (void)notification;
    self.closed = YES;
}
@end

@interface DD2ContentView : NSView
@end

@implementation DD2ContentView
- (void)resetCursorRects {
    [super resetCursorRects];
    static NSCursor *s_blank_cursor = nil;
    if (!s_blank_cursor) {
        NSImage *img = [[NSImage alloc] initWithSize:NSMakeSize(16, 16)];
        [img lockFocus];
        [[NSColor clearColor] set];
        NSRectFill(NSMakeRect(0, 0, 16, 16));
        [img unlockFocus];
        s_blank_cursor = [[NSCursor alloc] initWithImage:img hotSpot:NSMakePoint(0, 0)];
    }
    [self addCursorRect:[self bounds] cursor:s_blank_cursor];
}
@end

static NSWindow *g_nswindow = nil;
static DD2ContentView *g_content_view = nil;
static DD2WindowDelegate *g_delegate = nil;
static id<NSObject> g_latency_activity = nil;
static int g_win_w = 800;
static int g_win_h = 600;
static uint32_t g_mouse_buttons = 0;

static const void *g_pending_bgra = nullptr;
static int g_pending_w = 0;
static int g_pending_h = 0;
static int g_pending_pitch = 0;
static const void *g_last_primary_bgra = nullptr;
static int g_last_primary_w = 0;
static int g_last_primary_h = 0;
static int g_last_primary_pitch = 0;
static uint64_t g_last_upload_ns = 0;

static MacWindowPumpStats g_pump_stats{};

void mac_window_take_stats(MacWindowPumpStats *out) {
    if (out)
        *out = g_pump_stats;
    g_pump_stats = MacWindowPumpStats{};
}

static void upload_frame_now(const void *bgra, int w, int h, int pitch) {
    if (!bgra || w <= 0 || h <= 0)
        return;
    uint64_t t0 = os_monotonic_ns();
    @autoreleasepool {
        if (g_nswindow == nil) {
            mac_window_init(w, h);
        }
        static IOSurfaceRef s_io_surfaces[3] = {nullptr, nullptr, nullptr};
        static int s_io_w = 0, s_io_h = 0, s_io_idx = 0;
        if (w != s_io_w || h != s_io_h || !s_io_surfaces[0]) {
            for (int i = 0; i < 3; ++i) {
                if (s_io_surfaces[i]) {
                    CFRelease(s_io_surfaces[i]);
                    s_io_surfaces[i] = nullptr;
                }
            }
            int aligned_bpr = ((w * 4) + 63) & ~63;
            NSDictionary *props = @{
                (__bridge NSString *)kIOSurfaceWidth : @(w),
                (__bridge NSString *)kIOSurfaceHeight : @(h),
                (__bridge NSString *)kIOSurfaceBytesPerElement : @(4),
                (__bridge NSString *)kIOSurfaceBytesPerRow : @(aligned_bpr),
                (__bridge NSString *)kIOSurfacePixelFormat : @((uint32_t)'BGRA'),
            };
            for (int i = 0; i < 3; ++i)
                s_io_surfaces[i] = IOSurfaceCreate((__bridge CFDictionaryRef)props);
            s_io_w = w;
            s_io_h = h;
            s_io_idx = 0;
        }
        IOSurfaceRef surf = s_io_surfaces[s_io_idx];
        s_io_idx = (s_io_idx + 1) % 3;
        if (surf && IOSurfaceLock(surf, 0, nullptr) == kIOReturnSuccess) {
            uint8_t *dst_base = (uint8_t *)IOSurfaceGetBaseAddress(surf);
            size_t dst_bpr = IOSurfaceGetBytesPerRow(surf);
            const uint8_t *src_base = (const uint8_t *)bgra;
            for (int y = 0; y < h; ++y) {
                const uint32_t *src32 = (const uint32_t *)(src_base + (size_t)y * (size_t)pitch);
                uint32_t *dst32 = (uint32_t *)(dst_base + (size_t)y * dst_bpr);
                for (int x = 0; x < w; ++x)
                    dst32[x] = src32[x] | 0xff000000u;
            }
            IOSurfaceUnlock(surf, 0, nullptr);
            [CATransaction begin];
            [CATransaction setDisableActions:YES];
            g_content_view.layer.contents = (__bridge id)surf;
            [CATransaction commit];
        } else {
            static CGColorSpaceRef s_cs = nullptr;
            if (!s_cs)
                s_cs = CGColorSpaceCreateDeviceRGB();
            CFDataRef data = CFDataCreateWithBytesNoCopy(kCFAllocatorDefault, (const UInt8 *)bgra,
                                                         (CFIndex)pitch * h, kCFAllocatorNull);
            if (data) {
                CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
                CGBitmapInfo bmi = (CGBitmapInfo)kCGBitmapByteOrder32Little | (CGBitmapInfo)kCGImageAlphaNoneSkipFirst;
                CGImageRef img = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)pitch,
                                               s_cs, bmi, provider, NULL, false, kCGRenderingIntentDefault);
                if (img) {
                    [CATransaction begin];
                    [CATransaction setDisableActions:YES];
                    g_content_view.layer.contents = (__bridge id)img;
                    [CATransaction commit];
                    CGImageRelease(img);
                }
                CGDataProviderRelease(provider);
                CFRelease(data);
            }
        }
    }
    uint64_t now = os_monotonic_ns();
    g_last_upload_ns = now;
    g_pump_stats.upload_ns += (now - t0);
}

void mac_window_init(int w, int h) {
    if (![NSThread isMainThread]) {
        dispatch_sync(dispatch_get_main_queue(), ^{
            mac_window_init(w, h);
        });
        return;
    }
    if (g_nswindow != nil)
        return;
    @autoreleasepool {
        g_win_w = w > 0 ? w : 800;
        g_win_h = h > 0 ? h : 600;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];

        NSRect rect = NSMakeRect(0, 0, g_win_w, g_win_h);
        NSWindowStyleMask style = NSWindowStyleMaskTitled |
                                  NSWindowStyleMaskClosable |
                                  NSWindowStyleMaskMiniaturizable |
                                  NSWindowStyleMaskResizable;
        g_nswindow = [[NSWindow alloc] initWithContentRect:rect
                                                 styleMask:style
                                                   backing:NSBackingStoreBuffered
                                                     defer:NO];
        [g_nswindow setTitle:@"Diner Dash 2: Restaurant Rescue — ARM64 Static Recomp"];
        [g_nswindow setContentAspectRatio:NSMakeSize(g_win_w, g_win_h)];
        [g_nswindow center];
        [g_nswindow setAcceptsMouseMovedEvents:YES];

        g_delegate = [[DD2WindowDelegate alloc] init];
        [g_nswindow setDelegate:g_delegate];

        g_content_view = [[DD2ContentView alloc] initWithFrame:rect];
        [g_content_view setWantsLayer:YES];
        g_content_view.layer.opaque = YES;
        g_content_view.layer.magnificationFilter = kCAFilterLinear;
        g_content_view.layer.minificationFilter = kCAFilterLinear;
        [g_nswindow setContentView:g_content_view];
        [g_nswindow invalidateCursorRectsForView:g_content_view];

        [NSApp finishLaunching];
        [g_nswindow makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        if (g_latency_activity == nil) {
            NSActivityOptions opts = NSActivityUserInitiated | NSActivityLatencyCritical;
            g_latency_activity = [[NSProcessInfo processInfo] beginActivityWithOptions:opts
                                                                                reason:@"Diner Dash 2 interactive gameplay"];
        }
    }
}

static void translate_mouse_point(NSEvent *ev, int32_t *out_x, int32_t *out_y) {
    NSPoint loc = [ev locationInWindow];
    NSPoint pt = [g_content_view convertPoint:loc fromView:nil];
    NSRect bounds = [g_content_view bounds];
    double bw = bounds.size.width > 1.0 ? bounds.size.width : (double)g_win_w;
    double bh = bounds.size.height > 1.0 ? bounds.size.height : (double)g_win_h;
    int32_t x = (int32_t)((pt.x / bw) * (double)g_win_w);
    int32_t y = (int32_t)(((bh - pt.y) / bh) * (double)g_win_h);
    if (x < 0) x = 0;
    if (x >= g_win_w) x = g_win_w - 1;
    if (y < 0) y = 0;
    if (y >= g_win_h) y = g_win_h - 1;
    *out_x = x;
    *out_y = y;
}

static void send_appkit_event(NSEvent *ev) {
    uint64_t t0 = os_monotonic_ns();
    [NSApp sendEvent:ev];
    g_pump_stats.send_event_ns += (os_monotonic_ns() - t0);
}

static bool event_in_content_view(NSEvent *ev) {
    if (g_nswindow == nil || g_content_view == nil || [ev window] != g_nswindow)
        return false;
    NSPoint loc = [ev locationInWindow];
    NSPoint pt = [g_content_view convertPoint:loc fromView:nil];
    return NSPointInRect(pt, [g_content_view bounds]);
}

void mac_window_pump(bool is_static_draw) {
    // CRITICAL: AppKit's nextEventMatchingMask MUST only ever be called on the main thread.
    if (![NSThread isMainThread])
        return;
    if (g_pending_bgra != nullptr) {
        upload_frame_now(g_pending_bgra, g_pending_w, g_pending_h, g_pending_pitch);
        g_pending_bgra = nullptr;
    } else if (is_static_draw && g_last_primary_bgra != nullptr) {
        uint64_t now = os_monotonic_ns();
        if (now - g_last_upload_ns >= 16000000ull) {
            upload_frame_now(g_last_primary_bgra, g_last_primary_w, g_last_primary_h, g_last_primary_pitch);
        }
    }
    if (g_nswindow == nil)
        return;
    uint64_t t_appkit0 = os_monotonic_ns();
    @autoreleasepool {
        uint32_t hwnd = host_main_window();
        const bool is_key = [g_nswindow isKeyWindow];
        bool pending_move = false;
        int32_t pending_move_x = 0, pending_move_y = 0;
        uint32_t pending_move_buttons = 0;
        auto flush_pending_move = [&]() {
            if (pending_move && hwnd) {
                host_post_client_mouse_message(hwnd, 0x0200 /* WM_MOUSEMOVE */, pending_move_buttons,
                                               pending_move_x, pending_move_y);
                pending_move = false;
            }
        };
        constexpr uint32_t kMaxEventsPerPass = 64;
        constexpr uint64_t kMaxAppKitBudgetNs = 2000000ull; // 2 ms soft budget per pump pass
        for (uint32_t drained = 0; drained < kMaxEventsPerPass; ++drained) {
            if (drained > 0 && (os_monotonic_ns() - t_appkit0) >= kMaxAppKitBudgetNs)
                break;
            NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                             untilDate:[NSDate distantPast]
                                                inMode:NSDefaultRunLoopMode
                                               dequeue:YES];
            if (!ev)
                break;
            ++g_pump_stats.events_drained;
            NSEventType type = [ev type];
            switch (type) {
            case NSEventTypeMouseMoved:
            case NSEventTypeLeftMouseDragged:
            case NSEventTypeRightMouseDragged: {
                bool in_content = event_in_content_view(ev);
                if (hwnd && [ev window] == g_nswindow) {
                    int32_t x = 0, y = 0;
                    translate_mouse_point(ev, &x, &y);
                    if (pending_move)
                        ++g_pump_stats.mouse_coalesced;
                    pending_move = true;
                    pending_move_x = x;
                    pending_move_y = y;
                    pending_move_buttons = g_mouse_buttons;
                }
                if (!is_key || !in_content)
                    send_appkit_event(ev);
                break;
            }
            case NSEventTypeLeftMouseDown: {
                flush_pending_move();
                bool in_content = event_in_content_view(ev);
                if (hwnd && in_content) {
                    int32_t x = 0, y = 0;
                    translate_mouse_point(ev, &x, &y);
                    g_mouse_buttons |= 1u;
                    host_post_client_mouse_message(hwnd, 0x0200 /* WM_MOUSEMOVE */, 0, x, y);
                    host_post_client_mouse_message(hwnd, 0x0201 /* WM_LBUTTONDOWN */, g_mouse_buttons, x, y);
                }
                if (!is_key || !in_content)
                    send_appkit_event(ev);
                break;
            }
            case NSEventTypeLeftMouseUp: {
                flush_pending_move();
                bool in_content = event_in_content_view(ev);
                if (hwnd && [ev window] == g_nswindow) {
                    int32_t x = 0, y = 0;
                    translate_mouse_point(ev, &x, &y);
                    g_mouse_buttons &= ~1u;
                    host_post_client_mouse_message(hwnd, 0x0200 /* WM_MOUSEMOVE */, g_mouse_buttons, x, y);
                    host_post_client_mouse_message(hwnd, 0x0202 /* WM_LBUTTONUP */, g_mouse_buttons, x, y);
                }
                if (!is_key || !in_content)
                    send_appkit_event(ev);
                break;
            }
            case NSEventTypeRightMouseDown: {
                flush_pending_move();
                bool in_content = event_in_content_view(ev);
                if (hwnd && in_content) {
                    int32_t x = 0, y = 0;
                    translate_mouse_point(ev, &x, &y);
                    g_mouse_buttons |= 2u;
                    host_post_client_mouse_message(hwnd, 0x0200 /* WM_MOUSEMOVE */, 0, x, y);
                    host_post_client_mouse_message(hwnd, 0x0204 /* WM_RBUTTONDOWN */, g_mouse_buttons, x, y);
                }
                if (!is_key || !in_content)
                    send_appkit_event(ev);
                break;
            }
            case NSEventTypeRightMouseUp: {
                flush_pending_move();
                bool in_content = event_in_content_view(ev);
                if (hwnd && [ev window] == g_nswindow) {
                    int32_t x = 0, y = 0;
                    translate_mouse_point(ev, &x, &y);
                    g_mouse_buttons &= ~2u;
                    host_post_client_mouse_message(hwnd, 0x0205 /* WM_RBUTTONUP */, g_mouse_buttons, x, y);
                }
                if (!is_key || !in_content)
                    send_appkit_event(ev);
                break;
            }
            case NSEventTypeFlagsChanged: {
                NSEventModifierFlags flags = [ev modifierFlags];
                host_set_key_state(0x10 /* VK_SHIFT */, (flags & NSEventModifierFlagShift) != 0);
                host_set_key_state(0x11 /* VK_CONTROL */, (flags & NSEventModifierFlagControl) != 0);
                host_set_key_state(0x12 /* VK_MENU */, (flags & NSEventModifierFlagOption) != 0);
                break;
            }
            case NSEventTypeKeyDown: {
                flush_pending_move();
                if ([ev modifierFlags] & NSEventModifierFlagCommand) {
                    send_appkit_event(ev);
                    break;
                }
                NSString *chars = [ev characters];
                if ([chars length] > 0) {
                    unichar ch = [chars characterAtIndex:0];
                    // u_TranslateMessage synthesizes WM_CHAR from WM_KEYDOWN for
                    // VK_BACK (0x08), VK_RETURN (0x0d), VK_ESCAPE (0x1b), VK_SPACE (0x20),
                    // '0'-'9' (0x30-0x39), and 'A'-'Z' (0x41-0x5a). Posting WM_CHAR manually
                    // for those keys caused duplicate characters ("mmiiaauucciittoo").
                    if (ch == 0x7f || ch == 0x08) {
                        host_set_key_state(0x08, true);
                        host_post_key_message(0x0100 /* WM_KEYDOWN */, 0x08 /* VK_BACK */, 0);
                    } else if (ch == '\r' || ch == '\n' || ch == 3) {
                        host_set_key_state(0x0d, true);
                        host_post_key_message(0x0100 /* WM_KEYDOWN */, 0x0d /* VK_RETURN */, 0);
                    } else if (ch == 0x1b) {
                        host_set_key_state(0x1b, true);
                        host_post_key_message(0x0100 /* WM_KEYDOWN */, 0x1b /* VK_ESCAPE */, 0);
                    } else if (ch == ' ') {
                        host_set_key_state(0x20, true);
                        host_post_key_message(0x0100 /* WM_KEYDOWN */, 0x20 /* VK_SPACE */, 0);
                    } else if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
                        bool is_upper = (ch >= 'A' && ch <= 'Z');
                        host_set_key_state(0x10 /* VK_SHIFT */,
                                           is_upper || (([ev modifierFlags] & NSEventModifierFlagShift) != 0));
                        uint32_t vk = (ch >= 'a' && ch <= 'z') ? (uint32_t)(ch - 32) : (uint32_t)ch;
                        host_set_key_state((int)vk, true);
                        host_post_key_message(0x0100 /* WM_KEYDOWN */, vk, 0);
                    } else if (ch >= 33 && ch <= 126) {
                        // Punctuation/symbols not synthesized by u_TranslateMessage: post WM_CHAR directly.
                        host_post_key_message(0x0102 /* WM_CHAR */, (uint32_t)ch, 0);
                    }
                }
                break;
            }
            case NSEventTypeKeyUp: {
                flush_pending_move();
                if ([ev modifierFlags] & NSEventModifierFlagCommand) {
                    send_appkit_event(ev);
                    break;
                }
                NSString *chars = [ev characters];
                if ([chars length] > 0) {
                    unichar ch = [chars characterAtIndex:0];
                    if (ch == 0x7f || ch == 0x08) {
                        host_set_key_state(0x08, false);
                        host_post_key_message(0x0101 /* WM_KEYUP */, 0x08, 0);
                    } else if (ch == '\r' || ch == '\n' || ch == 3) {
                        host_set_key_state(0x0d, false);
                        host_post_key_message(0x0101 /* WM_KEYUP */, 0x0d, 0);
                    } else if (ch == 0x1b) {
                        host_set_key_state(0x1b, false);
                        host_post_key_message(0x0101 /* WM_KEYUP */, 0x1b, 0);
                    } else if (ch >= 32 && ch <= 126) {
                        uint32_t vk = (ch >= 'a' && ch <= 'z') ? (uint32_t)(ch - 32) : (uint32_t)ch;
                        host_set_key_state((int)vk, false);
                        host_post_key_message(0x0101 /* WM_KEYUP */, vk, 0);
                    }
                }
                break;
            }
            default:
                send_appkit_event(ev);
                break;
            }
        }
        flush_pending_move();
    }
    g_pump_stats.appkit_ns += (os_monotonic_ns() - t_appkit0);
    uint64_t t_yield0 = os_monotonic_ns();
    if (is_static_draw) {
        uint64_t now = t_yield0;
        uint64_t elapsed_ns = (g_last_upload_ns > 0 && now >= g_last_upload_ns) ? (now - g_last_upload_ns) : 0;
        if (elapsed_ns >= 32000000ull) {
            guest_sleep_ms(4);
        } else if (elapsed_ns < 14000000ull) {
            guest_sleep_ms(1);
        } else {
            host_guest_yield();
        }
    } else {
        host_guest_yield();
    }
    g_pump_stats.yield_ns += (os_monotonic_ns() - t_yield0);
}

void mac_window_present(const void *bgra, int w, int h, int pitch) {
    if (!bgra || w <= 0 || h <= 0)
        return;
    g_last_primary_bgra = bgra;
    g_last_primary_w = w;
    g_last_primary_h = h;
    g_last_primary_pitch = pitch;
    if ([NSThread isMainThread]) {
        // Coalesce multiple dirty-rectangle Blts within the same frame so we only upload
        // the 800x600 framebuffer to CALayer once per frame (or if >= 10ms elapsed).
        // AppKit event pumping is handled at a single point in TWindowManager::Draw.
        g_pending_bgra = bgra;
        g_pending_w = w;
        g_pending_h = h;
        g_pending_pitch = pitch;
        uint64_t now = os_monotonic_ns();
        if (now - g_last_upload_ns >= 10000000ull) {
            upload_frame_now(bgra, w, h, pitch);
            g_pending_bgra = nullptr;
        }
    } else {
        static uint64_t s_last_bg_ns = 0;
        uint64_t now = os_monotonic_ns();
        if (now - s_last_bg_ns < 14000000ull)
            return;
        s_last_bg_ns = now;
        @autoreleasepool {
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            CFDataRef data = CFDataCreate(kCFAllocatorDefault, (const UInt8 *)bgra, (CFIndex)pitch * h);
            if (data) {
                CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
                CGBitmapInfo bmi = (CGBitmapInfo)kCGBitmapByteOrder32Little | (CGBitmapInfo)kCGImageAlphaNoneSkipFirst;
                CGImageRef img = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)pitch,
                                               cs, bmi, provider, NULL, false, kCGRenderingIntentDefault);
                if (img) {
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (g_nswindow == nil) {
                            mac_window_init(w, h);
                        }
                        g_content_view.layer.contents = (__bridge id)img;
                        CGImageRelease(img);
                    });
                }
                CGDataProviderRelease(provider);
                CFRelease(data);
            }
            CGColorSpaceRelease(cs);
        }
    }
}

bool mac_window_should_close() {
    return g_delegate != nil && g_delegate.closed;
}

// --- Native macOS CoreAudio (AudioQueue) Sink for DirectSound Mixer ----------

namespace {
class CoreAudioSink final : public AudioSink {
  public:
    ~CoreAudioSink() override {
        stop();
    }
    bool start(double rate, std::function<void(float *, float *, uint32_t)> render) override {
        if (queue_)
            return true;
        render_ = std::move(render);
        AudioStreamBasicDescription fmt = {};
        fmt.mSampleRate = rate > 0 ? rate : 48000.0;
        fmt.mFormatID = kAudioFormatLinearPCM;
        fmt.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        fmt.mBytesPerPacket = 8;
        fmt.mFramesPerPacket = 1;
        fmt.mBytesPerFrame = 8;
        fmt.mChannelsPerFrame = 2;
        fmt.mBitsPerChannel = 32;

        OSStatus st = AudioQueueNewOutput(&fmt, &CoreAudioSink::callback, this,
                                          nullptr, nullptr, 0, &queue_);
        if (st != noErr || !queue_) {
            fprintf(stderr, "[host] CoreAudio AudioQueueNewOutput failed: %d\n", (int)st);
            queue_ = nullptr;
            return false;
        }
        const uint32_t frames_per_buf = 1024;
        const uint32_t bytes_per_buf = frames_per_buf * 2 * sizeof(float);
        for (int i = 0; i < kNumBuffers; ++i) {
            st = AudioQueueAllocateBuffer(queue_, bytes_per_buf, &buffers_[i]);
            if (st == noErr && buffers_[i]) {
                buffers_[i]->mAudioDataByteSize = bytes_per_buf;
                memset(buffers_[i]->mAudioData, 0, bytes_per_buf);
                AudioQueueEnqueueBuffer(queue_, buffers_[i], 0, nullptr);
            }
        }
        st = AudioQueueStart(queue_, nullptr);
        if (st != noErr) {
            AudioQueueDispose(queue_, true);
            queue_ = nullptr;
            if (recomp_env("SIM_AUDIO_SINK")) {
                running_ = true;
                sim_thread_ = std::thread([this, frames_per_buf]() {
                    std::vector<float> l(frames_per_buf), r(frames_per_buf);
                    while (running_) {
                        l.assign(frames_per_buf, 0.0f);
                        r.assign(frames_per_buf, 0.0f);
                        render_(l.data(), r.data(), frames_per_buf);
                        usleep(21333);
                    }
                });
                printf("[host] Simulated 48kHz AudioSink thread started (headless CLI mode)\n");
                fflush(stdout);
                return true;
            }
            if (!failed_once_) {
                failed_once_ = true;
                fprintf(stderr, "[host] CoreAudio AudioQueueStart failed: %d (silencing retries)\n", (int)st);
            }
            running_ = true;
            return true;
        }
        running_ = true;
        printf("[host] CoreAudio AudioQueue started at %.0f Hz stereo float32\n", fmt.mSampleRate);
        fflush(stdout);
        return true;
    }
    void stop() override {
        running_ = false;
        if (sim_thread_.joinable())
            sim_thread_.join();
        if (!queue_)
            return;
        AudioQueueStop(queue_, true);
        AudioQueueDispose(queue_, true);
        queue_ = nullptr;
    }
    bool running() const override {
        return running_;
    }
    void pause(bool paused) override {
        if (!queue_)
            return;
        if (paused)
            AudioQueuePause(queue_);
        else
            AudioQueueStart(queue_, nullptr);
    }

  private:
    static constexpr int kNumBuffers = 4;
    static void callback(void *user_data, AudioQueueRef q, AudioQueueBufferRef buf) {
        auto *self = static_cast<CoreAudioSink *>(user_data);
        if (!self->running_)
            return;
        uint32_t frames = buf->mAudioDataBytesCapacity / (2 * sizeof(float));
        self->left_.assign(frames, 0.0f);
        self->right_.assign(frames, 0.0f);
        self->render_(self->left_.data(), self->right_.data(), frames);
        float *out = static_cast<float *>(buf->mAudioData);
        for (uint32_t i = 0; i < frames; ++i) {
            out[i * 2 + 0] = self->left_[i];
            out[i * 2 + 1] = self->right_[i];
        }
        buf->mAudioDataByteSize = frames * 2 * sizeof(float);
        AudioQueueEnqueueBuffer(q, buf, 0, nullptr);
    }
    AudioQueueRef queue_ = nullptr;
    AudioQueueBufferRef buffers_[kNumBuffers] = {};
    std::atomic<bool> running_{false};
    bool failed_once_ = false;
    std::thread sim_thread_;
    std::function<void(float *, float *, uint32_t)> render_;
    std::vector<float> left_, right_;
};
} // namespace

std::unique_ptr<AudioSink> make_sdl_sink() {
    return std::make_unique<CoreAudioSink>();
}
