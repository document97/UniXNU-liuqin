/* SPDX-License-Identifier: MIT
 * iPadOS 18 runtime adapter. No 20G81 QuartzCore/Settings addresses or vtables.
 * Device input reuses the actual Pong kernel event queue and runtime HID APIs.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/mount.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#include <unistd.h>
#include <notify.h>
#include "touch.h"

static bool software_composition;
static bool scanout_format;
static bool renderer_installed;
static bool format_installed;
static bool personas_installed;
static bool springboard_process;
static bool phone_ui_process;
static bool skip_setup;
static IMP setup_reason_original;
static bool activation_installed;
static ptrdiff_t activation_offset;
static bool launchservices_process, launchservices_installed;
static bool installd_process, installd_directory_installed;
static bool pluginkit_process, pluginkit_directory_attempted;
static CFURLRef ls_base, ls_system, ls_user, ls_shared;
static CFURLRef installd_library;
static CFURLRef pluginkit_container;
static IMP battery_original;
static struct {Class cls;IMP original;} statusbar_factories[5];
static unsigned statusbar_factory_count;
static Class statusbar_provider;
static bool statusbar_fallback_bridge_installed;
static bool statusbar_diagnostic_item_removed;
static char statusbar_delegate_key;
static char statusbar_rebuild_key;
static IMP statusbar_fallback_get,statusbar_fallback_set,statusbar_fallback_responds,statusbar_fallback_setup_original;
static Class (*phone_selector_original)(id,id);
static bool phone_selector_installed;
static IMP phone_prepare_original;
static Ivar phone_provider_ivar;
static IMP phone_layout_original;
static bool (*phone_gestalt_bool_original)(CFStringRef);
static CFMutableDictionaryRef (*service_matching)(const char *);
static uint32_t (*matching_service)(uint32_t,CFDictionaryRef);
static int (*release_service)(uint32_t);
static CFURLRef container_root, container_library;
static void launchservices_directories(void);
static void installd_directory(void);
static void pluginkit_directory(void);
static void keyboard_touch_policy(void);
static void keyboard_traits_policy(void);
static void metal_iosurface_sync_policy(void);
static void metal_gmem_image(const struct mach_header *,intptr_t);
static void phone_selector_image(const struct mach_header *,intptr_t);
static void phone_gestalt_image(const struct mach_header *,intptr_t);
static void phone_repair_actual_bar(void *);
static void stui_repair_bar(id);
static bool boot_option(const char *option);
static bool own_directory(const char *path);
void pong_boot_snapshot_start(const char *name);
void pong_settings18_start(void);
void pong_audio_volume18_start(void);

static char abi_type_kind(const char *type)
{
    /* Objective-C qualifiers describe ownership/direction, not the register
     * ABI. Darwin24 declares NSError ** as o^@; checking its first byte
     * against '^' silently disabled the PosterBoard storage adapter. */
    if(!type)return 0;
    while(*type && strchr("rnNoORV",*type))type++;
    return *type;
}
static bool method_abi(Method method,const char *result,unsigned argc,const char *arguments)
{
    if(!method || method_getNumberOfArguments(method)!=argc+2)return false;
    char *type=method_copyReturnType(method);
    char kind=abi_type_kind(type);
    bool valid=kind && strchr(result,kind);
    free(type);
    for(unsigned i=0;valid && i<argc;i++) {
        type=method_copyArgumentType(method,i+2);
        valid=abi_type_kind(type)==arguments[i];
        free(type);
    }
    return valid;
}

/* The adapted launch cache has one canonical LaunchDaemons directory. That
 * loses launchd's Angel classification for PosterBoard: RunningBoard chose
 * the SystemXPCService 6 MiB defaults instead of its stock Angel policy.
 * Use an identity view ONLY for this synchronous policy lookup. The original
 * identity, bundle, PID, entitlements and service registration stay native.
 * RunningBoard still constructs its own limits from the matching board plist.
 */
static IMP poster_jetsam_original;
static IMP jetsam_limit_original;
static Class poster_jetsam_identity;
static char poster_jetsam_source_key;
static int jetsam_limit_hook(id self,SEL selector,id category,unsigned char *strength)
{
    int orig=((int(*)(id,SEL,id,unsigned char *))jetsam_limit_original)(self,selector,category,strength);
    int boosted=orig;
    if(orig>=24 && orig<640) {
        boosted=orig+384;
        if(boosted>768)boosted=768;
    } else if(orig>0 && orig<24) {
        boosted=orig+64;
    }
    if(boosted!=orig) {
        static unsigned logged;
        if(__atomic_fetch_add(&logged,1,__ATOMIC_RELAXED)<16)
            fprintf(stderr,"Pong Jetsam18: limit %d -> %d MiB\n",orig,boosted);
    }
    return boosted;
}
static id poster_jetsam_source(id self)
{ return objc_getAssociatedObject(self,&poster_jetsam_source_key); }
static unsigned char poster_jetsam_service_type(id self,SEL selector)
{ (void)self;(void)selector;return 3; /* native osServiceType: Angel */ }
static BOOL poster_jetsam_is_application(id self,SEL selector)
{ (void)self;(void)selector;return NO; }
static id poster_jetsam_label(id self,SEL selector)
{ return ((id(*)(id,SEL))objc_msgSend)(poster_jetsam_source(self),selector); }
static id poster_jetsam_forward(id self,SEL selector,SEL query)
{ (void)selector;(void)query;return poster_jetsam_source(self); }
static BOOL poster_jetsam_responds(id self,SEL selector,SEL query)
{ (void)selector;return ((BOOL(*)(id,SEL,SEL))objc_msgSend)(poster_jetsam_source(self),sel_registerName("respondsToSelector:"),query); }
static id poster_jetsam_properties(id self,SEL selector,int pid,id identity,id bundle,BOOL platform)
{
    SEL label_query=sel_registerName("consistentLaunchdJobLabel");
    Method label=identity?class_getInstanceMethod(object_getClass(identity),label_query):NULL;
    if(method_abi(label,"@",0,"")) {
        id value=((id(*)(id,SEL))objc_msgSend)(identity,label_query);
        if(value && (CFEqual((CFTypeRef)value,CFSTR("com.apple.PosterBoard")) ||
                     CFEqual((CFTypeRef)value,CFSTR("com.apple.InputUI")))) {
            id view=((id(*)(id,SEL))objc_msgSend)((id)poster_jetsam_identity,sel_registerName("new"));
            if(view) {
                objc_setAssociatedObject(view,&poster_jetsam_source_key,identity,OBJC_ASSOCIATION_RETAIN_NONATOMIC);
                id result=((id(*)(id,SEL,int,id,id,BOOL))poster_jetsam_original)(self,selector,pid,view,bundle,platform);
                ((void(*)(id,SEL))objc_msgSend)(view,sel_registerName("release"));
                static unsigned reported;
                if(__atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)<6)
                    fprintf(stderr,"Pong Poster18: native Angel memory policy selected for %s\n",
                        CFEqual((CFTypeRef)value,CFSTR("com.apple.InputUI"))?"InputUI":"PosterBoard");
                return result;
            }
        }
    }
    return ((id(*)(id,SEL,int,id,id,BOOL))poster_jetsam_original)(self,selector,pid,identity,bundle,platform);
}
static void poster_jetsam_image(const struct mach_header *header,intptr_t slide)
{
    (void)header;(void)slide;
    if(!jetsam_limit_original) {
        Class props=objc_lookUpClass("RBJetsamProperties");
        SEL s_lim=sel_registerName("memoryLimitForCategory:strength:");
        Method ml=props?class_getInstanceMethod(props,s_lim):NULL;
        if(method_abi(ml,"i",2,"@^")) {
            jetsam_limit_original=method_getImplementation(ml);
            method_setImplementation(ml,(IMP)jetsam_limit_hook);
            fprintf(stderr,"Pong Jetsam18: installed RBJetsamProperties memoryLimitForCategory:strength: boost\n");
        } else if(props) {
            static bool dumped;
            if(!dumped) {
                dumped=true;
                unsigned mc=0;
                Method *ms=class_copyMethodList(props,&mc);
                fprintf(stderr,"Pong Jetsam18: RBJetsamProperties mismatch (ml=%p enc=%s) methods=%u\n",
                    (void *)ml,ml?method_getTypeEncoding(ml):"nil",mc);
                for(unsigned i=0;i<mc && i<16;i++)
                    fprintf(stderr,"  RBJetsamProperties: %s (%s)\n",
                        sel_getName(method_getName(ms[i])),method_getTypeEncoding(ms[i]));
                free(ms);
            }
        }
    }
    if(poster_jetsam_original)return;
    Class manager=objc_lookUpClass("RBJetsamPropertyManager");
    Class identity=objc_lookUpClass("RBSProcessIdentity");
    SEL query=sel_registerName("jetsamPropertiesForProcess:identity:bundleProperties:isPlatformBinary:");
    Method method=manager?class_getInstanceMethod(manager,query):NULL;
    Method type=identity?class_getInstanceMethod(identity,sel_registerName("osServiceType")):NULL;
    if(!method_abi(method,"@",4,"i@@B") || !method_abi(type,"C",0,""))return;
    Class view=objc_allocateClassPair(objc_lookUpClass("NSObject"),"PongPosterJetsamIdentity18",0);
    if(!view)return;
    if(!class_addMethod(view,sel_registerName("osServiceType"),(IMP)poster_jetsam_service_type,method_getTypeEncoding(type)) ||
       !class_addMethod(view,sel_registerName("isApplication"),(IMP)poster_jetsam_is_application,"B16@0:8") ||
       !class_addMethod(view,sel_registerName("consistentLaunchdJobLabel"),(IMP)poster_jetsam_label,"@16@0:8") ||
       !class_addMethod(view,sel_registerName("forwardingTargetForSelector:"),(IMP)poster_jetsam_forward,"@24@0:8:16") ||
       !class_addMethod(view,sel_registerName("respondsToSelector:"),(IMP)poster_jetsam_responds,"B24@0:8:16")) {
        objc_disposeClassPair(view);return;
    }
    objc_registerClassPair(view);poster_jetsam_identity=view;
    poster_jetsam_original=method_setImplementation(method,(IMP)poster_jetsam_properties);
}

/* Phone identity still uses Pong's real screen. The native provider factory
 * falls back to a diagnostic label for an unlisted width/height tuple. Reuse
 * its real 1080px phone layout only for this main display, with the factory's
 * normal initialization and the supplied 22H374 Objective-C signatures. */
static double phone_reference_scale(id self,SEL selector)
{
    (void)self;(void)selector;
    /* This class method also runs during UIKit's screen/provider discovery.
     * Reentering +mainScreen here can wait on that same initialization. Pong's
     * ADT and framebuffer use scale 3; no UIKit calls are needed to report it. */
    return 3.0;
}
/* 22H374 can retain a diagnostic provider selected before +load completes.
 * Give that provider a real, separately allocated phone layout. Its 24-byte
 * instance cannot be changed into a 240-byte DynamicSplit object in place.
 * All regions, placements, clocks and battery views still come from UIKit;
 * none are drawn by this adapter and no hardware values are synthesized. */
static id phone_fallback_delegate(id self)
{
    id delegate=objc_getAssociatedObject(self,&statusbar_delegate_key);
    if(delegate || !statusbar_provider)return delegate;
    delegate=((id(*)(id,SEL))objc_msgSend)((id)statusbar_provider,sel_registerName("new"));
    if(!delegate)return nil;
    id bar=((id(*)(id,SEL))statusbar_fallback_get)(self,sel_registerName("statusBar"));
    ((void(*)(id,SEL,id))objc_msgSend)(delegate,sel_registerName("setStatusBar:"),bar);
    objc_setAssociatedObject(self,&statusbar_delegate_key,delegate,OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    ((void(*)(id,SEL))objc_msgSend)(delegate,sel_registerName("release"));
    // This weak statusBar link also finds server-owned bars absent from
    // UIApplication.windows. Rebuild once after the current native update
    // unwinds; swapping an in-use provider synchronously is unsafe.
    if(bar && !objc_getAssociatedObject(bar,&statusbar_rebuild_key)) {
        objc_setAssociatedObject(bar,&statusbar_rebuild_key,(id)kCFBooleanTrue,OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        id retained=((id(*)(id,SEL))objc_msgSend)(bar,sel_registerName("retain"));
        dispatch_async_f(dispatch_get_main_queue(),retained,phone_repair_actual_bar);
    }
    return objc_getAssociatedObject(self,&statusbar_delegate_key);
}
static void phone_fallback_set_bar(id self,SEL selector,id bar)
{
    ((void(*)(id,SEL,id))statusbar_fallback_set)(self,selector,bar);
    id delegate=phone_fallback_delegate(self);
    if(delegate)((void(*)(id,SEL,id))objc_msgSend)(delegate,selector,bar);
}
static id phone_fallback_setup(id self,SEL selector,id container)
{
    id delegate=phone_fallback_delegate(self);
    if(!delegate)return ((id(*)(id,SEL,id))statusbar_fallback_setup_original)(self,selector,container);
    id regions=((id(*)(id,SEL,id))objc_msgSend)(delegate,selector,container);
    static unsigned reported;
    if(__atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)<3)
        fprintf(stderr,"Pong UI18: diagnostic provider replaced by native phone regions\n");
    return regions;
}
static id phone_fallback_placements(id self,SEL selector,id region)
{ return ((id(*)(id,SEL,id))objc_msgSend)(phone_fallback_delegate(self),selector,region); }
static id phone_fallback_style(id self,SEL selector,long long style)
{ return ((id(*)(id,SEL,long long))objc_msgSend)(phone_fallback_delegate(self),selector,style); }
static id phone_fallback_clock(id self,SEL selector)
{ return ((id(*)(id,SEL))objc_msgSend)(phone_fallback_delegate(self),selector); }
static BOOL phone_fallback_responds(id self,SEL selector,SEL query)
{
    if(((BOOL(*)(id,SEL,SEL))statusbar_fallback_responds)(self,selector,query))return YES;
    return ((BOOL(*)(id,SEL,SEL))objc_msgSend)(phone_fallback_delegate(self),selector,query);
}
static id phone_fallback_forward(id self,SEL selector,SEL query)
{
    (void)selector;
    id delegate=phone_fallback_delegate(self);
    return delegate && ((BOOL(*)(id,SEL,SEL))objc_msgSend)(delegate,sel_registerName("respondsToSelector:"),query)?delegate:nil;
}
static BOOL phone_fallback_class_flag(id self,SEL selector)
{ (void)self;return ((BOOL(*)(id,SEL))objc_msgSend)((id)statusbar_provider,selector); }
static CGSize phone_fallback_class_size(id self,SEL selector,long long orientation)
{ (void)self;return ((CGSize(*)(id,SEL,long long))objc_msgSend)((id)statusbar_provider,selector,orientation); }
static void phone_fallback_policy(void)
{
    if(statusbar_fallback_bridge_installed || !statusbar_provider)return;
    Class fallback=objc_lookUpClass("_UIStatusBarVisualProvider_Fallback");
    const char *names[]={"statusBar","setStatusBar:","setupInContainerView:",
        "orderedDisplayItemPlacementsInRegionWithIdentifier:","styleAttributesForStyle:","clockFont"};
    const char *results[]={"@","v","@","@","@","@"};
    const unsigned counts[]={0,1,1,1,1,0};
    const char *args[]={"","@","@","@","q",""};
    Method methods[6];
    for(unsigned i=0;i<6;i++) {
        SEL sel=sel_registerName(names[i]);
        methods[i]=fallback?class_getInstanceMethod(fallback,sel):NULL;
        if(!method_abi(methods[i],results[i],counts[i],args[i]) ||
           !method_abi(class_getInstanceMethod(statusbar_provider,sel),results[i],counts[i],args[i]))return;
    }
    SEL responds=sel_registerName("respondsToSelector:"),forward=sel_registerName("forwardingTargetForSelector:");
    Method rm=class_getInstanceMethod(fallback,responds),fm=class_getInstanceMethod(fallback,forward);
    if(!method_abi(rm,"Bc",1,":") || !method_abi(fm,"@",1,":"))return;
    Class meta=object_getClass((id)fallback);
    const char *flags[]={"scalesWithScreenNativeScale","requiresIterativeOverflowLayout"};
    for(unsigned i=0;i<2;i++)if(!method_abi(class_getClassMethod(fallback,sel_registerName(flags[i])),"Bc",0,"") ||
        !method_abi(class_getClassMethod(statusbar_provider,sel_registerName(flags[i])),"Bc",0,""))return;
    SEL size=sel_registerName("intrinsicContentSizeForOrientation:");
    Method sm=class_getClassMethod(fallback,size),ps=class_getClassMethod(statusbar_provider,size);
    if(!method_abi(sm,"{",1,"q") || !method_abi(ps,"{",1,"q"))return;
    statusbar_fallback_get=method_getImplementation(methods[0]);
    statusbar_fallback_set=method_setImplementation(methods[1],(IMP)phone_fallback_set_bar);
    statusbar_fallback_setup_original=method_setImplementation(methods[2],(IMP)phone_fallback_setup);
    method_setImplementation(methods[3],(IMP)phone_fallback_placements);
    method_setImplementation(methods[4],(IMP)phone_fallback_style);
    method_setImplementation(methods[5],(IMP)phone_fallback_clock);
    statusbar_fallback_responds=method_getImplementation(rm);
    class_addMethod(fallback,responds,(IMP)phone_fallback_responds,method_getTypeEncoding(rm));
    class_addMethod(fallback,forward,(IMP)phone_fallback_forward,method_getTypeEncoding(fm));
    for(unsigned i=0;i<2;i++)method_setImplementation(class_getClassMethod(fallback,sel_registerName(flags[i])),(IMP)phone_fallback_class_flag);
    method_setImplementation(sm,(IMP)phone_fallback_class_size);
    class_addMethod(meta,sel_registerName("referenceScreenScale"),(IMP)phone_reference_scale,"d16@0:8");
    statusbar_fallback_bridge_installed=true;
    fprintf(stderr,"Pong UI18: rdar diagnostic layout removed; native clock/battery layout connected\n");
}
static BOOL phone_diagnostic_item_enabled(id self,SEL selector,id item,id data)
{ (void)self;(void)selector;(void)item;(void)data;return NO; }
static void phone_remove_diagnostic_item(void)
{
    if(statusbar_diagnostic_item_removed)return;
    Class cls=objc_lookUpClass("_UIStatusBarFallbackItem");
    Method method=cls?class_getInstanceMethod(cls,sel_registerName("canEnableDisplayItem:fromData:")):NULL;
    if(!method_abi(method,"Bc",2,"@@"))return;
    method_setImplementation(method,(IMP)phone_diagnostic_item_enabled);
    statusbar_diagnostic_item_removed=true;
}
static Class phone_statusbar(unsigned index,id self,SEL selector,id screen,id info)
{
    /* Resolve the known Pong screen before entering the native candidate
     * enumerator, matching the order used before services42. */
    // UIKit uses nil for its default display during screen construction.
    // This adapter is already restricted to Pong; do not reenter mainScreen.
    if(!screen && statusbar_provider)return statusbar_provider;
    if(screen && statusbar_provider) {
        CGRect bounds=((CGRect(*)(id,SEL))objc_msgSend)(screen,sel_registerName("nativeBounds"));
        double scale=((double(*)(id,SEL))objc_msgSend)(screen,sel_registerName("nativeScale"));
        if(((bounds.size.width==1080 && bounds.size.height==2412) ||
            (bounds.size.height==1080 && bounds.size.width==2412)) && scale>0 && scale<=4) {
            static unsigned reported;
            if(__atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)<3)
                fprintf(stderr,"Pong UI18: actual 1080x2412 phone status bar selected\n");
            return statusbar_provider;
        }
    }
    return ((Class(*)(id,SEL,id,id))statusbar_factories[index].original)(self,selector,screen,info);
}
/* Darwin24 compares a candidate's IMP with its parent's IMP. Each factory
 * must have a distinct wrapper, even though the Pong screen policy is shared. */
#define PHONE_FACTORY(N) static Class phone_factory##N(id s,SEL c,id screen,id info) \
    { return phone_statusbar(N,s,c,screen,info); }
PHONE_FACTORY(0)
PHONE_FACTORY(1)
PHONE_FACTORY(2)
PHONE_FACTORY(3)
#undef PHONE_FACTORY
static void phone_presentation(void)
{
    if(!phone_ui_process || statusbar_factory_count)return;
    char product[64]={0};size_t size=sizeof(product);
    if(sysctlbyname("hw.product",product,&size,NULL,0) || strcmp(product,"iPhone17,1"))return;
    phone_remove_diagnostic_item();
    Class base=objc_lookUpClass("_UIStatusBarVisualProvider_DynamicSplitMedium");
    if(!base)base=objc_lookUpClass("_UIStatusBarVisualProvider_Split1080");
    if(!base)return;
    // DynamicSplitMedium does not declare referenceScreenScale in 22H374.
    // It is an optional class query, which this concrete Pong subclass adds.
    // Requiring it on the base silently skipped the entire provider adapter.
    Class provider=objc_allocateClassPair(base,"PongStatusBar18Phone1080",0);
    if(!provider)return;
    if(!class_addMethod(object_getClass((id)provider),sel_registerName("referenceScreenScale"),(IMP)phone_reference_scale,"d16@0:8")) {
        objc_disposeClassPair(provider);return;
    }
    objc_registerClassPair(provider);statusbar_provider=provider;
    phone_fallback_policy();
    // Keep _prepareVisualProviderIfNeeded's native class selection branch:
    // it initializes scale/reference/overflow flags before provider init.
    // Darwin24's C selector compares each subclass IMP with its parent.
    // Hooking every class to the same IMP makes it discard all candidates.
    // Keep the root implementation intact and use distinct child IMPs.
    const char *names[]={"_UIStatusBarVisualProvider_iOS","_UIStatusBarVisualProvider_Phone",
        "_UIStatusBarVisualProvider_Split","_UIStatusBarVisualProvider_DynamicSplit"};
    const IMP replacements[]={(IMP)phone_factory0,(IMP)phone_factory1,(IMP)phone_factory2,(IMP)phone_factory3};
    SEL selector=sel_registerName("visualProviderSubclassForScreen:visualProviderInfo:");
    /* services43 rendered with only the iOS factory adapted. The broader
     * services44 overrides ran before any scanout and never completed the
     * main-queue wake. Keep child factory discovery native during boot;
     * the extended candidate policy remains an explicit development option. */
    unsigned count=boot_option("pong_statusbar_factories=1")?4:1;
    for(unsigned i=0;i<count;i++) {
        Class factory=objc_lookUpClass(names[i]);
        Method method=factory?class_getClassMethod(factory,selector):NULL;
        if(!method_abi(method,"#",2,"@@"))continue;
        // Do not mutate an inherited method through a child class handle.
        unsigned n=0;Method *own=class_copyMethodList(object_getClass((id)factory),&n);
        bool declared=false;
        for(unsigned j=0;j<n;j++)if(method_getName(own[j])==selector)declared=true;
        free(own);if(!declared)continue;
        statusbar_factories[i].cls=factory;
        statusbar_factories[i].original=method_setImplementation(method,replacements[i]);
        statusbar_factory_count++;
    }
    fprintf(stderr,"Pong UI18: native phone status bar factories installed=%u\n",
        statusbar_factory_count);
}

