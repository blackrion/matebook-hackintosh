#import <Cocoa/Cocoa.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#import <Vision/Vision.h>

static NSDictionary *state(NSString *status, NSString *reason) {
    return @{@"status": status, @"reason": reason};
}

static void require(BOOL ok, NSString *reason) {
    if (!ok) [NSException raise:@"ProbeFailure" format:@"%@", reason];
}

static NSDictionary *measure(NSDictionary *(^work)(void)) {
    double start = CACurrentMediaTime();
    @try {
        NSMutableDictionary *result = [work() mutableCopy];
        result[@"status"] = @"observed";
        result[@"ms"] = @((CACurrentMediaTime() - start) * 1000);
        return result;
    } @catch (NSException *ex) {
        return state(@"failed", ex.reason ?: ex.name);
    }
}

static void submit(id<MTLCommandBuffer> cb) {
    require(cb != nil, @"no command buffer");
    [cb commit];
    [cb waitUntilCompleted];
    require(cb.status == MTLCommandBufferStatusCompleted, cb.error.localizedDescription ?: @"GPU command failed");
}

static NSDictionary *matrix(id<MTLCommandQueue> q) {
    float a[] = {1,2,3,4}, b[] = {5,6,7,8}, expected[] = {19,22,43,50};
    MPSMatrixDescriptor *desc = [MPSMatrixDescriptor matrixDescriptorWithRows:2 columns:2
        rowBytes:2*sizeof(float) dataType:MPSDataTypeFloat32];
    MPSMatrix *(^make)(float *) = ^(float *data) {
        id<MTLBuffer> buf = [q.device newBufferWithBytes:data length:sizeof(a) options:MTLResourceStorageModeShared];
        require(buf != nil, @"matrix buffer allocation failed");
        return [[MPSMatrix alloc] initWithBuffer:buf descriptor:desc];
    };
    MPSMatrix *left = make(a), *right = make(b), *out = make(a);
    MPSMatrixMultiplication *mul = [[MPSMatrixMultiplication alloc] initWithDevice:q.device
        resultRows:2 resultColumns:2 interiorColumns:2];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    [mul encodeToCommandBuffer:cb leftMatrix:left rightMatrix:right resultMatrix:out];
    submit(cb);
    float *values = out.data.contents, error = 0;
    require(values != NULL, @"matrix readback unavailable");
    for (int i = 0; i < 4; ++i) {
        require(isfinite(values[i]), @"nonfinite matrix output");
        error = fmaxf(error, fabsf(values[i] - expected[i]));
    }
    require(error <= 1e-4, [NSString stringWithFormat:@"matrix max error %g", error]);
    return @{@"max_abs_error": @(error)};
}

static NSDictionary *blur(id<MTLCommandQueue> q) {
    MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR8Unorm
        width:64 height:64 mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    id<MTLTexture> src = [q.device newTextureWithDescriptor:desc];
    require(src != nil, @"texture unavailable");
    uint8_t input[4096] = {0}, pixels[2][4096] = {0};
    input[32*64+32] = 255;
    MTLRegion region = MTLRegionMake2D(0,0,64,64);
    [src replaceRegion:region mipmapLevel:0 withBytes:input bytesPerRow:64];
    MPSImageGaussianBlur *filter = [[MPSImageGaussianBlur alloc] initWithDevice:q.device sigma:1];
    for (int i = 0; i < 2; ++i) {
        id<MTLTexture> dst = [q.device newTextureWithDescriptor:desc];
        require(dst != nil, @"output texture unavailable");
        id<MTLCommandBuffer> cb = [q commandBuffer];
        [filter encodeToCommandBuffer:cb sourceTexture:src destinationTexture:dst];
        submit(cb);
        [dst getBytes:pixels[i] bytesPerRow:64 fromRegion:region mipmapLevel:0];
    }
    int peak = pixels[0][2080], neighbor = pixels[0][2081], sum = 0;
    for (int i = 0; i < 4096; ++i) sum += pixels[0][i];
    require(!memcmp(pixels[0], pixels[1], 4096), @"blur differs across runs");
    require(peak >= 20 && peak <= 65 && neighbor > 0 && neighbor < peak && sum >= 200 && sum <= 300,
            [NSString stringWithFormat:@"blur peak %d neighbor %d sum %d", peak, neighbor, sum]);
    return @{@"peak": @(peak), @"neighbor": @(neighbor), @"sum": @(sum)};
}

