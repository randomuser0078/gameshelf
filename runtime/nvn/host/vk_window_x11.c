/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* Linux: vk_window.h on the runtime's own X11 window (backend_x11.c), as vk_window_hwnd.c does on Windows */
#include "vk_window.h"
#include "vk_internal.h"
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int backend_vk_window(void** display, void** surface, int* w, int* h);   /* backend_x11.c: its own Display, the window */
static Display* g_dpy; static Window g_win; static volatile LONG g_serial; static int g_w, g_h;
void nvn_window_set(void* hwnd){ (void)hwnd; }
void nvn_window_resized(int w, int h){ g_w=w; g_h=h; swr_atomic_inc(&g_serial); }
int vkw_open(const char* title, int width, int height, int hidden){
  (void)title; (void)width; (void)height; (void)hidden;
  void *d=NULL, *s=NULL; int w=0, h=0;
  if(backend_vk_window(&d,&s,&w,&h)!=1 || !d || !s){ VKRED("no X11 window"); return -1; }
  g_dpy=(Display*)d; g_win=(Window)(uintptr_t)s; g_w=w; g_h=h;
  VKLOG("window %dx%d pixels (X11)", g_w, g_h);
  return 0; }
void vkw_close(void){}
int vkw_is_open(void){ return g_win!=0; }
const char* const* vkw_instance_exts(uint32_t* n){ static const char* const e[]={VK_KHR_SURFACE_EXTENSION_NAME,"VK_KHR_xlib_surface"}; *n=2; return e; }
int vkw_create_surface(VkInstance inst, VkSurfaceKHR* out){
  VkXlibSurfaceCreateInfoKHR c={VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR}; c.dpy=g_dpy; c.window=g_win;
  PFN_vkCreateXlibSurfaceKHR f=(PFN_vkCreateXlibSurfaceKHR)vkGetInstanceProcAddr(inst,"vkCreateXlibSurfaceKHR");
  if(!f || f(inst,&c,NULL,out)!=VK_SUCCESS){ VKRED("vkCreateXlibSurfaceKHR failed"); return -1; }
  return 0; }
void vkw_pixel_size(int* w, int* h){ if(g_dpy && g_win){ XWindowAttributes a; if(XGetWindowAttributes(g_dpy,g_win,&a) && a.width>0){ g_w=a.width; g_h=a.height; } } *w=g_w; *h=g_h; }
uint32_t vkw_resize_serial(void){ return (uint32_t)g_serial; }
int vkw_minimized(void){ return 0; }
int vkw_display_hz(void){ return 60; }
void vkw_request_size(int w, int h){ (void)w; (void)h; }
void vkw_request_fullscreen(int on){ (void)on; }
void vkw_set_close_handler(void (*fn)(void)){ (void)fn; }
void vkw_set_title(const char* title){ (void)title; }

/* NVIDIA's driver crashed the game now and then as a swapchain was made (2026-12-30: Star Fox 2 of 18 starts, Ocarina once on 12-28; 620.73 and
   620.85, libnvidia-glcore+e2c8c9). At most once a millisecond, whichever thread is in the driver (a semaphore wait is enough) walks the
   device's list of swapchains without a lock; a list that has to grow meanwhile is read half made. It grows when a swapchain is made beside the old
   one, which on NVIDIA happens at the 3rd present of nearly every start ("suboptimal"). No lock of ours covers it: the game's waits would
   have to be in it too. So the list is made long before any other thread uses the device: GUARD swapchains on a 16x16 window that is never
   shown, all but the last destroyed again. The last one keeps the list long, the real ones take the free places before it.
   Proof (research/refs1230/sc/scrace.c, junk-filled memory): 16 of 20 runs crash without, 0 of 60 with. NXRT_VK_SC_GUARD=0 = without */
enum { GUARD = 24 };   /* the present thread keeps 8 old swapchains at most, beside the one in use and the one being made */
static VkSwapchainKHR g_guard_sc; static VkSurfaceKHR g_guard_surf; static Window g_guard_win;
void vkw_swapchain_guard(void){
  const char* e=getenv("NXRT_VK_SC_GUARD"); if((e && *e=='0') || !g_dpy || g_guard_sc) return;
  VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(g_vk.pd,&pr); if(pr.vendorID!=0x10de) return;
  PFN_vkCreateXlibSurfaceKHR f=(PFN_vkCreateXlibSurfaceKHR)vkGetInstanceProcAddr(g_vk.inst,"vkCreateXlibSurfaceKHR"); if(!f) return;
  XSetWindowAttributes wa; memset(&wa,0,sizeof wa); wa.override_redirect=True;
  g_guard_win=XCreateWindow(g_dpy,DefaultRootWindow(g_dpy),0,0,16,16,0,CopyFromParent,InputOutput,CopyFromParent,CWOverrideRedirect,&wa); XSync(g_dpy,False);
  VkXlibSurfaceCreateInfoKHR c={VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR}; c.dpy=g_dpy; c.window=g_guard_win;
  if(f(g_vk.inst,&c,NULL,&g_guard_surf)!=VK_SUCCESS){ XDestroyWindow(g_dpy,g_guard_win); g_guard_win=0; VKLOG("swapchain guard: no surface, left out"); return; }
  VkSwapchainKHR sc[GUARD]; int n=0; VkBool32 ok=VK_FALSE; VkSurfaceCapabilitiesKHR cap; uint32_t nf=1; VkSurfaceFormatKHR fm; VkResult r=VK_ERROR_UNKNOWN;
  if(vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.pd,g_vk.qfam,g_guard_surf,&ok)==VK_SUCCESS && ok
     && vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.pd,g_guard_surf,&cap)==VK_SUCCESS
     && vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.pd,g_guard_surf,&nf,&fm)>=0 && nf)
    for(; n<GUARD; n++){
      VkSwapchainCreateInfoKHR ci={VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,NULL,0,g_guard_surf,cap.minImageCount,fm.format,fm.colorSpace,cap.currentExtent,1,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,VK_SHARING_MODE_EXCLUSIVE,0,NULL,cap.currentTransform,
        (cap.supportedCompositeAlpha&VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)?VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR:(VkCompositeAlphaFlagBitsKHR)cap.supportedCompositeAlpha,
        VK_PRESENT_MODE_FIFO_KHR,VK_TRUE,n?sc[n-1]:VK_NULL_HANDLE};
      if((r=vkCreateSwapchainKHR(g_vk.dev,&ci,NULL,&sc[n]))!=VK_SUCCESS) break; }
  for(int i=0;i<n-1;i++) vkDestroySwapchainKHR(g_vk.dev,sc[i],NULL);
  if(n) g_guard_sc=sc[n-1];
  if(n==GUARD) VKLOG("swapchain guard: the driver's list made %d long before the game's threads start",n);
  else VKRED("swapchain guard: only %d of %d (%d)",n,GUARD,r); }
void vkw_swapchain_guard_end(void){
  if(g_guard_sc){ vkDestroySwapchainKHR(g_vk.dev,g_guard_sc,NULL); g_guard_sc=VK_NULL_HANDLE; }
  if(g_guard_surf){ vkDestroySurfaceKHR(g_vk.inst,g_guard_surf,NULL); g_guard_surf=VK_NULL_HANDLE; }
  if(g_guard_win){ XDestroyWindow(g_dpy,g_guard_win); g_guard_win=0; } }
