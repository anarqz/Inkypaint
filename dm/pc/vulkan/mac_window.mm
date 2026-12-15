// SPDX-License-Identifier: GPL-3.0-or-later
#import "mac_window.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>
#include <vulkan/vulkan_metal.h>

#include <atomic>
#include <mutex>
#include <stdexcept>

@interface InkypaintMetalView : NSView
@property (nonatomic, assign) std::atomic<uint64_t> *keysDownMask;
@property (nonatomic, assign) std::atomic<uint32_t> *moveMask;
@end

@implementation InkypaintMetalView

+ (Class)layerClass {
    return [CAMetalLayer class];
}

- (BOOL)wantsUpdateLayer {
    return YES;
}

- (CALayer *)makeBackingLayer {
    CAMetalLayer *layer = [CAMetalLayer layer];
    layer.contentsScale = self.window ? self.window.backingScaleFactor : [NSScreen mainScreen].backingScaleFactor;
    return layer;
}

- (BOOL)acceptsFirstResponder {
    return YES;
}

- (void)updateKeyCode:(unsigned short)kc pressed:(BOOL)down {
    uint64_t btn = 0;
    uint32_t mv = 0;
    switch (kc) {
    case 49: case 40: btn = (1ull << 0); break;  // Space / K -> A
    case 37: case 7:  btn = (1ull << 1); break;  // L / X -> B
    case 38:          btn = (1ull << 2); break;  // J -> X
    case 34:          btn = (1ull << 3); break;  // I -> Y
    case 12:          btn = (1ull << 6); break;  // Q -> L
    case 14:          btn = (1ull << 7); break;  // E -> R
    case 18:          btn = (1ull << 8); break;  // 1 -> ZL
    case 20:          btn = (1ull << 9); break;  // 3 -> ZR
    case 36:          btn = (1ull << 10); break; // Return -> Plus
    case 48:          btn = (1ull << 11); break; // Tab -> Minus
    case 123:         btn = (1ull << 12); break; // Left -> D-Left
    case 126:         btn = (1ull << 13); break; // Up -> D-Up
    case 124:         btn = (1ull << 14); break; // Right -> D-Right
    case 125:         btn = (1ull << 15); break; // Down -> D-Down
    case 13:          mv = 1u << 0; break;       // W -> Left Stick Up
    case 1:           mv = 1u << 1; break;       // S -> Left Stick Down
    case 0:           mv = 1u << 2; break;       // A -> Left Stick Left
    case 2:           mv = 1u << 3; break;       // D -> Left Stick Right
    default: break;
    }
    if (btn && self.keysDownMask) {
        if (down) self.keysDownMask->fetch_or(btn, std::memory_order_relaxed);
        else self.keysDownMask->fetch_and(~btn, std::memory_order_relaxed);
    }
    if (mv && self.moveMask) {
        if (down) self.moveMask->fetch_or(mv, std::memory_order_relaxed);
        else self.moveMask->fetch_and(~mv, std::memory_order_relaxed);
    }
}

- (void)keyDown:(NSEvent *)event {
    [self updateKeyCode:event.keyCode pressed:YES];
}

- (void)keyUp:(NSEvent *)event {
    [self updateKeyCode:event.keyCode pressed:NO];
}

- (void)flagsChanged:(NSEvent *)event {
    if (!self.keysDownMask) return;
    const BOOL shift = (event.modifierFlags & NSEventModifierFlagShift) != 0;
    if (shift) self.keysDownMask->fetch_or(1ull << 1, std::memory_order_relaxed);
    else self.keysDownMask->fetch_and(~(1ull << 1), std::memory_order_relaxed);
}

@end

@interface InkypaintWindowDelegate : NSObject <NSWindowDelegate>
@property (nonatomic, assign) std::atomic<bool> *closedFlag;
@end

@implementation InkypaintWindowDelegate
- (void)windowWillClose:(NSNotification *)notification {
    (void)notification;
    if (self.closedFlag) self.closedFlag->store(true, std::memory_order_release);
}
@end

