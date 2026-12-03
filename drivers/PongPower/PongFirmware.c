/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/vnode.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <IOKit/IOLib.h>
int sheng_fw_open(const char *path,void **handle,uint64_t *size) {
 if(strcmp(path,"/pong/firmware/adsp.mbn"))return EINVAL;
 vnode_t vnode=NULLVP;vfs_context_t ctx=vfs_context_kernel();
 int rc=vnode_open(path,FREAD,0,0,&vnode,ctx);if(rc)return rc;
 struct vnode_attr va;VATTR_INIT(&va);VATTR_WANTED(&va,va_data_size);
 rc=vnode_getattr(vnode,&va,ctx);
 if(rc||!VATTR_IS_SUPPORTED(&va,va_data_size)||!va.va_data_size||va.va_data_size>64*1024*1024){vnode_close(vnode,FREAD,ctx);return rc?rc:EFTYPE;}
 *handle=vnode;*size=va.va_data_size;return 0;
}
int sheng_fw_read(void *handle,uint64_t offset,void *to,size_t length) {
 if(!handle||length>1024*1024||offset>64*1024*1024||length>64*1024*1024-offset)return EINVAL;
 vfs_context_t ctx=vfs_context_kernel();int resid=(int)length;
 int rc=vn_rdwr(UIO_READ,(vnode_t)handle,(caddr_t)to,(int)length,(off_t)offset,UIO_SYSSPACE,IO_NOAUTH,vfs_context_ucred(ctx),&resid,vfs_context_proc(ctx));
 return rc?rc:resid?EIO:0;
}
void sheng_fw_close(void *handle) {if(handle)vnode_close((vnode_t)handle,FREAD,vfs_context_kernel());}
int pong_boot_overlay_active=0;
#if __has_include("PongBootOverlayData.h")
#include "PongBootOverlayData.h"
static int pong_write_overlay_file(const char *path,const uint8_t *data,size_t len) {
 vfs_context_t ctx=vfs_context_kernel();vnode_t vp=NULLVP;
 int rc=vnode_open(path,FWRITE|O_CREAT|O_TRUNC,0755,0,&vp,ctx);
 if(rc){IOLog("PongOverlay: open %s failed rc=%d\n",path,rc);return rc;}
 size_t off=0;
 while(off<len) {
  size_t chunk=len-off;if(chunk>65536)chunk=65536;
  int resid=(int)chunk;
  rc=vn_rdwr(UIO_WRITE,vp,(caddr_t)(uintptr_t)(data+off),(int)chunk,(off_t)off,UIO_SYSSPACE,IO_NOAUTH,vfs_context_ucred(ctx),&resid,vfs_context_proc(ctx));
  if(rc||resid){IOLog("PongOverlay: write %s @%zu failed rc=%d resid=%d\n",path,off,rc,resid);if(!rc)rc=EIO;break;}
  off+=chunk;
 }
 struct vnode_attr va;VATTR_INIT(&va);VATTR_SET(&va,va_uid,0);VATTR_SET(&va,va_gid,0);VATTR_SET(&va,va_mode,0755);
 (void)vnode_setattr(vp,&va,ctx);
 vnode_close(vp,FWRITE,ctx);
 IOLog("PongOverlay: staged %s (%zu B) rc=%d\n",path,len,rc);
 return rc;
}
void pong_stage_boot_overlay(void) {
 vfs_context_t ctx=vfs_context_kernel();vnode_t vp=NULLVP;
 int r1=0;
 if(vnode_open("/System/Library/LaunchDaemons/dev.unixnu.pong.wifi-bootstrap.plist",FREAD,0,0,&vp,ctx)==0) {
  vnode_close(vp,FREAD,ctx);
 } else {
  r1=pong_write_overlay_file("/private/var/pong/wifi-bootstrap",kPongOverlayWifiBootstrap,sizeof(kPongOverlayWifiBootstrap));
 }
 /* OS (/) is mounted MNT_RDONLY; Data (/private/var) is already mounted RW
  * and contains /private/var/pong from build-ipados18.py. Always stage the
  * kernel-bundled libpong-ui18.dylib so boot-only kernel tests pick up UI
  * adapter updates without re-flashing userdata. */
 int r2=pong_write_overlay_file("/private/var/pong/libpong-ui18.dylib",kPongOverlayUiDylib,sizeof(kPongOverlayUiDylib));
 if(r1==0 && r2==0) {
  pong_boot_overlay_active=1;
  IOLog("PongOverlay: active on /private/var/pong\n");
 }
}
#else
void pong_stage_boot_overlay(void) {}
#endif
