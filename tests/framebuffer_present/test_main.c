/* Synthetic frame ownership tests, no game assets or window interaction. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../src/video/fb_present.c"

static uint32_t guest[2 * 640 * 480 + 1024];
ptrdiff_t xbox_GetMemoryOffset(void) { return (ptrdiff_t)(uintptr_t)guest; }
static unsigned checks, failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)
static DWORD WINAPI producer(LPVOID arg)
{
    unsigned n = (unsigned)(uintptr_t)arg;
    uint32_t va = 4096 + n * 640 * 480 * 4;
    for (unsigned i=0; i<160; ++i) xbox_FramebufferWindowPresent(va, 2560);
    return 0;
}
int main(void)
{
    _putenv_s("RECOMP_FB_WINDOW", "");
    _putenv_s("RECOMP_FB_TRACE", "");
    _putenv_s("RECOMP_FB_VA", "");
    CHECK(!s_fb_latched);
    for (unsigned i=1024; i<1024+640*480; ++i) guest[i]=0xFF123456;
    for (unsigned i=1024+640*480; i<1024+2*640*480; ++i) guest[i]=0xFFABCDEF;
    xbox_FramebufferWindowPresent(4096,2560);
    CHECK(s_fb_latched && s_rgb[0]==0xFF123456 && s_rgb[640*480-1]==0xFF123456);
    guest[1024]=0;
    CHECK(s_rgb[0]==0xFF123456); /* A later clear cannot alter a published copy. */
    guest[1024]=0xFF123456;
    HANDLE a=CreateThread(NULL,0,producer,(LPVOID)0,0,NULL);
    HANDLE b=CreateThread(NULL,0,producer,(LPVOID)1,0,NULL);
    CHECK(a && b);
    if (a && b) {
        for (unsigned sample=0; sample<300; ++sample) {
            AcquireSRWLockShared(&s_frame_lock);
            uint32_t first=s_rgb[0]; int uniform=1;
            for (unsigned i=1;i<640*480;++i) if (s_rgb[i]!=first) { uniform=0; break; }
            CHECK(uniform && (first==0xFF123456 || first==0xFFABCDEF));
            ReleaseSRWLockShared(&s_frame_lock);
            SwitchToThread();
        }
        CHECK(WaitForSingleObject(a,10000)==WAIT_OBJECT_0);
        CHECK(WaitForSingleObject(b,10000)==WAIT_OBJECT_0);
    }
    if(a) CloseHandle(a); if(b) CloseHandle(b);
    uint16_t *rgb565=(uint16_t *)((uint8_t *)guest+4096);
    for(unsigned i=0;i<640*480;++i) rgb565[i]=0xF800;
    xbox_FramebufferWindowPresent(4096,1280);
    CHECK(s_rgb[0]==0x00FF0000 && s_rgb[640*480-1]==0x00FF0000);
    uint32_t saved=s_rgb[0];
    fb_wndproc(NULL,WM_CLOSE,0,0);
    xbox_FramebufferWindowPresent(4096+640*480*4,2560);
    xbox_FramebufferWindowStart();
    CHECK(s_fb_closed_by_user && !s_fb_running && s_rgb[0]==saved);
    printf("%u framebuffer ownership checks; %u failures\n",checks,failures);
    return failures ? 1:0;
}