namespace nvk {

struct MacWindow::Impl {
    NSWindow *window = nil;
    InkypaintMetalView *view = nil;
    InkypaintWindowDelegate *delegate = nil;
    CAMetalLayer *layer = nil;
    std::atomic<bool> closed{false};
    std::atomic<uint64_t> buttons{0};
    std::atomic<uint32_t> move_bits{0};
    uint32_t width = 1280;
    uint32_t height = 720;
};

static void pump_cocoa_events() {
    if (![NSThread isMainThread]) return;
    @autoreleasepool {
        for (;;) {
            NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                             untilDate:nil
                                                inMode:NSDefaultRunLoopMode
                                               dequeue:YES];
            if (!ev) break;
            [NSApp sendEvent:ev];
        }
        [NSApp updateWindows];
    }
}

MacWindow::MacWindow(uint32_t width, uint32_t height, const std::string &title) : impl_(new Impl) {
    impl_->width = width;
    impl_->height = height;
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp finishLaunching];

        const NSRect frame = NSMakeRect(120, 120, width, height);
        const NSWindowStyleMask style =
            NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
            NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
        impl_->window = [[NSWindow alloc] initWithContentRect:frame
                                                    styleMask:style
                                                      backing:NSBackingStoreBuffered
                                                        defer:NO];
        if (!impl_->window) {
            delete impl_;
            impl_ = nullptr;
            throw std::runtime_error("Could not create Cocoa window");
        }
        impl_->window.title = [NSString stringWithUTF8String:title.c_str()];
        impl_->view = [[InkypaintMetalView alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
        impl_->view.wantsLayer = YES;
        impl_->view.keysDownMask = &impl_->buttons;
        impl_->view.moveMask = &impl_->move_bits;
        impl_->layer = static_cast<CAMetalLayer *>(impl_->view.layer);
        if (!impl_->layer) {
            impl_->layer = [CAMetalLayer layer];
            impl_->view.layer = impl_->layer;
        }
        impl_->layer.contentsScale = impl_->window.backingScaleFactor;
        impl_->delegate = [[InkypaintWindowDelegate alloc] init];
        impl_->delegate.closedFlag = &impl_->closed;
        impl_->window.delegate = impl_->delegate;
        impl_->window.contentView = impl_->view;
        [impl_->window makeFirstResponder:impl_->view];
        [impl_->window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        pump_cocoa_events();
    }
}

MacWindow::~MacWindow() {
    if (!impl_) return;
    @autoreleasepool {
        if (impl_->window) {
            impl_->window.delegate = nil;
            [impl_->window close];
            [impl_->window release];
        }
        if (impl_->view) [impl_->view release];
        if (impl_->delegate) [impl_->delegate release];
    }
    delete impl_;
    impl_ = nullptr;
}

const char *const *MacWindow::required_extensions(uint32_t &count) {
    static const char *const kExts[] = {
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_EXT_METAL_SURFACE_EXTENSION_NAME,
    };
    count = 2;
    return kExts;
}

VkResult MacWindow::create_surface(VkInstance instance, VkSurfaceKHR *out_surface) const {
    auto fn = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(
        vkGetInstanceProcAddr(instance, "vkCreateMetalSurfaceEXT"));
    if (!fn || !impl_ || !impl_->layer) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkMetalSurfaceCreateInfoEXT ci{VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
    ci.pLayer = impl_->layer;
    return fn(instance, &ci, nullptr, out_surface);
}

void MacWindow::framebuffer_size(uint32_t &w, uint32_t &h) const {
    if (!impl_ || !impl_->view) {
        w = 1280;
        h = 720;
        return;
    }
    const NSRect px = [impl_->view convertRectToBacking:impl_->view.bounds];
    w = static_cast<uint32_t>(px.size.width > 1.0 ? px.size.width : impl_->width);
    h = static_cast<uint32_t>(px.size.height > 1.0 ? px.size.height : impl_->height);
}

bool MacWindow::should_close() const {
    return impl_ && impl_->closed.load(std::memory_order_acquire);
}

void MacWindow::poll_input(pc_aot::NpadLiveState &out) {
    if (!impl_) return;
    pump_cocoa_events();
    const uint64_t b = impl_->buttons.load(std::memory_order_relaxed);
    const uint32_t m = impl_->move_bits.load(std::memory_order_relaxed);
    const int32_t lx = ((m & (1u << 3)) ? 32767 : 0) - ((m & (1u << 2)) ? 32767 : 0);
    const int32_t ly = ((m & (1u << 0)) ? 32767 : 0) - ((m & (1u << 1)) ? 32767 : 0);
    out = {b, lx, ly, 0, 0};
}

} // namespace nvk