/* This restore supplies iPad artwork. Use 22H374 WallpaperKit's own
 * compatibility selectors for its real catalogs on Pong, rather than clone
 * collection UUIDs or change the user's selected iPhone identity. */
static bool wallpaper_process,wallpaper_paths_process,wallpaper_policy_installed;
static BOOL (*wallpaper_original_collection)(id,SEL,id);
static BOOL wallpaper_collection_path(id self,SEL selector,id url)
{
    if(!wallpaper_original_collection(self,selector,url))return NO;
    if(!url || CFGetTypeID((CFTypeRef)url)!=CFURLGetTypeID())return YES;
    CFStringRef path=CFURLCopyFileSystemPath((CFURLRef)url,kCFURLPOSIXPathStyle);
    char original[PATH_MAX],phone[PATH_MAX];
    bool usable=path && CFStringGetCString(path,original,sizeof original,kCFStringEncodingUTF8);
    if(path)CFRelease(path);
    if(!usable)return YES;
    const char *prefix="/Library/Wallpaper/Collections/";
    if(strncmp(original,prefix,strlen(prefix)))return YES;
    char *suffix=strstr(original,"~ipad.wallpaperCollection");
    if(!suffix || strcmp(suffix,"~ipad.wallpaperCollection"))return YES;
    // _loadSystemWallpaperCollections keys by UUID. An iPad directory
    // scanned after its phone wrapper overwrote the adapted screen variant.
    // Only exclude the duplicate when the matching real wrapper is present.
    int n=snprintf(phone,sizeof phone,"%.*s~iphone.wallpaperCollection/WallpaperCollection.plist",
        (int)(suffix-original),original);
    return n>0 && (size_t)n<sizeof phone && access(phone,R_OK)==0?NO:YES;
}
static BOOL wallpaper_resource_compat(id self,SEL selector)
{ (void)self;(void)selector;return YES; }
static void wallpaper_resource_policy(void)
{
    if(wallpaper_paths_process && !wallpaper_original_collection) {
        Class cls=objc_lookUpClass("WKWallpaperRepresentingCollection");
        Method method=cls?class_getClassMethod(cls,sel_registerName("shouldLoadWallpaperCollectionAtURL:")):NULL;
        if(method_abi(method,"Bc",1,"@")) {
            wallpaper_original_collection=(BOOL (*)(id,SEL,id))method_setImplementation(method,(IMP)wallpaper_collection_path);
            fprintf(stderr,"Pong UI18: native wallpaper scan prefers installed phone path per UUID\n");
        }
    }
    if(!wallpaper_process || wallpaper_policy_installed)return;
    Class cls=objc_lookUpClass("NSUserDefaults");
    Method product=cls?class_getInstanceMethod(cls,sel_registerName("wk_ignoreProductTypesForWallpaperBundle")):NULL;
    Method screen=cls?class_getInstanceMethod(cls,sel_registerName("wk_ignoreLogicalScreenClassForWallpaperBundle")):NULL;
    if(!method_abi(product,"Bc",0,"") || !method_abi(screen,"Bc",0,""))return;
    method_setImplementation(product,(IMP)wallpaper_resource_compat);
    method_setImplementation(screen,(IMP)wallpaper_resource_compat);
    wallpaper_policy_installed=true;
    fprintf(stderr,"Pong UI18: original 22H374 wallpaper catalogs enabled for Pong screen\n");
}

/* Same single-user container policy as the working iOS16 port. Native
 * UID containers remain in use. Do not disable launchd's Darwin24 proxy
 * personas, which are separate from per-user MCM persona containers. */
static BOOL no_container_personas(id self,SEL selector)
{ (void)self;(void)selector;return NO; }

/* 22H374 SBLockdownManager still stores its local UI state as an int.
 * Its original method maps Activated/FactoryActivated to 2. Discover the
 * ivar at runtime, rather than copying the old OS's +8 offset. This is a
 * development SpringBoard setup policy, not a mobileactivationd/SEP reply. */
static void setup_activation(id self,SEL selector)
{
    (void)selector;
    const int state=2;
    memcpy((char *)self+activation_offset,&state,sizeof(state));
    static unsigned reported;
    if(__atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)==0)
        fprintf(stderr,"Pong UI18: development SpringBoard activation UI selected\n");
}

/* The supplied 22H374 method is B24@0:8Q16, as on 20G81. Keep its actual
 * transition/notification implementation and return value, passing the
 * no-assistant reason requested by the Pong bring-up boot option. */
static BOOL setup_reason(id self,SEL selector,unsigned long long reason)
{
    static unsigned reported;
    if(reason && __atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)<3)
        fprintf(stderr,"Pong UI18: development setup reason %llu skipped\n",reason);
    return ((BOOL(*)(id,SEL,unsigned long long))setup_reason_original)(self,selector,0);
}

static void springboard_setup_policy(void)
{
    if(!springboard_process || !skip_setup)return;
    if(!activation_installed) {
        Class cls=objc_lookUpClass("SBLockdownManager");
        Method method=cls?class_getInstanceMethod(cls,sel_registerName("_setupActivationState")):NULL;
        Ivar ivar=cls?class_getInstanceVariable(cls,"_state"):NULL;
        const char *type=ivar?ivar_getTypeEncoding(ivar):NULL;
        ptrdiff_t offset=ivar?ivar_getOffset(ivar):-1;
        if(method_abi(method,"v",0,"") && type && type[0] && strchr("iI",type[0]) &&
           offset>=(ptrdiff_t)sizeof(void *) &&
           (size_t)offset+sizeof(int)<=class_getInstanceSize(cls)) {
            activation_offset=offset;
            method_setImplementation(method,(IMP)setup_activation);
            activation_installed=true;
            fprintf(stderr,"Pong UI18: 22H374 activation UI policy installed\n");
        }
    }
    if(!setup_reason_original) {
        Class cls=objc_lookUpClass("SBSetupManager");
        Method method=cls?class_getInstanceMethod(cls,sel_registerName("_setSetupRequiredReason:")):NULL;
        if(method_abi(method,"B",1,"Q")) {
            setup_reason_original=method_setImplementation(method,(IMP)setup_reason);
            fprintf(stderr,"Pong UI18: 22H374 Setup Assistant UI policy installed\n");
        }
    }
}

/* Reuse the working iOS16 policy, with 22H374's actual method ABI.
 * The method normally queries connectedDevices before returning nil when
 * there is no internal battery. Avoid its powerd wait only while this port
 * has no published physical power source. Keep the original path whenever
 * an IOPMPowerSource is present; never invent charge/health values. */
static id internal_battery(id self,SEL selector)
{
    CFMutableDictionaryRef match=service_matching("IOPMPowerSource");
    if(!match)return ((id(*)(id,SEL))battery_original)(self,selector);
    uint32_t source=matching_service(0,match); /* consumes match */
    if(source) {
        release_service(source);
        return ((id(*)(id,SEL))battery_original)(self,selector);
    }
    static unsigned reported;
    if(__atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)==0)
        fprintf(stderr,"Pong UI18: no physical power source; omit unavailable battery status\n");
    return nil;
}

static void springboard_platform_policy(void)
{
    if(!springboard_process || battery_original)return;
    Class cls=objc_lookUpClass("BCBatteryDeviceController");
    Method method=cls?class_getInstanceMethod(cls,sel_registerName("sb_deviceInternalBattery")):NULL;
    if(!method_abi(method,"@",0,""))return;
    service_matching=(__typeof__(service_matching))dlsym(RTLD_DEFAULT,"IOServiceMatching");
    matching_service=(__typeof__(matching_service))dlsym(RTLD_DEFAULT,"IOServiceGetMatchingService");
    release_service=(__typeof__(release_service))dlsym(RTLD_DEFAULT,"IOObjectRelease");
    if(!service_matching || !matching_service || !release_service)return;
    battery_original=method_setImplementation(method,(IMP)internal_battery);
}

static void container_persona_policy(void)
{
    if(personas_installed)return;
    Class cls=objc_lookUpClass("MCMUserIdentityCache");
    Method method=cls?class_getClassMethod(cls,sel_registerName("personasAreSupported")):NULL;
    if(!method_abi(method,"Bc",0,""))return;
    method_setImplementation(method,(IMP)no_container_personas);
    personas_installed=true;
    fprintf(stderr,"Pong UI18: native single-user container paths selected\n");
}

/* A new unencrypted Data has no persona.kb. In 22H374 --init can finish
 * without creating it, but the daemon's disk loader then aborts on ENOENT.
 * Let the matching executable's own platform class create and serialize
 * its empty initial registry. No plist schema, users, key material or
 * persona IDs are fabricated; existing registries are never replaced. */
static void initialize_persona_manifest(void)
{
    const char *path="/private/var/keybags/persona.kb";
    struct stat st;
    if(geteuid()!=0 || lstat(path,&st)==0 || errno!=ENOENT)return;
    if(lstat("/private/var/keybags",&st)!=0 || !S_ISDIR(st.st_mode) ||
       st.st_uid!=0 || (st.st_mode&0077))return;
    Class cls=objc_lookUpClass("UMDPersonaManifest");
    SEL make=sel_registerName("manifest"),encode=sel_registerName("dataValue");
    if(!method_abi(cls?class_getClassMethod(cls,make):NULL,"@",0,""))return;
    id manifest=((id(*)(id,SEL))objc_msgSend)((id)cls,make);
    if(!manifest || !method_abi(class_getInstanceMethod(object_getClass(manifest),encode),"@",0,""))return;
    id data=((id(*)(id,SEL))objc_msgSend)(manifest,encode);
    if(!data || CFGetTypeID((CFTypeRef)data)!=CFDataGetTypeID())return;
    CFIndex length=CFDataGetLength((CFDataRef)data);
    if(length<=0 || length>4*1024*1024)return;
    /* Publish only a complete registry. A crash during the old direct
     * O_EXCL write left a truncated persona.kb that all later boots kept. */
    char temporary[]="/private/var/keybags/.persona.kb.pong.XXXXXX";
    int fd=mkstemp(temporary);
    if(fd<0)return;
    (void)fcntl(fd,F_SETFD,FD_CLOEXEC);
    const UInt8 *bytes=CFDataGetBytePtr((CFDataRef)data);
    size_t written=0;
    while(written<(size_t)length) {
        ssize_t n=write(fd,bytes+written,(size_t)length-written);
        if(n<0 && errno==EINTR)continue;
        if(n<=0)break;
        written+=(size_t)n;
    }
    int saved=0;
    if(written!=(size_t)length || fsync(fd)!=0)saved=errno?errno:EIO;
    if(close(fd)!=0 && !saved)saved=errno;
    bool published=false;
    if(!saved) {
        if(link(temporary,path)==0)published=true;
        else if(errno!=EEXIST)saved=errno;
    }
    (void)unlink(temporary);
    if(saved) {
        fprintf(stderr,"Pong UI18: native persona registry write failed errno=%d\n",saved);
    } else if(published) {
        int directory=open("/private/var/keybags",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(directory>=0) {
            if(fsync(directory)!=0)
                fprintf(stderr,"Pong UI18: persona registry published; directory sync errno=%d\n",errno);
            (void)close(directory);
        }
        fprintf(stderr,"Pong UI18: 22H374 serialized initial persona registry (%ld bytes)\n",(long)length);
    }
}

static bool executable_image_range(const struct mach_header_64 *header,intptr_t slide,
                                   uintptr_t target,size_t bytes)
{
    if(!bytes || (uintptr_t)(header+1)>UINTPTR_MAX-header->sizeofcmds)return false;
    const struct load_command *lc=(const void *)(header+1);
    const char *end=(const char *)lc+header->sizeofcmds;
    for(uint32_t i=0;i<header->ncmds;i++) {
        if((const char *)lc+sizeof(*lc)>end || lc->cmdsize<sizeof(*lc) ||
           lc->cmdsize>(size_t)(end-(const char *)lc))return false;
        if(lc->cmd==LC_SEGMENT_64 && lc->cmdsize>=sizeof(struct segment_command_64)) {
            const struct segment_command_64 *segment=(const void *)lc;
            const vm_prot_t needed=VM_PROT_READ|VM_PROT_EXECUTE;
            uintptr_t start;
            if((segment->initprot&needed)==needed) {
                if(slide>=0) {
                    if(segment->vmaddr>UINTPTR_MAX-(uintptr_t)slide)return false;
                    start=(uintptr_t)segment->vmaddr+(uintptr_t)slide;
                } else {
                    uintptr_t amount=0-(uintptr_t)slide;
                    if(segment->vmaddr<amount)return false;
                    start=(uintptr_t)segment->vmaddr-amount;
                }
                if(segment->vmsize<=UINTPTR_MAX-start && target>=start &&
                   target-start<=segment->vmsize && bytes<=segment->vmsize-(target-start))return true;
            }
        }
        lc=(const void *)((const char *)lc+lc->cmdsize);
    }
    return false;
}

static bool install_compositor_code(const struct mach_header *header,intptr_t slide,uintptr_t offset,
    const uint32_t *expected,const uint32_t *replacement,size_t bytes,const char *label)
{
    if(offset>UINTPTR_MAX-(uintptr_t)header || !bytes || bytes>vm_page_size)return false;
    uintptr_t target=(uintptr_t)header+offset;
    if(!executable_image_range((const void *)header,slide,target,bytes)) {
        fprintf(stderr,"Pong UI18: %s outside executable image range; SKIP\n",label);return false;
    }
    if(memcmp((const void *)target,expected,bytes)) {
        fprintf(stderr,"Pong UI18: 22H374 %s entry differs; SKIP\n",label);return false;
    }
    const vm_address_t page=target&~((vm_address_t)vm_page_size-1);
    if(target-page>vm_page_size-bytes)return false;
    kern_return_t kr=vm_protect(mach_task_self(),page,vm_page_size,FALSE,
                               VM_PROT_READ|VM_PROT_WRITE|VM_PROT_COPY);
    if(kr!=KERN_SUCCESS) {
        fprintf(stderr,"Pong UI18: %s protection failed %d\n",label,kr);return false;
    }
    memcpy((void *)target,replacement,bytes);
    sys_icache_invalidate((void *)target,bytes);
    kr=vm_protect(mach_task_self(),page,vm_page_size,FALSE,VM_PROT_READ|VM_PROT_EXECUTE);
    if(kr!=KERN_SUCCESS) {
        memcpy((void *)target,expected,bytes);
        sys_icache_invalidate((void *)target,bytes);
        (void)vm_protect(mach_task_self(),page,vm_page_size,FALSE,VM_PROT_READ|VM_PROT_EXECUTE);
        fprintf(stderr,"Pong UI18: %s RX restore failed %d; original restored\n",label,kr);
        return false;
    }
    fprintf(stderr,"Pong UI18: 22H374 %s selected\n",label);return true;
}

/* 22H374 initializes its missing-calibration fallback limits by converting
 * slider values BEFORE it allocates its built-in marketing curve. The helper
 * tests for a null curve, then unconditionally reads curve[0]. services84 IPS
 * records all stop there. Use that SAME selected runtime's built-in software
 * curve during this initialization window; calibrated/native mappings still
 * call the original helper. This is not measured Pong panel photometry. */
static float (*brightness18_slider_original)(void *,float);
static float brightness18_defaults[3];
struct pong_tracked_brightness_state {unsigned char a,b,c,d;};
static void brightness18_skip_uncalibrated_telemetry(id self,SEL selector,int64_t event,
    float from,float to,struct pong_tracked_brightness_state state)
{
    (void)self;(void)selector;(void)event;(void)from;(void)to;(void)state;
    // This is only CBSliderCommitTelemetry's reporting entry, not the
    // brightness transaction or the control-center slider implementation.
}
static void brightness18_telemetry(const struct mach_header_64 *header,intptr_t slide)
{
    Class cls=objc_lookUpClass("CBSliderCommitTelemetry");
    if(!cls)return;
    unsigned count=0;Method *methods=class_copyMethodList(cls,&count);
    const uintptr_t entry=(uintptr_t)header+0xf22f0;
    if(!executable_image_range(header,slide,entry,4)){free(methods);return;}
    for(unsigned i=0;i<count;i++) {
        Method method=methods[i];
        const char *encoding=method_getTypeEncoding(method);
        if((uintptr_t)method_getImplementation(method)!=entry ||
           !method_abi(method,"v",4,"qff{") || !encoding ||
           !strstr(encoding,"{TrackedState=BBBB}"))continue;
        method_setImplementation(method,(IMP)brightness18_skip_uncalibrated_telemetry);
        fprintf(stderr,"Pong brightness18: uncalibrated slider telemetry skipped; native brightness control retained\n");
        break;
    }
    free(methods);
}
static float brightness18_slider(void *display,float slider)
{
    uintptr_t curve=0;
    if(display)memcpy(&curve,(const char *)display+0x48,sizeof(curve));
    if(display && !curve) {
        if(!(slider>=0.0f))slider=0.0f;
        if(slider>1.0f)slider=1.0f;
        const float position=slider*2.0f;
        const unsigned lower=position>=1.0f?1:0;
        static unsigned reported;
        if(__atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)==0)
            fprintf(stderr,"Pong brightness18: native software curve used before mapping initialization\n");
        return brightness18_defaults[lower]+(position-(float)lower)*
            (brightness18_defaults[lower+1]-brightness18_defaults[lower]);
    }
    return brightness18_slider_original(display,slider);
}
static void brightness18_image(const struct mach_header *header,intptr_t slide)
{
    if(brightness18_slider_original || strcmp(getprogname(),"backboardd") || header->magic!=MH_MAGIC_64)return;
    static const uint8_t uuid[16]={0x0a,0x02,0x14,0x08,0xa8,0xf4,0x37,0x2c,
                                 0xb5,0xd5,0x5f,0xdf,0xcc,0x83,0xc3,0x4a};
    const struct mach_header_64 *h=(const void *)header;
    const struct load_command *lc=(const void *)(h+1);
    const char *end=(const char *)lc+h->sizeofcmds;bool matched=false;
    for(uint32_t i=0;i<h->ncmds;i++) {
        if((const char *)lc+sizeof(*lc)>end || lc->cmdsize<sizeof(*lc) ||
           lc->cmdsize>(size_t)(end-(const char *)lc))return;
        if(lc->cmd==LC_UUID && lc->cmdsize==sizeof(struct uuid_command) &&
           !memcmp(((const struct uuid_command *)lc)->uuid,uuid,sizeof(uuid)))matched=true;
        lc=(const void *)((const char *)lc+lc->cmdsize);
    }
    if(!matched)return;
    // Restrict the adapter to the actually published NT37705 DCS service.
    CFMutableDictionaryRef (*matching)(const char *)=dlsym(RTLD_DEFAULT,"IOServiceMatching");
    uint32_t (*get)(uint32_t,CFDictionaryRef)=dlsym(RTLD_DEFAULT,"IOServiceGetMatchingService");
    int (*release)(uint32_t)=dlsym(RTLD_DEFAULT,"IOObjectRelease");
    if(!matching||!get||!release)return;
    // pong publishes the NT37705 DCS service; liuqin its KTZ8866 I2C service (drivers/PongPower/LiuqinBacklight.cpp).
    static const char *const panels[]={"NT37705 Visionox / SM8475 DSI0","KTZ8866 LCD / liuqin QUP0 SE1"};
    uint32_t service=0;
    for(size_t i=0;i<sizeof(panels)/sizeof(panels[0]) && !service;i++) {
        CFMutableDictionaryRef dict=matching("IOService");
        CFStringRef name=CFStringCreateWithCString(NULL,panels[i],kCFStringEncodingUTF8);
        const void *key=CFSTR("PongPanel"),*value=name;
        CFDictionaryRef properties=name?CFDictionaryCreate(NULL,&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks):NULL;
        if(name)CFRelease(name);
        if(!dict || !properties){if(dict)CFRelease(dict);if(properties)CFRelease(properties);return;}
        CFDictionarySetValue(dict,CFSTR("IOPropertyMatch"),properties);CFRelease(properties);
        service=get(0,dict); // consumes dict
    }
    if(!service)return;release(service);
    // Same exact 22H374 CoreBrightness UUID and actual Pong panel as below.
    // Its optional telemetry expects DisplayBrightness/NitsPhysical to be a
    // calibration dictionary; the board's native scalar state is not one.
    brightness18_telemetry(h,slide);
    const uintptr_t offset=0x144f5c,entry=(uintptr_t)header+offset;
    const uintptr_t defaults=(uintptr_t)header+0x1bead4;
    static const uint32_t expected[]={0xd10103ff,0xa9037bfd,0x9100c3fd,0xf81f83a0};
    if(!executable_image_range(h,slide,entry,sizeof(expected)) ||
       !executable_image_range(h,slide,defaults,sizeof(brightness18_defaults)) ||
       memcmp((const void *)entry,expected,sizeof(expected)))return;
    memcpy(brightness18_defaults,(const void *)defaults,sizeof(brightness18_defaults));
    if(!(brightness18_defaults[0]>0.0f && brightness18_defaults[0]<brightness18_defaults[1] &&
         brightness18_defaults[1]<brightness18_defaults[2] && brightness18_defaults[2]<100000.0f))return;
    vm_address_t trampoline=0;
    if(vm_allocate(mach_task_self(),&trampoline,vm_page_size,VM_FLAGS_ANYWHERE)!=KERN_SUCCESS)return;
    uint32_t back[]={0x58000050,0xd61f0200,(uint32_t)(entry+16),(uint32_t)((entry+16)>>32)};
    memcpy((void *)trampoline,expected,sizeof(expected));memcpy((void *)(trampoline+16),back,sizeof(back));
    sys_icache_invalidate((void *)trampoline,32);
    if(vm_protect(mach_task_self(),trampoline,vm_page_size,FALSE,VM_PROT_READ|VM_PROT_EXECUTE)!=KERN_SUCCESS) {
        (void)vm_deallocate(mach_task_self(),trampoline,vm_page_size);return;
    }
    const uintptr_t replacement=(uintptr_t)brightness18_slider;
    const uint32_t jump[]={0x58000050,0xd61f0200,(uint32_t)replacement,(uint32_t)(replacement>>32)};
    brightness18_slider_original=(float(*)(void *,float))trampoline;
    if(!install_compositor_code(header,slide,offset,expected,jump,sizeof(expected),"CoreBrightness fallback mapping initialization")) {
        brightness18_slider_original=NULL;(void)vm_deallocate(mach_task_self(),trampoline,vm_page_size);
    }
}

/* This build's generated deviceSupportsDynamicIsland getter calls
 * MGGetBoolAnswer with this exact key. Keep every other answer native: in
 * particular this does not advertise Face ID, telephony or camera hardware.
 * Identity/artwork/home gestures are provided by the ADT, not by this hook.
 */
