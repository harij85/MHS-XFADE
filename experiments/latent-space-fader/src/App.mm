#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include "Audio.hpp"
#include "Neural.hpp"
#include "Musical.hpp"
#include "DisplayTimer.hpp"
#include <algorithm>
#include <deque>
#include <fstream>
#include <iomanip>
#include <numbers>
#include <sstream>

namespace {
NSColor* grey(CGFloat w){return [NSColor colorWithWhite:w alpha:1];}
NSColor* accent(){return [NSColor colorWithRed:.47 green:.81 blue:.75 alpha:1];}
NSString* str(const std::string& s){NSString* value=[NSString stringWithUTF8String:s.c_str()];return value ? value : @"";}
void text(NSString* s,CGFloat x,CGFloat y,CGFloat size=12,NSColor* color=nil) {
    [s drawAtPoint:NSMakePoint(x,y) withAttributes:@{NSFontAttributeName:[NSFont monospacedSystemFontOfSize:size weight:NSFontWeightRegular],NSForegroundColorAttributeName:color ? color : grey(.75)}];
}
void line(CGFloat x1,CGFloat y1,CGFloat x2,CGFloat y2,NSColor* color,CGFloat width=1) {
    [color setStroke];NSBezierPath* p=[NSBezierPath bezierPath];[p moveToPoint:NSMakePoint(x1,y1)];[p lineToPoint:NSMakePoint(x2,y2)];p.lineWidth=width;[p stroke];
}
NSString* clockText(double sec){return [NSString stringWithFormat:@"%02d:%05.2f",int(sec/60),std::fmod(sec,60)];}
std::string number(double v,int precision=1){std::ostringstream o;o<<std::fixed<<std::setprecision(precision)<<v;return o.str();}
}
@class LSFDelegate;
@interface FaderView : NSView {
@public
    lsf::Engine* engine;
    std::shared_ptr<const lsf::Session> session;
    lsf::Control state;
    std::deque<lsf::Latent> history;
    double minX,maxX,minY,maxY;
    NSString* status;
}
- (void)refreshSession;
@end
@implementation FaderView
- (BOOL)isFlipped{return YES;}
- (void)refreshSession {
    session=engine->snapshot();history.clear();minX=minY=-1;maxX=maxY=1;
    for(const auto& path:session->paths)for(const auto& z:path){
        minX=std::min(minX,z[0]);maxX=std::max(maxX,z[0]);minY=std::min(minY,z[1]);maxY=std::max(maxY,z[1]);
    }
    const double padX=(maxX-minX)*.12,padY=(maxY-minY)*.12;
    minX-=padX;maxX+=padX;minY-=padY;maxY+=padY;
    status=str(session->status);[self setNeedsDisplay:YES];
}
- (NSPoint)point:(const lsf::Latent&)z {
    return NSMakePoint(56+std::clamp((z[0]-minX)/(maxX-minX),0.,1.)*632,
                      576-std::clamp((z[1]-minY)/(maxY-minY),0.,1.)*246);
}
- (void)drawRect:(NSRect)dirty {
    (void)dirty;[grey(.055) setFill];NSRectFill(self.bounds);
    text(@"LATENT SPACE FADER",24,18,19,grey(.95));
    text(@"LOCAL PCA EXPERIMENT",795,22,11,grey(.5));
    line(24,75,1096,75,grey(.23));
    const float cpu=engine->renderer.cpu.load();
    const float peak=engine->renderer.peak.load();
    text([NSString stringWithFormat:@"AUDIO CPU %4.1f%%  |  PEAK %5.1f dBFS",cpu,20*std::log10(std::max(peak,1e-6f))],680,52,11);
    text([NSString stringWithFormat:@"CLIPS %llu",engine->renderer.clips.load()],1000,52,11,engine->renderer.clips.load()?accent():grey(.5));
    for(int d=0;d<2;++d) {
        CGFloat x=24+d*548;
        text(d?@"TRACK B":@"TRACK A",x,94,12,grey(.9));
        const auto deckState=engine->renderer.deckStates[d].load();
        text(deckState==lsf::DeckState::playing?@"PLAYING":deckState==lsf::DeckState::paused?@"PAUSED":deckState==lsf::DeckState::ended?@"ENDED":@"STOPPED",x,115,9,grey(.5));
        NSRect box=NSMakeRect(x,131,524,75);
        [grey(.095) setFill];NSRectFill(box);
        const auto& track=session->tracks[d];
        if(track) {
            NSMutableParagraphStyle* ps=[NSMutableParagraphStyle new];ps.lineBreakMode=NSLineBreakByTruncatingMiddle;
            [str(track->name) drawInRect:NSMakeRect(x+90,94,320,20) withAttributes:@{NSFontAttributeName:[NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular],NSForegroundColorAttributeName:grey(.6),NSParagraphStyleAttributeName:ps}];
            [grey(d?.42:.75) setStroke];NSBezierPath* p=[NSBezierPath bezierPath];
            for(size_t k=0;k<track->waveform.size();++k) {
                CGFloat px=x+double(k)/track->waveform.size()*524;
                CGFloat a=std::min(1.f,track->waveform[k])*32;
                [p moveToPoint:NSMakePoint(px,168-a)];[p lineToPoint:NSMakePoint(px,168+a)];
            }
            p.lineWidth=.6;[p stroke];
            double seconds=engine->renderer.positions[d].load()/lsf::rate;
            CGFloat playX=x+std::clamp(seconds/track->duration(),0.,1.)*524;
            line(playX,131,playX,206,accent());
            text([NSString stringWithFormat:@"%@ / %@",clockText(seconds),clockText(track->duration())],x,213,11);
        } else text(@"Load a mono or stereo audio file",x+100,160,11,grey(.4));
    }
    const int activeBridge=engine->renderer.bridgeActive.load();
    NSString* bridgeStatus=activeBridge<0 ? @"Generate source-derived material manually, or arm it for the outgoing file's end." :
        [NSString stringWithFormat:@"%@ from %@ · %@ generated · incoming Play can hand off over 2 s",
            engine->renderer.bridgePaused.load()?@"PAUSED":@"GENERATING",activeBridge==0?@"A":@"B",clockText(engine->renderer.bridgeFrames.load()/lsf::rate)];
    if(engine->renderer.bridgeNoSignal.load())bridgeStatus=@"No usable audio in the selected phrase. Seek to an audible passage and generate again.";
    if(engine->renderer.bridgeNoSignal.load()&&engine->renderer.bridgeMode.load()>=lsf::BridgeMode::melodyNeural)
        bridgeStatus=@"No reliable changing melody detected. Try a clear melodic source/stem; other modes remain available.";
    text(@"SOURCE BRIDGE",24,250,12,grey(.95));text(@"BPM",968,250,11);
    if(engine->renderer.bridgeNoSignal.load()&&engine->renderer.bridgeMode.load()!=lsf::BridgeMode::granular)
        bridgeStatus=@"Neural model unavailable for this source. Load audible audio or choose Granular baseline.";
    text(bridgeStatus,24,283,10,activeBridge>=0?accent():grey(.55));
    const int source=activeBridge>=0?activeBridge:(session->neuralModels[0]?0:1);
    const auto& learned=session->neuralModels[source];
    if(learned&&learned->ready) {
        if(learned->musical&&learned->musical->ready) {
            const int midi=engine->renderer.neural->musical->midi.load();
            text([NSString stringWithFormat:@"MELODY %zu pitches · MIDI %d · %llu attacks · %llu late notes",learned->musical->uniquePitches,midi,engine->renderer.neural->musical->attacks.load(),engine->renderer.neural->musical->lateNotes.load()],394,314,10);
        } else text(@"Melody tracking uncertain · use a clear pitched source or stem",394,314,10,grey(.5));
    } else text(@"Local neural models train when audio is loaded",394,314,10,grey(.5));
    [NSGraphicsContext saveGraphicsState];
    NSAffineTransform* lower=[NSAffineTransform transform];[lower translateXBy:0 yBy:108];[lower concat];
    text(@"SHARED LATENT SPACE",24,268,12,grey(.95));
    text(@"A  white   B  grey   + target   ◇ estimated output",24,294,11);
    NSRect graph=NSMakeRect(48,322,652,264);[grey(.075) setFill];NSRectFill(graph);
    for(int i=0;i<=4;++i) {
        line(56+i*158,330,56+i*158,576,grey(.14));line(56,330+i*61.5,688,330+i*61.5,grey(.14));
    }
    text([NSString stringWithFormat:@"PC1  %.1f%%",100*session->model.variance[0]],580,594,11);
    text([NSString stringWithFormat:@"PC2  %.1f%%",100*session->model.variance[1]],24,311,10);
    text(str(number(minX)),52,580,9,grey(.4));text(str(number(maxX)),658,580,9,grey(.4));
    if(session->model.retained) {
        for(size_t d=0;d<2;++d) {
            const auto& path=session->paths[d];[grey(d?.32:.57) setStroke];
            NSBezierPath* p=[NSBezierPath bezierPath];bool first=true;
            const size_t stride=std::max<size_t>(1,path.size()/1200);
            for(size_t i=0;i<path.size();i+=stride) {
                NSPoint pt=[self point:path[i]];if(first)[p moveToPoint:pt];else[p lineToPoint:pt];first=false;
            }
            p.lineWidth=.5;[p stroke];
        }
        if(history.size()>1) {
            for(size_t i=1;i<history.size();++i) {
                NSPoint a=[self point:history[i-1]],b=[self point:history[i]];
                line(a.x,a.y,b.x,b.y,[accent() colorWithAlphaComponent:.1+.6*double(i)/history.size()],1.2);
            }
        }
        NSBezierPath* trajectory=[NSBezierPath bezierPath];
        for(int i=0;i<=40;++i) {
            double u=i/40.;lsf::Latent z{};
            for(size_t k=0;k<lsf::components;++k)z[k]=std::lerp(state.a[k],state.b[k],u)+
                (engine->excursion.load()?engine->depth.load()*std::sin(std::numbers::pi*u)*session->model.excursion[k]:0);
            if(i==0)[trajectory moveToPoint:[self point:z]];else[trajectory lineToPoint:[self point:z]];
        }
        if(session->tracks[0]&&session->tracks[1]){[accent() setStroke];trajectory.lineWidth=1.4;[trajectory stroke];}
        NSPoint pa=[self point:state.a],pb=[self point:state.b],pt=[self point:state.target],po=[self point:state.estimated];
        if(session->tracks[0]){[grey(.95) setFill];[[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(pa.x-4,pa.y-4,8,8)]fill];text(@"A",pa.x+6,pa.y-16,10,grey(.95));}
        if(session->tracks[1]){[grey(.55) setFill];NSRectFill(NSMakeRect(pb.x-4,pb.y-4,8,8));text(@"B",pb.x+6,pb.y-16,10);}
        line(pt.x-6,pt.y,pt.x+6,pt.y,accent(),2);line(pt.x,pt.y-6,pt.x,pt.y+6,accent(),2);
        NSBezierPath* diamond=[NSBezierPath bezierPath];[diamond moveToPoint:NSMakePoint(po.x,po.y-6)];
        [diamond lineToPoint:NSMakePoint(po.x+6,po.y)];[diamond lineToPoint:NSMakePoint(po.x,po.y+6)];
        [diamond lineToPoint:NSMakePoint(po.x-6,po.y)];[diamond closePath];[grey(.95) setStroke];[diamond stroke];
    } else text(@"Load varying audio to show actual PCA observations",110,441,11,grey(.4));
    line(730,267,730,612,grey(.23));
    text(@"TRAJECTORY / DSP",758,268,12,grey(.95));
    text(@"Excursion depth",758,354,11);
    text(@"Analysis smoothing (next load)",758,416,11);
    text(@"Band controller · output estimated",758,476,10,grey(.55));
    text([NSString stringWithFormat:@"LOW  %+4.1f   MID  %+4.1f   HIGH  %+4.1f dB",state.parameters.eqDb[0],state.parameters.eqDb[1],state.parameters.eqDb[2]],758,501,10);
    text([NSString stringWithFormat:@"HP %5.0f Hz    LP %5.0f Hz",state.parameters.hpHz,state.parameters.lpHz],758,522,11);
    text([NSString stringWithFormat:@"Est. tracking error  %.2f",state.error],758,547,11);
    text([NSString stringWithFormat:@"%zu PCs   reconstruction MSE %.4f",session->model.retained,session->model.reconstructionError],758,571,10);
    line(24,629,1096,629,grey(.23));
    text(@"DJ CROSSFADER",24,646,12,grey(.95));text(@"A",24,681,11);text(@"B",1054,681,11);
    text(@"LATENT FADER",24,708,12,grey(.95));text(@"A",24,745,11);text(@"B",1054,745,11);
    text([NSString stringWithFormat:@"%.3f",engine->renderer.dj.load()],1020,646,11);
    text([NSString stringWithFormat:@"%.3f",engine->latent.load()],1020,708,11);
    NSMutableParagraphStyle* paragraph=[NSMutableParagraphStyle new];paragraph.lineBreakMode=NSLineBreakByTruncatingTail;
    [status ? status : @"" drawInRect:NSMakeRect(24,788,1072,24) withAttributes:@{NSFontAttributeName:[NSFont monospacedSystemFontOfSize:10 weight:NSFontWeightRegular],NSForegroundColorAttributeName:grey(.6),NSParagraphStyleAttributeName:paragraph}];
    [NSGraphicsContext restoreGraphicsState];
}
- (void)mouseDown:(NSEvent*)event {
    NSPoint p=[self convertPoint:event.locationInWindow fromView:nil];
    for(int d=0;d<2;++d)if(NSPointInRect(p,NSMakeRect(24+d*548,131,524,75))&&session->tracks[d]) {
        double u=std::clamp((p.x-24-d*548)/524,0.,1.);
        engine->renderer.seeks[d].store(uint64_t(u*session->tracks[d]->frames()));history.clear();
    }
}
@end

