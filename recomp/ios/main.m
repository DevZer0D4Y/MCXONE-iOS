/* iOS app shell: a fullscreen Metal view, game-file discovery in the app's
 * Documents folder, and the recompiled title running on its own thread. */
#import <UIKit/UIKit.h>
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/CAMetalLayer.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <dirent.h>

int xr_main(int argc, char **argv);
extern void *gfx_metal_layer;

@interface MetalView : UIView
@end
@implementation MetalView
+ (Class)layerClass { return [CAMetalLayer class]; }
- (void)layoutSubviews
{
    [super layoutSubviews];
    CAMetalLayer *l = (CAMetalLayer *)self.layer;
    CGFloat s = self.window.screen.nativeScale ?: UIScreen.mainScreen.nativeScale;
    l.contentsScale = s;
    l.drawableSize = CGSizeMake(self.bounds.size.width * s, self.bounds.size.height * s);
}
@end

#import "TouchControls.h"

@interface GameViewController : UIViewController
@property (strong, nonatomic) TouchControls *controls;
@end
@implementation GameViewController
- (void)loadView
{
    self.view = [MetalView new];
    self.view.backgroundColor = UIColor.blackColor;
    self.controls = [[TouchControls alloc] initWithFrame:self.view.bounds];
    [self.view addSubview:self.controls];
}
- (void)viewDidLayoutSubviews
{
    [super viewDidLayoutSubviews];
    /* The app window stays fullscreen; controls remain reachable around
     * the camera cutout and home-gesture area in either landscape orientation. */
    self.controls.frame = UIEdgeInsetsInsetRect(self.view.bounds, self.view.safeAreaInsets);
}
- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures { return UIRectEdgeAll; }
- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskLandscape; }
@end

static void *game_thread(void *arg)
{
    (void)arg;
    exit(xr_main(0, 0));
    return 0;
}

/* find a directory entry ignoring case (the Files app keeps whatever case the user copied) */
static NSString *find_ci(NSString *dir, NSString *name)
{
    NSArray *items = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:dir error:nil];
    for (NSString *it in items)
        if ([it caseInsensitiveCompare:name] == NSOrderedSame) return [dir stringByAppendingPathComponent:it];
    return nil;
}

static void log_uncaught_exception(NSException *exception)
{
    fprintf(stderr, "[ios] uncaught %s: %s\n", exception.name.UTF8String,
            exception.reason.UTF8String ?: "(no reason)");
    for (NSString *frame in exception.callStackSymbols)
        fprintf(stderr, "[ios] %s\n", frame.UTF8String);
    fflush(stderr);
}

@interface AppDelegate : UIResponder <UIApplicationDelegate>
@property (strong, nonatomic) UIWindow *window;
@end
@implementation AppDelegate
- (BOOL)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)opts
{
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    GameViewController *vc = [GameViewController new];
    self.window.rootViewController = vc;
    [self.window makeKeyAndVisible];
    app.idleTimerDisabled = YES;

    NSString *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
    NSString *bundle = [NSBundle mainBundle].bundlePath;
    /* log to Documents/mcxr.log (visible in the Files app) */
    freopen([docs stringByAppendingPathComponent:@"mcxr.log"].fileSystemRepresentation, "w", stderr);
    setvbuf(stderr, 0, _IOLBF, 0);
    NSSetUncaughtExceptionHandler(log_uncaught_exception);

    NSString *game = find_ci(docs, @"Mount");
    NSString *exe = game ? find_ci(game, @"Minecraft.Client.exe") : nil;
    if (!exe) {
        UILabel *l = [[UILabel alloc] initWithFrame:CGRectInset(vc.view.bounds, 40, 40)];
        l.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        l.numberOfLines = 0;
        l.textColor = UIColor.whiteColor;
        l.textAlignment = NSTextAlignmentCenter;
        l.text = @"Game files not found.\n\nCopy your Minecraft: Xbox One Edition \"Mount\" folder (the one containing "
                  "Minecraft.Client.exe) into:\nFiles > On My iPhone > MCXONE\n\nthen open the app again.";
        [vc.view addSubview:l];
        [[NSFileManager defaultManager] createDirectoryAtPath:[docs stringByAppendingPathComponent:@"Mount"]
                                  withIntermediateDirectories:YES attributes:nil error:nil];
        return YES;
    }
    NSString *data = [docs stringByAppendingPathComponent:@"userdata"];
    [[NSFileManager defaultManager] createDirectoryAtPath:data withIntermediateDirectories:YES attributes:nil error:nil];
    setenv("XR_GAME_DIR", game.fileSystemRepresentation, 1);
    setenv("XR_SYS_DIR", [bundle stringByAppendingPathComponent:@"sysdlls"].fileSystemRepresentation, 1);
    setenv("XR_DATA_DIR", data.fileSystemRepresentation, 1);

    [[AVAudioSession sharedInstance] setCategory:AVAudioSessionCategoryAmbient error:nil];
    [[AVAudioSession sharedInstance] setActive:YES error:nil];

    [vc.view layoutIfNeeded];
    gfx_metal_layer = (__bridge void *)vc.view.layer;

    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 64u << 20);   /* recompiled code runs deep on the host stack */
    pthread_t t;
    pthread_create(&t, &a, game_thread, 0);
    return YES;
}
@end

int main(int argc, char *argv[])
{
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass([AppDelegate class]));
    }
}
