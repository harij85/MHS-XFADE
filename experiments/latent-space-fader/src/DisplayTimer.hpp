#pragma once
#import <Foundation/Foundation.h>

namespace lsf {
inline NSTimer* startDisplayTimer(id target, SEL callback) {
    NSTimer* timer = [NSTimer timerWithTimeInterval:1. / 30
                                            target:target
                                          selector:callback
                                          userInfo:nil
                                           repeats:YES];
    // Slider drags run in NSEventTrackingRunLoopMode. A default-mode-only timer
    // stalls the plot, waveforms and meters until the mouse is released.
    [[NSRunLoop mainRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];
    return timer;
}
} // namespace lsf