static bool phone_gestalt_bool(CFStringRef key)
{
    if(key && (CFEqual(key,CFSTR("YlEtTtHlNesRBMal1CqRaA")) ||
               CFEqual(key,CFSTR("DeviceSupportsDynamicIsland"))))return true;
    return phone_gestalt_bool_original(key);
}
static void phone_gestalt_image(const struct mach_header *header,intptr_t slide)
{
    if(!phone_ui_process || phone_gestalt_bool_original || header->magic!=MH_MAGIC_64)return;
    static const uint8_t uuid[16]={0xbe,0xed,0x77,0xde,0x98,0x7a,0x34,0x7e,
                                 0xad,0xa9,0x88,0x63,0x4a,0x6b,0xe5,0x6a};
    const struct mach_header_64 *h=(const void *)header;
    const struct load_command *lc=(const void *)(h+1);
    const char *end=(const char *)lc+h->sizeofcmds;bool matched=false;
    for(uint32_t i=0;i<h->ncmds;i++) {
        if((const char *)lc+sizeof(*lc)>end || lc->cmdsize<sizeof(*lc) ||
           lc->cmdsize>(size_t)(end-(const char *)lc))return;
        if(lc->cmd==LC_UUID && lc->cmdsize==sizeof(struct uuid_command) &&
           !memcmp(((const struct uuid_command *)lc)->uuid,uuid,16))matched=true;
        lc=(const void *)((const char *)lc+lc->cmdsize);
    }
    if(!matched)return;
    char product[64]={0};size_t size=sizeof(product);
    if(sysctlbyname("hw.product",product,&size,NULL,0) || strcmp(product,"iPhone17,1"))return;
    const uintptr_t offset=0xf00,entry=(uintptr_t)header+offset;
    // Four position-independent prologue instructions from MGGetBoolAnswer.
    static const uint32_t expected[]={0xd100c3ff,0xa9014ff4,0xa9027bfd,0x910083fd};
    if(!executable_image_range((const void *)header,slide,entry,sizeof(expected)) ||
       memcmp((const void *)entry,expected,sizeof(expected)))return;
    vm_address_t trampoline=0;
    if(vm_allocate(mach_task_self(),&trampoline,vm_page_size,VM_FLAGS_ANYWHERE)!=KERN_SUCCESS)return;
    uint32_t back[]={0x58000050,0xd61f0200,(uint32_t)(entry+16),(uint32_t)((entry+16)>>32)};
    memcpy((void *)trampoline,expected,16);memcpy((void *)(trampoline+16),back,16);
    sys_icache_invalidate((void *)trampoline,32);
    if(vm_protect(mach_task_self(),trampoline,vm_page_size,FALSE,VM_PROT_READ|VM_PROT_EXECUTE)!=KERN_SUCCESS) {
        (void)vm_deallocate(mach_task_self(),trampoline,vm_page_size);return;
    }
    const uintptr_t replacement=(uintptr_t)phone_gestalt_bool;
    uint32_t jump[]={0x58000050,0xd61f0200,(uint32_t)replacement,(uint32_t)(replacement>>32)};
    phone_gestalt_bool_original=(bool(*)(CFStringRef))trampoline;
    if(!install_compositor_code(header,slide,offset,expected,jump,sizeof(expected),"MobileGestalt Dynamic Island")) {
        phone_gestalt_bool_original=NULL;(void)vm_deallocate(mach_task_self(),trampoline,vm_page_size);
    }
}

/* 22H374 _prepareVisualProviderIfNeeded directly calls this C selector,
 * bypassing the iOS class factory used by 20G81. Adapt that selection point
 * before UIKit computes provider flags/scale, preserving the native result
 * for supported layouts and every screen other than Pong's real panel. */
static Class phone_selected_class(id screen,id info)
{
    Class selected=phone_selector_original(screen,info);
    Class fallback=objc_lookUpClass("_UIStatusBarVisualProvider_Fallback");
    static unsigned decisions;
    if(__atomic_fetch_add(&decisions,1,__ATOMIC_RELAXED)<2)
        fprintf(stderr,"Pong UI18: native provider decision=%s screen=%s\n",
            selected?class_getName(selected):"nil",screen?object_getClassName(screen):"default");
    if((selected && selected!=fallback) || !statusbar_provider)return selected;
    /* UIKit also asks for its default display with nil while UIScreen is
     * being initialized. Calling mainScreen here would recurse into that
     * initialization; use the same Pong-only default as the class factory. */
    if(screen) {
        CGRect bounds=((CGRect(*)(id,SEL))objc_msgSend)(screen,sel_registerName("nativeBounds"));
        double scale=((double(*)(id,SEL))objc_msgSend)(screen,sel_registerName("nativeScale"));
        if(!((bounds.size.width==1080 && bounds.size.height==2412) ||
             (bounds.size.width==2412 && bounds.size.height==1080)) || scale!=3.0)return selected;
    }
    static unsigned reported;
    if(__atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)<3)
        fprintf(stderr,"Pong UI18: Darwin24 selector chose native 1080 phone provider\n");
    return statusbar_provider;
}
static void phone_prepare_provider(id self,SEL selector)
{
    /* A class assigned before the selector was adapted skips the selector
     * entirely in Darwin24. Re-run native discovery only for an unbuilt
     * diagnostic provider; do not replace a live provider or pre-set its
     * scale/overflow flags. Both accessors and the ivar are from this OS's
     * runtime metadata, not a 20G81 offset. */
    Class assigned=((Class(*)(id,SEL))objc_msgSend)(self,sel_registerName("_visualProviderClass"));
    Class fallback=objc_lookUpClass("_UIStatusBarVisualProvider_Fallback");
    id current=object_getIvar(self,phone_provider_ivar);
    if(current && object_getClass(current)==fallback) {
        // Native callers inside UIKit can invoke this entry directly. Tear
        // down an already built diagnostic region before native discovery
        // recomputes scale/overflow flags and constructs the phone provider.
        ((void(*)(id,SEL))objc_msgSend)(self,sel_registerName("resetVisualProvider"));
        object_setIvarWithStrongDefault(self,phone_provider_ivar,nil);
        ((void(*)(id,SEL,Class))objc_msgSend)(self,sel_registerName("_setVisualProviderClass:"),Nil);
    }
    if(assigned==fallback && !object_getIvar(self,phone_provider_ivar)) {
        ((void(*)(id,SEL,Class))objc_msgSend)(self,sel_registerName("_setVisualProviderClass:"),Nil);
    }
    ((void(*)(id,SEL))phone_prepare_original)(self,selector);
}
static void phone_repair_actual_bar(void *context)
{
    id bar=(id)context;
    Class cls=objc_lookUpClass("_UIStatusBar");
    if(phone_prepare_original && phone_provider_ivar && cls &&
       ((BOOL(*)(id,SEL,Class))objc_msgSend)(bar,sel_registerName("isKindOfClass:"),cls)) {
        id current=object_getIvar(bar,phone_provider_ivar);
        if(current && object_getClass(current)==objc_lookUpClass("_UIStatusBarVisualProvider_Fallback")) {
            phone_prepare_provider(bar,sel_registerName("_prepareVisualProviderIfNeeded"));
            ((void(*)(id,SEL))objc_msgSend)(bar,sel_registerName("setNeedsLayout"));
            current=object_getIvar(bar,phone_provider_ivar);
            fprintf(stderr,"Pong UI18: actual status bar rebuilt provider=%s\n",current?object_getClassName(current):"nil");
        }
    }
    ((void(*)(id,SEL))objc_msgSend)(bar,sel_registerName("release"));
}
static void phone_layout_provider(id self,SEL selector)
{
    // A status-bar server window need not belong to UIApplication.windows.
    // Rebuild an early fallback at its first layout, on the actual view,
    // using native teardown and preparation rather than changing its class.
    id current=object_getIvar(self,phone_provider_ivar);
    Class fallback=objc_lookUpClass("_UIStatusBarVisualProvider_Fallback");
    if(current && object_getClass(current)==fallback) {
        SEL reset=sel_registerName("resetVisualProvider");
        ((void(*)(id,SEL))objc_msgSend)(self,reset);
        object_setIvarWithStrongDefault(self,phone_provider_ivar,nil);
        ((void(*)(id,SEL,Class))objc_msgSend)(self,sel_registerName("_setVisualProviderClass:"),Nil);
        ((void(*)(id,SEL))phone_prepare_original)(self,sel_registerName("_prepareVisualProviderIfNeeded"));
        current=object_getIvar(self,phone_provider_ivar);
        fprintf(stderr,"Pong UI18: status layout rebuilt provider=%s\n",current?object_getClassName(current):"nil");
    }
    ((void(*)(id,SEL))phone_layout_original)(self,selector);
}
static void phone_prepare_policy(const struct mach_header *header,intptr_t slide)
{
    if(phone_prepare_original || !phone_selector_installed)return;
    Class cls=objc_lookUpClass("_UIStatusBar");
    Method prepare=cls?class_getInstanceMethod(cls,sel_registerName("_prepareVisualProviderIfNeeded")):NULL;
    Method get=cls?class_getInstanceMethod(cls,sel_registerName("_visualProviderClass")):NULL;
    Method set=cls?class_getInstanceMethod(cls,sel_registerName("_setVisualProviderClass:")):NULL;
    Ivar ivar=cls?class_getInstanceVariable(cls,"_visualProvider"):NULL;
    const char *type=ivar?ivar_getTypeEncoding(ivar):NULL;
    if(!method_abi(prepare,"v",0,"") || !method_abi(get,"#",0,"") ||
       !method_abi(set,"v",1,"#") || !type || type[0]!='@')return;
    // In 22H374 UIKit's own status paths also call the native IMP directly;
    // a method-table replacement alone leaves those cached callers intact.
    // This exact four-instruction prologue contains no PC-relative operand.
    const uintptr_t offset=0x1860f2fa0ULL-0x184f96000ULL;
    const uintptr_t entry=(uintptr_t)header+offset;
    static const uint32_t expected[]={0xd102c3ff,0x6d0623e9,0xa9075ff8,0xa90857f6};
    if(!executable_image_range((const void *)header,slide,entry,sizeof(expected)) ||
       memcmp((const void *)entry,expected,sizeof(expected)))return;
    vm_address_t trampoline=0;
    if(vm_allocate(mach_task_self(),&trampoline,vm_page_size,VM_FLAGS_ANYWHERE)!=KERN_SUCCESS)return;
    uint32_t back[]={0x58000050,0xd61f0200,(uint32_t)(entry+16),(uint32_t)((entry+16)>>32)};
    memcpy((void *)trampoline,expected,16);memcpy((void *)(trampoline+16),back,16);
    sys_icache_invalidate((void *)trampoline,32);
    if(vm_protect(mach_task_self(),trampoline,vm_page_size,FALSE,VM_PROT_READ|VM_PROT_EXECUTE)!=KERN_SUCCESS) {
        (void)vm_deallocate(mach_task_self(),trampoline,vm_page_size);return;
    }
    const uintptr_t replacement=(uintptr_t)phone_prepare_provider;
    uint32_t jump[]={0x58000050,0xd61f0200,(uint32_t)replacement,(uint32_t)(replacement>>32)};
    phone_provider_ivar=ivar;
    phone_prepare_original=(IMP)trampoline;
    if(!install_compositor_code(header,slide,offset,expected,jump,sizeof(expected),"phone provider prepare entry")) {
        phone_prepare_original=NULL;(void)vm_deallocate(mach_task_self(),trampoline,vm_page_size);return;
    }
    method_setImplementation(prepare,(IMP)phone_prepare_provider);
    SEL layout=sel_registerName("layoutSubviews"),reset=sel_registerName("resetVisualProvider");
    Method lm=class_getInstanceMethod(cls,layout),rm=class_getInstanceMethod(cls,reset);
    if(method_abi(lm,"v",0,"") && method_abi(rm,"v",0,"")) {
        phone_layout_original=method_getImplementation(lm);
        if(!class_addMethod(cls,layout,(IMP)phone_layout_provider,method_getTypeEncoding(lm)))
            method_setImplementation(lm,(IMP)phone_layout_provider);
    }
}

/* A status view may be built by UIKit/SpringBoard +load before the injected
 * runtime's constructor. Factory hooks cannot change that existing object.
 * On the main queue, rebuild only a real fallback provider using 22H374's
 * native region teardown, strong ivar ownership and initialization path.
 * Native scale/reference/overflow flags are computed by UIKit again.
 */
static void phone_repair_view(id view,unsigned depth,unsigned *remaining)
{
    if(!view || !depth || !*remaining)return;
    --*remaining;
    stui_repair_bar(view);
    Class bar=objc_lookUpClass("_UIStatusBar");
    if(bar && ((BOOL(*)(id,SEL,Class))objc_msgSend)(view,sel_registerName("isKindOfClass:"),bar) &&
       phone_prepare_original && phone_provider_ivar) {
        id current=object_getIvar(view,phone_provider_ivar);
        Class fallback=objc_lookUpClass("_UIStatusBarVisualProvider_Fallback");
        if(current && object_getClass(current)==fallback) {
            SEL reset=sel_registerName("resetVisualProvider"),prepare=sel_registerName("_prepareVisualProviderIfNeeded");
            Method teardown=class_getInstanceMethod(bar,reset);
            if(method_abi(teardown,"v",0,"")) {
                ((void(*)(id,SEL))objc_msgSend)(view,reset);
                object_setIvarWithStrongDefault(view,phone_provider_ivar,nil);
                ((void(*)(id,SEL,Class))objc_msgSend)(view,sel_registerName("_setVisualProviderClass:"),Nil);
                ((void(*)(id,SEL))phone_prepare_original)(view,prepare);
                ((void(*)(id,SEL))objc_msgSend)(view,sel_registerName("setNeedsLayout"));
                id installed=object_getIvar(view,phone_provider_ivar);
                fprintf(stderr,"Pong UI18: existing status provider rebuilt %s -> %s\n",
                    class_getName(fallback),installed?object_getClassName(installed):"nil");
            }
        }
    }
    id children=((id(*)(id,SEL))objc_msgSend)(view,sel_registerName("subviews"));
    if(!children)return;
    CFIndex count=CFArrayGetCount((CFArrayRef)children);
    for(CFIndex i=0;i<count && *remaining;i++)
        phone_repair_view((id)CFArrayGetValueAtIndex((CFArrayRef)children,i),depth-1,remaining);
}
static void phone_repair_existing(void *unused)
{
    (void)unused;
    if(!phone_ui_process || !phone_selector_installed)return;
    Class cls=objc_lookUpClass("UIApplication");
    id app=cls?((id(*)(id,SEL))objc_msgSend)((id)cls,sel_registerName("sharedApplication")):nil;
    id windows=app?((id(*)(id,SEL))objc_msgSend)(app,sel_registerName("windows")):nil;
    if(!windows)return;
    unsigned remaining=2048;CFIndex count=CFArrayGetCount((CFArrayRef)windows);
    for(CFIndex i=0;i<count && remaining;i++)
        phone_repair_view((id)CFArrayGetValueAtIndex((CFArrayRef)windows,i),16,&remaining);
}
static void phone_selector_image(const struct mach_header *header,intptr_t slide)
{
    static const struct mach_header *uikit;
    static intptr_t uikit_slide;
    static bool attempted;
    if(!phone_ui_process || phone_selector_installed || attempted || header->magic!=MH_MAGIC_64)return;
    static const uint8_t uuid[16]={0x15,0x0b,0x91,0xd9,0xf3,0x7e,0x35,0x9f,
                                 0xad,0x9d,0x95,0x26,0xa4,0x3b,0x81,0xaa};
    const struct mach_header_64 *h=(const void *)header;
    const struct load_command *lc=(const void *)(h+1);
    const char *end=(const char *)lc+h->sizeofcmds;
    for(uint32_t i=0;i<h->ncmds;i++) {
        if((const char *)lc+sizeof(*lc)>end || lc->cmdsize<sizeof(*lc) ||
           lc->cmdsize>(size_t)(end-(const char *)lc))return;
        if(lc->cmd==LC_UUID && lc->cmdsize==sizeof(struct uuid_command) &&
           !memcmp(((const struct uuid_command *)lc)->uuid,uuid,16)){uikit=header;uikit_slide=slide;}
        lc=(const void *)((const char *)lc+lc->cmdsize);
    }
    if(!uikit || !statusbar_provider)return;
    attempted=true;
    const uintptr_t offset=0x1860cbb90ULL-0x184f96000ULL;
    const uintptr_t entry=(uintptr_t)uikit+offset;
    // These four instructions only adjust SP/save registers; no PC-relative
    // operand is relocated. The rest of the original selector runs unchanged.
    static const uint32_t expected[]={0xd10443ff,0x6d0a23e9,0xa90b6ffc,0xa90c67fa};
    if(!executable_image_range((const void *)uikit,uikit_slide,entry,sizeof(expected)) ||
       memcmp((const void *)entry,expected,sizeof(expected)))return;
    vm_address_t trampoline=0;
    if(vm_allocate(mach_task_self(),&trampoline,vm_page_size,VM_FLAGS_ANYWHERE)!=KERN_SUCCESS)return;
    uint32_t back[]={0x58000050,0xd61f0200,(uint32_t)(entry+16),(uint32_t)((entry+16)>>32)};
    memcpy((void *)trampoline,expected,16);memcpy((void *)(trampoline+16),back,16);
    sys_icache_invalidate((void *)trampoline,32);
    if(vm_protect(mach_task_self(),trampoline,vm_page_size,FALSE,VM_PROT_READ|VM_PROT_EXECUTE)!=KERN_SUCCESS){
        (void)vm_deallocate(mach_task_self(),trampoline,vm_page_size);return;
    }
    const uintptr_t replacement=(uintptr_t)phone_selected_class;
    uint32_t jump[]={0x58000050,0xd61f0200,(uint32_t)replacement,(uint32_t)(replacement>>32)};
    phone_selector_original=(Class(*)(id,id))trampoline;
    phone_selector_installed=install_compositor_code(uikit,uikit_slide,offset,
        expected,jump,sizeof(expected),"phone provider selector");
    if(!phone_selector_installed){phone_selector_original=NULL;(void)vm_deallocate(mach_task_self(),trampoline,vm_page_size);}
    else phone_prepare_policy(uikit,uikit_slide);
}

/* Darwin24's system status bar moved out of UIKitCore. It has distinct
 * STUI classes and a 368-byte DynamicSplit provider, not the 240-byte UIKit
 * one. Select and initialize that native implementation; never mix objects,
 * copy a 20G81 offset or replace a small fallback object's isa. */
static Class stui_provider;
static Ivar stui_provider_ivar;
static IMP stui_select_original,stui_prepare_original,stui_layout_original;
static Class stui_selected_class(id screen,id info)
{
    if(stui_provider) {
        bool pong=!screen;
        if(screen) {
            CGRect bounds=((CGRect(*)(id,SEL))objc_msgSend)(screen,sel_registerName("nativeBounds"));
            double scale=((double(*)(id,SEL))objc_msgSend)(screen,sel_registerName("nativeScale"));
            pong=((bounds.size.width==1080 && bounds.size.height==2412) ||
                  (bounds.size.width==2412 && bounds.size.height==1080)) && scale==3.0;
        }
        if(pong) {
            static unsigned reported;
            if(__atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)<3)
                fprintf(stderr,"Pong UI18: SystemStatusUI selected native Pong clock/battery layout\n");
            return stui_provider;
        }
    }
    return ((Class(*)(id,id))stui_select_original)(screen,info);
}
static void stui_prepare_provider(id self,SEL selector)
{
    Class fallback=objc_lookUpClass("STUIStatusBarVisualProvider_Fallback");
    id current=object_getIvar(self,stui_provider_ivar);
    Class assigned=((Class(*)(id,SEL))objc_msgSend)(self,sel_registerName("_visualProviderClass"));
    if(current && object_getClass(current)==fallback) {
        ((void(*)(id,SEL))objc_msgSend)(self,sel_registerName("resetVisualProvider"));
        object_setIvarWithStrongDefault(self,stui_provider_ivar,nil);
        ((void(*)(id,SEL,Class))objc_msgSend)(self,sel_registerName("_setVisualProviderClass:"),Nil);
    } else if(!current && assigned==fallback) {
        ((void(*)(id,SEL,Class))objc_msgSend)(self,sel_registerName("_setVisualProviderClass:"),Nil);
    }
    ((void(*)(id,SEL))stui_prepare_original)(self,selector);
}
static void stui_repair_bar(id bar)
{
    if(!stui_prepare_original || !stui_provider_ivar)return;
    Class cls=objc_lookUpClass("STUIStatusBar");
    if(!cls || !((BOOL(*)(id,SEL,Class))objc_msgSend)(bar,sel_registerName("isKindOfClass:"),cls))return;
    id current=object_getIvar(bar,stui_provider_ivar);
    if(current && object_getClass(current)==objc_lookUpClass("STUIStatusBarVisualProvider_Fallback")) {
        stui_prepare_provider(bar,sel_registerName("_prepareVisualProviderIfNeeded"));
        ((void(*)(id,SEL))objc_msgSend)(bar,sel_registerName("setNeedsLayout"));
    }
}
static void stui_layout_provider(id self,SEL selector)
{
    stui_repair_bar(self);
    ((void(*)(id,SEL))stui_layout_original)(self,selector);
}
static bool stui_install_entry(const struct mach_header *h,intptr_t slide,uintptr_t offset,
    const uint32_t expected[4],IMP replacement,IMP *saved,const char *name)
{
    const uintptr_t entry=(uintptr_t)h+offset;
    if(!executable_image_range((const void *)h,slide,entry,16) || memcmp((const void *)entry,expected,16))return false;
    vm_address_t code=0;
    if(vm_allocate(mach_task_self(),&code,vm_page_size,VM_FLAGS_ANYWHERE)!=KERN_SUCCESS)return false;
    uint32_t back[]={0x58000050,0xd61f0200,(uint32_t)(entry+16),(uint32_t)((entry+16)>>32)};
    memcpy((void *)code,expected,16);memcpy((void *)(code+16),back,16);
    sys_icache_invalidate((void *)code,32);
    if(vm_protect(mach_task_self(),code,vm_page_size,FALSE,VM_PROT_READ|VM_PROT_EXECUTE)!=KERN_SUCCESS) {
        (void)vm_deallocate(mach_task_self(),code,vm_page_size);return false;
    }
    const uintptr_t target=(uintptr_t)replacement;
    uint32_t jump[]={0x58000050,0xd61f0200,(uint32_t)target,(uint32_t)(target>>32)};
    *saved=(IMP)code;
    if(install_compositor_code(h,slide,offset,expected,jump,16,name))return true;
    *saved=NULL;(void)vm_deallocate(mach_task_self(),code,vm_page_size);return false;
}
static void stui_phone_image(const struct mach_header *header,intptr_t slide)
{
    if(!phone_ui_process || stui_select_original || header->magic!=MH_MAGIC_64)return;
    static const uint8_t uuid[]={0x0e,0x5c,0x36,0xcc,0x88,0x46,0x36,0x1c,
                                0x85,0x8b,0xba,0x51,0x0f,0xf8,0xdc,0x0d};
    const struct mach_header_64 *h=(const void *)header;
    const struct load_command *lc=(const void *)(h+1);
    const char *end=(const char *)lc+h->sizeofcmds;bool matched=false;
    for(uint32_t i=0;i<h->ncmds;i++) {
        if((const char *)lc+sizeof(*lc)>end || lc->cmdsize<sizeof(*lc) || lc->cmdsize>(size_t)(end-(const char *)lc))return;
        if(lc->cmd==LC_UUID && lc->cmdsize==sizeof(struct uuid_command))
            matched=!memcmp(((const struct uuid_command *)lc)->uuid,uuid,16);
        lc=(const void *)((const char *)lc+lc->cmdsize);
    }
    if(!matched)return;
    Class cls=objc_lookUpClass("STUIStatusBar"),base=objc_lookUpClass("STUIStatusBarVisualProvider_DynamicSplitMedium");
    Method prepare=cls?class_getInstanceMethod(cls,sel_registerName("_prepareVisualProviderIfNeeded")):NULL;
    Method reset=cls?class_getInstanceMethod(cls,sel_registerName("resetVisualProvider")):NULL;
    Method set=cls?class_getInstanceMethod(cls,sel_registerName("_setVisualProviderClass:")):NULL;
    Ivar ivar=cls?class_getInstanceVariable(cls,"_visualProvider"):NULL;
    if(!base || !method_abi(prepare,"v",0,"") || !method_abi(reset,"v",0,"") ||
       !method_abi(set,"v",1,"#") || !ivar || ivar_getTypeEncoding(ivar)[0]!='@')return;
    Class provider=objc_allocateClassPair(base,"PongSystemStatus18Phone1080",0);
    if(!provider)return;
    if(!class_addMethod(object_getClass((id)provider),sel_registerName("referenceScreenScale"),(IMP)phone_reference_scale,"d16@0:8")) {
        objc_disposeClassPair(provider);return;
    }
    objc_registerClassPair(provider);stui_provider=provider;stui_provider_ivar=ivar;
    // The matched four-instruction prologues only save SP/registers.
    static const uint32_t select_code[]={0xd102c3ff,0x6d0523e9,0xa90667fa,0xa9075ff8};
    if(!stui_install_entry(header,slide,0x1d1d5ef68ULL-0x1d1d5d000ULL,select_code,
        (IMP)stui_selected_class,&stui_select_original,"SystemStatusUI provider selector"))return;
    static const uint32_t prepare_code[]={0xd102c3ff,0x6d0623e9,0xa9075ff8,0xa90857f6};
    if(stui_install_entry(header,slide,0x1d1d61eb8ULL-0x1d1d5d000ULL,prepare_code,
        (IMP)stui_prepare_provider,&stui_prepare_original,"SystemStatusUI provider prepare")) {
        method_setImplementation(prepare,(IMP)stui_prepare_provider);
        SEL layout=sel_registerName("layoutSubviews");Method lm=class_getInstanceMethod(cls,layout);
        if(method_abi(lm,"v",0,"")) {
            stui_layout_original=method_getImplementation(lm);
            if(!class_addMethod(cls,layout,(IMP)stui_layout_provider,method_getTypeEncoding(lm)))
                method_setImplementation(lm,(IMP)stui_layout_provider);
        }
    }
    Class fallback=objc_lookUpClass("STUIStatusBarFallbackItem");
    Method diagnostic=fallback?class_getInstanceMethod(fallback,sel_registerName("canEnableDisplayItem:fromData:")):NULL;
    if(method_abi(diagnostic,"Bc",2,"@@"))method_setImplementation(diagnostic,(IMP)phone_diagnostic_item_enabled);
}

