#import "common.h"
#import <VideoToolbox/VideoToolbox.h>

enum { Width = 1920, Height = 1080, Frames = 24 };

static id sourceFrame(int phase) {
  CVPixelBufferRef pixel = NULL;
  NSDictionary *attrs = @{(id)kCVPixelBufferIOSurfacePropertiesKey : @{}};
  if (CVPixelBufferCreate(NULL, Width, Height,
                          kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                          (__bridge CFDictionaryRef)attrs, &pixel))
    return nil;
  id owner = CFBridgingRelease(pixel);
  if (CVPixelBufferLockBaseAddress(pixel, 0))
    return nil;
  for (int plane = 0; plane < 2; ++plane) {
    uint8_t *row = CVPixelBufferGetBaseAddressOfPlane(pixel, plane);
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pixel, plane);
    for (int y = 0; y < (Height >> plane); ++y, row += stride) {
      if (plane)
        memset(row, 128, Width);
      else
        for (int x = 0; x < Width; ++x)
          row[x] = 16 + (((x + phase * 9) ^ (y + phase * 3)) % 220);
    }
  }
  return CVPixelBufferUnlockBaseAddress(pixel, 0) ? nil : owner;
}

static BOOL hardware(VTSessionRef session, CFStringRef key) {
  CFTypeRef value = NULL;
  OSStatus err = VTSessionCopyProperty(session, key, NULL, &value);
  BOOL verified = !err && value && CFEqual(value, kCFBooleanTrue);
  if (value)
    CFRelease(value);
  return verified;
}

static NSDictionary *unverified(NSString *reason, OSStatus err) {
  return @{@"status" : @"unverified", @"reason" : reason, @"osstatus" : @(err)};
}

