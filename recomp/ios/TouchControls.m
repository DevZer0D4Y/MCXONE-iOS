#import "TouchControls.h"
#import <QuartzCore/CADisplayLink.h>
#include "touch_controls.h"
#include <string.h>

void xr_touch_set(uint32_t,const float[6]);
int xr_controller_connected(void);
void gfx_set_present_fill(int);

@interface MCTouch : NSObject
@property NSInteger role;
@property CGPoint origin,previous;
@property CFTimeInterval began;
@property CGFloat travel;
@property BOOL mining;
@end
@implementation MCTouch
@end

@interface MCTickTarget : NSObject
@property (weak,nonatomic) TouchControls *view;
- (void)tick:(CADisplayLink *)link;
@end
@interface TouchControls ()
- (void)tick:(CADisplayLink *)link;
- (void)resetInput;
@end
@implementation MCTickTarget
- (void)tick:(CADisplayLink *)link { [self.view tick:link]; }
@end

@implementation TouchControls {
    NSMapTable<UITouch *,MCTouch *> *_touches;
    CADisplayLink *_display;
    MCTickTarget *_target;
    NSTimer *_controllerTimer;
    BOOL _play,_fill;
    CFTimeInterval _lastTick,_pulse[TC_MAX_BUTTONS],_attackUntil,_navUntil;
    uint32_t _navBits,_drawButtons;
    float _drawAxes[6];
    CGSize _oldSize;
}
- (instancetype)initWithFrame:(CGRect)frame
{
    if((self=[super initWithFrame:frame])) {
        self.multipleTouchEnabled=YES;
        self.backgroundColor=UIColor.clearColor;
        self.contentMode=UIViewContentModeRedraw;
        _touches=[NSMapTable strongToStrongObjectsMapTable];
        /* Start with menu navigation every launch. Zoom preference is explicit;
         * absence of this key selects the unzoomed full-frame Fit presentation. */
        _fill=[[NSUserDefaults standardUserDefaults] boolForKey:@"MCXONE.fillDisplay"];
        gfx_set_present_fill(_fill);
        _target=[MCTickTarget new];_target.view=self;
        _display=[CADisplayLink displayLinkWithTarget:_target selector:@selector(tick:)];
        [_display addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
        __weak TouchControls *weakSelf=self;
        _controllerTimer=[NSTimer scheduledTimerWithTimeInterval:.5 repeats:YES block:^(NSTimer *timer){
            (void)timer;TouchControls *v=weakSelf;if(!v)return;
            BOOL connected=xr_controller_connected();
            if(connected&&!v.hidden)[v resetInput];
            v.hidden=connected;
        }];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(suspended:) name:UIApplicationWillResignActiveNotification object:nil];
    }
    return self;
}
- (void)dealloc
{
    [_display invalidate];[_controllerTimer invalidate];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    float axes[6]={0};xr_touch_set(0,axes);
}
- (void)suspended:(NSNotification *)note { (void)note;[self resetInput]; }
- (void)layoutSubviews
{
    [super layoutSubviews];
    if(!CGSizeEqualToSize(_oldSize,self.bounds.size)){[self resetInput];_oldSize=self.bounds.size;}
}
- (void)resetInput
{
    [_touches removeAllObjects];memset(_pulse,0,sizeof _pulse);
    _attackUntil=_navUntil=0;_navBits=_drawButtons=0;memset(_drawAxes,0,sizeof _drawAxes);
    float axes[6]={0};xr_touch_set(0,axes);[self setNeedsDisplay];
}
- (TcLayout)controlLayout { return tc_layout(self.bounds.size.width,self.bounds.size.height,_play,_fill); }
- (void)tick:(CADisplayLink *)link
{
    CFTimeInterval now=CACurrentMediaTime(),dt=_lastTick?now-_lastTick:1./60;
    BOOL sampleLook=link!=nil;
    if(sampleLook)_lastTick=now;if(self.hidden)return;
    if(dt<1./240)dt=1./240;if(dt>.05)dt=.05;
    TcLayout layout=[self controlLayout];uint32_t buttons=now<_navUntil?_navBits:0;
    float axes[6]={0};if(now<_attackUntil)axes[5]=1;
    for(unsigned i=0;i<layout.count;++i)if(now<_pulse[i]){
        TcButton b=layout.buttons[i];buttons|=b.bit;if(b.axis>=0)axes[b.axis]=1;
    }
    for(UITouch *touch in _touches){
        MCTouch *r=[_touches objectForKey:touch];CGPoint p=[touch locationInView:self];
        if(r.role==TC_PAD)buttons|=tc_pad(&layout,p.x,p.y,_play,axes);
        else if(r.role==TC_LOOK&&_play){
            CGFloat distance=hypot(p.x-r.origin.x,p.y-r.origin.y);
            if(distance>r.travel)r.travel=distance;
            /* A stationary long press mines; a swipe only looks. */
            if(now-r.began>.32&&r.travel<12)r.mining=YES;
            if(r.mining)axes[5]=1;
            if(sampleLook){
                axes[2]=fmaxf(-1,fminf(1,(p.x-r.previous.x)/(240*dt)));
                axes[3]=fmaxf(-1,fminf(1,-(p.y-r.previous.y)/(240*dt)));
                r.previous=p;
            }else{
                /* Jump/use/button events update their buttons immediately but
                 * must not split the camera's frame interval into tiny samples. */
                axes[2]=_drawAxes[2];axes[3]=_drawAxes[3];
            }
        }else if(r.role>=0&&r.role<(NSInteger)layout.count){
            TcButton b=layout.buttons[r.role];buttons|=b.bit;if(b.axis>=0)axes[b.axis]=1;
        }
    }
    xr_touch_set(buttons,axes);
    if(buttons!=_drawButtons||memcmp(axes,_drawAxes,sizeof axes)){
        _drawButtons=buttons;memcpy(_drawAxes,axes,sizeof axes);[self setNeedsDisplay];
    }
    (void)link;
}
- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
    (void)event;TcLayout layout=[self controlLayout];CFTimeInterval now=CACurrentMediaTime();
    for(UITouch *touch in touches){
        CGPoint p=[touch locationInView:self];int role=tc_hit(&layout,p.x,p.y);
        if(role>=0&&role<(int)layout.count){
            int action=layout.buttons[role].action;
            if(action==TC_MODE){_play=!_play;[self resetInput];return;}
            if(action==TC_ZOOM){_fill=!_fill;gfx_set_present_fill(_fill);
                [[NSUserDefaults standardUserDefaults] setBool:_fill forKey:@"MCXONE.fillDisplay"];
                [self resetInput];return;}
        }
        if(role==TC_LOOK&&(!_play||p.x<self.bounds.size.width*.42))continue;
        /* One owner per pad/look area prevents a second finger from moving
         * the first finger's origin or overwriting its sample. Buttons may overlap holds. */
        BOOL occupied=NO;
        if(role==TC_PAD||role==TC_LOOK)for(UITouch *other in _touches)
            if([_touches objectForKey:other].role==role)occupied=YES;
        if(occupied)continue;
        MCTouch *r=[MCTouch new];r.role=role;r.origin=r.previous=p;r.began=now;
        [_touches setObject:r forKey:touch];
        if(role==TC_PAD){_navUntil=0;_navBits=0;}
    }
    [self tick:nil];
}
- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event
{
    (void)event;
    for(UITouch *touch in touches){MCTouch *r=[_touches objectForKey:touch];if(!r)continue;
        CGPoint p=[touch locationInView:self];CGFloat distance=hypot(p.x-r.origin.x,p.y-r.origin.y);
        if(distance>r.travel)r.travel=distance;
    }
    /* Swipe deltas are sampled once per display tick, not per touch event. */
}
- (void)finishTouches:(NSSet<UITouch *> *)touches cancelled:(BOOL)cancelled
{
    CFTimeInterval now=CACurrentMediaTime();TcLayout layout=[self controlLayout];
    for(UITouch *touch in touches){
        MCTouch *r=[_touches objectForKey:touch];if(!r)continue;
        CGPoint end=[touch locationInView:self];
        r.travel=fmax(r.travel,hypot(end.x-r.origin.x,end.y-r.origin.y));
        if(!cancelled){
            if(r.role>=0&&r.role<(NSInteger)layout.count&&now-r.began<.10)_pulse[r.role]=now+.10;
            if(r.role==TC_LOOK&&_play&&!r.mining&&r.travel<12&&now-r.began<.25)_attackUntil=now+.12;
            if(r.role==TC_PAD&&!_play&&now-r.began<.10){CGPoint p=[touch locationInView:self];float axes[6]={0};
                _navBits=tc_pad(&layout,p.x,p.y,0,axes);_navUntil=now+.10;}
        }
        [_touches removeObjectForKey:touch];
    }
    [self tick:nil];
}
- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event { (void)event;[self finishTouches:touches cancelled:NO]; }
- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event { (void)event;[self finishTouches:touches cancelled:YES]; }

