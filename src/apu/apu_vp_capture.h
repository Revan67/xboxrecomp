/* LGPL-2.0-or-later. Opt-in one-frame diagnostic; never changes samples.
 * Snapshot under existing APU lock; file I/O on a separate short-lived worker.
 * Little-endian Windows capture: 12 u32, 1024 f32 bin-major, 32 f32 peaks.
 */
#pragma once
#ifdef _WIN32
typedef struct VpCapture {
    uint32_t header[12]; float samples[32][32],peaks[32]; char path[1024];
} VpCapture;
static DWORD WINAPI vp_capture_write(void *opaque)
{
    VpCapture *c=opaque; FILE *f=fopen(c->path,"wb"); bool ok=false;
    if(f) {
        ok=fwrite(c->header,sizeof(c->header),1,f)==1 &&
           fwrite(c->samples,sizeof(c->samples),1,f)==1 &&
           fwrite(c->peaks,sizeof(c->peaks),1,f)==1;
        if(fclose(f)) ok=false;
    }
    fprintf(stderr,"[VP-CAPTURE] frame=%u sub=%u mask=%08X saved=%d; shadow evidence only\n",
        c->header[2],c->header[3],c->header[4],ok);
    free(c);return 0;
}
static void vp_capture_once(MCPXAPUState *d,float bins[32][32])
{
    static bool attempted; static uint32_t sequence,nonzero_frames;
    uint32_t frame=sequence++;
    const char *path=getenv("RECOMP_VP_FRAME_CAPTURE");
    if(attempted || !path || !*path) return;
    uint32_t mask=0;float peaks[32]={0};
    for(unsigned b=0;b<32;++b) for(unsigned i=0;i<32;++i) {
        float magnitude=fabsf(bins[b][i]);
        if(isfinite(magnitude)&&magnitude>peaks[b]) peaks[b]=magnitude;
    }
    for(unsigned b=0;b<32;++b) if(peaks[b]>0.000001f) mask|=1u<<b;
    if(!mask) return;
    const char *skip=getenv("RECOMP_VP_CAPTURE_SKIP");
    if(nonzero_frames++ < (skip?strtoul(skip,NULL,0):0)) return;
    attempted=true;
    VpCapture *c=calloc(1,sizeof(*c));if(!c) return;
    if(strlen(path)>=sizeof(c->path)) { free(c);return; }
    strcpy(c->path,path);
    c->header[0]=0x31504656;c->header[1]=1;c->header[2]=frame;
    c->header[3]=d->ep_frame_div%8;c->header[4]=mask;c->header[5]=32;c->header[6]=32;
    c->header[7]=d->regs[NV_PAPU_TVL2D];c->header[8]=d->regs[NV_PAPU_TVL3D];
    c->header[9]=d->regs[NV_PAPU_TVLMP];c->header[10]=d->ep_frame_div;
    memcpy(c->samples,bins,sizeof(c->samples));memcpy(c->peaks,peaks,sizeof(peaks));
    HANDLE worker=CreateThread(NULL,0,vp_capture_write,c,0,NULL);
    if(worker) CloseHandle(worker);else free(c);
}
#else
static void vp_capture_once(MCPXAPUState *d,float bins[32][32]) { (void)d;(void)bins; }
#endif