static NSDictionary *vision(int repeats) {
    CVPixelBufferRef image = NULL;
    NSDictionary *attributes = @{(id)kCVPixelBufferIOSurfacePropertiesKey: @{}};
    require(CVPixelBufferCreate(NULL, 512, 512, kCVPixelFormatType_32BGRA,
                                (__bridge CFDictionaryRef)attributes, &image) == 0,
            @"pixel buffer allocation failed");
    @try {
        require(CVPixelBufferLockBaseAddress(image, 0) == 0, @"pixel buffer lock failed");
        for (int y = 0; y < 512; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)CVPixelBufferGetBaseAddress(image)
                                         + y*CVPixelBufferGetBytesPerRow(image));
            for (int x = 0; x < 512; ++x)
                row[x] = x >= 64 && x < 448 && y >= 96 && y < 416 ? 0xffffffff : 0xff000000;
        }
        require(CVPixelBufferUnlockBaseAddress(image, 0) == 0, @"pixel buffer unlock failed");
        VNFeaturePrintObservation *first = nil;
        float distance = NAN;
        NSUInteger rectangles = 0;
        for (int i = 0; i < repeats; ++i) {
            VNDetectRectanglesRequest *rect = [VNDetectRectanglesRequest new];
            VNGenerateImageFeaturePrintRequest *fp = [VNGenerateImageFeaturePrintRequest new];
            VNImageRequestHandler *handler = [[VNImageRequestHandler alloc] initWithCVPixelBuffer:image options:@{}];
            NSError *err = nil;
            BOOL ok = [handler performRequests:@[rect, fp] error:&err];
            require(ok, err.localizedDescription ?: @"Vision requests failed");
            rectangles = rect.results.count;
            CGRect box = rect.results.firstObject.boundingBox;
            require(rectangles && fabs(box.origin.x-.125)<.03 && fabs(box.origin.y-.1875)<.03 &&
                    fabs(box.size.width-.75)<.03 && fabs(box.size.height-.625)<.03, @"expected rectangle missing");
            VNFeaturePrintObservation *obs = fp.results.firstObject;
            require(obs.elementType == VNElementTypeFloat && obs.elementCount >= 128 &&
                    obs.data.length == obs.elementCount*sizeof(float), @"invalid feature vector shape");
            NSData *data = obs.data;
            const float *v = data.bytes;
            double norm = 0;
            for (NSUInteger j = 0; j < obs.elementCount; ++j) norm += v[j]*v[j];
            require(isfinite(norm) && norm > 0, @"empty or nonfinite feature vector");
            if (first) {
                ok = [first computeDistance:&distance toFeaturePrintObservation:obs error:&err];
                require(ok && first.elementCount == obs.elementCount && distance >= 0 && distance <= 1e-4,
                        err.localizedDescription ?: @"feature repeat distance exceeds tolerance");
            } else first = obs;
        }
        // Reuse the same pixel buffer with different contents. An invariant
        // output or stale IOSurface must not pass just because it repeats.
        require(CVPixelBufferLockBaseAddress(image, 0) == 0, @"control lock failed");
        for (int y = 0; y < 512; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)CVPixelBufferGetBaseAddress(image)
                                         + y * CVPixelBufferGetBytesPerRow(image));
            for (int x = 0; x < 512; ++x)
                row[x] = ((x / 48 + y / 48) & 1) ? 0xff2476e4 : 0xffedca37;
        }
        require(CVPixelBufferUnlockBaseAddress(image, 0) == 0, @"control unlock failed");
        VNGenerateImageFeaturePrintRequest *other = [VNGenerateImageFeaturePrintRequest new];
        VNImageRequestHandler *handler = [[VNImageRequestHandler alloc] initWithCVPixelBuffer:image options:@{}];
        NSError *error = nil;
        float control = NAN;
        require([handler performRequests:@[other] error:&error] && other.results.count == 1 &&
                [first computeDistance:&control toFeaturePrintObservation:other.results.firstObject error:&error] &&
                isfinite(control) && control > 1e-4,
                error.localizedDescription ?: @"different image returned the same feature print");
        return @{@"repeats": @(repeats), @"rectangles": @(rectangles), @"dimensions": @(first.elementCount),
                 @"distance": @(distance), @"control_distance": @(control)};
    } @finally {
        CVPixelBufferRelease(image);
    }
}

int main(void) {
    @autoreleasepool {
        NSArray *args = NSProcessInfo.processInfo.arguments;
        BOOL quick = [args containsObject:@"--quick"];
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = [device newCommandQueue];
        NSDictionary *missing = device ? state(@"failed", @"no command queue") : state(@"unverified", @"no default Metal device");
        NSDictionary *mul = queue ? measure(^{ return matrix(queue); }) : missing;
        NSDictionary *filter = queue ? measure(^{ return blur(queue); }) : missing;
        NSDictionary *vn = measure(^{ return vision(quick ? 2 : 5); });
        NSString *status = @"observed";
        for (NSDictionary *part in @[mul, filter, vn]) {
            if ([part[@"status"] isEqual:@"failed"]) { status = @"failed"; break; }
            if ([part[@"status"] isEqual:@"unverified"]) status = @"unverified";
        }
        NSDictionary *report = @{@"status": status, @"device": device.name ?: @"",
            @"matrix": mul, @"blur": filter, @"vision": vn, @"quick": @(quick)};
        NSData *json = [NSJSONSerialization dataWithJSONObject:report
            options:[args containsObject:@"--json"] ? 0 : NSJSONWritingPrettyPrinted error:nil];
        if (!json) return 2;
        fwrite(json.bytes, 1, json.length, stdout);
        puts("");
        return [status isEqual:@"observed"] ? 0 : 1;
    }
}
