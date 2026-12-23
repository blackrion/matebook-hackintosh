// Read only. Private CoreBrightness ABI is checked before passing output buffers.
#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#import <sys/sysctl.h>

typedef struct {
    BOOL active, enabled, permitted;
    int mode;
    int schedule[4];
    uint64_t flags;
    BOOL suspended;
} BlueStatus;

@protocol BlueReader
- (BOOL)supported;
- (BOOL)getBlueLightStatus:(BlueStatus *)status;
- (BOOL)getCCT:(float *)value;
- (BOOL)getStrength:(float *)value;
@end

static BOOL matches(id client, SEL sel, const char *encoding) {
    Method m = class_getInstanceMethod([client class], sel);
    return m && !strcmp(method_getTypeEncoding(m), encoding);
}

static id counter(const char *name) {
    uint64_t value = 0;
    size_t size = sizeof(value);
    if (sysctlbyname(name, &value, &size, NULL, 0) || (size != 4 && size != 8))
        return NSNull.null;
    return @(value);
}

static id gammaSize(void) {
    io_iterator_t it;
    id result = NSNull.null;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IntelXeFramebuffer"), &it))
        return result;
    io_service_t fb;
    while ((fb = IOIteratorNext(it))) {
        NSNumber *pipe = CFBridgingRelease(IORegistryEntryCreateCFProperty(
            fb, CFSTR("IntelXeFBPipe"), NULL, 0));
        if ([pipe isEqual:@0]) {
            id size = CFBridgingRelease(IORegistryEntryCreateCFProperty(
                fb, CFSTR("IntelXeFBPipeGammaSize"), NULL, 0));
            if ([size isKindOfClass:NSNumber.class]) result = size;
        }
        IOObjectRelease(fb);
    }
    IOObjectRelease(it);
    return result;
}

int main(void) {
    @autoreleasepool {
        [[NSBundle bundleWithPath:@"/System/Library/PrivateFrameworks/CoreBrightness.framework"] load];
        id<BlueReader> client = [NSClassFromString(@"CBBlueLightClient") new];
        BlueStatus status = {0};
        BOOL ok = matches(client, @selector(getBlueLightStatus:),
                          "c24@0:8^{?=ccci{?={?=ii}{?=ii}}Qc}16") &&
                  [client getBlueLightStatus:&status];
        float cct = 0, strength = 0;
        id missing = NSNull.null;
        NSDictionary *snapshot = @{
            @"supported": matches(client, @selector(supported), "c16@0:8") ? @([client supported]) : missing,
            @"enabled": ok ? @(status.enabled) : missing,
            @"active": ok ? @(status.active) : missing,
            @"mode": ok ? @(status.mode) : missing,
            @"cct_kelvin": matches(client, @selector(getCCT:), "c24@0:8^f16") &&
                [client getCCT:&cct] && isfinite(cct) && cct > 0 ? @(cct) : missing,
            @"strength": matches(client, @selector(getStrength:), "c24@0:8^f16") &&
                [client getStrength:&strength] && isfinite(strength) ? @(strength) : missing,
            @"pipe_a_gamma_size": gammaSize(),
            @"agdc_gamma": counter("debug.nmxagdc_gamma"),
            @"agdc_answers": counter("debug.nmxagdc_gamma_answers"),
            @"accel_gamma": counter("debug.nmxaccel_gamma"),
            @"accel_loads": counter("debug.nmxaccel_gamma_loads"),
            @"accel_fail": counter("debug.nmxaccel_gamma_fail"),
        };
        NSData *data = [NSJSONSerialization dataWithJSONObject:snapshot options:0 error:nil];
        if (!data) return 1;
        fwrite(data.bytes, 1, data.length, stdout);
        puts("");
    }
}
