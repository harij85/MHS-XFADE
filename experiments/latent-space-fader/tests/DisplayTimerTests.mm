#import <Cocoa/Cocoa.h>
#include "DisplayTimer.hpp"
#include <iostream>

@interface TickCounter : NSObject
@property NSUInteger count;
- (void)tick:(NSTimer*)timer;
@end
@implementation TickCounter
- (void)tick:(NSTimer*)timer { (void)timer; ++self.count; }
@end

static void runFor(NSRunLoopMode mode, NSTimeInterval seconds) {
    NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (deadline.timeIntervalSinceNow > 0)
        [[NSRunLoop mainRunLoop] runMode:mode beforeDate:deadline];
}

int main() {
    @autoreleasepool {
        [NSApplication sharedApplication];
        TickCounter* display = [TickCounter new];
        TickCounter* defaultOnly = [TickCounter new];
        NSTimer* refresh = lsf::startDisplayTimer(display, @selector(tick:));
        // Negative control reproduces the old timer's behaviour.
        NSTimer* oldTimer = [NSTimer scheduledTimerWithTimeInterval:1. / 30
                                                           target:defaultOnly
                                                         selector:@selector(tick:)
                                                         userInfo:nil repeats:YES];
        runFor(NSDefaultRunLoopMode, .2);
        const NSUInteger normalTicks = display.count;
        const NSUInteger oldNormalTicks = defaultOnly.count;
        runFor(NSEventTrackingRunLoopMode, .2);
        const NSUInteger trackingTicks = display.count - normalTicks;
        const bool passed = normalTicks >= 2 && oldNormalTicks >= 2 &&
                            trackingTicks >= 2 && defaultOnly.count == oldNormalTicks;
        [refresh invalidate];
        [oldTimer invalidate];
        std::cout << (passed ? "PASS" : "FAIL") << ": display refresh during slider tracking; "
                  << normalTicks << " normal ticks, " << trackingTicks << " tracking ticks; "
                  << defaultOnly.count - oldNormalTicks << " default-only tracking ticks\n";
        return passed ? 0 : 1;
    }
}