static bool boot_option(const char *key)
{
    char args[2048];size_t size=sizeof(args)-1;
    if(sysctlbyname("kern.bootargs",args,&size,NULL,0))return false;
    args[size<sizeof(args)?size:sizeof(args)-1]='\0';
    const size_t length=strlen(key);
    for(const char *p=args;(p=strstr(p,key));p+=length) {
        if((p==args || p[-1]==' ' || p[-1]=='\t') &&
           (p[length]=='\0' || p[length]==' ' || p[length]=='\t'))return true;
    }
    return false;
}

/* 22H374 QuartzCore, UUID FAF7D7EA-18F0-3C2D-816C-AC56D16C40A3.
 * Its AccelServer::render_update calls renderer(), and on nullptr branches
 * to Server::render_update -> sw_renderer() -> the original SWContext.
 * Replace the method body before the constructor's direct call, as on iOS16.
 * This selects a real software backend; no Metal device is fabricated.
 * Match this image's UUID and entry instructions, never a 20G81 address.
 */
static void compositor_image(const struct mach_header *header,intptr_t slide)
{
    metal_gmem_image(header,slide);
    metal_iosurface_sync_policy();
    phone_gestalt_image(header,slide);
    phone_presentation();
    phone_selector_image(header,slide);
    stui_phone_image(header,slide);
    wallpaper_resource_policy();
    container_persona_policy();
    if(phone_ui_process)keyboard_touch_policy();
    keyboard_traits_policy();
    springboard_platform_policy();
    springboard_setup_policy();
    launchservices_directories();
    installd_directory();
    pluginkit_directory();
    if((!software_composition && !scanout_format) || ((!software_composition || renderer_installed) && format_installed) || header->magic!=MH_MAGIC_64)return;
    const struct mach_header_64 *h=(const struct mach_header_64 *)header;
    static const unsigned char expected_uuid[16]={
        0xfa,0xf7,0xd7,0xea,0x18,0xf0,0x3c,0x2d,0x81,0x6c,0xac,0x56,0xd1,0x6c,0x40,0xa3};
    const struct load_command *lc=(const void *)(h+1);
    const char *end=(const char *)lc+h->sizeofcmds;
    bool matched=false;
    for(uint32_t i=0;i<h->ncmds;i++) {
        if((const char *)lc+sizeof(*lc)>end || lc->cmdsize<sizeof(*lc) ||
           lc->cmdsize>(size_t)(end-(const char *)lc))return;
        if(lc->cmd==LC_UUID && lc->cmdsize==sizeof(struct uuid_command))
            matched=memcmp(((const struct uuid_command *)lc)->uuid,expected_uuid,16)==0;
        lc=(const void *)((const char *)lc+lc->cmdsize);
    }
    if(!matched)return;
    static const uint32_t expected[]={0xa9be4ff4,0xa9017bfd};
    static const uint32_t cpu_renderer[]={0xd2800000,0xd65f03c0}; /* return nullptr */
    if(software_composition && !renderer_installed)renderer_installed=install_compositor_code(header,slide,
        0x184393468ULL-0x184339000ULL,expected,cpu_renderer,sizeof(expected),"stock CPU compositor");
    /* The 18.x IOMFBDisplay format method branches to this implementation.
     * Match its own prologue, not the four-byte thunk or 20G81 vtable.
     * MiniIOMFB's CPU backend consumes uncompressed eight-bit BGRA only. */
    static const uint32_t format_expected[]={0xa9bd57f6,0xa9014ff4,0xa9027bfd};
    static const uint32_t bgra_format[]={0x528a4820,0x72a848e0,0xd65f03c0};
    if(!format_installed)format_installed=install_compositor_code(header,slide,
        0x184396060ULL-0x184339000ULL,format_expected,bgra_format,sizeof(format_expected),"software scanout BGRA");
}

static id singleton(const char *name)
{
    Class cls=objc_lookUpClass(name);SEL selector=sel_registerName("sharedInstance");
    return method_abi(cls?class_getClassMethod(cls,selector):NULL,"@",0,"")?
        ((id(*)(id,SEL))objc_msgSend)((id)cls,selector):nil;
}

static void wake_home(void *unused)
{
    (void)unused;
    id screen=((id(*)(id,SEL))objc_msgSend)((id)objc_lookUpClass("UIScreen"),sel_registerName("mainScreen"));
    if(screen) {
        CGRect native=((CGRect(*)(id,SEL))objc_msgSend)(screen,sel_registerName("nativeBounds"));
        CGRect logical=((CGRect(*)(id,SEL))objc_msgSend)(screen,sel_registerName("bounds"));
        double scale=((double(*)(id,SEL))objc_msgSend)(screen,sel_registerName("scale"));
        double nativeScale=((double(*)(id,SEL))objc_msgSend)(screen,sel_registerName("nativeScale"));
        fprintf(stderr,"Pong UI18: screen native=%.0fx%.0f logical=%.2fx%.2f scale=%.2f nativeScale=%.2f\n",
            native.size.width,native.size.height,logical.size.width,logical.size.height,scale,nativeScale);
    }
    id backlight=singleton("SBBacklightController"),lock=singleton("SBLockScreenManager");
    SEL hold=sel_registerName("preventIdleSleepForNumberOfSeconds:");
    if(backlight && method_abi(class_getInstanceMethod(object_getClass(backlight),hold),"v",1,"f"))
        ((void(*)(id,SEL,float))objc_msgSend)(backlight,hold,300.0f);
    SEL wake=sel_registerName("turnOnScreenFullyWithBacklightSource:");
    if(backlight && method_abi(class_getInstanceMethod(object_getClass(backlight),wake),"v",1,"q"))
        ((void(*)(id,SEL,long long))objc_msgSend)(backlight,wake,0);
    SEL locked=sel_registerName("isUILocked"),unlock=sel_registerName("unlockUIFromSource:withOptions:");
    if(lock && method_abi(class_getInstanceMethod(object_getClass(lock),locked),"Bc",0,"") &&
       ((BOOL(*)(id,SEL))objc_msgSend)(lock,locked) &&
       method_abi(class_getInstanceMethod(object_getClass(lock),unlock),"Bc",2,"i@")) {
        BOOL accepted=((BOOL(*)(id,SEL,int,id))objc_msgSend)(lock,unlock,24,nil);
        fprintf(stderr,"Pong UI18: native home request accepted=%d\n",accepted);
    }
    fprintf(stderr,"Pong UI18: main queue wake completed backlight=%d lockscreen=%d\n",backlight!=nil,lock!=nil);
}

static bool own_directory(const char *path)
{
    if(mkdir(path,0700) && errno!=EEXIST)return false;
    struct stat st;
    return lstat(path,&st)==0 && S_ISDIR(st.st_mode) && st.st_uid==geteuid();
}

static id installation_library(id self,SEL selector)
{ (void)self;(void)selector;return (id)installd_library; }

static id plugin_state_container(id self,SEL selector)
{ (void)self;(void)selector;return (id)pluginkit_container; }

/* The services20 exception stack ends at 22H374's
 * -[PKDAnnotationStore containerURL] + 0xd8: its class-10 com.apple.pkd
 * query fails with error 52. Give this daemon's annotation store a real
 * directory on Data. Keep the stock database filename, serialization,
 * extension discovery and app container/security providers unchanged.
 * A system or mobile instance uses its own UID-owned home, never another
 * user's container. An unavailable directory retains the native failure.
 */
static void pluginkit_directory(void)
{
    if(!pluginkit_process || pluginkit_directory_attempted)return;
    const uid_t uid=geteuid();
    if(uid!=0 && uid!=501)return;
    Class cls=objc_lookUpClass("PKDAnnotationStore");
    Method method=cls?class_getInstanceMethod(cls,sel_registerName("containerURL")):NULL;
    if(!method_abi(method,"@",0,""))return;
    pluginkit_directory_attempted=true;
    const char *home=uid==0?"/private/var/root/Library":"/private/var/mobile/Library";
    char parent[128],path[160];
    snprintf(parent,sizeof(parent),"%s/Pong",home);
    snprintf(path,sizeof(path),"%s/PlugInKit",parent);
    if(!own_directory(home) || !own_directory(parent) || !own_directory(path)) {
        fprintf(stderr,"Pong PK18: annotation directory unavailable uid=%u errno=%d\n",uid,errno);
        return;
    }
    pluginkit_container=CFURLCreateFromFileSystemRepresentation(NULL,
        (const UInt8 *)path,strlen(path),true);
    if(!pluginkit_container)return;
    method_setImplementation(method,(IMP)plugin_state_container);
    fprintf(stderr,"Pong PK18: native annotations use %s uid=%u\n",path,uid);
}

/* 22H374 InstalledContentLibrary's daemonUserDataLibraryDirectory queries
 * class-10 com.apple.installd with a persona, and fatally terminates when
 * the query fails. Use the actual _installd home from this build's passwd
 * on our single-user Data. Its original currentUserDataDirectory and
 * currentUserCachesDirectory append MobileInstallation and Caches to this
 * NSURL. Keep all installation, signature and app-container operations.
 * Resolve the Objective-C method at runtime; never write private ivars or
 * reuse the iOS16 framework's addresses.
 */
static void installd_directory(void)
{
    if(!installd_process || installd_directory_installed || geteuid()!=33)return;
    Class cls=objc_lookUpClass("MIDaemonConfiguration");
    Method method=cls?class_getInstanceMethod(cls,
        sel_registerName("daemonUserDataLibraryDirectory")):NULL;
    if(!method_abi(method,"@",0,""))return;
    const char *dirs[]={"/private/var/installd","/private/var/installd/Library",
        "/private/var/installd/Library/MobileInstallation",
        "/private/var/installd/Library/Caches"};
    for(unsigned i=0;i<sizeof(dirs)/sizeof(dirs[0]);i++) {
        if(!own_directory(dirs[i])) {
            fprintf(stderr,"Pong MI18: daemon directory unavailable %s errno=%d\n",dirs[i],errno);
            return;
        }
    }
    installd_library=CFURLCreateFromFileSystemRepresentation(NULL,
        (const UInt8 *)dirs[1],strlen(dirs[1]),true);
    if(!installd_library)return;
    method_setImplementation(method,(IMP)installation_library);
    installd_directory_installed=true;
    fprintf(stderr,"Pong MI18: native installd uses writable _installd Library\n");
}

static id ls_directory(id self,SEL selector)
{
    (void)self;
    if(selector==sel_registerName("systemContainerBaseURL"))return (id)ls_base;
    if(selector==sel_registerName("systemContainerURL"))return (id)ls_system;
    if(selector==sel_registerName("systemGroupContainerURL"))return (id)ls_shared;
    return (id)ls_user;
}

/* 22H374 databaseContainerURL selects userContainerURL for an ordinary lsd.
 * LS_DATABASE_DIR covers only __LSDefaultsBaseSystemContainerURL, so it
 * cannot avoid userContainerURL's class-10 persona query -> abort path.
 * Apply the port's single-user storage policy to this server's own state,
 * preserving the original database/schema, app containers and XPC methods.
 * These are real directories, not successful replies from a fake MCM daemon.
 */
static void launchservices_directories(void)
{
    if(!launchservices_process || launchservices_installed || geteuid()!=501)return;
    Class cls=objc_lookUpClass("_LSDefaults");
    const char *names[]={"systemContainerBaseURL","systemContainerURL",
        "userContainerURL","systemGroupContainerURL"};
    Method methods[4];
    for(unsigned i=0;i<4;i++) {
        methods[i]=cls?class_getInstanceMethod(cls,sel_registerName(names[i])):NULL;
        if(!method_abi(methods[i],"@",0,""))return;
    }
    const char *dirs[]={
        "/private/var/mobile/Library/Pong",
        "/private/var/mobile/Library/Pong/LaunchServices",
        "/private/var/mobile/Library/Pong/LaunchServices/Library",
        "/private/var/mobile/Library/Pong/LaunchServices/Library/Caches",
        "/private/var/mobile/Library/Pong/LaunchServices/User",
        "/private/var/mobile/Library/Pong/LaunchServices/User/Library",
        "/private/var/mobile/Library/Pong/LaunchServices/User/Library/Caches",
        "/private/var/mobile/Library/Pong/LaunchServices/Shared",
        "/private/var/mobile/Library/Pong/LaunchServices/Shared/Library",
        "/private/var/mobile/Library/Pong/LaunchServices/Shared/Library/Caches"
    };
    for(unsigned i=0;i<sizeof(dirs)/sizeof(dirs[0]);i++) {
        if(!own_directory(dirs[i])) {
            fprintf(stderr,"Pong LS18: writable directory unavailable %s errno=%d\n",dirs[i],errno);
            return;
        }
    }
    const char *paths[]={dirs[1],dirs[3],dirs[6],dirs[9]};
    CFURLRef urls[4]={0};
    for(unsigned i=0;i<4;i++) {
        urls[i]=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)paths[i],strlen(paths[i]),true);
        if(!urls[i]) {
            for(unsigned j=0;j<i;j++)CFRelease(urls[j]);
            return;
        }
    }
    ls_base=urls[0];ls_system=urls[1];ls_user=urls[2];ls_shared=urls[3];
    for(unsigned i=0;i<4;i++)method_setImplementation(methods[i],(IMP)ls_directory);
    launchservices_installed=true;
    fprintf(stderr,"Pong LS18: native lsd database uses writable single-user paths\n");
}

/* Keep the real fatal signal. Retain bounded frames because ReportCrash's
 * osanalytics backend is absent in this port; never resume after SIGABRT. */
static void lsd_abort(int number,siginfo_t *info,void *saved)
{
    (void)info;
    ucontext_t *context=saved;
    char line[160];uint64_t fp=0;
    if(context && context->uc_mcontext) {
        int n=snprintf(line,sizeof(line),"Pong LS18: fatal signal=%d pc=%llx lr=%llx\n",
            number,(unsigned long long)context->uc_mcontext->__ss.__pc,
            (unsigned long long)context->uc_mcontext->__ss.__lr);
        if(n>0)(void)write(2,line,(size_t)n<sizeof(line)?(size_t)n:sizeof(line)-1);
        fp=context->uc_mcontext->__ss.__fp;
    }
    for(unsigned i=0;i<12 && fp>=0x100000000ULL && !(fp&15);i++) {
        uint64_t frame[2];vm_size_t size=0;
        if(vm_read_overwrite(mach_task_self(),(vm_address_t)fp,sizeof(frame),
            (vm_address_t)frame,&size)!=KERN_SUCCESS || size!=sizeof(frame))break;
        int n=snprintf(line,sizeof(line),"Pong LS18: fatal frame[%u]=%llx\n",i,(unsigned long long)frame[1]);
        if(n>0)(void)write(2,line,(size_t)n<sizeof(line)?(size_t)n:sizeof(line)-1);
        if(frame[0]<=fp || frame[0]-fp>0x100000)break;
        fp=frame[0];
    }
    signal(number,SIG_DFL);raise(number);
}


/* Preserve the actual PosterBoard fatal signal and a small persistent stack.
 * The restored catalog and eligibility policy are the functional changes;
 * this retains a usable cause if the native 22H374 renderer still rejects it.
 */
static int poster_log=-1;
static bool poster_directory_installed;
static CFURLRef poster_data_root,poster_legacy_root;
static IMP poster_base_original,poster_store_original;
static IMP poster_database_original;
static IMP poster_resource_original,poster_resource_tree_original,poster_resource_update_original;

/* The Pong Data volume is ordinary unencrypted APFS. Its real inode class
 * is 0 and it does not advertise MNT_CPROTECT. It cannot persist a class-D
 * encryption policy. Adapt PosterBoard's expected attributes to that volume
 * capability instead of claiming a successful protection class transition.
 * Reachability, POSIX access, directory checks and SQLite validation still
 * run in the original 22H374 methods. Encrypted volumes are untouched. */
static bool poster_unprotected_data(id url)
{
    UInt8 path[1024];
    if(!url || !CFURLGetFileSystemRepresentation((CFURLRef)url,true,path,sizeof(path)))return false;
    const char *p=(const char *)path;
    const char *roots[]={"/private/var/mobile/Library/Application Support/PRBPosterExtensionDataStore",
        "/var/mobile/Library/Application Support/PRBPosterExtensionDataStore",
        "/private/var/mobile/Library/Pong/PosterBoard", "/var/mobile/Library/Pong/PosterBoard"};
    bool scoped=false;
    for(unsigned i=0;i<sizeof(roots)/sizeof(roots[0]);i++) {
        size_t n=strlen(roots[i]);
        if(!strncmp(p,roots[i],n) && (!p[n] || p[n]=='/'))scoped=true;
    }
    struct stat st;struct statfs fs;
    if(!scoped || lstat(p,&st) || S_ISLNK(st.st_mode) || st.st_uid!=geteuid() ||
       statfs(p,&fs) || strcmp(fs.f_fstypename,"apfs") ||
       (strcmp(fs.f_mntonname,"/private/var") && strcmp(fs.f_mntonname,"/var")))return false;
    // Darwin24 bsd/sys/mount.h: MNT_CPROTECT = 0x00000080.
    return !(fs.f_flags&0x00000080u);
}
static CFMutableDictionaryRef poster_volume_resources(id url,id resources)
{
    const CFStringRef *key=dlsym(RTLD_DEFAULT,"NSURLFileProtectionKey");
    if(!resources || CFGetTypeID((CFTypeRef)resources)!=CFDictionaryGetTypeID() ||
       !key || !*key || !CFDictionaryContainsKey((CFDictionaryRef)resources,*key) ||
       !poster_unprotected_data(url))return NULL;
    CFMutableDictionaryRef actual=CFDictionaryCreateMutableCopy(NULL,0,(CFDictionaryRef)resources);
    if(actual)CFDictionaryRemoveValue(actual,*key);
    static unsigned reported;
    if(actual && __atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)<3)
        fprintf(stderr,"Pong Poster18: native resource validation uses unencrypted Data capabilities\n");
    return actual;
}
static BOOL poster_resource_values(id self,SEL selector,id values,id *error)
{
    CFMutableDictionaryRef actual=poster_volume_resources(self,values);
    BOOL result=((BOOL(*)(id,SEL,id,id *))poster_resource_original)(self,selector,actual?(id)actual:values,error);
    if(actual)CFRelease(actual);
    return result;
}
static BOOL poster_resource_tree(id self,SEL selector,id values,id *nonconforming,id *error)
{
    CFMutableDictionaryRef actual=poster_volume_resources(self,values);
    BOOL result=((BOOL(*)(id,SEL,id,id *,id *))poster_resource_tree_original)(self,selector,actual?(id)actual:values,nonconforming,error);
    if(actual)CFRelease(actual);
    return result;
}
static BOOL poster_resource_update(id self,SEL selector,id values,id *error)
{
    CFMutableDictionaryRef actual=poster_volume_resources(self,values);
    BOOL result=((BOOL(*)(id,SEL,id,id *))poster_resource_update_original)(self,selector,actual?(id)actual:values,error);
    if(actual)CFRelease(actual);
    return result;
}
static void poster_volume_policy(void)
{
    if(poster_resource_original)return;
    Class cls=objc_lookUpClass("NSURL");
    Method single=cls?class_getInstanceMethod(cls,sel_registerName("pbf_URLIsReachableAndConformToResourceValues:error:")):NULL;
    Method tree=cls?class_getInstanceMethod(cls,sel_registerName("pbf_recursivelyValidateContentsAreReachableAndConformToResourceValues:URLsNotConformingToAttributes:error:")):NULL;
    Method update=cls?class_getInstanceMethod(cls,sel_registerName("pbf_recursivelyUpdateResourceValues:error:")):NULL;
    if(!method_abi(single,"Bc",2,"@^") || !method_abi(tree,"Bc",3,"@^^") || !method_abi(update,"Bc",2,"@^"))return;
    poster_resource_original=method_setImplementation(single,(IMP)poster_resource_values);
    poster_resource_tree_original=method_setImplementation(tree,(IMP)poster_resource_tree);
    poster_resource_update_original=method_setImplementation(update,(IMP)poster_resource_update);
}

/* The restore can leave a current-version directory without its database.
 * 22H374's option 1 validates/opens an existing database and does not create
 * it. Its native option 8 path opens SQLite read/write/create and runs the
 * matching schema setup. Use that path only for an absent Poster database
 * below a real mobile-owned Data directory; preserve every existing store.
 */
