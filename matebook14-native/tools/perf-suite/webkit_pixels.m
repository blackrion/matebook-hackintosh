// A visible, nonpersistent WKWebView with no network resources. Context
// creation alone can succeed even when the GPU process loses the context.
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#import "display_visibility.h"

static NSWindow *window;
static DisplayVisibility visibility;

static void finish(NSString *state, NSString *reason, NSDictionary *result) {
  checkDisplay(&visibility, window);
  observeWindow(&visibility, window);
  if (visibility.ready != 2 || visibility.visible != 2) {
    state = @"unverified";
    reason = @"window visibility or unlocked display not confirmed";
  }
  NSDictionary *record = @{@"status": state, @"reason": reason, @"result": result ?: @{},
                           @"visibility": displayEvidence(&visibility)};
  NSData *json = [NSJSONSerialization dataWithJSONObject:record options:0 error:nil];
  if (!json) exit(2);
  fwrite(json.bytes, 1, json.length, stdout);
  puts("");
  fflush(stdout);
  [window orderOut:nil];
  exit([state isEqual:@"observed"] ? 0 : [state isEqual:@"failed"] ? 1 : 2);
}

@interface WebProbe : NSObject <WKNavigationDelegate>
@end

@implementation WebProbe
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)view {
  finish(@"failed", @"content process terminated", nil);
}

- (void)webView:(WKWebView *)view didFinishNavigation:(WKNavigation *)navigation {
  checkDisplay(&visibility, window);
  observeWindow(&visibility, window);
  NSString *source =
      @"const frame=()=>new Promise(resolve=>requestAnimationFrame(resolve));"
       "await frame();"
       "const cpu=document.getElementById('flat').getContext('2d');"
       "cpu.fillStyle='rgb(0,255,0)'; cpu.fillRect(0,0,64,64);"
       "const output={canvas:Array.from(cpu.getImageData(31,31,1,1).data),"
       "  visible:document.visibilityState==='visible', webgl:[]};"
       "const gl=document.getElementById('gpu').getContext('webgl2');"
       "output.context=!!gl;"
       "if(gl) for(const red of [0,1]){"
       "  await frame(); gl.clearColor(red,1-red,0,1); gl.clear(gl.COLOR_BUFFER_BIT);"
       "  const bytes=new Uint8Array(4); gl.readPixels(31,31,1,1,gl.RGBA,gl.UNSIGNED_BYTE,bytes);"
       "  output.webgl.push({rgba:Array.from(bytes),error:gl.getError(),lost:gl.isContextLost()});"
       "}"
       "return output;";
  [view callAsyncJavaScript:source arguments:@{} inFrame:nil inContentWorld:WKContentWorld.pageWorld
      completionHandler:^(id result, NSError *error) {
        if (error || ![result isKindOfClass:NSDictionary.class])
          finish(@"unverified", error.localizedDescription ?: @"no canvas results", nil);
        if (![result[@"visible"] boolValue]) finish(@"unverified", @"WebKit document hidden", result);
        NSArray *expected = @[@[@0,@255,@0,@255], @[@255,@0,@0,@255]];
        NSArray *samples = result[@"webgl"];
        BOOL ok = [result[@"canvas"] isEqual:expected[0]] && samples.count == 2;
        for (NSUInteger i = 0; ok && i < samples.count; ++i) {
          NSDictionary *sample = samples[i];
          ok = [sample[@"error"] isEqual:@0] && [sample[@"lost"] isEqual:@NO] &&
               [sample[@"rgba"] isEqual:expected[i]];
        }
        finish(ok ? @"observed" : @"failed", ok ? @"readback matched" : @"canvas or WebGL2 readback failed", result);
      }];
}
@end

int main(void) {
  @autoreleasepool {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    [NSApp finishLaunching];
    WKWebViewConfiguration *configuration = [WKWebViewConfiguration new];
    configuration.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 520, 300)
        styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    window.title = @"WebKit · Canvas / WebGL 2";
    WKWebView *view = [[WKWebView alloc] initWithFrame:window.contentView.bounds configuration:configuration];
    __attribute__((objc_precise_lifetime)) WebProbe *delegate = [WebProbe new];
    view.navigationDelegate = delegate;
    window.contentView = view;
    [window center];
    [window orderFrontRegardless];
    [view loadHTMLString:@"<!doctype html><style>body{display:flex;justify-content:space-evenly;"
         "margin-top:80px;font:18px -apple-system;text-align:center}canvas{display:block;margin:12px auto}</style>"
         "<div>Canvas 2D<canvas id=flat width=64 height=64></canvas></div>"
         "<div>WebGL 2<canvas id=gpu width=64 height=64></canvas></div>" baseURL:nil];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC),
                   dispatch_get_main_queue(), ^{ finish(@"unverified", @"WebKit timeout", nil); });
    [NSApp run];
  }
  return 2;
}