static void label(NSString *text,CGRect rect,CGFloat size,UIColor *color)
{
    NSDictionary *attrs=@{NSFontAttributeName:[UIFont boldSystemFontOfSize:size],NSForegroundColorAttributeName:color};
    CGSize extent=[text sizeWithAttributes:attrs];
    [text drawAtPoint:CGPointMake(CGRectGetMidX(rect)-extent.width/2,CGRectGetMidY(rect)-extent.height/2) withAttributes:attrs];
}
- (void)drawRect:(CGRect)rect
{
    (void)rect;TcLayout l=[self controlLayout];
    for(unsigned i=0;i<l.count;++i){
        TcButton b=l.buttons[i];BOOL down=(b.bit&&(_drawButtons&b.bit))||(b.axis>=0&&_drawAxes[b.axis]>.5);
        CGRect r=CGRectMake(b.x-b.w/2,b.y-b.h/2,b.w,b.h);
        UIBezierPath *path=b.round?[UIBezierPath bezierPathWithOvalInRect:r]:[UIBezierPath bezierPathWithRoundedRect:r cornerRadius:4*l.scale];
        [[UIColor colorWithWhite:down?.85:.05 alpha:down?.65:.40] setFill];[path fill];
        [[UIColor colorWithWhite:1 alpha:.55] setStroke];path.lineWidth=1.5;[path stroke];
        UIColor *ink=UIColor.whiteColor;
        if(!_play&&b.bit==(1u<<4))ink=[UIColor colorWithRed:.35 green:1 blue:.45 alpha:1];
        if(!_play&&b.bit==(1u<<5))ink=[UIColor colorWithRed:1 green:.4 blue:.35 alpha:1];
        if(!_play&&b.bit==(1u<<6))ink=[UIColor colorWithRed:.35 green:.7 blue:1 alpha:1];
        if(!_play&&b.bit==(1u<<7))ink=[UIColor colorWithRed:1 green:.85 blue:.3 alpha:1];
        label([NSString stringWithUTF8String:b.label],r,(b.round&&!_play?22:12)*l.scale,ink);
    }
    /* Pocket-style square cross. Menu mode sends real directional button bits,
     * gameplay sends a normalized analog movement vector, including diagonals. */
    const int offsets[4][2]={{0,-1},{0,1},{-1,0},{1,0}};
    for(unsigned i=0;i<4;++i){
        float x=l.pad_x+offsets[i][0]*l.unit,y=l.pad_y+offsets[i][1]*l.unit,u=l.unit-4;
        CGRect r=CGRectMake(x-u/2,y-u/2,u,u);
        uint32_t bit=1u<<(8+i);BOOL down=_play?(i==0?_drawAxes[1]>.1:i==1?_drawAxes[1]<-.1:i==2?_drawAxes[0]<-.1:_drawAxes[0]>.1):!!(_drawButtons&bit);
        [[UIColor colorWithWhite:down?.8:.05 alpha:down?.65:.40] setFill];
        UIBezierPath *tile=[UIBezierPath bezierPathWithRoundedRect:r cornerRadius:2];[tile fill];
        [[UIColor colorWithWhite:1 alpha:.55] setStroke];[tile stroke];
        CGPoint c=CGPointMake(x,y);CGFloat a=8*l.scale;
        UIBezierPath *arrow=[UIBezierPath bezierPath];
        float dx=offsets[i][0],dy=offsets[i][1];
        [arrow moveToPoint:CGPointMake(c.x+dx*a,c.y+dy*a)];
        [arrow addLineToPoint:CGPointMake(c.x-dx*a*.6-dy*a*.7,c.y-dy*a*.6+dx*a*.7)];
        [arrow addLineToPoint:CGPointMake(c.x-dx*a*.6+dy*a*.7,c.y-dy*a*.6-dx*a*.7)];
        [arrow closePath];[UIColor.whiteColor setFill];[arrow fill];
    }
}
@end
