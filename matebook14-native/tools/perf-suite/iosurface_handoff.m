// Exercise the single-plane LA08 layout used by QuartzCore, with a same-byte
// RGBA and RGhA controls. Share only this probe's own surface. Never use a global ID
// lookup. A correct CPU copy and a shared device backing are separate checks.
#import "common.h"
#include <crt_externs.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>

enum { Height = 1920, Pitch = 5888, PortSlot = 2, Rounds = 8 };

static void releasePorts(mach_port_array_t ports, mach_msg_type_number_t count) {
  if (!ports) return;
  for (unsigned i = 0; i < count; ++i)
    if (MACH_PORT_VALID(ports[i])) mach_port_deallocate(mach_task_self(), ports[i]);
  vm_deallocate(mach_task_self(), (vm_address_t)ports, count * sizeof(*ports));
}

// Only use an empty slot in the probe's own task. Restore the parent's port
// array immediately after spawning the second copy of the probe.
static pid_t reader(const char *exe, IOSurfaceRef surface, int channel) {
  mach_port_array_t ports = NULL;
  mach_msg_type_number_t count = 0;
  if (mach_ports_lookup(mach_task_self(), &ports, &count)) return -1;
  pid_t pid = -1;
  if (count > PortSlot && ports[PortSlot] == MACH_PORT_NULL) {
    mach_port_t send = IOSurfaceCreateMachPort(surface);
    ports[PortSlot] = send;
    if (MACH_PORT_VALID(send) && !mach_ports_register(mach_task_self(), ports, count)) {
      posix_spawn_file_actions_t actions;
      if (!posix_spawn_file_actions_init(&actions)) {
        char *args[] = {(char *)exe, "--reader", NULL};
        if (!posix_spawn_file_actions_adddup2(&actions, channel, STDIN_FILENO) &&
            posix_spawn(&pid, exe, &actions, NULL, args, *_NSGetEnviron())) pid = -1;
        posix_spawn_file_actions_destroy(&actions);
      }
      ports[PortSlot] = MACH_PORT_NULL;
      if (mach_ports_register(mach_task_self(), ports, count)) exit(3);
      mach_port_deallocate(mach_task_self(), send);
    }
  }
  releasePorts(ports, count);
  return pid;
}

static id<MTLTexture> texture(id<MTLDevice> device, IOSurfaceRef s, BOOL writer) {
  if (!s) return nil;
  MTLPixelFormat format;
  size_t cpp;
  switch (IOSurfaceGetPixelFormat(s)) {
    case 'LA08': format = MTLPixelFormatRG8Unorm; cpp = 2; break;
    case 'RGBA': format = MTLPixelFormatRGBA8Unorm; cpp = 4; break;
    case 'RGhA': format = MTLPixelFormatRGBA16Float; cpp = 8; break;
    default: return nil;
  }
  if (IOSurfaceGetPlaneCount(s) ||
      IOSurfaceGetHeight(s) != Height || IOSurfaceGetElementWidth(s) != 1 || IOSurfaceGetElementHeight(s) != 1 ||
      IOSurfaceGetBytesPerRow(s) != Pitch || IOSurfaceGetBytesPerElement(s) != cpp ||
      IOSurfaceGetWidth(s) * cpp > Pitch || IOSurfaceGetAllocSize(s) != Pitch * Height)
    return nil;
  MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
      width:IOSurfaceGetWidth(s) height:Height mipmapped:NO];
  d.storageMode = MTLStorageModeShared;
  d.usage = MTLTextureUsageShaderRead | (writer ? MTLTextureUsageRenderTarget : 0);
  return [device newTextureWithDescriptor:d iosurface:s plane:0];
}

static BOOL matches(const uint8_t *bytes, size_t width, unsigned round) {
  for (size_t y = 0; y < Height; ++y)
    for (size_t x = 0; x < width; ++x)
      if (bytes[y * Pitch + x] != (uint8_t)(round * 37 + x * 7 + y * 13)) return NO;
  return YES;
}

