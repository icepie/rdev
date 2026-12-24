#import "TVVirtualMonitor.h"

// CoreGraphics exports these Objective-C classes without public SDK headers.
// Keep the private interface local to the virtual-monitor feature.
@interface CGVirtualDisplayDescriptor : NSObject
@property(nonatomic, copy) NSString *name;
@property(nonatomic) uint32_t maxPixelsWide, maxPixelsHigh, vendorID, productID, serialNum;
@property(nonatomic) CGSize sizeInMillimeters;
- (void)setDispatchQueue:(dispatch_queue_t)queue;
@end

@interface CGVirtualDisplayMode : NSObject
- (instancetype)initWithWidth:(NSUInteger)width height:(NSUInteger)height refreshRate:(CGFloat)rate;
@end

@interface CGVirtualDisplaySettings : NSObject
@property(nonatomic, strong) NSArray<CGVirtualDisplayMode *> *modes;
@property(nonatomic) unsigned int hiDPI;
@end

@interface CGVirtualDisplay : NSObject
- (instancetype)initWithDescriptor:(CGVirtualDisplayDescriptor *)descriptor;
- (BOOL)applySettings:(CGVirtualDisplaySettings *)settings;
@property(nonatomic, readonly) CGDirectDisplayID displayID;
@end

@implementation TVVirtualMonitor {
    CGVirtualDisplay *_display;
}
- (instancetype)initWithName:(NSString *)name {
    if ((self = [super init])) {
        CGVirtualDisplayDescriptor *descriptor = [CGVirtualDisplayDescriptor new];
        [descriptor setDispatchQueue:dispatch_get_main_queue()];
        descriptor.name = name;
        descriptor.vendorID = 0x5456;
        descriptor.productID = 1;
        descriptor.serialNum = 1;
        descriptor.maxPixelsWide = 8192;
        descriptor.maxPixelsHigh = 8192;
        descriptor.sizeInMillimeters = CGSizeMake(520, 325);
        _display = [[CGVirtualDisplay alloc] initWithDescriptor:descriptor];
        if (!_display) return nil;
    }
    return self;
}
- (CGDirectDisplayID)displayID {
    return _display.displayID;
}
- (BOOL)setWidth:(NSUInteger)width height:(NSUInteger)height highDensity:(BOOL)highDensity {
    return [self setWidth:width height:height highDensity:highDensity refreshRate:60.0];
}
- (BOOL)setWidth:(NSUInteger)width height:(NSUInteger)height highDensity:(BOOL)highDensity refreshRate:(CGFloat)refreshRate {
    CGFloat rate = refreshRate > 0 ? refreshRate : 60.0;
    CGVirtualDisplaySettings *settings = [CGVirtualDisplaySettings new];
    settings.hiDPI = highDensity;
    settings.modes = @[[[CGVirtualDisplayMode alloc] initWithWidth:width height:height refreshRate:rate]];
    return [_display applySettings:settings];
}
@end