static NSDictionary *measure(double startup, VTCompressionSessionRef *encoder,
                             VTDecompressionSessionRef *decoder) {
  NSMutableArray *inputs = [NSMutableArray array];
  NSMutableArray *samples = [NSMutableArray array];
  NSMutableIndexSet *decoded = [NSMutableIndexSet indexSet];
  for (int i = 0; i <= Frames; ++i) {
    id pixel = sourceFrame(i);
    if (!pixel)
      return unverified(@"NV12 source allocation or mapping failed", 0);
    [inputs addObject:pixel];
    [samples addObject:NSNull.null];
  }

  NSDictionary *encSpec = @{
    (id)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder : @YES
  };
  NSDictionary *decSpec = @{
    (id)kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder : @YES
  };
  double cold = CACurrentMediaTime(), first = 0, encode = 0, decode = 0;
  OSStatus err = VTCompressionSessionCreate(NULL, Width, Height, kCMVideoCodecType_H264,
      (__bridge CFDictionaryRef)encSpec, NULL, NULL, NULL, NULL, encoder);
  if (err)
    return unverified(@"hardware H.264 encoder creation failed", err);
  err = VTSessionSetProperty(*encoder, kVTCompressionPropertyKey_AllowFrameReordering,
                             kCFBooleanFalse);
  if (err)
    return unverified(@"cannot disable frame reordering", err);

  // Drain one cold round trip, then time each stage of the remaining batch.
  for (int start = 0; start <= 1; ++start) {
    int end = start ? Frames + 1 : 1;
    double t = CACurrentMediaTime();
    for (int i = start; i < end; ++i) {
      err = VTCompressionSessionEncodeFrameWithOutputHandler(
          *encoder, (__bridge CVPixelBufferRef)inputs[i], CMTimeMake(i, 60),
          CMTimeMake(1, 60), NULL, NULL,
          ^(OSStatus status, VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
            if (!status && !(flags & kVTEncodeInfo_FrameDropped) && sample &&
                CMSampleBufferDataIsReady(sample) && CMSampleBufferGetTotalSampleSize(sample)) {
              @synchronized(samples) {
                samples[i] = (__bridge id)sample;
              }
            }
          });
      if (err)
        return unverified(@"encode submission failed", err);
    }
    err = VTCompressionSessionCompleteFrames(*encoder, kCMTimeInvalid);
    encode = CACurrentMediaTime() - t;
    if (err)
      return unverified(@"encoder drain failed", err);
    for (int i = start; i < end; ++i)
      if (samples[i] == NSNull.null)
        return unverified(@"missing or invalid encoded frame", 0);

    if (!start) {
      CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(
          (__bridge CMSampleBufferRef)samples[0]);
      if (!format || CMFormatDescriptionGetMediaSubType(format) != kCMVideoCodecType_H264)
        return unverified(@"missing H.264 format description", 0);
      err = VTDecompressionSessionCreate(NULL, format, (__bridge CFDictionaryRef)decSpec,
                                         NULL, NULL, decoder);
      if (err)
        return unverified(@"hardware H.264 decoder creation failed", err);
    }
    t = CACurrentMediaTime();
    for (int i = start; i < end; ++i) {
      err = VTDecompressionSessionDecodeFrameWithOutputHandler(
          *decoder, (__bridge CMSampleBufferRef)samples[i],
          kVTDecodeFrame_EnableAsynchronousDecompression, NULL,
          ^(OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef image,
            CMTime pts, CMTime duration) {
            if (!status && !(flags & kVTDecodeInfo_FrameDropped) && image &&
                CVPixelBufferGetWidth(image) == Width && CVPixelBufferGetHeight(image) == Height) {
              @synchronized(decoded) {
                [decoded addIndex:i];
              }
            }
          });
      if (err)
        return unverified(@"decode submission failed", err);
    }
    err = VTDecompressionSessionFinishDelayedFrames(*decoder);
    if (!err)
      err = VTDecompressionSessionWaitForAsynchronousFrames(*decoder);
    decode = CACurrentMediaTime() - t;
    if (err || decoded.count != end)
      return unverified(@"decoder drain failed or missing 1080p output", err);
    if (!start)
      first = CACurrentMediaTime() - cold;
    if (!hardware(*encoder, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder))
      return unverified(@"encoder hardware use unconfirmed", 0);
    if (!hardware(*decoder, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder))
      return unverified(@"decoder hardware use unconfirmed", 0);
  }
  if (first <= 0 || encode <= 0 || decode <= 0)
    return unverified(@"invalid timing interval", 0);
  return @{
    @"status" : @"observed", @"frames" : @(Frames), @"first_frame_ms" : @(first * 1000),
    @"startup_to_first_frame_ms" : @((cold - startup + first) * 1000),
    @"encode_fps" : @(Frames / encode), @"decode_fps" : @(Frames / decode),
    @"hardware_encode" : @YES, @"hardware_decode" : @YES
  };
}