static int readFrames(void) {
  alarm(30);  // Bound the child even when the parent exits during a GPU wait.
  mach_port_array_t ports = NULL;
  mach_msg_type_number_t count = 0;
  if (mach_ports_lookup(mach_task_self(), &ports, &count)) return 3;
  IOSurfaceRef s = count > PortSlot && MACH_PORT_VALID(ports[PortSlot])
      ? IOSurfaceLookupFromMachPort(ports[PortSlot]) : NULL;
  releasePorts(ports, count);
  if (!s) return 3;
  id<MTLDevice> device = MTLCreateSystemDefaultDevice();
  id<MTLCommandQueue> queue = [device newCommandQueue];
  id<MTLTexture> src = texture(device, s, NO);
  id<MTLBuffer> result = [device newBufferWithLength:Pitch * Height options:MTLResourceStorageModeShared];
  if (!src || !result || !queue) return 3;
  uint8_t token = 0;
  if (write(STDIN_FILENO, &token, 1) != 1) return 3;
  while (read(STDIN_FILENO, &token, 1) == 1) {
    @autoreleasepool {
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
      [blit copyFromTexture:src sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0)
          sourceSize:MTLSizeMake(src.width, Height, 1) toBuffer:result destinationOffset:0
          destinationBytesPerRow:Pitch destinationBytesPerImage:Pitch * Height];
      [blit endEncoding];
      if (!complete(cb)) return 4;
      uint8_t answer = matches(result.contents, src.width * IOSurfaceGetBytesPerElement(s), token) ? token : 0;
      if (write(STDIN_FILENO, &answer, 1) != 1) return 3;
    }
  }
  CFRelease(s);
  return 0;
}

static NSString *backing(IOSurfaceRef s) {
  size_t size = 0;
  const char *key = "debug.intelxe.surfvram_list";
  if (sysctlbyname(key, NULL, &size, NULL, 0) || !size || size > (8 << 20)) return nil;
  NSMutableData *raw = [NSMutableData dataWithLength:size];
  if (sysctlbyname(key, raw.mutableBytes, &size, NULL, 0)) return nil;
  NSString *lines = [[NSString alloc] initWithBytes:raw.bytes length:size encoding:NSUTF8StringEncoding];
  NSString *prefix = [NSString stringWithFormat:@"sid %u p0 ", IOSurfaceGetID(s)];
  NSString *owner = [NSString stringWithFormat:@"(%d) at ", getpid()];
  for (NSString *line in [lines componentsSeparatedByString:@"\n"])
    if ([line hasPrefix:prefix] && [line containsString:owner]) return line;
  return @"";
}