@interface LSFDelegate : NSObject <NSApplicationDelegate,NSWindowDelegate> {
    std::unique_ptr<lsf::Engine> engine;
    std::thread loader;
    NSWindow* window;
    FaderView* view;
    NSTimer* timer;
    NSButton *loadA,*loadB,*link,*bypass,*play,*exportButton;
    NSSlider *dj,*latent,*depth,*smoothing,*output;
    NSPopUpButton *mode,*bridgeArm,*bridgeSynthesis;
    NSButton *autoHandoff,*bridgePause;
    NSTextField* bpm;
    bool handoff;
    double handoffStart,handoffFrom,handoffTo;
    bool busy;
}
@end
@implementation LSFDelegate
- (NSButton*)button:(NSString*)title x:(CGFloat)x y:(CGFloat)y width:(CGFloat)w action:(SEL)action {
    // The bridge rows add 108 points above the original lower control/plot layout.
    NSButton* b=[NSButton buttonWithTitle:title target:self action:action];b.frame=NSMakeRect(x,y+(y>=268?108:0),w,26);[view addSubview:b];return b;
}
- (NSSlider*)sliderX:(CGFloat)x y:(CGFloat)y width:(CGFloat)w value:(double)value action:(SEL)action {
    NSSlider* s=[NSSlider sliderWithValue:value minValue:0 maxValue:1 target:self action:action];
    s.frame=NSMakeRect(x,y+(y>=268?108:0),w,24);s.continuous=YES;[view addSubview:s];return s;
}
- (void)applicationDidFinishLaunching:(NSNotification*)note {
    (void)note;engine=std::make_unique<lsf::Engine>();
    NSMenu* menu=[NSMenu new];NSMenuItem* root=[NSMenuItem new];[menu addItem:root];
    NSMenu* appMenu=[NSMenu new];[appMenu addItemWithTitle:@"Quit Latent Space Fader" action:@selector(terminate:) keyEquivalent:@"q"];root.submenu=appMenu;
    NSApp.mainMenu=menu;
    NSRect available=NSScreen.mainScreen.visibleFrame;
    CGFloat width=std::min<CGFloat>(1120,available.size.width-40),height=std::min<CGFloat>(928,available.size.height-60);
    window=[[NSWindow alloc]initWithContentRect:NSMakeRect(0,0,width,height) styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable|NSWindowStyleMaskResizable backing:NSBackingStoreBuffered defer:NO];
    window.minSize=NSMakeSize(std::min<CGFloat>(900,width),std::min<CGFloat>(620,height));
    window.title=@"Latent Space Fader";window.delegate=self;window.releasedWhenClosed=NO;
    window.appearance=[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    view=[[FaderView alloc]initWithFrame:NSMakeRect(0,0,1120,928)];view->engine=engine.get();
    NSScrollView* scroll=[[NSScrollView alloc]initWithFrame:NSMakeRect(0,0,width,height)];
    scroll.hasVerticalScroller=YES;scroll.hasHorizontalScroller=YES;scroll.autohidesScrollers=YES;
    scroll.drawsBackground=YES;scroll.backgroundColor=grey(.055);scroll.documentView=view;window.contentView=scroll;
    play=[self button:@"Play both" x:24 y:44 width:90 action:@selector(playBoth:)];
    [self button:@"Pause all" x:118 y:44 width:90 action:@selector(pauseAll:)];
    [self button:@"Stop all" x:212 y:44 width:90 action:@selector(stopAll:)];
    [self button:@"−6 dB" x:312 y:44 width:72 action:@selector(resetOutput:)];
    output=[self sliderX:392 y:44 width:180 value:.75 action:@selector(outputChanged:)];output.accessibilityLabel=@"Output level";output.toolTip=@"Master level: −24 to 0 dB. Default −6 dB. Safety sample clamp at −0.18 dBFS.";
    loadA=[self button:@"Load A…" x:442 y:88 width:106 action:@selector(load:)];loadA.tag=0;
    loadB=[self button:@"Load B…" x:990 y:88 width:106 action:@selector(load:)];loadB.tag=1;
    for(int d=0;d<2;++d) {
        NSButton* p=[self button:@"Play" x:250+d*548 y:209 width:88 action:@selector(deckPlay:)];p.tag=d;
        p.accessibilityLabel=d?@"Play track B":@"Play track A";
        NSButton* pause=[self button:@"Pause" x:340+d*548 y:209 width:88 action:@selector(deckPause:)];pause.tag=d;
        pause.accessibilityLabel=d?@"Pause track B":@"Pause track A";
        NSButton* stop=[self button:@"Stop" x:430+d*548 y:209 width:88 action:@selector(deckStop:)];stop.tag=d;
        stop.accessibilityLabel=d?@"Stop track B and rewind":@"Stop track A and rewind";
    }
    NSButton* generateA=[self button:@"Generate A" x:166 y:244 width:104 action:@selector(generate:)];generateA.tag=0;
    NSButton* generateB=[self button:@"Generate B" x:276 y:244 width:104 action:@selector(generate:)];generateB.tag=1;
    generateA.toolTip=generateB.toolTip=@"Generate using the selected neural or granular mode; pause the original file and sustain new audio through this deck's DJ-fader gain. Independent of latent EQ bypass.";
    bridgePause=[self button:@"Pause bridge" x:386 y:244 width:114 action:@selector(pauseBridge:)];
    [self button:@"Stop bridge" x:506 y:244 width:106 action:@selector(stopBridge:)];
    autoHandoff=[NSButton checkboxWithTitle:@"Auto handoff" target:self action:@selector(handoffChanged:)];
    autoHandoff.state=NSControlStateValueOn;autoHandoff.frame=NSMakeRect(624,244,148,26);
    autoHandoff.toolTip=@"Incoming deck Play moves the DJ fader to that deck over 2 seconds and releases the bridge. LINK also moves the latent fader. Drag either fader to cancel.";[view addSubview:autoHandoff];
    bridgeArm=[[NSPopUpButton alloc]initWithFrame:NSMakeRect(778,244,176,26) pullsDown:NO];
    [bridgeArm addItemsWithTitles:@[@"Auto bridge off",@"Arm A at file end",@"Arm B at file end"]];
    bridgeArm.target=self;bridgeArm.action=@selector(armBridge:);[view addSubview:bridgeArm];
    bpm=[[NSTextField alloc]initWithFrame:NSMakeRect(1006,244,90,24)];bpm.stringValue=@"120";
    NSNumberFormatter* tempo=[NSNumberFormatter new];tempo.minimum=@60;tempo.maximum=@180;tempo.allowsFloats=NO;bpm.formatter=tempo;
    bpm.target=self;bpm.action=@selector(bpmChanged:);bpm.accessibilityLabel=@"Bridge tempo in beats per minute";
    bpm.toolTip=@"60–180 BPM. Set to the outgoing tempo BEFORE LOADING for note extraction. Generation follows this tempo. Reload after changing the training tempo.";[view addSubview:bpm];
    bridgeSynthesis=[[NSPopUpButton alloc]initWithFrame:NSMakeRect(24,307,350,26) pullsDown:NO];
    [bridgeSynthesis addItemsWithTitles:@[@"Granular baseline",@"Neural generation · PCA guidance OFF",@"Neural generation + PCA composition",@"Neural source-melody continuation",@"Neural melody + PCA expression"]];
    [bridgeSynthesis selectItemAtIndex:4];engine->renderer.bridgeMode.store(lsf::BridgeMode::melodyPca);
    bridgeSynthesis.target=self;bridgeSynthesis.action=@selector(synthesisChanged:);
    bridgeSynthesis.toolTip=@"Melody modes predict source notes, holds and rests with bar lookback, then render pitched neural timbre. Set source BPM before loading. Spectral modes remain as older comparison baselines.";[view addSubview:bridgeSynthesis];
    bypass=[NSButton checkboxWithTitle:@"Latent EQ / filter processing" target:self action:@selector(bypassChanged:)];
    bypass.frame=NSMakeRect(758,402,310,24);bypass.state=NSControlStateValueOn;bypass.toolTip=@"Bypasses EQ/filter modulation. Neural generation and PCA composition are controlled separately by the bridge mode.";[view addSubview:bypass];
    mode=[[NSPopUpButton alloc]initWithFrame:NSMakeRect(758,432,338,26) pullsDown:NO];
    [mode addItemsWithTitles:@[@"Linear latent fade",@"Latent excursion · bass / brightness dip"]];mode.target=self;mode.action=@selector(modeChanged:);[view addSubview:mode];
    depth=[self sliderX:758 y:376 width:338 value:.65 action:@selector(depthChanged:)];depth.accessibilityLabel=@"Excursion depth";depth.toolTip=@"Excursion depth: 0–1. Resolves at both endpoints. Direction comes from the low and high band loadings.";
    smoothing=[self sliderX:758 y:438 width:338 value:.24 action:@selector(smoothingChanged:)];smoothing.accessibilityLabel=@"Feature smoothing for next load";smoothing.toolTip=@"Offline feature EMA, 0–500 ms. Applies to each newly loaded track. Reload both to change their smoothing.";
    exportButton=[self button:@"PCA loadings / export…" x:758 y:594 width:338 action:@selector(exportReport:)];
    dj=[self sliderX:53 y:674 width:980 value:0 action:@selector(djChanged:)];dj.accessibilityLabel=@"DJ crossfader";
    latent=[self sliderX:53 y:736 width:980 value:0 action:@selector(latentChanged:)];latent.accessibilityLabel=@"Latent space fader";
    link=[NSButton checkboxWithTitle:@"LINK" target:self action:@selector(linkChanged:)];link.state=NSControlStateValueOn;link.frame=NSMakeRect(202,748,90,24);[view addSubview:link];
    [view refreshSession];
    std::string error=engine->start();if(!error.empty())view->status=str("Audio output unavailable: "+error);
    [window center];[window makeKeyAndOrderFront:nil];[NSApp activateIgnoringOtherApps:YES];
    timer=lsf::startDisplayTimer(self,@selector(tick:));
    // Optional local paths support reproducible manual smoke tests. No demo points or audio.
    NSArray<NSString*>* args=NSProcessInfo.processInfo.arguments;
    if(args.count>2) {
        [self beginLoad:args[1] deck:0 completion:^{[self beginLoad:args[2] deck:1 completion:nil];}];
    }
}
- (void)tick:(id)sender {
    (void)sender;view->state=engine->current();
    if(handoff) {
        const double u=std::clamp((NSProcessInfo.processInfo.systemUptime-handoffStart)/2.,0.,1.);
        dj.doubleValue=std::lerp(handoffFrom,handoffTo,u);engine->renderer.dj.store(dj.doubleValue);
        if(link.state==NSControlStateValueOn){latent.doubleValue=dj.doubleValue;engine->latent.store(dj.doubleValue);}
        if(u>=1){handoff=false;engine->renderer.stopBridge();[bridgeArm selectItemAtIndex:0];}
    }
    if((engine->renderer.deckStates[0].load()==lsf::DeckState::playing||engine->renderer.deckStates[1].load()==lsf::DeckState::playing||engine->renderer.bridgeActive.load()>=0)&&view->session->model.retained) {
        view->history.push_back(view->state.target);if(view->history.size()>180)view->history.pop_front();
    }
    bridgePause.title=engine->renderer.bridgePaused.load()?@"Resume bridge":@"Pause bridge";[view setNeedsDisplay:YES];
}
- (BOOL)ensureOutput {
    std::string error=engine->start();if(!error.empty()){view->status=str(error);return NO;}return YES;
}
- (void)playBoth:(id)sender {
    (void)sender;if(![self ensureOutput])return;handoff=false;
    auto s=engine->snapshot();for(size_t d=0;d<2;++d)if(s->tracks[d])engine->renderer.playDeck(d);
    engine->renderer.bridgePaused.store(false);
}
- (void)pauseAll:(id)sender {
    (void)sender;handoff=false;for(size_t d=0;d<2;++d)engine->renderer.pauseDeck(d);engine->renderer.bridgePaused.store(true);
}
- (void)stopAll:(id)sender {
    (void)sender;handoff=false;for(size_t d=0;d<2;++d)engine->renderer.stopDeck(d);
    engine->renderer.stopBridge();[bridgeArm selectItemAtIndex:0];view->history.clear();
}
- (void)deckPlay:(NSButton*)sender {
    const int d=int(sender.tag);if(!engine->snapshot()->tracks[d]||![self ensureOutput])return;
    engine->renderer.playDeck(d);
    if(engine->renderer.bridgeActive.load()<0)engine->renderer.bridgePaused.store(false);
    const int outgoing=engine->renderer.bridgeActive.load();
    if(outgoing>=0&&outgoing!=d&&autoHandoff.state==NSControlStateValueOn) {
        engine->renderer.bridgePaused.store(false);handoff=true;handoffStart=NSProcessInfo.processInfo.systemUptime;
        handoffFrom=dj.doubleValue;handoffTo=d?1:0;
    }
}
- (void)deckPause:(NSButton*)sender {handoff=false;engine->renderer.pauseDeck(sender.tag);}
- (void)deckStop:(NSButton*)sender {handoff=false;engine->renderer.stopDeck(sender.tag);view->history.clear();}
- (void)bpmChanged:(id)sender {(void)sender;engine->renderer.bridgeBpm.store(std::clamp(bpm.doubleValue,60.,180.));}
- (void)generate:(NSButton*)sender {
    if(!engine->snapshot()->tracks[sender.tag]||![self ensureOutput])return;
    [self bpmChanged:nil];handoff=false;
    engine->renderer.pauseDeck(sender.tag);engine->renderer.generateBridge(int(sender.tag));
}
- (void)synthesisChanged:(id)sender {
    (void)sender;handoff=false;engine->renderer.bridgeMode.store(static_cast<lsf::BridgeMode>(bridgeSynthesis.indexOfSelectedItem));
    const int source=engine->renderer.bridgeActive.load();if(source>=0)engine->renderer.generateBridge(source);
}
- (void)armBridge:(id)sender {
    (void)sender;[self bpmChanged:nil];engine->renderer.bridgeArmed.store(int(bridgeArm.indexOfSelectedItem)-1);
}
- (void)pauseBridge:(id)sender {(void)sender;handoff=false;engine->renderer.bridgePaused.store(!engine->renderer.bridgePaused.load());}
- (void)stopBridge:(id)sender {(void)sender;handoff=false;engine->renderer.stopBridge();[bridgeArm selectItemAtIndex:0];}
- (void)handoffChanged:(id)sender {(void)sender;if(autoHandoff.state!=NSControlStateValueOn)handoff=false;}
- (void)djChanged:(id)sender {(void)sender;handoff=false;engine->renderer.dj.store(dj.doubleValue);if(link.state==NSControlStateValueOn){latent.doubleValue=dj.doubleValue;engine->latent.store(dj.doubleValue);}}
- (void)latentChanged:(id)sender {(void)sender;handoff=false;engine->latent.store(latent.doubleValue);if(link.state==NSControlStateValueOn){dj.doubleValue=latent.doubleValue;engine->renderer.dj.store(latent.doubleValue);}}
- (void)linkChanged:(id)sender {(void)sender;if(link.state==NSControlStateValueOn){latent.doubleValue=dj.doubleValue;engine->latent.store(dj.doubleValue);}}
- (void)bypassChanged:(id)sender {(void)sender;engine->renderer.enabled.store(bypass.state==NSControlStateValueOn);}
- (void)modeChanged:(id)sender {(void)sender;engine->excursion.store(mode.indexOfSelectedItem==1);}
- (void)depthChanged:(id)sender {(void)sender;engine->depth.store(depth.doubleValue);}
- (void)smoothingChanged:(id)sender {(void)sender;smoothing.toolTip=[NSString stringWithFormat:@"%.0f ms EMA for next load. Reload both tracks for a consistent setting.",500*smoothing.doubleValue];}
- (void)outputChanged:(id)sender {(void)sender;engine->renderer.masterDb.store(-24+24*output.doubleValue);output.toolTip=[NSString stringWithFormat:@"Output %.1f dB",engine->renderer.masterDb.load()];}
- (void)resetOutput:(id)sender {(void)sender;output.doubleValue=.75;engine->renderer.masterDb.store(-6);}
- (void)load:(NSButton*)sender {
    if(busy)return;
    NSOpenPanel* panel=[NSOpenPanel openPanel];panel.allowsMultipleSelection=NO;panel.canChooseDirectories=NO;
    panel.allowedContentTypes=@[UTTypeAudio];
    [panel beginSheetModalForWindow:window completionHandler:^(NSModalResponse response){
        if(response==NSModalResponseOK)[self beginLoad:panel.URL.path deck:int(sender.tag) completion:nil];
    }];
}
- (void)beginLoad:(NSString*)path deck:(int)deck completion:(void(^)(void))completion {
    if(busy)return;if(loader.joinable())loader.join();busy=true;loadA.enabled=loadB.enabled=NO;
    view->status=@"Decoding, analysing and training neural models locally… Existing audio remains playable.";
    auto previous=engine->snapshot();double seconds=smoothing.doubleValue*.5;double sourceBpm=std::clamp(bpm.doubleValue,60.,180.);std::string file=path.UTF8String;
    loader=std::thread([self,previous,file,deck,seconds,sourceBpm,completion]{
        @autoreleasepool {
            try {
                auto track=lsf::decode(file);auto prepared=lsf::prepareSession(previous,track,deck,seconds,true,sourceBpm);
                dispatch_async(dispatch_get_main_queue(),^{
                    engine->install(prepared,deck);[view refreshSession];busy=false;loadA.enabled=loadB.enabled=YES;
                    if(completion)completion();
                });
            } catch(const std::exception& e) {
                NSString* message=str(std::string("Could not load audio: ")+e.what());
                dispatch_async(dispatch_get_main_queue(),^{view->status=message;busy=false;loadA.enabled=loadB.enabled=YES;});
            }
        }
    });
}
- (void)exportReport:(id)sender {
    (void)sender;auto s=engine->snapshot();if(!s->model.retained){view->status=@"Load varying audio before inspecting the PCA / neural model.";return;}
    std::ostringstream detail;
    for(size_t k=0;k<s->model.retained;++k) {
        std::array<size_t,lsf::dimensions> order{};for(size_t d=0;d<lsf::dimensions;++d)order[d]=d;
        std::sort(order.begin(),order.end(),[&](size_t a,size_t b){return std::abs(s->model.loadings[k][a])>std::abs(s->model.loadings[k][b]);});
        detail<<"PC"<<k+1<<" ("<<number(100*s->model.variance[k])<<"%): ";
        for(int n=0;n<3;++n)detail<<lsf::names[order[n]]<<" "<<number(s->model.loadings[k][order[n]],3)<<(n<2?", ":"\n");
    }
    for(size_t d=0;d<2;++d)if(s->neuralModels[d]) {
        const auto& learned=*s->neuralModels[d];
        detail<<"\nDeck "<<(d?'B':'A')<<" neural decoder: initial MSE "<<number(learned.spectralEvidence.initial,5)
              <<", validation "<<number(learned.spectralEvidence.validation,5)<<", mean baseline "<<number(learned.spectralEvidence.meanBaseline,5)
              <<". Training "<<number(learned.secondsToTrain,2)<<" s. Live inferences "<<engine->renderer.neural->inferences.load()<<".\n";
    }
    detail<<"\nOutput position is estimated. Controller uses reconstructed band energies; no measured sensitivity matrix.\n\nExport includes means, scales, all loadings, eigenvalues, explained variance, normalized reconstruction error, and time-indexed features / projections.";
    NSAlert* alert=[NSAlert new];alert.messageText=@"Shared PCA · actual feature loadings";alert.informativeText=str(detail.str());
    [alert addButtonWithTitle:@"Export JSON…"];[alert addButtonWithTitle:@"Close"];
    [alert beginSheetModalForWindow:window completionHandler:^(NSModalResponse result){
        if(result!=NSAlertFirstButtonReturn)return;
        NSSavePanel* save=[NSSavePanel savePanel];save.nameFieldStringValue=@"latent-pca-report.json";save.allowedContentTypes=@[UTTypeJSON];
        [save beginSheetModalForWindow:window completionHandler:^(NSModalResponse response){
            if(response==NSModalResponseOK) {
                std::ofstream out(save.URL.path.UTF8String);out<<"{\"pca\":"<<lsf::report(*s)<<",\"neural_models\":[";
                for(size_t d=0;d<2;++d){if(d)out<<',';out<<(s->neuralModels[d]?lsf::neuralReport(*s->neuralModels[d]):"null");}out<<"]}\n";
                view->status=out.good()?@"PCA report exported locally.":@"Could not write the PCA report.";
            }
        }];
    }];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {(void)sender;return YES;}
- (void)applicationWillTerminate:(NSNotification*)note {(void)note;[timer invalidate];if(loader.joinable())loader.join();engine.reset();}
@end

int main(int argc,const char* argv[]) {
    (void)argc;(void)argv;
    @autoreleasepool {
        NSApplication* app=[NSApplication sharedApplication];app.activationPolicy=NSApplicationActivationPolicyRegular;
        LSFDelegate* delegate=[LSFDelegate new];app.delegate=delegate;[app run];
    }
    return 0;
}