static id poster_database(id self,SEL selector,id url,unsigned long long options,id *error)
{
    UInt8 path[1024];
    if(options==1 && url && CFURLGetFileSystemRepresentation((CFURLRef)url,true,path,sizeof(path))) {
        const char *p=(const char *)path;
        const char *native="/private/var/mobile/Library/Application Support/PRBPosterExtensionDataStore/";
        const char *port="/private/var/mobile/Library/Pong/PosterBoard/";
        const char *native_alias="/var/mobile/Library/Application Support/PRBPosterExtensionDataStore/";
        const char *port_alias="/var/mobile/Library/Pong/PosterBoard/";
        bool own_path=!strncmp(p,native,strlen(native)) || !strncmp(p,port,strlen(port)) ||
            !strncmp(p,native_alias,strlen(native_alias)) || !strncmp(p,port_alias,strlen(port_alias));
        struct stat st;
        if(own_path && lstat(p,&st)!=0 && errno==ENOENT) {
            char parent[sizeof(path)];strlcpy(parent,p,sizeof(parent));
            char *slash=strrchr(parent,'/');if(slash)*slash=0;
            if(slash && lstat(parent,&st)==0 && S_ISDIR(st.st_mode) && st.st_uid==geteuid()) {
                options|=8;
                fprintf(stderr,"Pong Poster18: initialize absent database with native schema %s\n",p);
            }
        }
    }
    id result=((id(*)(id,SEL,id,unsigned long long,id *))poster_database_original)(self,selector,url,options,error);
    if(!result) {
        id text=error && *error?((id(*)(id,SEL))objc_msgSend)(*error,sel_registerName("description")):nil;
        char detail[768]={0};if(text)CFStringGetCString((CFStringRef)text,detail,sizeof(detail),kCFStringEncodingUTF8);
        fprintf(stderr,"Pong Poster18: native database initialization failed: %s errno=%d\n",detail,errno);
    }
    return result;
}

/* The 22H374 scene constructor requires the real PBF data store. Its
 * _baseDataStoreURL: can resolve an unavailable shared/container home on
 * this single-user port. Use a UID-owned directory on the mounted Data,
 * keeping PBF's database, migration, role configuration and renderer intact. */
static void poster_directory_protection(id url)
{
    if(poster_unprotected_data(url))return;
    UInt8 path[1024];
    if(!url || !CFURLGetFileSystemRepresentation((CFURLRef)url,true,path,sizeof(path)))return;
    const char *p=(const char *)path;
    const char *roots[]={"/private/var/mobile/Library/Application Support/PRBPosterExtensionDataStore",
        "/var/mobile/Library/Application Support/PRBPosterExtensionDataStore",
        "/private/var/mobile/Library/Pong/PosterBoard/", "/var/mobile/Library/Pong/PosterBoard/"};
    bool owned=false;for(unsigned i=0;i<sizeof(roots)/sizeof(roots[0]);i++) {
        size_t n=strlen(roots[i]);
        if(!strncmp(p,roots[i],n) && (roots[i][n-1]=='/' || !p[n] || p[n]=='/'))owned=true;
    }
    if(!owned)return;
    const CFStringRef *key=dlsym(RTLD_DEFAULT,"NSURLFileProtectionKey");
    const CFStringRef *value=dlsym(RTLD_DEFAULT,"NSURLFileProtectionNone");
    if(!key || !value || !*key || !*value)return;
    // PFPosterPathURLResourceValues requires IsReadable=YES and protection
    // None. A writable directory with inherited class C still fails this
    // native check. Set the actual filesystem attribute; do not bypass it.
    // 22H374's minimum version is 59 but its current version is 61.
    // Resolve both from the loaded framework. Never create or rename a
    // version directory here: the real migrator owns that transition.
    Class store=objc_lookUpClass("PBFPosterExtensionDataStore");
    SEL minimum=sel_registerName("minimumDataStoreVersion"),current=sel_registerName("dataStoreVersion");
    if(!method_abi(store?class_getClassMethod(store,minimum):NULL,"Qq",0,"") ||
       !method_abi(class_getClassMethod(store,current),"Qq",0,""))return;
    unsigned long long first=((unsigned long long(*)(id,SEL))objc_msgSend)((id)store,minimum);
    unsigned long long last=((unsigned long long(*)(id,SEL))objc_msgSend)((id)store,current);
    if(first>last || last-first>16)return;
    const char *suffixes[]={"","/Extensions","/GalleryCache"};
    unsigned count=1+(unsigned)(last-first+1)*3;
    for(unsigned i=0;i<count;i++) {
        char target[1200];
        if(!i)strlcpy(target,p,sizeof(target));
        else snprintf(target,sizeof(target),"%s/%llu%s",p,first+(i-1)/3,suffixes[(i-1)%3]);
        struct stat st;if(lstat(target,&st) || !S_ISDIR(st.st_mode) || st.st_uid!=geteuid())continue;
        CFURLRef directory=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)target,strlen(target),true);
        if(!directory)continue;
        SEL get=sel_registerName("getResourceValue:forKey:error:"),set=sel_registerName("setResourceValue:forKey:error:");
        Class cls=object_getClass((id)directory);
        Method gm=class_getInstanceMethod(cls,get),sm=class_getInstanceMethod(cls,set);
        if(method_abi(gm,"Bc",3,"^@^") && method_abi(sm,"Bc",3,"@@^")) {
            id current=nil,error=nil;
            BOOL readable=((BOOL(*)(id,SEL,id *,id,id *))objc_msgSend)((id)directory,get,&current,(id)*key,&error);
            if(!readable || !current || !CFEqual((CFTypeRef)current,*value)) {
                error=nil;
                BOOL applied=((BOOL(*)(id,SEL,id,id,id *))objc_msgSend)((id)directory,set,(id)*value,(id)*key,&error);
                char detail[512]={0};id text=error?((id(*)(id,SEL))objc_msgSend)(error,sel_registerName("description")):nil;
                if(text)CFStringGetCString((CFStringRef)text,detail,sizeof(detail),kCFStringEncodingUTF8);
                static unsigned reported;
                if(!applied || __atomic_fetch_add(&reported,1,__ATOMIC_RELAXED)<8)
                    fprintf(stderr,"Pong Poster18: native directory protection %s %s %s\n",applied?"set":"failed",target,detail);
            }
        }
        CFRelease(directory);
    }
}
static void poster_base_directory_protection(id base)
{
    // PBF's base is Application Support (or the distinct shared/legacy
    // fallback), not PRBPosterExtensionDataStore itself. Derive the same
    // store root as its native NSURL category before touching attributes.
    UInt8 path[1024];
    if(!base || !CFURLGetFileSystemRepresentation((CFURLRef)base,true,path,sizeof(path)))return;
    const char *p=(const char *)path;
    const char *allowed[]={"/private/var/mobile/Library/Application Support",
        "/var/mobile/Library/Application Support",
        "/private/var/mobile/Library/Pong/PosterBoard/Shared",
        "/private/var/mobile/Library/Pong/PosterBoard/Legacy",
        "/var/mobile/Library/Pong/PosterBoard/Shared",
        "/var/mobile/Library/Pong/PosterBoard/Legacy"};
    bool owned=false;
    for(unsigned i=0;i<sizeof(allowed)/sizeof(allowed[0]);i++)
        if(!strcmp(p,allowed[i]))owned=true;
    if(!owned)return;
    struct stat st;
    if(lstat(p,&st) || !S_ISDIR(st.st_mode) || st.st_uid!=geteuid() || access(p,W_OK|X_OK))return;
    CFURLRef root=CFURLCreateCopyAppendingPathComponent(NULL,(CFURLRef)base,
        CFSTR("PRBPosterExtensionDataStore"),true);
    if(root){poster_directory_protection((id)root);CFRelease(root);}
}
static id poster_base_url(id self,SEL selector,BOOL use_shared)
{
    id original=((id(*)(id,SEL,BOOL))poster_base_original)(self,selector,use_shared);
    UInt8 path[1024];
    if(original && CFURLGetFileSystemRepresentation((CFURLRef)original,true,path,sizeof(path)) &&
       access((const char *)path,W_OK|X_OK)==0) {
        poster_base_directory_protection(original);return original;
    }
    id selected=(id)(use_shared?poster_data_root:poster_legacy_root);
    poster_base_directory_protection(selected);return selected;
}
static id poster_store(id self,SEL selector)
{
    (void)selector;id error=nil;
    /* The stock dataStore accessor is a tail call to this exact method with
     * a null error pointer. Preserve the operation and retain its real error. */
    id store=((id(*)(id,SEL,id *))objc_msgSend)(self,sel_registerName("_dataStoreWithError:"),&error);
    if(!store) {
        id description=error?((id(*)(id,SEL))objc_msgSend)(error,sel_registerName("description")):nil;
        char detail[768]={0};
        if(description)CFStringGetCString((CFStringRef)description,detail,sizeof(detail),kCFStringEncodingUTF8);
        fprintf(stderr,"Pong Poster18: native DataStore unavailable: %s\n",detail);
        if(poster_log>=0){(void)write(poster_log,detail,strlen(detail));(void)write(poster_log,"\n",1);}
    }
    return store;
}
static void poster_image(const struct mach_header *header,intptr_t slide)
{
    (void)header;(void)slide;
    wallpaper_resource_policy();
    // MCM may arrive after PosterFoundation. Keep applying its real
    // single-user policy on later image loads, even once PBF is adapted.
    container_persona_policy();
    poster_volume_policy();
    if(poster_directory_installed)return;
    if(geteuid()!=501)return;
    Class cls=objc_lookUpClass("PBFPosterExtensionDataStoreXPCServiceGlue");
    Method base=cls?class_getInstanceMethod(cls,sel_registerName("_baseDataStoreURL:")):NULL;
    Method store=cls?class_getInstanceMethod(cls,sel_registerName("dataStore")):NULL;
    Method error=cls?class_getInstanceMethod(cls,sel_registerName("_dataStoreWithError:")):NULL;
    if(!method_abi(base,"@",1,"B") || !method_abi(store,"@",0,"") ||
       !method_abi(error,"@",1,"^"))return;
    const char *parent="/private/var/mobile/Library/Pong";
    const char *path="/private/var/mobile/Library/Pong/PosterBoard";
    const char *shared="/private/var/mobile/Library/Pong/PosterBoard/Shared";
    const char *legacy="/private/var/mobile/Library/Pong/PosterBoard/Legacy";
    if(!own_directory(parent) || !own_directory(path) ||
       !own_directory(shared) || !own_directory(legacy))return;
    // Native migration compares the old per-user and new shared locations;
    // do not alias those two distinct roots to the same directory.
    poster_data_root=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)shared,strlen(shared),true);
    poster_legacy_root=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)legacy,strlen(legacy),true);
    if(!poster_data_root || !poster_legacy_root)return;
    poster_base_original=method_setImplementation(base,(IMP)poster_base_url);
    poster_store_original=method_setImplementation(store,(IMP)poster_store);
    Class database=objc_lookUpClass("PBFPosterExtensionDataStoreSQLiteDatabase");
    Method initializer=database?class_getInstanceMethod(database,sel_registerName("initWithURL:options:error:")):NULL;
    if(method_abi(initializer,"@",3,"@Q^")) {
        poster_database_original=method_setImplementation(initializer,(IMP)poster_database);
    }
    poster_directory_installed=true;
    container_persona_policy();
    fprintf(stderr,"Pong Poster18: native DataStore fallback uses writable %s\n",path);
}
static void poster_fatal(int number,siginfo_t *info,void *saved)
{
    (void)info;ucontext_t *context=saved;
    char line[176];uint64_t fp=0;
    if(context && context->uc_mcontext) {
        int n=snprintf(line,sizeof(line),"Pong Poster18: fatal=%d pc=%llx lr=%llx\n",number,
            (unsigned long long)context->uc_mcontext->__ss.__pc,
            (unsigned long long)context->uc_mcontext->__ss.__lr);
        if(n>0 && n<(int)sizeof(line)){(void)write(2,line,(size_t)n);if(poster_log>=0)(void)write(poster_log,line,(size_t)n);}
        fp=context->uc_mcontext->__ss.__fp;
    }
    for(unsigned i=0;i<12 && fp>=0x100000000ULL && !(fp&15);i++) {
        uint64_t frame[2];vm_size_t bytes=0;
        if(vm_read_overwrite(mach_task_self(),(vm_address_t)fp,sizeof(frame),(vm_address_t)frame,&bytes)!=KERN_SUCCESS || bytes!=sizeof(frame))break;
        int n=snprintf(line,sizeof(line),"Pong Poster18: frame[%u]=%llx\n",i,(unsigned long long)frame[1]);
        if(n>0 && n<(int)sizeof(line)){(void)write(2,line,(size_t)n);if(poster_log>=0)(void)write(poster_log,line,(size_t)n);}
        if(frame[0]<=fp || frame[0]-fp>0x100000)break;
        fp=frame[0];
    }
    if(poster_log>=0)(void)fsync(poster_log);
    signal(number,SIG_DFL);raise(number);
}
static void poster_fatal_capture(void)
{
    poster_log=open("/private/var/mobile/Library/Logs/Pong-Poster18.log",O_WRONLY|O_CREAT|O_APPEND,0644);
    Dl_info image={0};
    if(dladdr((const void *)objc_msgSend,&image)) {
        char line[192];int n=snprintf(line,sizeof(line),"Pong Poster18: pid=%d libobjc base=%p\n",getpid(),image.dli_fbase);
        if(n>0 && n<(int)sizeof(line) && poster_log>=0)(void)write(poster_log,line,(size_t)n);
    }
    struct sigaction action={0};action.sa_sigaction=poster_fatal;
    action.sa_flags=SA_SIGINFO|SA_RESETHAND;sigemptyset(&action.sa_mask);
    (void)sigaction(SIGTRAP,&action,NULL);(void)sigaction(SIGABRT,&action,NULL);
}

/* This board has no CoreMotion activity provider yet. The iPhone identity
 * must not make contextstored synchronously query a nonexistent motion
 * service during CDMonitorManager construction. On 22H374 that blocks its
 * complete context endpoint, then PowerUIAgent and the Battery pane. Use
 * CoreMotion's own unavailable branch, scoped to contextstored; preserve
 * all battery, power, location and other contextual monitors. */
static bool context_motion_installed;
static BOOL context_activity_unavailable(id self,SEL selector)
{ (void)self;(void)selector;return NO; }
static void context_motion_image(const struct mach_header *header,intptr_t slide)
{
    (void)header;(void)slide;
    if(context_motion_installed)return;
    Class cls=objc_lookUpClass("CMMotionActivityManager");
    Method method=cls?class_getClassMethod(cls,sel_registerName("isActivityAvailable")):NULL;
    if(!method_abi(method,"Bc",0,""))return;
    method_setImplementation(method,(IMP)context_activity_unavailable);
    context_motion_installed=true;
    fprintf(stderr,"Pong context18: activity hardware unavailable; native motion monitor remains inactive\n");
}

/* The 22H374 SBRendererService aborts in NUDevice_iOS when CoreImage
 * cannot construct its Metal context. Keep a real CPU CoreImage context
 * as a failure-only path for this image service, never a fake renderer or
 * a global switch away from the board's working Metal compositor. */
static IMP poster_ci_original;
static id poster_ci_context(id self,SEL selector,id device,id options)
{
    id context=((id(*)(id,SEL,id,id))poster_ci_original)(self,selector,device,options);
    if(context)return context;
    const CFStringRef *software=dlsym(RTLD_DEFAULT,"kCIContextUseSoftwareRenderer");
    if(!software || !*software)return nil;
    CFMutableDictionaryRef fallback=options?CFDictionaryCreateMutableCopy(NULL,0,(CFDictionaryRef)options):
        CFDictionaryCreateMutable(NULL,0,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    if(!fallback)return nil;
    CFDictionarySetValue(fallback,*software,kCFBooleanTrue);
    context=((id(*)(id,SEL,id))objc_msgSend)(self,sel_registerName("contextWithOptions:"),(id)fallback);
    CFRelease(fallback);
    return context;
}
static void poster_ci_image(const struct mach_header *header,intptr_t slide)
{
    metal_gmem_image(header,slide);
    metal_iosurface_sync_policy();
    if(poster_ci_original)return;
    Class cls=objc_lookUpClass("CIContext");
    Method method=cls?class_getClassMethod(cls,sel_registerName("contextWithMTLDevice:options:")):NULL;
    Method cpu=cls?class_getClassMethod(cls,sel_registerName("contextWithOptions:")):NULL;
    if(!method_abi(method,"@",2,"@@") || !method_abi(cpu,"@",1,"@"))return;
    poster_ci_original=method_setImplementation(method,(IMP)poster_ci_context);
}

/* PowerUI's 22H374 startup asks CoreDuet synchronously for external power.
 * The board publishes that measurement on its real IOPMPowerSource. Read
 * it directly rather than making battery discovery depend on optional
 * contextual monitors. Absence of a valid measurement retains native code. */
static IMP powerui_external_original;
static CFTypeRef (*powerui_property)(uint32_t,CFStringRef,CFAllocatorRef,uint32_t);
static BOOL powerui_external(id self,SEL selector)
{
    uint32_t source=matching_service(0,service_matching("IOPMPowerSource"));
    if(source) {
        CFTypeRef value=powerui_property(source,CFSTR("ExternalConnected"),NULL,0);
        release_service(source);
        if(value) {
            bool valid=CFGetTypeID(value)==CFBooleanGetTypeID();
            BOOL connected=valid?CFBooleanGetValue(value):NO;
            CFRelease(value);if(valid)return connected;
        }
    }
    return ((BOOL(*)(id,SEL))powerui_external_original)(self,selector);
}
static void powerui_image(const struct mach_header *header,intptr_t slide)
{
    (void)header;(void)slide;if(powerui_external_original)return;
    Class cls=objc_lookUpClass("PowerUISmartChargeManager");
    Method method=cls?class_getInstanceMethod(cls,sel_registerName("isExternalConnected")):NULL;
    if(!method_abi(method,"Bc",0,""))return;
    // Image callbacks also run while dyld installs dependencies. Resolve
    // existing exports only; never recursively dlopen from this callback.
    void *kit=RTLD_DEFAULT;
    service_matching=(__typeof__(service_matching))dlsym(kit,"IOServiceMatching");
    matching_service=(__typeof__(matching_service))dlsym(kit,"IOServiceGetMatchingService");
    release_service=(__typeof__(release_service))dlsym(kit,"IOObjectRelease");
    powerui_property=(__typeof__(powerui_property))dlsym(kit,"IORegistryEntryCreateCFProperty");
    if(!service_matching||!matching_service||!release_service||!powerui_property)return;
    powerui_external_original=method_setImplementation(method,(IMP)powerui_external);
}

static id process_root(id self,SEL selector)
{ (void)self;(void)selector;return (id)container_root; }
static id process_library(id self,SEL selector)
{ (void)self;(void)selector;return (id)container_library; }

/* The 22H374 backboardd trace enters this provider with a nil system
 * container Library string. Supply the port's actual, process-owned Data
 * directories. Its original cachesPath appends Caches to libraryPath.
 * This is confined to backboardd, with no global NSURL/exception overrides
 * and no changes to launchd's native system-proxy personas.
 */
static void backboard_container(void)
{
    Class cls=objc_lookUpClass("BSSystemContainerForCurrentProcessPathProvider");
    SEL root_sel=sel_registerName("defaultPath"),lib_sel=sel_registerName("libraryPath");
    Method root=cls?class_getInstanceMethod(cls,root_sel):NULL;
    Method lib=cls?class_getInstanceMethod(cls,lib_sel):NULL;
    if(!root || !lib || method_getNumberOfArguments(root)!=2 || method_getNumberOfArguments(lib)!=2)return;
    char *root_type=method_copyReturnType(root),*lib_type=method_copyReturnType(lib);
    bool valid=root_type && lib_type && root_type[0]=='@' && lib_type[0]=='@';
    free(root_type);free(lib_type);
    if(!valid)return;
    const char *base="/private/var/mobile/Library/Pong";
    const char *path="/private/var/mobile/Library/Pong/backboardd";
    const char *library="/private/var/mobile/Library/Pong/backboardd/Library";
    if(!own_directory(base) || !own_directory(path) || !own_directory(library) ||
       !own_directory("/private/var/mobile/Library/Pong/backboardd/Library/Caches")) {
        fprintf(stderr,"Pong UI18: backboardd Data directories unavailable errno=%d\n",errno);return;
    }
    container_root=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)path,strlen(path),true);
    container_library=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)library,strlen(library),true);
    if(!container_root || !container_library)return;
    class_replaceMethod(cls,root_sel,(IMP)process_root,method_getTypeEncoding(root));
    class_replaceMethod(cls,lib_sel,(IMP)process_library,method_getTypeEncoding(lib));
    fprintf(stderr,"Pong UI18: backboardd container uses writable %s\n",path);
}

/* Sileo is a no-container system app. Resolve its real mobile directories before
 * Evander caches them and avoid requesting SEP-backed file protection for its
 * local cache/database on this software-keybag development port. */
static IMP sileo_urls_original,sileo_mkdir_original;
static id sileo_urls(id self,SEL selector,unsigned long directory,unsigned long domains)
{
    const char *path=directory==5?"/var/mobile/Library":directory==9?"/var/mobile/Documents":
        directory==13?"/var/mobile/Library/Caches":directory==14?"/var/mobile/Library/Application Support":NULL;
    if(path && (domains&1)) {
        CFURLRef url=CFURLCreateFromFileSystemRepresentation(NULL,(const UInt8 *)path,strlen(path),true);
        if(url) {CFArrayRef list=CFArrayCreate(NULL,(const void **)&url,1,&kCFTypeArrayCallBacks);CFRelease(url);
            return list?((id(*)(id,SEL))objc_msgSend)((id)list,sel_registerName("autorelease")):nil;}
    }
    return ((id(*)(id,SEL,unsigned long,unsigned long))sileo_urls_original)(self,selector,directory,domains);
}
static BOOL sileo_mkdir(id self,SEL selector,id url,BOOL parents,id attributes,id *error)
{
    UInt8 path[PATH_MAX]={0};CFMutableDictionaryRef sanitized=NULL;
    if(url && CFURLGetFileSystemRepresentation((CFURLRef)url,true,path,sizeof(path)) &&
       (!strncmp((const char *)path,"/var/jb/var/mobile/",19) ||
        !strncmp((const char *)path,"/private/var/jb/var/mobile/",27) ||
        !strncmp((const char *)path,"/var/mobile/",12) ||
        !strncmp((const char *)path,"/private/var/mobile/",20)) && attributes &&
       CFGetTypeID((CFTypeRef)attributes)==CFDictionaryGetTypeID()) {
        sanitized=CFDictionaryCreateMutableCopy(NULL,0,(CFDictionaryRef)attributes);
        if(sanitized)CFDictionaryRemoveValue(sanitized,CFSTR("NSFileProtectionKey"));
    }
    BOOL result=((BOOL(*)(id,SEL,id,BOOL,id,id *))sileo_mkdir_original)(self,selector,url,parents,
        sanitized?(id)sanitized:attributes,error);
    if(sanitized)CFRelease(sanitized);
    if(!result)fprintf(stderr,"Pong Sileo: directory create failed: %s\n",url?(const char *)path:"(nil)");
    return result;
}
static void sileo_directories(void)
{
    setenv("HOME","/var/mobile",1);setenv("CFFIXED_USER_HOME","/var/mobile",1);
    setenv("TMPDIR","/var/mobile/Library/Caches/",1);
    Class cls=objc_lookUpClass("NSFileManager");
    SEL urls=sel_registerName("URLsForDirectory:inDomains:");
    SEL mkdir=sel_registerName("createDirectoryAtURL:withIntermediateDirectories:attributes:error:");
    Method um=class_getInstanceMethod(cls,urls),dm=class_getInstanceMethod(cls,mkdir);
    if(um && dm) {
        sileo_urls_original=method_getImplementation(um);sileo_mkdir_original=method_getImplementation(dm);
        class_replaceMethod(cls,urls,(IMP)sileo_urls,method_getTypeEncoding(um));
        class_replaceMethod(cls,mkdir,(IMP)sileo_mkdir,method_getTypeEncoding(dm));
        fprintf(stderr,"Pong Sileo: writable mobile database directories selected\n");
    }
}

