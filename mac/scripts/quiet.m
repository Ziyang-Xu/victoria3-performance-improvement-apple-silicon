// Loaded into the game by bench.py only: keeps a benchmark from disturbing whoever uses the computer.
// The game may not come to the front, take a space of its own, show in the Dock, move the pointer or
// accept clicks; its window is transparent and lies behind all others.
//   clang -dynamiclib -arch arm64 -fobjc-arc -framework AppKit -o quiet.dylib quiet.m
#import <AppKit/AppKit.h>
#import <objc/runtime.h>

static void replace(Class owner, SEL name, id block) {
    Method method = class_getInstanceMethod(owner, name);
    if (method) method_setImplementation(method, imp_implementationWithBlock(block));
}

static CGError stay(CGPoint point) { return kCGErrorSuccess; }
static CGError keep(boolean_t connected) { return kCGErrorSuccess; }
static CGError visible(CGDirectDisplayID display) { return kCGErrorSuccess; }

__attribute__((used, section("__DATA,__interpose"))) static const struct { const void *ours, *theirs; } pointer[] = {
    {stay, CGWarpMouseCursorPosition}, {keep, CGAssociateMouseAndMouseCursorPosition}, {visible, CGDisplayHideCursor}};

__attribute__((constructor)) static void start(void) {
    Class application = NSApplication.class, window = NSWindow.class;
    void (*policy)(id, SEL, NSInteger) = (void *)class_getMethodImplementation(application, @selector(setActivationPolicy:));
    replace(application, @selector(setActivationPolicy:), ^BOOL(NSApplication *app, NSInteger wanted) {
        policy(app, @selector(setActivationPolicy:), NSApplicationActivationPolicyAccessory);
        return YES;
    });
    replace(application, @selector(activateIgnoringOtherApps:), ^(NSApplication *app, BOOL others) {});
    replace(application, @selector(activate), ^(NSApplication *app) {});
    replace(window, @selector(toggleFullScreen:), ^(NSWindow *w, id sender) {});
    id behind = ^(NSWindow *w, id sender) {
        w.alphaValue = 0;
        w.ignoresMouseEvents = YES;
        w.collectionBehavior = NSWindowCollectionBehaviorStationary | NSWindowCollectionBehaviorIgnoresCycle;
        [w orderBack:nil];
    };
    replace(window, @selector(makeKeyAndOrderFront:), behind);
    replace(window, @selector(orderFront:), behind);
    replace(window, @selector(orderFrontRegardless), ^(NSWindow *w) { [w orderBack:nil]; });
}