static NSDictionary *test(const char *exe, id<MTLDevice> device, NSUInteger width, unsigned cpp) {
  NSString *name = cpp == 2 ? @"LA08" : cpp == 4 ? @"RGBA" : @"RGhA";
  IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)@{
    (id)kIOSurfaceWidth: @(width), (id)kIOSurfaceHeight: @(Height),
    (id)kIOSurfaceBytesPerRow: @(Pitch), (id)kIOSurfaceBytesPerElement: @(cpp),
    (id)kIOSurfacePixelFormat: @(cpp == 2 ? 'LA08' : cpp == 4 ? 'RGBA' : 'RGhA')});
  if (!s) return nil;
  id<MTLTexture> dst = texture(device, s, YES);
  id<MTLCommandQueue> queue = [device newCommandQueue];
  id<MTLBuffer> input = [device newBufferWithLength:Pitch * Height options:MTLResourceStorageModeShared];
  int fd[2];
  if (!dst || !queue || !input || socketpair(AF_UNIX, SOCK_STREAM, 0, fd)) {
    CFRelease(s);
    return nil;
  }
  struct timeval timeout = {8, 0};
  if (fcntl(fd[0], F_SETFD, FD_CLOEXEC) || fcntl(fd[1], F_SETFD, FD_CLOEXEC) ||
      setsockopt(fd[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout))) {
    close(fd[0]); close(fd[1]); CFRelease(s);
    return nil;
  }
  pid_t pid = reader(exe, s, fd[1]);
  close(fd[1]);
  unsigned gpu = 0, cpu = 0;
  uint8_t ack;
  BOOL ready = pid > 0 && read(fd[0], &ack, 1) == 1 && !ack;
  const size_t activeBytes = width * cpp;
  for (uint8_t i = 1; ready && i <= Rounds; ++i) {
    @autoreleasepool {
      uint8_t *bytes = input.contents;
      for (size_t y = 0; y < Height; ++y)
        for (size_t x = 0; x < activeBytes; ++x)
          bytes[y * Pitch + x] = (uint8_t)(i * 37 + x * 7 + y * 13);
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
      [blit copyFromBuffer:input sourceOffset:0 sourceBytesPerRow:Pitch sourceBytesPerImage:Pitch * Height
          sourceSize:MTLSizeMake(width, Height, 1) toTexture:dst destinationSlice:0 destinationLevel:0
          destinationOrigin:MTLOriginMake(0,0,0)];
      [blit endEncoding];
      [cb commit];
      [cb waitUntilScheduled];
      // Have the already-bound reader consume this exact frame before a CPU
      // read could page it off and accidentally make a broken GPU path pass.
      if (write(fd[0], &i, 1) != 1 || read(fd[0], &ack, 1) != 1) break;
      [cb waitUntilCompleted];
      if (cb.status != MTLCommandBufferStatusCompleted) break;
      gpu += ack == i;
      if (IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL)) break;
      BOOL correct = matches(IOSurfaceGetBaseAddress(s), activeBytes, i);
      if (IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL)) break;
      cpu += correct;
    }
  }
  NSString *entry = backing(s);
  close(fd[0]);
  int status = 0;
  BOOL exited = pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status);
  unsigned imports = 0, marks = 0, failures = 0;
  const char *counts = entry.length ? strstr(entry.UTF8String, "| imports ") : NULL;
  BOOL shared = counts && sscanf(counts, "| imports %u, marks ok %u failed %u", &imports, &marks, &failures) == 3
      && imports >= 2 && marks >= Rounds && !failures && [entry containsString:@"copy errors 0,"];
  BOOL correct = ready && exited && gpu == Rounds && cpu == Rounds;
  NSDictionary *result = @{@"format": name, @"width": @(width), @"height": @(Height),
      @"pitch": @(Pitch), @"bytes": @(IOSurfaceGetAllocSize(s)), @"rounds": @(Rounds),
      @"gpu_matches": @(gpu), @"cpu_matches": @(cpu), @"reader_ok": @((BOOL)(ready && exited)),
      @"imports": @(imports), @"dirty_marks": @(marks), @"shared": @(shared),
      @"layout": !entry.length ? @"unverified" : [entry containsString:@" KB T4 by "] ? @"tile4" : @"linear",
      @"backing_observed": @((BOOL)(entry.length > 0)), @"correct": @(correct)};
  CFRelease(s);
  return result;
}

int main(int argc, char **argv) {
  @autoreleasepool {
    signal(SIGPIPE, SIG_IGN);
    if (argc == 2 && !strcmp(argv[1], "--reader")) return readFrames();
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return 2;
    NSMutableArray *cases = [NSMutableArray array];
    BOOL correct = YES, shared = YES;
    for (NSNumber *width in @[@1440, @720, @2846, @2848, @2880]) {
      @autoreleasepool {
        unsigned cpp = width.intValue == 1440 ? 4 : width.intValue == 720 ? 8 : 2;
        NSDictionary *row = test(argv[0], device, width.unsignedIntegerValue, cpp);
        if (!row) return 2;
        [cases addObject:row];
        correct &= [row[@"correct"] boolValue];
        shared &= [row[@"shared"] boolValue];
      }
    }
    emit(@{@"device": device.name, @"cases": cases, @"correct": @(correct), @"shared": @(shared),
           @"status": !correct ? @"failed" : shared ? @"observed" : @"unverified"});
    return !correct ? 1 : shared ? 0 : 2;
  }
}