/* Setup is skipped on this port. A fresh Data seed therefore has locale
 * preferences but no AppleKeyboards list (confirmed in services108).
 * Initialize only an absent/empty native list; retain user choices. */
static void keyboard_defaults(void)
{
    CFTypeRef old=CFPreferencesCopyValue(CFSTR("AppleKeyboards"),kCFPreferencesAnyApplication,
        kCFPreferencesCurrentUser,kCFPreferencesAnyHost);
    bool needed=!old || (CFGetTypeID(old)==CFArrayGetTypeID() && !CFArrayGetCount(old));
    // 22H374's native TextInput preferences normalized the old seed to
    // Pinyin-Simplified, but AppleKeyboards still named the unmatched Pinyin
    // layout. Migrate that exact obsolete seed; retain all user-added modes.
    if(old && CFGetTypeID(old)==CFArrayGetTypeID() && CFArrayGetCount(old)) {
        CFMutableArrayRef updated=CFArrayCreateMutableCopy(NULL,0,(CFArrayRef)old);
        bool changed=false;
        if(updated)for(CFIndex i=0;i<CFArrayGetCount(updated);i++) {
            CFTypeRef mode=CFArrayGetValueAtIndex(updated,i);
            if(mode && CFGetTypeID(mode)==CFStringGetTypeID() &&
               CFEqual(mode,CFSTR("zh_Hans-Pinyin@sw=Pinyin;hw=US"))) {
                CFArraySetValueAtIndex(updated,i,CFSTR("zh_Hans-Pinyin@sw=Pinyin-Simplified;hw=US"));changed=true;
            }
        }
        if(changed) {
            CFPreferencesSetValue(CFSTR("AppleKeyboards"),updated,kCFPreferencesAnyApplication,
                kCFPreferencesCurrentUser,kCFPreferencesAnyHost);
            (void)CFPreferencesSynchronize(kCFPreferencesAnyApplication,kCFPreferencesCurrentUser,kCFPreferencesAnyHost);
        }
        if(updated)CFRelease(updated);
    }
    if(old)CFRelease(old);
    if(!needed)return;
    const void *modes[]={CFSTR("zh_Hans-Pinyin@sw=Pinyin-Simplified;hw=US"),
        CFSTR("en_US@sw=QWERTY;hw=Automatic"),CFSTR("emoji@sw=Emoji")};
    CFArrayRef list=CFArrayCreate(NULL,modes,3,&kCFTypeArrayCallBacks);
    if(!list)return;
    CFPreferencesSetValue(CFSTR("AppleKeyboards"),list,kCFPreferencesAnyApplication,
        kCFPreferencesCurrentUser,kCFPreferencesAnyHost);
    Boolean saved=CFPreferencesSynchronize(kCFPreferencesAnyApplication,
        kCFPreferencesCurrentUser,kCFPreferencesAnyHost);
    CFRelease(list);
    fprintf(stderr,"Pong keyboard: native Pinyin/English/emoji defaults saved=%u\n",saved);
}

static bool keyboard_native_scheduled;
static bool keyboard_phone_installed;
static bool keyboard_hw_policy_installed;
static bool keyboard_screen_adapter_installed;
static bool keyboard_size_adapter_installed;
static bool keyboard_tui_adapter_installed;
static bool keyboard_derived_adapter_installed;
static int keyboard_ipad_mode; /* 1=UIKBDerivedKeyboard+TUI native-width 900, 2=834x1194, 3=UIScreen ref 810x1080 */
static IMP kb_class_hw_original,kb_impl_hw_original,kb_impl_min_original,kb_scene_min_original;
static IMP kb_sm_hw_original,kb_sm_min_original;
static IMP kb_derived_set_size_original,kb_derived_get_size_original;
static IMP kb_tree_vstyle_original,kb_rf_class_original;
static IMP kb_screen_ref_original,kb_screen_unj_original,kb_screen_main_original,kb_screen_nat_original;
static IMP kb_def_size_original,kb_size_orient_original,kb_size_ign_original,kb_size_del_original;
static IMP kb_tui_layout_class_original,kb_tui_fac_suffix_original,kb_tui_fac_prefix_original;
static IMP kb_tui_ser_suffix_original,kb_tui_ser_prefix_original;
static unsigned kb_hw_logged,kb_size_logged,kb_tui_logged,kb_derived_logged;

static void kb_console_log(const char *msg)
{
    fprintf(stderr,"%s",msg);
    if(strcmp(getprogname(),"Preferences")==0) {
        int fd=open("/dev/console",O_WRONLY|O_NOCTTY);
        if(fd>=0){(void)write(fd,msg,strlen(msg));close(fd);}
    }
}
static int kb_detect_ipad_mode(void)
{
    if(boot_option("pong_kb_ipad810=2"))return 2;
    if(boot_option("pong_kb_ipad810=3"))return 3;
    if(boot_option("pong_kb_ipad810=1"))return 1;
    return 0;
}
static CGRect kb_map_rect_any(CGRect orig)
{
    double tw=keyboard_ipad_mode==2?834.0:810.0;
    double th=keyboard_ipad_mode==2?1194.0:1080.0;
    if(orig.size.width==900.0 && orig.size.height==1440.0){CGRect r={{orig.origin.x,orig.origin.y},{tw,th}};return r;}
    if(orig.size.width==1440.0 && orig.size.height==900.0){CGRect r={{orig.origin.x,orig.origin.y},{th,tw}};return r;}
    if(orig.size.width==1800.0 && orig.size.height==2880.0){CGRect r={{orig.origin.x,orig.origin.y},{tw*2.0,th*2.0}};return r;}
    if(orig.size.width==2880.0 && orig.size.height==1800.0){CGRect r={{orig.origin.x,orig.origin.y},{th*2.0,tw*2.0}};return r;}
    return orig;
}
static CGSize kb_map_size_any(CGSize orig)
{
    double tw=keyboard_ipad_mode==2?834.0:810.0;
    double th=keyboard_ipad_mode==2?1194.0:1080.0;
    if(orig.width==900.0 && orig.height==1440.0){CGSize s={tw,th};return s;}
    if(orig.width==1440.0 && orig.height==900.0){CGSize s={th,tw};return s;}
    if(orig.width==1800.0 && orig.height==2880.0){CGSize s={tw*2.0,th*2.0};return s;}
    if(orig.width==2880.0 && orig.height==1800.0){CGSize s={th*2.0,tw*2.0};return s;}
    return orig;
}
static CGSize kb_fix_collapsed_size(CGSize orig,long long orient,const char *tag)
{
    if(orig.height>0.0 && orig.height<=40.0 && orig.width>=700.0) {
        CGSize fixed={orig.width,(orient==3 || orient==4)?352.0:282.0};
        if(__atomic_fetch_add(&kb_size_logged,1,__ATOMIC_RELAXED)<6) {
            char line[160];
            snprintf(line,sizeof(line),"Pong keyboard[%s]: %s(o=%lld) %.0fx%.0f -> %.0fx%.0f\n",
                getprogname(),tag,orient,orig.width,orig.height,fixed.width,fixed.height);
            kb_console_log(line);
        }
        return fixed;
    }
    return orig;
}
static CGSize kb_def_size_hook(id self,SEL selector,long long orient)
{ return kb_fix_collapsed_size(((CGSize(*)(id,SEL,long long))kb_def_size_original)(self,selector,orient),orient,"defaultSize"); }
static CGSize kb_size_orient_hook(id self,SEL selector,long long orient)
{ return kb_fix_collapsed_size(((CGSize(*)(id,SEL,long long))kb_size_orient_original)(self,selector,orient),orient,"sizeFor"); }
static CGSize kb_size_ign_hook(id self,SEL selector,long long orient,BOOL ign)
{ return kb_fix_collapsed_size(((CGSize(*)(id,SEL,long long,BOOL))kb_size_ign_original)(self,selector,orient,ign),orient,"sizeForIgn"); }
static CGSize kb_size_del_hook(id self,SEL selector,long long orient,id del)
{ return kb_fix_collapsed_size(((CGSize(*)(id,SEL,long long,id))kb_size_del_original)(self,selector,orient,del),orient,"sizeForDel"); }

static CGRect kb_screen_ref_hook(id self,SEL selector)
{ return kb_map_rect_any(((CGRect(*)(id,SEL))kb_screen_ref_original)(self,selector)); }
static CGRect kb_screen_unj_hook(id self,SEL selector)
{ return kb_map_rect_any(((CGRect(*)(id,SEL))kb_screen_unj_original)(self,selector)); }
static CGRect kb_screen_main_hook(id self,SEL selector)
{ return kb_map_rect_any(((CGRect(*)(id,SEL))kb_screen_main_original)(self,selector)); }
static CGRect kb_screen_nat_hook(id self,SEL selector)
{ return kb_map_rect_any(((CGRect(*)(id,SEL))kb_screen_nat_original)(self,selector)); }
static long long kb_tui_layout_class_hook(id self,SEL selector,CGSize dim)
{
    CGSize mapped=kb_map_size_any(dim);
    double mn=mapped.width<mapped.height?mapped.width:mapped.height;
    if(mn>=815.0 && mn<=960.0){mapped.width=810.0;mapped.height=1080.0;}
    long long r=((long long(*)(id,SEL,CGSize))kb_tui_layout_class_original)(self,selector,mapped);
    if(__atomic_fetch_add(&kb_tui_logged,1,__ATOMIC_RELAXED)<10) {
        char line[160];
        snprintf(line,sizeof(line),"Pong keyboard[%s]: TUIKeyplane layoutClass(%.0fx%.0f -> %.0fx%.0f) = %lld\n",
            getprogname(),dim.width,dim.height,mapped.width,mapped.height,r);
        kb_console_log(line);
    }
    return r;
}
static id kb_tui_fac_suffix_hook(id self,SEL selector,CGSize dim)
{
    CGSize mapped=kb_map_size_any(dim);
    double mn=mapped.width<mapped.height?mapped.width:mapped.height;
    if(mn>=815.0 && mn<=960.0){mapped.width=810.0;mapped.height=1080.0;}
    id r=((id(*)(id,SEL,CGSize))kb_tui_fac_suffix_original)(self,selector,mapped);
    if(__atomic_fetch_add(&kb_tui_logged,1,__ATOMIC_RELAXED)<10) {
        char sbuf[48]="(nil)";
        if(r && CFGetTypeID((CFTypeRef)r)==CFStringGetTypeID())
            CFStringGetCString((CFStringRef)r,sbuf,sizeof(sbuf),kCFStringEncodingUTF8);
        char line[160];
        snprintf(line,sizeof(line),"Pong keyboard[%s]: TUIFactory suffix(%.0fx%.0f -> %.0fx%.0f) = %s\n",
            getprogname(),dim.width,dim.height,mapped.width,mapped.height,sbuf);
        kb_console_log(line);
    }
    return r;
}
static id kb_tui_fac_prefix_hook(id self,SEL selector,double w,BOOL edge)
{
    double mw=w;
    if(mw>=815.0 && mw<=960.0)mw=810.0;
    else if(mw>=1200.0 && mw<=1500.0)mw=1080.0;
    id r=((id(*)(id,SEL,double,BOOL))kb_tui_fac_prefix_original)(self,selector,mw,edge);
    if(__atomic_fetch_add(&kb_tui_logged,1,__ATOMIC_RELAXED)<10) {
        char sbuf[48]="(nil)";
        if(r && CFGetTypeID((CFTypeRef)r)==CFStringGetTypeID())
            CFStringGetCString((CFStringRef)r,sbuf,sizeof(sbuf),kCFStringEncodingUTF8);
        char line[160];
        snprintf(line,sizeof(line),"Pong keyboard[%s]: TUIFactory prefix(%.0f->%.0f, edge=%d) = %s\n",
            getprogname(),w,mw,(int)edge,sbuf);
        kb_console_log(line);
    }
    return r;
}
static id kb_tui_ser_suffix_hook(id self,SEL selector,float w)
{
    float mw=(w>=815.0f && w<=960.0f)?810.0f:w;
    return ((id(*)(id,SEL,float))kb_tui_ser_suffix_original)(self,selector,mw);
}
static id kb_tui_ser_prefix_hook(id self,SEL selector,float w,BOOL edge)
{
    float mw=w;
    if(mw>=815.0f && mw<=960.0f)mw=810.0f;
    else if(mw>=1200.0f && mw<=1500.0f)mw=1080.0f;
    return ((id(*)(id,SEL,float,BOOL))kb_tui_ser_prefix_original)(self,selector,mw,edge);
}

static CGSize kb_derived_fix_size(CGSize sz,const char *tag)
{
    if(sz.width>=500.0 && sz.height>=0.0 && sz.height<=40.0) {
        double h=-1.0;
        if(sz.width>=1200.0)h=370.0;
        else if(sz.width>=840.0)h=310.0;
        CGSize fixed={sz.width,h};
        if(__atomic_fetch_add(&kb_derived_logged,1,__ATOMIC_RELAXED)<8) {
            char line[160];
            snprintf(line,sizeof(line),"Pong keyboard[%s]: UIKBDerivedKeyboard %s %.0fx%.0f -> %.0fx%.0f\n",
                getprogname(),tag,sz.width,sz.height,fixed.width,fixed.height);
            kb_console_log(line);
        }
        return fixed;
    }
    return sz;
}
static void kb_derived_set_size_hook(id self,SEL selector,CGSize sz)
{
    ((void(*)(id,SEL,CGSize))kb_derived_set_size_original)(self,selector,kb_derived_fix_size(sz,"set"));
}
static CGSize kb_derived_get_size_hook(id self,SEL selector)
{
    return kb_derived_fix_size(((CGSize(*)(id,SEL))kb_derived_get_size_original)(self,selector),"get");
}
static uint32_t kb_tree_vstyle_hook(id self,SEL selector,id traits)
{
    uint32_t st=((uint32_t(*)(id,SEL,id))kb_tree_vstyle_original)(self,selector,traits);
    if((st & 0x3fu)==0x17u)st=(st & ~0x3fu)|0x19u;
    return st;
}
static Class kb_rf_class_hook(id self,SEL selector,uint32_t st,id ctx)
{
    if((st & 0x3fu)==0x17u)st=(st & ~0x3fu)|0x19u;
    return ((Class(*)(id,SEL,uint32_t,id))kb_rf_class_original)(self,selector,st,ctx);
}

static void keyboard_traits_policy(void)
{
    int mode=kb_detect_ipad_mode();
    if(!mode)return;
    keyboard_ipad_mode=mode;
    if(!keyboard_derived_adapter_installed) {
        Class drv=objc_lookUpClass("UIKBDerivedKeyboard");
        if(drv) {
            unsigned dh=0;
            Method m=class_getInstanceMethod(drv,sel_registerName("setKeyboardSize:"));
            if(!kb_derived_set_size_original && method_abi(m,"v",1,"{")) {
                kb_derived_set_size_original=method_setImplementation(m,(IMP)kb_derived_set_size_hook);dh++;
            }
            m=class_getInstanceMethod(drv,sel_registerName("keyboardSize"));
            if(!kb_derived_get_size_original && method_abi(m,"{",0,"")) {
                kb_derived_get_size_original=method_setImplementation(m,(IMP)kb_derived_get_size_hook);dh++;
            }
            Class tree=objc_lookUpClass("UIKBTree");
            if(tree) {
                m=class_getInstanceMethod(tree,sel_registerName("visualStylingForScreenTraits:"));
                if(!kb_tree_vstyle_original && (method_abi(m,"{",1,"@") || method_abi(m,"IiQq",1,"@"))) {
                    kb_tree_vstyle_original=method_setImplementation(m,(IMP)kb_tree_vstyle_hook);dh++;
                }
            }
            Class rf=objc_lookUpClass("UIKBRenderFactory");
            if(rf) {
                m=class_getClassMethod(rf,sel_registerName("factoryClassForVisualStyle:renderingContext:"));
                if(!kb_rf_class_original && (method_abi(m,"#@",2,"{@") || method_abi(m,"#@",2,"I@") || method_abi(m,"#@",2,"i@") || method_abi(m,"#@",2,"Q@"))) {
                    kb_rf_class_original=method_setImplementation(m,(IMP)kb_rf_class_hook);dh++;
                }
            }
            if(dh) {
                keyboard_derived_adapter_installed=true;
                char line[160];
                snprintf(line,sizeof(line),"Pong keyboard[%s]: UIKBDerivedKeyboard+style fix mode=%d hooked=%u\n",
                    getprogname(),mode,dh);
                kb_console_log(line);
            }
        }
    }
    if(!keyboard_tui_adapter_installed) {
        unsigned th=0,tmask=0;
        Class kp=objc_lookUpClass("TUIKeyplane");
        if(kp) {
            Method m=class_getClassMethod(kp,sel_registerName("layoutClassFromScreenDimensions:"));
            if(!kb_tui_layout_class_original && method_abi(m,"q",1,"{")) {
                kb_tui_layout_class_original=method_setImplementation(m,(IMP)kb_tui_layout_class_hook);th++;tmask|=1;
            }
        }
        Class fac=objc_lookUpClass("TUIKeyboardLayoutFactory");
        if(fac) {
            Method m=class_getInstanceMethod(fac,sel_registerName("keyboardSuffixForScreenDimensions:"));
            if(!kb_tui_fac_suffix_original && method_abi(m,"@",1,"{")) {
                kb_tui_fac_suffix_original=method_setImplementation(m,(IMP)kb_tui_fac_suffix_hook);th++;tmask|=2;
            }
            m=class_getInstanceMethod(fac,sel_registerName("keyboardPrefixForWidth:andEdge:"));
            if(!kb_tui_fac_prefix_original && (method_abi(m,"@",2,"dB") || method_abi(m,"@",2,"dc"))) {
                kb_tui_fac_prefix_original=method_setImplementation(m,(IMP)kb_tui_fac_prefix_hook);th++;tmask|=4;
            }
        }
        Class ser=objc_lookUpClass("TUIKBGraphSerialization");
        if(ser) {
            Method m=class_getInstanceMethod(ser,sel_registerName("keyboardSuffixForPortraitWidth:"));
            if(!kb_tui_ser_suffix_original && method_abi(m,"@",1,"f")) {
                kb_tui_ser_suffix_original=method_setImplementation(m,(IMP)kb_tui_ser_suffix_hook);th++;tmask|=8;
            }
            m=class_getInstanceMethod(ser,sel_registerName("keyboardPrefixForWidth:andEdge:"));
            if(!kb_tui_ser_prefix_original && (method_abi(m,"@",2,"fB") || method_abi(m,"@",2,"fc"))) {
                kb_tui_ser_prefix_original=method_setImplementation(m,(IMP)kb_tui_ser_prefix_hook);th++;tmask|=16;
            }
        }
        if(kb_tui_layout_class_original && kb_tui_fac_suffix_original && kb_tui_ser_suffix_original) {
            keyboard_tui_adapter_installed=true;
            char line[160];
            snprintf(line,sizeof(line),"Pong keyboard[%s]: TextInputUI 815-threshold adapter mode=%d hooked=%u mask=0x%x\n",
                getprogname(),mode,th,tmask);
            kb_console_log(line);
        }
    }
    if(!keyboard_size_adapter_installed) {
        Class kb=objc_lookUpClass("UIKeyboard");
        if(kb) {
            unsigned sh=0;
            Method m=class_getClassMethod(kb,sel_registerName("defaultSizeForInterfaceOrientation:"));
            if(method_abi(m,"{",1,"q")){kb_def_size_original=method_setImplementation(m,(IMP)kb_def_size_hook);sh++;}
            m=class_getClassMethod(kb,sel_registerName("sizeForInterfaceOrientation:"));
            if(method_abi(m,"{",1,"q")){kb_size_orient_original=method_setImplementation(m,(IMP)kb_size_orient_hook);sh++;}
            m=class_getClassMethod(kb,sel_registerName("sizeForInterfaceOrientation:ignoringRotation:"));
            if(method_abi(m,"{",2,"qB") || method_abi(m,"{",2,"qc")){kb_size_ign_original=method_setImplementation(m,(IMP)kb_size_ign_hook);sh++;}
            m=class_getClassMethod(kb,sel_registerName("sizeForInterfaceOrientation:inputDelegate:"));
            if(method_abi(m,"{",2,"q@")){kb_size_del_original=method_setImplementation(m,(IMP)kb_size_del_hook);sh++;}
            if(sh) {
                keyboard_size_adapter_installed=true;
                char line[160];
                snprintf(line,sizeof(line),"Pong keyboard[%s]: UIKeyboard size adapter hooked=%u\n",getprogname(),sh);
                kb_console_log(line);
            }
        }
    }
}