// When encoder discovery fails, a normal round trip never calls the decoder.
// Use the same fixed H.264 access unit in two independent processes instead.
static NSDictionary *decodeOnly(void) {
  NSData *input = [NSFileHandle.fileHandleWithStandardInput readDataToEndOfFile];
  id packet = [NSPropertyListSerialization propertyListWithData:input options:NSPropertyListImmutable
                                                         format:nil error:nil];
  if (![packet isKindOfClass:NSDictionary.class]) return unverified(@"missing access unit", 0);
  for (NSString *key in @[@"sps", @"pps", @"frame"]) {
    if (![packet[key] isKindOfClass:NSData.class] || ![packet[key] length])
      return unverified(@"incomplete access unit", 0);
  }
  NSData *sps = packet[@"sps"], *pps = packet[@"pps"];
  __attribute__((objc_precise_lifetime)) NSData *frame = packet[@"frame"];
  const uint8_t *params[] = {sps.bytes, pps.bytes};
  size_t lengths[] = {sps.length, pps.length}, n = frame.length;
  CMVideoFormatDescriptionRef format = NULL;
  OSStatus err = CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, 2, params, lengths, 4, &format);
  if (err) return unverified(@"invalid H.264 access unit", err);
  NSDictionary *spec = @{(id)kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder: @YES};
  VTDecompressionSessionRef session = NULL;
  err = VTDecompressionSessionCreate(NULL, format, (__bridge CFDictionaryRef)spec, NULL, NULL, &session);
  if (err) {
    CFRelease(format);
    return unverified(@"hardware H.264 decoder creation failed", err);
  }
  CMBlockBufferRef block = NULL;
  CMSampleBufferRef sample = NULL;
  CMSampleTimingInfo timing = {CMTimeMake(1, 30), kCMTimeZero, kCMTimeInvalid};
  err = CMBlockBufferCreateWithMemoryBlock(NULL, (void *)frame.bytes, n, kCFAllocatorNull, NULL, 0, n, 0, &block);
  if (!err) err = CMSampleBufferCreateReady(NULL, block, format, 1, 1, &timing, 1, &n, &sample);
  __block BOOL decoded = NO;
  if (!err) err = VTDecompressionSessionDecodeFrameWithOutputHandler(session, sample, 0, NULL,
      ^(OSStatus status, VTDecodeInfoFlags flags, CVImageBufferRef im, CMTime pts, CMTime duration) {
        decoded = !status && !(flags & kVTDecodeInfo_FrameDropped) && im &&
                  CVPixelBufferGetWidth(im) == 176 && CVPixelBufferGetHeight(im) == 144;
      });
  if (!err) err = VTDecompressionSessionFinishDelayedFrames(session);
  if (!err) err = VTDecompressionSessionWaitForAsynchronousFrames(session);
  BOOL hw = hardware(session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder);
  VTDecompressionSessionInvalidate(session);
  CFRelease(session);
  if (sample) CFRelease(sample);
  if (block) CFRelease(block);
  CFRelease(format);
  if (!decoded || !hw || err) return unverified(@"hardware H.264 IDR decode failed", err);
  return @{@"status": @"observed", @"frames": @1, @"hardware_decode": @YES};
}

int main(int argc, char **argv) {
  double startup = CACurrentMediaTime();
  @autoreleasepool {
    BOOL metalFirst = argc > 1 && !strcmp(argv[1], "--metal-first");
    int next = metalFirst ? 2 : 1;
    NSMutableDictionary *report = [@{
      @"bootstrap" : metalFirst ? @"metal-first" : @"direct",
      @"metal_init_ms" : @0, @"metal_device" : NSNull.null,
      @"startup_to_first_frame_ms" : NSNull.null
    } mutableCopy];
    BOOL decoderOnly = argc == next + 1 && !strcmp(argv[next], "--decode-only");
    if (!decoderOnly && argc > next && (argc != next + 1 || strcmp(argv[next], "--json"))) {
      [report addEntriesFromDictionary:unverified(@"expected vt_roundtrip [--metal-first] [--json]", 0)];
      emit(report);
      return 2;
    }
    // Keep the device alive through both sessions. Direct must never prime Metal.
    __attribute__((objc_precise_lifetime)) id<MTLDevice> device = nil;
    if (metalFirst) {
      double begin = CACurrentMediaTime();
      device = MTLCreateSystemDefaultDevice();
      report[@"metal_init_ms"] = @((CACurrentMediaTime() - begin) * 1000);
      if (!device) {
        [report addEntriesFromDictionary:unverified(@"no default Metal device", 0)];
        emit(report);
        return 0;
      }
      report[@"metal_device"] = device.name;
    }
    if (decoderOnly) {
      [report addEntriesFromDictionary:decodeOnly()];
      emit(report);
      return 0;
    }
    VTCompressionSessionRef encoder = NULL;
    VTDecompressionSessionRef decoder = NULL;
    [report addEntriesFromDictionary:measure(startup, &encoder, &decoder)];
    if (decoder) {
      VTDecompressionSessionInvalidate(decoder);
      CFRelease(decoder);
    }
    if (encoder) {
      VTCompressionSessionInvalidate(encoder);
      CFRelease(encoder);
    }
    emit(report);
  }
  return 0;
}