static BOOL kb_no_hw_class(id self,SEL selector)
{
    BOOL orig=((BOOL(*)(id,SEL))kb_class_hw_original)(self,selector);
    if(__atomic_fetch_add(&kb_hw_logged,1,__ATOMIC_RELAXED)<8)
        fprintf(stderr,"Pong keyboard[%s]: +[UIKeyboard isInHardwareKeyboardMode] orig=%d -> 0\n",getprogname(),(int)orig);
    return NO;
}
static BOOL kb_no_hw_impl(id self,SEL selector)
{
    BOOL orig=((BOOL(*)(id,SEL))kb_impl_hw_original)(self,selector);
    if(__atomic_fetch_add(&kb_hw_logged,1,__ATOMIC_RELAXED)<8)
        fprintf(stderr,"Pong keyboard[%s]: -[UIKeyboardImpl isInHardwareKeyboardMode] orig=%d -> 0\n",getprogname(),(int)orig);
    return NO;
}
static BOOL kb_no_min_impl(id self,SEL selector)
{
    BOOL orig=((BOOL(*)(id,SEL))kb_impl_min_original)(self,selector);
    if(orig && __atomic_fetch_add(&kb_hw_logged,1,__ATOMIC_RELAXED)<12)
        fprintf(stderr,"Pong keyboard[%s]: -[UIKeyboardImpl isMinimized] orig=%d -> 0\n",getprogname(),(int)orig);
    return NO;
}
static BOOL kb_no_min_scene(id self,SEL selector)
{
    BOOL orig=((BOOL(*)(id,SEL))kb_scene_min_original)(self,selector);
    if(orig && __atomic_fetch_add(&kb_hw_logged,1,__ATOMIC_RELAXED)<12)
        fprintf(stderr,"Pong keyboard[%s]: -[UIKeyboardSceneDelegate isMinimized] orig=%d -> 0\n",getprogname(),(int)orig);
    return NO;
}
static BOOL kb_no_hw_sm(id self,SEL selector)
{
    BOOL orig=((BOOL(*)(id,SEL))kb_sm_hw_original)(self,selector);
    if(orig && __atomic_fetch_add(&kb_hw_logged,1,__ATOMIC_RELAXED)<12)
        fprintf(stderr,"Pong keyboard[%s]: -[_UIKeyboardStateManager isInHardwareKeyboardMode] orig=%d -> 0\n",getprogname(),(int)orig);
    return NO;
}
static BOOL kb_no_min_sm(id self,SEL selector)
{
    BOOL orig=((BOOL(*)(id,SEL))kb_sm_min_original)(self,selector);
    if(orig && __atomic_fetch_add(&kb_hw_logged,1,__ATOMIC_RELAXED)<12)
        fprintf(stderr,"Pong keyboard[%s]: -[_UIKeyboardStateManager isMinimized] orig=%d -> 0\n",getprogname(),(int)orig);
    return NO;
}
static void keyboard_touch_policy(void)
{
    if(keyboard_hw_policy_installed || boot_option("pong_hw_kbd=1"))return;
    Class kb=objc_lookUpClass("UIKeyboard");
    Class impl=objc_lookUpClass("UIKeyboardImpl");
    Class scene=objc_lookUpClass("UIKeyboardSceneDelegate");
    Class sm=objc_lookUpClass("_UIKeyboardStateManager");
    if(!kb && !impl)return;
    unsigned installed=0;
    Method m=kb?class_getClassMethod(kb,sel_registerName("isInHardwareKeyboardMode")):NULL;
    if(!kb_class_hw_original && method_abi(m,"Bc",0,"")) {
        kb_class_hw_original=method_setImplementation(m,(IMP)kb_no_hw_class);installed++;
    }
    m=impl?class_getInstanceMethod(impl,sel_registerName("isInHardwareKeyboardMode")):NULL;
    if(!kb_impl_hw_original && method_abi(m,"Bc",0,"")) {
        kb_impl_hw_original=method_setImplementation(m,(IMP)kb_no_hw_impl);installed++;
    }
    m=impl?class_getInstanceMethod(impl,sel_registerName("isMinimized")):NULL;
    if(!kb_impl_min_original && method_abi(m,"Bc",0,"")) {
        kb_impl_min_original=method_setImplementation(m,(IMP)kb_no_min_impl);installed++;
    }
    m=scene?class_getInstanceMethod(scene,sel_registerName("isMinimized")):NULL;
    if(!kb_scene_min_original && method_abi(m,"Bc",0,"")) {
        kb_scene_min_original=method_setImplementation(m,(IMP)kb_no_min_scene);installed++;
    }
    m=sm?class_getInstanceMethod(sm,sel_registerName("isInHardwareKeyboardMode")):NULL;
    if(!kb_sm_hw_original && method_abi(m,"Bc",0,"")) {
        kb_sm_hw_original=method_setImplementation(m,(IMP)kb_no_hw_sm);installed++;
    }
    m=sm?class_getInstanceMethod(sm,sel_registerName("isMinimized")):NULL;
    if(!kb_sm_min_original && method_abi(m,"Bc",0,"")) {
        kb_sm_min_original=method_setImplementation(m,(IMP)kb_no_min_sm);installed++;
    }
    if(installed) {
        keyboard_hw_policy_installed=true;
        fprintf(stderr,"Pong keyboard[%s]: touch keyboard policy installed hooks=%u\n",getprogname(),installed);
    }
    keyboard_traits_policy();
}
static void keyboard_retire_old_images(void)
{
    const char *marker="/private/var/mobile/Library/Caches/.pong-keyboard-phone152";
    struct stat st={0};if(lstat(marker,&st)==0)return;
    // Only rendered key images are disposable. Do not touch learned words,
    // replacements, input modes or the keyboard dictionaries/databases.
    Class manager=objc_lookUpClass("NSFileManager");
    if(!manager)return;
    id files=((id(*)(id,SEL))objc_msgSend)((id)manager,sel_registerName("defaultManager"));
    SEL remove=sel_registerName("removeItemAtPath:error:");
    if(!method_abi(class_getInstanceMethod(manager,remove),"B",2,"@^"))return;
    id path=(id)CFSTR("/private/var/mobile/Library/Caches/com.apple.keyboards/images");
    const char *images="/private/var/mobile/Library/Caches/com.apple.keyboards/images";
    const int present=lstat(images,&st);
    bool done=present!=0 && errno==ENOENT;
    if(present==0 && S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode))
        done=((BOOL(*)(id,SEL,id,id *))objc_msgSend)(files,remove,path,NULL);
    if(done) {
        int fd=open(marker,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);
        if(fd>=0)close(fd);
    }
}
static long long keyboard_phone_idiom(id self,SEL selector)
{(void)self;(void)selector;return 0; /* UIUserInterfaceIdiomPhone */}
static void keyboard_phone_image(const struct mach_header *header,intptr_t slide)
{
    (void)header;(void)slide;
    if(keyboard_phone_installed)return;
    Class cls=objc_lookUpClass("UIDevice");
    Method method=cls?class_getInstanceMethod(cls,sel_registerName("userInterfaceIdiom")):NULL;
    if(!method_abi(method,"q",0,""))return;
    // InputUI is a separate native process: the SpringBoard-only phone
    // adapter never reached its keyboard/number keyplane layout decisions.
    // Use UIKit's phone layout/resources, not a coordinate/123-key emulation.
    method_setImplementation(method,(IMP)keyboard_phone_idiom);
    keyboard_phone_installed=true;
    fprintf(stderr,"Pong keyboard: InputUI native phone idiom selected\n");
}
static void keyboard_native_refresh(void *unused)
{
    (void)unused;
    Class cls=objc_lookUpClass("TIPreferencesController");
    SEL shared=sel_registerName("sharedPreferencesController");
    SEL update=sel_registerName("updateInputModes:");
    SEL shown=sel_registerName("setKeyboardShownByTouch:");
    SEL sync=sel_registerName("synchronizePreferences");
    if(!method_abi(class_getClassMethod(cls,shared),"@",0,"") ||
       !method_abi(class_getInstanceMethod(cls,update),"v",1,"@") ||
       !(method_abi(class_getInstanceMethod(cls,shown),"v",1,"B") ||
         method_abi(class_getInstanceMethod(cls,shown),"v",1,"c")))return;
    CFTypeRef list=CFPreferencesCopyValue(CFSTR("AppleKeyboards"),kCFPreferencesAnyApplication,
        kCFPreferencesCurrentUser,kCFPreferencesAnyHost);
    if(!list || CFGetTypeID(list)!=CFArrayGetTypeID() || !CFArrayGetCount(list)){if(list)CFRelease(list);return;}
    id prefs=((id(*)(id,SEL))objc_msgSend)((id)cls,shared);
    if(prefs) {
        // Use the selected OS's setter to register language preferences,
        // update its cache and issue its normal input-mode notifications.
        ((void(*)(id,SEL,id))objc_msgSend)(prefs,update,(id)list);
        ((void(*)(id,SEL,BOOL))objc_msgSend)(prefs,shown,YES);
        if(method_abi(class_getInstanceMethod(cls,sync),"v",0,""))
            ((void(*)(id,SEL))objc_msgSend)(prefs,sync);
        fprintf(stderr,"Pong keyboard: native TextInput modes refreshed count=%ld; touch keyboard enabled\n",(long)CFArrayGetCount(list));
    }
    CFRelease(list);
}
static void keyboard_native_image(const struct mach_header *header,intptr_t slide)
{
    (void)header;(void)slide;
    if(keyboard_native_scheduled || !objc_lookUpClass("TIPreferencesController"))return;
    keyboard_native_scheduled=true;
    // Never execute ObjC preference setters while dyld is loading images.
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,2*NSEC_PER_SEC),dispatch_get_main_queue(),NULL,keyboard_native_refresh);
}
static void keyboard_inputui_image(const struct mach_header *header,intptr_t slide)
{
    metal_gmem_image(header,slide);
    metal_iosurface_sync_policy();
    container_persona_policy();
    keyboard_touch_policy();
    keyboard_traits_policy();
    keyboard_native_image(header,slide);
    int mode=kb_detect_ipad_mode();
    if(!keyboard_screen_adapter_installed && mode>=2) {
        Class scr=objc_lookUpClass("UIScreen");
        if(scr) {
            keyboard_ipad_mode=mode;
            unsigned hooked=0;
            Method m=class_getInstanceMethod(scr,sel_registerName("_referenceBounds"));
            if(method_abi(m,"{",0,"")){kb_screen_ref_original=method_setImplementation(m,(IMP)kb_screen_ref_hook);hooked++;}
            m=class_getInstanceMethod(scr,sel_registerName("_unjailedReferenceBounds"));
            if(method_abi(m,"{",0,"")){kb_screen_unj_original=method_setImplementation(m,(IMP)kb_screen_unj_hook);hooked++;}
            m=class_getInstanceMethod(scr,sel_registerName("_mainSceneReferenceBounds"));
            if(method_abi(m,"{",0,"")){kb_screen_main_original=method_setImplementation(m,(IMP)kb_screen_main_hook);hooked++;}
            m=class_getInstanceMethod(scr,sel_registerName("nativeBounds"));
            if(method_abi(m,"{",0,"")){kb_screen_nat_original=method_setImplementation(m,(IMP)kb_screen_nat_hook);hooked++;}
            if(hooked) {
                keyboard_screen_adapter_installed=true;
                fprintf(stderr,"Pong keyboard[InputUI]: UIScreen ref adapter mode=%d hooked=%u\n",mode,hooked);
            }
        }
    }
}

/* NativeBridgeMetalFrontend's NBTexture -buffer returns nil for IOSurface
 * textures (per Metal spec), which caused syncActiveImports() in existing
 * SystemOS PongMetalBridge.dylib to skip tu_darwin_sync_host_batch for all
 * IOSurface BOs. Those BOs never set useExplicitSync(true), forcing the
 * kernel to brute-force dc civac every held IOSurface BO on every submit.
 * Auto-disables once NBTexture implements -backingBuffer (fixed bridge). */
typedef int32_t (*metal_sync_batch_fn)(const uint64_t *,uint32_t,uint32_t,uint64_t *);
static bool metal_sync_installed;
static bool metal_gmem_checked,metal_gmem_enabled,metal_gmem_patched;
static bool metal_scanout_opt;
static bool metal_surf_diag_enabled;
static bool metal_is_webkit_gpu;
static Class metal_buf_cls;
static IMP metal_cb_commit_original,metal_cb_finish_original,metal_newtex_surf_original;
static SEL metal_sel_surfaces,metal_sel_owners,metal_sel_committed,metal_sel_failed,metal_sel_encfail,metal_sel_status,metal_sel_iosurface;
static SEL metal_sel_wrapped,metal_sel_set_wrapped,metal_sel_length,metal_sel_iskind,metal_sel_pf,metal_sel_usage,metal_sel_allocsize;
static void *(*metal_iosurf_base)(void *);
static size_t (*metal_iosurf_size)(void *);
static uint32_t (*metal_iosurf_id)(void *);
static uint32_t (*metal_iosurf_fmt)(void *);
static size_t (*metal_iosurf_planes)(void *);
static size_t (*metal_iosurf_w)(void *);
static size_t (*metal_iosurf_h)(void *);
static size_t (*metal_iosurf_row)(void *);
static size_t (*metal_iosurf_prow)(void *,size_t);
static const char *(*metal_nmb_last_error)(void);
static void (*metal_release_idle_imports)(void);
static metal_sync_batch_fn metal_sync_batch_cached;
static unsigned metal_sync_reported,metal_scanout_reported,metal_surf_diag_logged,metal_surf_fail_logged;
static unsigned metal_wk_calls,metal_wk_mem_bucket,metal_wk_trim_bucket;
static uint32_t metal_surf_diag_seen[256];
static unsigned metal_surf_diag_seen_n;
static void *metal_scanout_seen[8];
static unsigned metal_scanout_seen_n;

static void metal_console_log(const char *msg)
{
    fputs(msg,stderr);
    if(metal_is_webkit_gpu) {
        int fd=open("/dev/console",O_WRONLY|O_NOCTTY);
        if(fd>=0){(void)write(fd,msg,strlen(msg));close(fd);}
    }
}

static void metal_extend_exec_inject(void)
{
    char cur[1024]={};
    size_t sz=sizeof(cur)-1;
    if(sysctlbyname("kern.exec_inject",cur,&sz,NULL,0)!=0 || !cur[0])return;
    if(strstr(cur,"com.apple.WebKit.GPU"))return;
    const char *add=" com.apple.WebKit.GPU";
    char next[1024]={};
    const char *semi=strchr(cur,';');
    if(semi) {
        size_t head=(size_t)(semi-cur);
        if(head+strlen(add)+strlen(semi)+1>=sizeof(next))return;
        memcpy(next,cur,head);
        memcpy(next+head,add,strlen(add));
        strlcpy(next+head+strlen(add),semi,sizeof(next)-head-strlen(add));
    } else {
        if(strlen(cur)+strlen(add)+1>=sizeof(next))return;
        snprintf(next,sizeof(next),"%s%s",cur,add);
    }
    int rc=sysctlbyname("kern.exec_inject",NULL,NULL,next,strlen(next)+1);
    fprintf(stderr,"Pong Metal18[%s]: exec_inject added com.apple.WebKit.GPU (rc=%d errno=%d)\n",getprogname(),rc,rc?errno:0);
}

static id metal_newtex_surf_hook(id self,SEL selector,id desc,void *surface,unsigned long plane)
{
    id tex=((id(*)(id,SEL,id,void *,unsigned long))metal_newtex_surf_original)(self,selector,desc,surface,plane);
    if(!surface)return tex;
    const char *err1=NULL,*err2=NULL;
    bool retried=false;
    if(!tex) {
        err1=metal_nmb_last_error?metal_nmb_last_error():"?";
        if(metal_release_idle_imports) {
            retried=true;
            metal_release_idle_imports();
            tex=((id(*)(id,SEL,id,void *,unsigned long))metal_newtex_surf_original)(self,selector,desc,surface,plane);
            if(!tex)err2=metal_nmb_last_error?metal_nmb_last_error():"?";
        }
    }
    if(metal_is_webkit_gpu) {
        unsigned calls=__atomic_add_fetch(&metal_wk_calls,1,__ATOMIC_RELAXED);
        if((calls&15u)==1u) {
            task_vm_info_data_t vmi={};
            mach_msg_type_number_t cnt=TASK_VM_INFO_COUNT;
            if(task_info(mach_task_self(),TASK_VM_INFO,(task_info_t)&vmi,&cnt)==KERN_SUCCESS) {
                unsigned mb=(unsigned)(vmi.phys_footprint>>20);
                unsigned bucket=mb/64u;
                unsigned prev=__atomic_load_n(&metal_wk_mem_bucket,__ATOMIC_RELAXED);
                if(bucket>prev && __atomic_compare_exchange_n(&metal_wk_mem_bucket,&prev,bucket,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {
                    unsigned long mtl_b=metal_sel_allocsize?((unsigned long(*)(id,SEL))objc_msgSend)(self,metal_sel_allocsize):0;
                    char mline[192];
                    snprintf(mline,sizeof(mline),"Pong MemDiag[WebKit.GPU]: phys=%uMiB mtl=%luMiB calls=%u\n",mb,mtl_b>>20,calls);
                    metal_console_log(mline);
                }
                if(mb>=224u && metal_release_idle_imports) {
                    unsigned tb=mb/32u;
                    unsigned ptk=__atomic_load_n(&metal_wk_trim_bucket,__ATOMIC_RELAXED);
                    if(tb>ptk && __atomic_compare_exchange_n(&metal_wk_trim_bucket,&ptk,tb,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED))
                        metal_release_idle_imports();
                }
            }
        }
    }
    uint32_t sid=metal_iosurf_id?metal_iosurf_id(surface):0;
    size_t w=metal_iosurf_w?metal_iosurf_w(surface):0;
    size_t h=metal_iosurf_h?metal_iosurf_h(surface):0;
    if(!tex || retried) {
        if(__atomic_fetch_add(&metal_surf_fail_logged,1,__ATOMIC_RELAXED)<80) {
            uint32_t fmt=metal_iosurf_fmt?metal_iosurf_fmt(surface):0;
            size_t planes=metal_iosurf_planes?metal_iosurf_planes(surface):0;
            size_t row=(planes && metal_iosurf_prow)?metal_iosurf_prow(surface,(size_t)plane):(metal_iosurf_row?metal_iosurf_row(surface):0);
            size_t alloc=metal_iosurf_size?metal_iosurf_size(surface):0;
            unsigned long mtl_pf=desc?((unsigned long(*)(id,SEL))objc_msgSend)(desc,metal_sel_pf):0;
            unsigned long mtl_use=desc?((unsigned long(*)(id,SEL))objc_msgSend)(desc,metal_sel_usage):0;
            void *base=metal_iosurf_base?metal_iosurf_base(surface):NULL;
            char line[320];
            snprintf(line,sizeof(line),"Pong SurfFail[%s]: id=%u %zux%zu fmt=%08x pl=%lu/%zu row=%zu alloc=%zu base=%p mtlPf=%lu use=0x%lx retry=%d ok=%d err1=%s err2=%s\n",
                getprogname(),sid,w,h,fmt,plane,planes,row,alloc,base,mtl_pf,mtl_use,(int)retried,tex!=nil,err1?err1:"-",err2?err2:"-");
            metal_console_log(line);
        }
        return tex;
    }
    if(!metal_surf_diag_enabled)return tex;
    bool safari_tile=(w==1024 || h==1024 || w==776 || w==976 || h==684);
    if(!safari_tile)return tex;
    bool seen=false;
    for(unsigned i=0;i<metal_surf_diag_seen_n;i++)if(metal_surf_diag_seen[i]==sid){seen=true;break;}
    if(seen)return tex;
    if(metal_surf_diag_seen_n<256)metal_surf_diag_seen[metal_surf_diag_seen_n++]=sid;
    if(__atomic_fetch_add(&metal_surf_diag_logged,1,__ATOMIC_RELAXED)<120) {
        uint32_t fmt=metal_iosurf_fmt?metal_iosurf_fmt(surface):0;
        size_t planes=metal_iosurf_planes?metal_iosurf_planes(surface):0;
        size_t row=(planes && metal_iosurf_prow)?metal_iosurf_prow(surface,(size_t)plane):(metal_iosurf_row?metal_iosurf_row(surface):0);
        size_t alloc=metal_iosurf_size?metal_iosurf_size(surface):0;
        unsigned long mtl_pf=desc?((unsigned long(*)(id,SEL))objc_msgSend)(desc,metal_sel_pf):0;
        unsigned long mtl_use=desc?((unsigned long(*)(id,SEL))objc_msgSend)(desc,metal_sel_usage):0;
        void *base=metal_iosurf_base?metal_iosurf_base(surface):NULL;
        const uint32_t *px=(const uint32_t *)base;
        uint32_t p0=(px && alloc>=16)?px[0]:0,p1=(px && alloc>=16)?px[alloc/8]:0;
        char line[256];
        snprintf(line,sizeof(line),"Pong SurfDiag[%s]: id=%u %zux%zu fmt=%08x pl=%lu/%zu row=%zu alloc=%zu mtlPf=%lu use=0x%lx px=%08x/%08x\n",
            getprogname(),sid,w,h,fmt,plane,planes,row,alloc,mtl_pf,mtl_use,p0,p1);
        metal_console_log(line);
    }
    return tex;
}

/* Unlock Adreno 730's 2 MiB on-chip GMEM tile cache (TU_DEBUG=nocb) when
 * pong_gmem=1 is passed in boot-args, patching PongAdrenoMetal's "sysmem,nocb"
 * literal before openDevice() calls setenv("TU_DEBUG", ...). */
static void metal_gmem_image(const struct mach_header *header,intptr_t slide)
{
    if(metal_gmem_patched || !header || header->magic!=MH_MAGIC_64)return;
    if(!metal_gmem_checked) {
        metal_gmem_checked=true;
        metal_gmem_enabled=boot_option("pong_gmem=1");
    }
    if(!metal_gmem_enabled)return;
    Dl_info info={0};
    if(!dladdr(header,&info) || !info.dli_fname || !strstr(info.dli_fname,"PongAdrenoMetal"))return;
    const struct mach_header_64 *h=(const struct mach_header_64 *)header;
    const struct load_command *lc=(const struct load_command *)(h+1);
    const char *end=(const char *)lc+h->sizeofcmds;
    for(uint32_t i=0;i<h->ncmds;i++) {
        if((const char *)lc+sizeof(*lc)>end || lc->cmdsize<sizeof(*lc) ||
           lc->cmdsize>(size_t)(end-(const char *)lc))return;
        if(lc->cmd==LC_SEGMENT_64 && lc->cmdsize>=sizeof(struct segment_command_64)) {
            const struct segment_command_64 *seg=(const struct segment_command_64 *)lc;
            if(!strcmp(seg->segname,"__TEXT")) {
                const struct section_64 *sect=(const struct section_64 *)(seg+1);
                for(uint32_t s=0;s<seg->nsects;s++) {
                    if(strcmp(sect[s].sectname,"__cstring")!=0 || sect[s].size<12)continue;
                    const char *base=(const char *)((uintptr_t)sect[s].addr+(uintptr_t)slide);
                    const size_t sz=(size_t)sect[s].size;
                    for(size_t off=0;off+12<=sz;off++) {
                        if((off==0 || base[off-1]=='\0') && memcmp(base+off,"sysmem,nocb",12)==0) {
                            uintptr_t target=(uintptr_t)(base+off);
                            vm_address_t page=(vm_address_t)(target&~(uintptr_t)(vm_page_size-1));
                            vm_size_t span=((target+12)>(uintptr_t)(page+vm_page_size))?vm_page_size*2:vm_page_size;
                            if(vm_protect(mach_task_self(),page,span,FALSE,VM_PROT_READ|VM_PROT_WRITE|VM_PROT_COPY)==KERN_SUCCESS) {
                                memcpy((void *)target,"nocb\0\0\0\0\0\0\0\0",12);
                                (void)vm_protect(mach_task_self(),page,span,FALSE,VM_PROT_READ|VM_PROT_EXECUTE);
                                metal_gmem_patched=true;
                                fprintf(stderr,"Pong Metal18: unlocked Adreno GMEM (TU_DEBUG=sysmem,nocb -> nocb)\n");
                            }
                            return;
                        }
                    }
                }
            }
        }
        lc=(const struct load_command *)((const char *)lc+lc->cmdsize);
    }
}

static bool metal_scanout_seen_has(void *p)
{
    for(unsigned i=0;i<metal_scanout_seen_n;i++)if(metal_scanout_seen[i]==p)return true;
    return false;
}
static void metal_scanout_seen_add(void *p)
{
    if(!p || metal_scanout_seen_has(p))return;
    if(metal_scanout_seen_n<8)metal_scanout_seen[metal_scanout_seen_n++]=p;
}
static bool metal_scanout_find_pair(id cb,id *b0_out,id *b1_out,void **w0_out,void **w1_out)
{
    if(!metal_scanout_opt)return false;
    id surfs=((id(*)(id,SEL))objc_msgSend)(cb,metal_sel_surfaces);
    if(surfs && CFSetGetCount((CFSetRef)surfs)!=0)return false;
    id owners=((id(*)(id,SEL))objc_msgSend)(cb,metal_sel_owners);
    if(!owners || CFSetGetCount((CFSetRef)owners)!=2)return false;
    const void *vals[2]={NULL,NULL};
    CFSetGetValues((CFSetRef)owners,vals);
    id b0=(id)vals[0],b1=(id)vals[1];
    if(!b0 || !b1)return false;
    if(!((BOOL(*)(id,SEL,Class))objc_msgSend)(b0,metal_sel_iskind,metal_buf_cls) ||
       !((BOOL(*)(id,SEL,Class))objc_msgSend)(b1,metal_sel_iskind,metal_buf_cls))return false;
    unsigned long l0=((unsigned long(*)(id,SEL))objc_msgSend)(b0,metal_sel_length);
    unsigned long l1=((unsigned long(*)(id,SEL))objc_msgSend)(b1,metal_sel_length);
    if(l0<16ul*1024ul*1024ul || l1<16ul*1024ul*1024ul)return false;
    void *w0=((void *(*)(id,SEL))objc_msgSend)(b0,metal_sel_wrapped);
    void *w1=((void *(*)(id,SEL))objc_msgSend)(b1,metal_sel_wrapped);
    if(!w0 || !w1)return false;
    *b0_out=b0;*b1_out=b1;*w0_out=w0;*w1_out=w1;
    return true;
}

static metal_sync_batch_fn metal_sync_resolve_batch(void)
{
    metal_sync_batch_fn fn=__atomic_load_n(&metal_sync_batch_cached,__ATOMIC_ACQUIRE);
    if(fn)return fn;
    fn=(metal_sync_batch_fn)dlsym(RTLD_DEFAULT,"tu_darwin_sync_host_batch");
    if(!fn) {
        for(uint32_t i=0,n=_dyld_image_count();i<n && !fn;i++) {
            const char *path=_dyld_get_image_name(i);
            if(!path || !strstr(path,"libvulkan_freedreno.dylib"))continue;
            void *h=dlopen(path,RTLD_NOW|RTLD_NOLOAD);
            if(!h)continue;
            fn=(metal_sync_batch_fn)dlsym(h,"tu_darwin_sync_host_batch");
            dlclose(h);
        }
    }
    if(fn)__atomic_store_n(&metal_sync_batch_cached,fn,__ATOMIC_RELEASE);
    return fn;
}

static void metal_sync_surfaces(id cb,uint32_t phase)
{
    id surfs=((id(*)(id,SEL))objc_msgSend)(cb,metal_sel_surfaces);
    if(!surfs)return;
    CFIndex count=CFSetGetCount((CFSetRef)surfs);
    if(count<=0)return;
    metal_sync_batch_fn batch=metal_sync_resolve_batch();
    if(!batch)return;
    uint64_t pg=(uint64_t)getpagesize();
    if(pg<4096u || (pg&(pg-1u)))pg=4096u;
    const void *stack_vals[128];
    const void **vals=stack_vals;
    if(count>128) {
        vals=(const void **)malloc((size_t)count*sizeof(*vals));
        if(!vals)return;
    }
    CFSetGetValues((CFSetRef)surfs,vals);
    uint64_t words[128];
    uint32_t n=0;
    for(CFIndex i=0;i<count;i++) {
        id tex=(id)vals[i];
        if(!tex)continue;
        void *surf=((void *(*)(id,SEL))objc_msgSend)(tex,metal_sel_iosurface);
        if(!surf)continue;
        uint64_t base=(uint64_t)(uintptr_t)metal_iosurf_base(surf);
        size_t alloc=metal_iosurf_size(surf);
        if(!base || !alloc || (base&4095u) || alloc>(size_t)(UINT64_MAX-pg))continue;
        uint64_t len=((uint64_t)alloc+pg-1u)&~(pg-1u);
        bool dup=false;
        for(uint32_t j=0;j<n;j++) {
            if(words[2*j]==base && words[2*j+1]==len){dup=true;break;}
        }
        if(dup)continue;
        words[2*n]=base;
        words[2*n+1]=len;
        n++;
        if(n==64) {
            uint64_t covered=0;
            int32_t rc=batch(words,n,phase,&covered);
            if(rc==0 && covered && __atomic_fetch_add(&metal_sync_reported,1,__ATOMIC_RELAXED)==0) {
                char msg[160];
                snprintf(msg,sizeof(msg),"Pong Metal18[%s]: IOSurface explicit sync active (phase=%u count=%u covered=0x%llx)\n",
                    getprogname(),phase,n,(unsigned long long)covered);
                metal_console_log(msg);
            }
            n=0;
        }
    }
    if(n>0) {
        uint64_t covered=0;
        int32_t rc=batch(words,n,phase,&covered);
        if(rc==0 && covered && __atomic_fetch_add(&metal_sync_reported,1,__ATOMIC_RELAXED)==0) {
            char msg[160];
            snprintf(msg,sizeof(msg),"Pong Metal18[%s]: IOSurface explicit sync active (phase=%u count=%u covered=0x%llx)\n",
                getprogname(),phase,n,(unsigned long long)covered);
            metal_console_log(msg);
        }
    }
    if(vals!=stack_vals)free(vals);
}

static void metal_cb_commit_hook(id self,SEL selector)
{
    id b0=nil,b1=nil;void *w0=NULL,*w1=NULL;
    if(!((BOOL(*)(id,SEL))objc_msgSend)(self,metal_sel_committed) &&
       !((id(*)(id,SEL))objc_msgSend)(self,metal_sel_encfail)) {
        if(metal_scanout_find_pair(self,&b0,&b1,&w0,&w1)) {
            if(metal_scanout_seen_has(w0) && metal_scanout_seen_has(w1)) {
                ((void(*)(id,SEL,void *))objc_msgSend)(b0,metal_sel_set_wrapped,NULL);
                ((void(*)(id,SEL,void *))objc_msgSend)(b1,metal_sel_set_wrapped,NULL);
                ((void(*)(id,SEL))metal_cb_commit_original)(self,selector);
                ((void(*)(id,SEL,void *))objc_msgSend)(b0,metal_sel_set_wrapped,w0);
                ((void(*)(id,SEL,void *))objc_msgSend)(b1,metal_sel_set_wrapped,w1);
                if(__atomic_fetch_add(&metal_scanout_reported,1,__ATOMIC_RELAXED)==0)
                    fprintf(stderr,"Pong Metal18: scanout_opaque zero-flush active (skipping 82 MiB/frame dc civac)\n");
                return;
            }
            ((void(*)(id,SEL))metal_cb_commit_original)(self,selector);
            metal_scanout_seen_add(w0);
            metal_scanout_seen_add(w1);
            return;
        }
        metal_sync_surfaces(self,2);
    }
    ((void(*)(id,SEL))metal_cb_commit_original)(self,selector);
}

static void metal_cb_finish_hook(id self,SEL selector)
{
    id b0=nil,b1=nil;void *w0=NULL,*w1=NULL;
    if(metal_scanout_find_pair(self,&b0,&b1,&w0,&w1) &&
       metal_scanout_seen_has(w0) && metal_scanout_seen_has(w1)) {
        ((void(*)(id,SEL,void *))objc_msgSend)(b0,metal_sel_set_wrapped,NULL);
        ((void(*)(id,SEL,void *))objc_msgSend)(b1,metal_sel_set_wrapped,NULL);
        ((void(*)(id,SEL))metal_cb_finish_original)(self,selector);
        ((void(*)(id,SEL,void *))objc_msgSend)(b0,metal_sel_set_wrapped,w0);
        ((void(*)(id,SEL,void *))objc_msgSend)(b1,metal_sel_set_wrapped,w1);
        return;
    }
    if(!((BOOL(*)(id,SEL))objc_msgSend)(self,metal_sel_failed) &&
       ((unsigned long(*)(id,SEL))objc_msgSend)(self,metal_sel_status)==4ul)
        metal_sync_surfaces(self,1);
    ((void(*)(id,SEL))metal_cb_finish_original)(self,selector);
}

static void metal_iosurface_sync_policy(void)
{
    if(metal_sync_installed)return;
    Class cb=objc_lookUpClass("NBCommandBuffer");
    Class tex=objc_lookUpClass("NBTexture");
    if(!cb || !tex)return;
    if(class_getInstanceMethod(tex,sel_registerName("backingBuffer"))) {
        metal_sync_installed=true;
        return;
    }
    SEL s_commit=sel_registerName("commit");
    SEL s_finish=sel_registerName("finish");
    SEL s_surfaces=sel_registerName("surfaces");
    SEL s_committed=sel_registerName("committed");
    SEL s_failed=sel_registerName("failedLocally");
    SEL s_encfail=sel_registerName("encodeFailure");
    SEL s_status=sel_registerName("status");
    SEL s_iosurf=sel_registerName("iosurface");
    Method m_commit=class_getInstanceMethod(cb,s_commit);
    Method m_finish=class_getInstanceMethod(cb,s_finish);
    if(!method_abi(m_commit,"v",0,"") || !method_abi(m_finish,"v",0,"") ||
       !method_abi(class_getInstanceMethod(cb,s_surfaces),"@",0,"") ||
       !method_abi(class_getInstanceMethod(cb,s_committed),"Bc",0,"") ||
       !method_abi(class_getInstanceMethod(cb,s_failed),"Bc",0,"") ||
       !method_abi(class_getInstanceMethod(cb,s_encfail),"@",0,"") ||
       !method_abi(class_getInstanceMethod(cb,s_status),"Qq",0,"") ||
       !method_abi(class_getInstanceMethod(tex,s_iosurf),"^",0,""))return;
    void *(*base_fn)(void *)=(void *(*)(void *))dlsym(RTLD_DEFAULT,"IOSurfaceGetBaseAddress");
    size_t (*size_fn)(void *)=(size_t (*)(void *))dlsym(RTLD_DEFAULT,"IOSurfaceGetAllocSize");
    if(!base_fn || !size_fn)return;
    metal_sel_surfaces=s_surfaces;
    metal_sel_committed=s_committed;
    metal_sel_failed=s_failed;
    metal_sel_encfail=s_encfail;
    metal_sel_status=s_status;
    metal_sel_iosurface=s_iosurf;
    metal_iosurf_base=base_fn;
    metal_iosurf_size=size_fn;
    const char *prog=getprogname();
    bool is_bb=prog && strcmp(prog,"backboardd")==0;
    bool is_wkgpu=prog && strcmp(prog,"com.apple.WebKit.GPU")==0;
    metal_is_webkit_gpu=is_wkgpu;
    metal_surf_diag_enabled=boot_option("pong_surf_diag=1");
    if(is_bb && boot_option("pong_scanout_opt=1")) {
        Class buf=objc_lookUpClass("NBBuffer");
        SEL s_owners=sel_registerName("resourceOwners");
        SEL s_wrap=sel_registerName("wrapped");
        SEL s_setwrap=sel_registerName("setWrapped:");
        SEL s_len=sel_registerName("length");
        SEL s_kind=sel_registerName("isKindOfClass:");
        if(buf &&
           method_abi(class_getInstanceMethod(cb,s_owners),"@",0,"") &&
           method_abi(class_getInstanceMethod(buf,s_wrap),"^",0,"") &&
           method_abi(class_getInstanceMethod(buf,s_setwrap),"v",1,"^") &&
           method_abi(class_getInstanceMethod(buf,s_len),"Qq",0,"") &&
           method_abi(class_getInstanceMethod(buf,s_kind),"Bc",1,"#")) {
            metal_buf_cls=buf;
            metal_sel_owners=s_owners;
            metal_sel_wrapped=s_wrap;
            metal_sel_set_wrapped=s_setwrap;
            metal_sel_length=s_len;
            metal_sel_iskind=s_kind;
            metal_scanout_opt=true;
        }
    }
    if(is_bb || is_wkgpu) {
        Class dev=objc_lookUpClass("NativeBridgeMetalDevice");
        const char *dev_name="NativeBridgeMetalDevice";
        if(!dev){dev=objc_lookUpClass("NBDeviceMethods");dev_name="NBDeviceMethods";}
        SEL s_newtex=sel_registerName("newTextureWithDescriptor:iosurface:plane:");
        Method mt=dev?class_getInstanceMethod(dev,s_newtex):NULL;
        if(method_abi(mt,"@",3,"@^Q") && !metal_newtex_surf_original) {
            metal_iosurf_id=(uint32_t(*)(void *))dlsym(RTLD_DEFAULT,"IOSurfaceGetID");
            metal_iosurf_fmt=(uint32_t(*)(void *))dlsym(RTLD_DEFAULT,"IOSurfaceGetPixelFormat");
            metal_iosurf_planes=(size_t(*)(void *))dlsym(RTLD_DEFAULT,"IOSurfaceGetPlaneCount");
            metal_iosurf_w=(size_t(*)(void *))dlsym(RTLD_DEFAULT,"IOSurfaceGetWidth");
            metal_iosurf_h=(size_t(*)(void *))dlsym(RTLD_DEFAULT,"IOSurfaceGetHeight");
            metal_iosurf_row=(size_t(*)(void *))dlsym(RTLD_DEFAULT,"IOSurfaceGetBytesPerRow");
            metal_iosurf_prow=(size_t(*)(void *,size_t))dlsym(RTLD_DEFAULT,"IOSurfaceGetBytesPerRowOfPlane");
            metal_sel_pf=sel_registerName("pixelFormat");
            metal_sel_usage=sel_registerName("usage");
            metal_sel_allocsize=sel_registerName("currentAllocatedSize");
            metal_newtex_surf_original=method_getImplementation(mt);
            Dl_info dli={0};
            if(dladdr((void *)metal_newtex_surf_original,&dli) && dli.dli_fname) {
                void *mh=dlopen(dli.dli_fname,RTLD_NOW|RTLD_NOLOAD);
                if(mh) {
                    metal_nmb_last_error=(const char *(*)(void))dlsym(mh,"nmb_last_error");
                    metal_release_idle_imports=(void (*)(void))dlsym(mh,"native_bridge_metal_release_idle_imports");
                    dlclose(mh);
                }
            }
            if(!metal_nmb_last_error)metal_nmb_last_error=(const char *(*)(void))dlsym(RTLD_DEFAULT,"nmb_last_error");
            if(!metal_release_idle_imports)metal_release_idle_imports=(void (*)(void))dlsym(RTLD_DEFAULT,"native_bridge_metal_release_idle_imports");
            method_setImplementation(mt,(IMP)metal_newtex_surf_hook);
            char iline[192];
            snprintf(iline,sizeof(iline),"Pong SurfDiag[%s]: probe installed on %s (err=%d trim=%d)\n",
                prog,dev_name,metal_nmb_last_error!=NULL,metal_release_idle_imports!=NULL);
            metal_console_log(iline);
        }
    }
    metal_cb_commit_original=method_getImplementation(m_commit);
    metal_cb_finish_original=method_getImplementation(m_finish);
    method_setImplementation(m_commit,(IMP)metal_cb_commit_hook);
    method_setImplementation(m_finish,(IMP)metal_cb_finish_hook);
    metal_sync_installed=true;
    {
        char sline[160];
        snprintf(sline,sizeof(sline),"Pong Metal18[%s]: installed NBCommandBuffer IOSurface sync shim (scanout_opt=%d)\n",
            prog?prog:"?",(int)metal_scanout_opt);
        metal_console_log(sline);
    }
}

static void keyboard_app_image(const struct mach_header *header,intptr_t slide)
{
    metal_gmem_image(header,slide);
    metal_iosurface_sync_policy();
    keyboard_touch_policy();
    keyboard_traits_policy();
}
static bool known_system_process(const char *name)
{
    static const char *const known[]={
        "SpringBoard","Preferences","MobilePhone","backboardd","wifid",
        "PowerUIAgent","SBRendererService","contextstored","PosterBoard",
        "CollectionsPoster","LegacyPoster","WallpaperSettingsIntents",
        "runningboardd","installd","pkd","lsd","usermanagerd",
        "containermanagerd","containermanagerd_system"
    };
    for(unsigned i=0;i<sizeof(known)/sizeof(known[0]);i++)
        if(!strcmp(name,known[i]))return true;
    return false;
}

__attribute__((constructor)) static void pong_ui18_start(void)
{
    const char *name=getprogname();
    if(!name)return;
    if(!strcmp(name,"InputUI")) {
        (void)dup2(2,1);setvbuf(stdout,NULL,_IONBF,0);setvbuf(stderr,NULL,_IONBF,0);
        fprintf(stderr,"Pong iPadOS18 adapter: InputUI (22H374)\n");
        char product[32]={};size_t length=sizeof(product);
        if((!sysctlbyname("hw.product",product,&length,NULL,0) && !strcmp(product,"iPhone17,1")) ||
           boot_option("pong_kb_phone=1"))
            _dyld_register_func_for_add_image(keyboard_phone_image);
        _dyld_register_func_for_add_image(keyboard_inputui_image);
        return; // Do not import SpringBoard/status-bar/container hooks here.
    }
    if(!strcmp(name,"Sileo")) {
        sileo_directories();
        _dyld_register_func_for_add_image(keyboard_app_image);
        return;
    }
    if(!known_system_process(name)) {
        // Lightweight GUI-app path (Spotlight, MobileSafari, Notes, third-party .app):
        // apply only the 2.8K touch/derived-keyboard geometry policy without
        // touching stdout/stderr, compositor, or daemon container hooks.
        _dyld_register_func_for_add_image(keyboard_app_image);
        return;
    }
    if(!strcmp(name,"SpringBoard")) {
        keyboard_retire_old_images();
        keyboard_defaults();_dyld_register_func_for_add_image(keyboard_native_image);
        pong_audio_volume18_start();
    }
    phone_ui_process=!strcmp(name,"Preferences") || !strcmp(name,"SpringBoard") || !strcmp(name,"MobilePhone");
    // Install the capability answer before status-provider +initialize can
    // cache it during the regular all-images callback below.
    if(phone_ui_process)for(uint32_t i=0,n=_dyld_image_count();i<n;i++)
        phone_gestalt_image(_dyld_get_image_header(i),_dyld_get_image_vmaddr_slide(i));
    if(phone_ui_process) {
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,15*NSEC_PER_SEC),dispatch_get_main_queue(),NULL,phone_repair_existing);
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,35*NSEC_PER_SEC),dispatch_get_main_queue(),NULL,phone_repair_existing);
    }
    /* services42 enabled unsupported restore variants globally. Keep the
     * known phone catalog wrappers and leave native defaults unchanged. */
    wallpaper_paths_process=phone_ui_process || !strcmp(name,"PosterBoard") ||
        !strcmp(name,"CollectionsPoster") || !strcmp(name,"LegacyPoster") ||
        !strcmp(name,"WallpaperSettingsIntents");
    wallpaper_process=boot_option("pong_wallpaper_catalog_override=1") && wallpaper_paths_process;
    (void)dup2(2,1);setvbuf(stdout,NULL,_IONBF,0);setvbuf(stderr,NULL,_IONBF,0);
    fprintf(stderr,"Pong iPadOS18 adapter: %s (22H374)\n",name);
    if(!strcmp(name,"wifid")) {
        metal_extend_exec_inject();
        if(access("/System/Library/LaunchDaemons/dev.unixnu.pong.wifi-bootstrap.plist",F_OK)!=0) {
            const char *wb=access("/pong/wifi-bootstrap",X_OK)==0?"/pong/wifi-bootstrap":
                (access("/private/var/pong/wifi-bootstrap",X_OK)==0?"/private/var/pong/wifi-bootstrap":NULL);
            if(wb) {
                pid_t pid=0;
                char prog[64];
                strlcpy(prog,wb,sizeof(prog));
                char path_env[]="PATH=/usr/bin:/bin:/usr/sbin:/sbin";
                char *argv[]={prog,NULL};
                char *envp[]={path_env,NULL};
                int rc=posix_spawn(&pid,prog,NULL,NULL,argv,envp);
                fprintf(stderr,"Pong Wi-Fi: spawned %s from wifid rc=%d pid=%d\n",prog,rc,(int)pid);
            }
        }
        if(boot_option("pong_boot_snapshot=1"))pong_boot_snapshot_start(name);
        return;
    }
    if(!strcmp(name,"PowerUIAgent")) {
        _dyld_register_func_for_add_image(powerui_image);return;
    }
    if(!strcmp(name,"SBRendererService")) {
        _dyld_register_func_for_add_image(poster_ci_image);return;
    }
    if(!strcmp(name,"contextstored")) {
        _dyld_register_func_for_add_image(context_motion_image);
        return;
    }
    if(strcmp(name,"Preferences")==0)pong_settings18_start();
    // Keep SpringBoard/compositor adapters out of the poster renderer.
    // Only its native storage path and single-user identity are adapted.
    if(!strcmp(name,"PosterBoard")){
        _dyld_register_func_for_add_image(poster_ci_image);
        poster_fatal_capture();_dyld_register_func_for_add_image(poster_image);
        if(boot_option("pong_poster_snapshot=1"))pong_boot_snapshot_start(name);
        return;
    }
    if(strcmp(name,"runningboardd")==0) {
        _dyld_register_func_for_add_image(poster_jetsam_image);
        if(boot_option("pong_boot_snapshot=1"))pong_boot_snapshot_start(name);
        return;
    }
    installd_process=strcmp(name,"installd")==0;
    pluginkit_process=strcmp(name,"pkd")==0;
    if(strcmp(name,"lsd")==0) {
        launchservices_process=true;
        struct sigaction action={0};
        action.sa_sigaction=lsd_abort;action.sa_flags=SA_SIGINFO|SA_RESETHAND;
        sigemptyset(&action.sa_mask);
        (void)sigaction(SIGABRT,&action,NULL);
    }
    if(strcmp(name,"usermanagerd")==0) {
        metal_extend_exec_inject();
        initialize_persona_manifest();return;
    }
    if(strcmp(name,"SpringBoard")==0) {
        springboard_process=true;
        // Physical volume keys stay on the native HID/system event route.
        skip_setup=boot_option("pong_skip_setup=1");
        CFPreferencesSetAppValue(CFSTR("SBDisableAutoDim"),kCFBooleanTrue,kCFPreferencesCurrentApplication);
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC),dispatch_get_main_queue(),NULL,wake_home);
    }
    if(strcmp(name,"backboardd")==0) {
        software_composition=boot_option("pong_ui_software=1");
        scanout_format=true;
        backboard_container();
        metal_extend_exec_inject();
        _dyld_register_func_for_add_image(brightness18_image);
        pong_touch_start();
    }
    _dyld_register_func_for_add_image(compositor_image);
    if(boot_option("pong_boot_snapshot=1"))pong_boot_snapshot_start(name);
}
