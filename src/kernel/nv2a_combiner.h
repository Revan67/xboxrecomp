#ifndef NV2A_COMBINER_H
#define NV2A_COMBINER_H
#include <stdint.h>
#include <string.h>
#include <math.h>

/* CPU register-combiner model. Packed fields follow the NV2A method layout;
 * arithmetic is independent of any title or video format. RGB and alpha
 * read the same pre-stage registers, then publish their results together.
 * Float arithmetic is not a hardware fixed-point precision claim. */
typedef struct Nv2aCombiner {
    uint32_t control, shader, rgb_in[8], alpha_in[8], rgb_out[8], alpha_out[8];
    uint32_t final[2];
    float constants[9][2][4];
    unsigned configured;
} Nv2aCombiner;
static inline uint32_t nv2a_rc_ay8(uint8_t value) { return (uint32_t)value*0x01010101u; }
/* Inputs here are finite normalized colors and bounded intermediates. Avoid
 * out-of-line C runtime min/max calls in the per-fragment arithmetic. */
static inline float nv2a_rc_clamp(float x, float lo, float hi) { return x<lo?lo:x>hi?hi:x; }
static inline void nv2a_rc_unpack(uint32_t argb, float out[4])
{
    out[0]=((argb>>16)&255)/255.0f; out[1]=((argb>>8)&255)/255.0f;
    out[2]=(argb&255)/255.0f; out[3]=(argb>>24)/255.0f;
}
static inline uint32_t nv2a_rc_pack(const float c[4])
{
    uint32_t r=(uint32_t)(nv2a_rc_clamp(c[0],0,1)*255+0.5f);
    uint32_t g=(uint32_t)(nv2a_rc_clamp(c[1],0,1)*255+0.5f);
    uint32_t b=(uint32_t)(nv2a_rc_clamp(c[2],0,1)*255+0.5f);
    uint32_t a=(uint32_t)(nv2a_rc_clamp(c[3],0,1)*255+0.5f);
    return (a<<24)|(r<<16)|(g<<8)|b;
}
static inline int nv2a_rc_upload(Nv2aCombiner *p,uint32_t m,uint32_t v)
{
    if(m==0x1e60) { p->control=v; p->configured=1; }
    else if(m==0x1e70) p->shader=v;
    else if(m==0x288 || m==0x28c) p->final[(m-0x288)/4]=v;
    else if(m>=0x260 && m<0x280) p->alpha_in[(m-0x260)/4]=v;
    else if(m>=0xac0 && m<0xae0) p->rgb_in[(m-0xac0)/4]=v;
    else if(m>=0xaa0 && m<0xac0) p->alpha_out[(m-0xaa0)/4]=v;
    else if(m>=0x1e40 && m<0x1e60) p->rgb_out[(m-0x1e40)/4]=v;
    else if(m>=0xa60 && m<0xaa0) nv2a_rc_unpack(v,p->constants[((m-0xa60)%32)/4][(m-0xa60)/32]);
    else if(m==0x1e20 || m==0x1e24) nv2a_rc_unpack(v,p->constants[8][(m-0x1e20)/4]);
    else return 0;
    return 1;
}
static inline int nv2a_rc_dest(unsigned r) { return !r || r==4 || r==5 || (r>=8 && r<=13); }
static inline int nv2a_rc_valid(const Nv2aCombiner *p)
{
    if(!p->configured || (p->control&255)>8) return 0;
    for(unsigned s=0;s<4;++s) if(((p->shader>>(s*5))&31)>1) return 0;
    for(unsigned s=0;s<(p->control&255);++s) {
        for(unsigned alpha=0;alpha<2;++alpha) {
            uint32_t in=alpha?p->alpha_in[s]:p->rgb_in[s];
            uint32_t out=alpha?p->alpha_out[s]:p->rgb_out[s];
            unsigned flags=out>>12, mapping=flags&0x38;
            if(mapping==0x28 || mapping==0x38 || (alpha && (flags&0xc3))) return 0;
            for(unsigned n=0;n<3;++n) if(!nv2a_rc_dest((out>>(n*4))&15)) return 0;
            for(unsigned n=0;n<4;++n) {
                unsigned r=(in>>(n*8))&15;
                /* Fog interpolation is not yet supplied by the rasterizer. */
                if(r==3 || r==6 || r==7 || r>=14) return 0;
            }
        }
    }
    if(p->final[0] || p->final[1]) {
        for(unsigned n=0;n<7;++n) {
            unsigned v=n<4?(p->final[0]>>(24-n*8))&255:(p->final[1]>>(24-(n-4)*8))&255;
            unsigned r=v&15;
            if((v&0xe0)>0x20 || r==3 || r==6 || r==7 || ((n==4 || n==5) && r==15)) return 0;
        }
    }
    return 1;
}
static inline float nv2a_rc_input(const float r[16][4],unsigned token,unsigned component,int alpha)
{
    unsigned c=(token&16)?3:alpha?2:component;
    float x=r[token&15][c], u=x>0?x:0;
    switch(token>>5) {
    case 0:return u;
    case 1:return 1-nv2a_rc_clamp(x,0,1);
    case 2:return 2*u-1;
    case 3:return 1-2*u;
    case 4:return u-.5f;
    case 5:return .5f-u;
    case 6:return x;
    default:return -x;
    }
}
static inline float nv2a_rc_map(float x,unsigned flags)
{
    switch(flags&0x38) {
    case 8:x-=.5f;break;
    case 0x10:x*=2;break;
    case 0x18:x=(x-.5f)*2;break;
    case 0x20:x*=4;break;
    case 0x30:x*=.5f;break;
    }
    return nv2a_rc_clamp(x,-1,1);
}
static inline void nv2a_rc_half(const float r[16][4],uint32_t in,uint32_t out,int alpha,unsigned control,float values[3][3])
{
    unsigned flags=out>>12;
    float ab[3]={0},cd[3]={0}; unsigned count=alpha?1:3;
    const unsigned ab_dest = (out >> 4) & 15, cd_dest = out & 15, sum_dest = (out >> 8) & 15;
    for(unsigned j=0;j<count;++j) {
        if (ab_dest || sum_dest)
            ab[j]=nv2a_rc_input(r,in>>24,j,alpha)*nv2a_rc_input(r,(in>>16)&255,j,alpha);
        if (cd_dest || sum_dest)
            cd[j]=nv2a_rc_input(r,(in>>8)&255,j,alpha)*nv2a_rc_input(r,in&255,j,alpha);
    }
    if(!alpha && (flags&2)) ab[0]=ab[1]=ab[2]=ab[0]+ab[1]+ab[2];
    if(!alpha && (flags&1)) cd[0]=cd[1]=cd[2]=cd[0]+cd[1]+cd[2];
    int mux = 0;
    if (sum_dest && (flags & 4))
        mux=(control&0x100)?r[12][3]>=.5f:((unsigned)(nv2a_rc_clamp(r[12][3],0,1)*255)&1)!=0;
    for(unsigned j=0;j<count;++j) {
        if (ab_dest) values[0][j]=nv2a_rc_map(ab[j],flags);
        if (cd_dest) values[1][j]=nv2a_rc_map(cd[j],flags);
        if (sum_dest) values[2][j]=nv2a_rc_map((flags&4)?(mux?cd[j]:ab[j]):ab[j]+cd[j],flags);
    }
}
static inline void nv2a_rc_store(float r[16][4],uint32_t out,int alpha,const float values[3][3])
{
    unsigned dest[3]={(out>>4)&15,out&15,(out>>8)&15};
    for(unsigned n=0;n<3;++n) if(dest[n]) {
        if(alpha) r[dest[n]][3]=values[n][0];
        else {
            memcpy(r[dest[n]],values[n],3*sizeof(float));
            if(n<2 && (out&(n==0?0x80000:0x40000))) r[dest[n]][3]=values[n][2];
        }
    }
}
static inline void nv2a_rc_run(const Nv2aCombiner *p,const float textures[4][4],const float diffuse[4],const float specular[4],float result[4])
{
    float r[16][4]={{0}};
    memcpy(r[4],diffuse,16);memcpy(r[5],specular,16);memcpy(r[8],textures,64);
    r[12][3]=(p->shader&31)?textures[0][3]:1;
    for(unsigned s=0;s<(p->control&255);++s) {
        memcpy(r[1],p->constants[(p->control&0x1000)?s:0][0],16);
        memcpy(r[2],p->constants[(p->control&0x10000)?s:0][1],16);
        float rgb[3][3]={{0}},alpha[3][3]={{0}};
        if(p->rgb_out[s]&0xfff) nv2a_rc_half(r,p->rgb_in[s],p->rgb_out[s],0,p->control,rgb);
        if(p->alpha_out[s]&0xfff) nv2a_rc_half(r,p->alpha_in[s],p->alpha_out[s],1,p->control,alpha);
        nv2a_rc_store(r,p->rgb_out[s],0,rgb);
        nv2a_rc_store(r,p->alpha_out[s],1,alpha);
    }
    if(!p->final[0] && !p->final[1]) {memcpy(result,r[12],16);return;}
    memcpy(r[1],p->constants[8][0],16);memcpy(r[2],p->constants[8][1],16);
    unsigned flags=p->final[1]&255;
    for(unsigned j=0;j<3;++j) {
        float v=(flags&0x40)?1-r[5][j]:r[5][j], t=(flags&0x20)?1-r[12][j]:r[12][j];
        r[14][j]=(flags&0x80)?nv2a_rc_clamp(v+t,0,1):v+t;
        r[15][j]=nv2a_rc_input(r,p->final[1]>>24,j,0)*nv2a_rc_input(r,(p->final[1]>>16)&255,j,0);
    }
    for(unsigned j=0;j<3;++j) {
        float a=nv2a_rc_input(r,p->final[0]>>24,j,0), b=nv2a_rc_input(r,(p->final[0]>>16)&255,j,0);
        float c=nv2a_rc_input(r,(p->final[0]>>8)&255,j,0), d=nv2a_rc_input(r,p->final[0]&255,j,0);
        result[j]=d+a*b+(1-a)*c;
    }
    result[3]=nv2a_rc_input(r,(p->final[1]>>8)&255,0,1);
}
/* One stage writes saturated 2*T0*diffuse to R0 for both RGB and alpha.
 * The final combiner copies R0. Match the complete active program so the
 * specialization is independent of draw identity and texture contents. */
static inline int nv2a_rc_is_double_modulate(const Nv2aCombiner *p)
{
    return p->configured && p->control == 1 && p->shader == 1
        && p->rgb_in[0] == 0x08040000u && p->alpha_in[0] == 0x18140000u
        && p->rgb_out[0] == 0x00010c00u && p->alpha_out[0] == 0x00010c00u
        && p->final[0] == 0x0000000cu && p->final[1] == 0x00001c80u;
}

static inline void nv2a_rc_double_modulate(const float texture[4],
                                           const float diffuse[4], float result[4])
{
    for (unsigned i = 0; i < 4; ++i) {
        const float t = texture[i] > 0 ? texture[i] : 0;
        const float d = diffuse[i] > 0 ? diffuse[i] : 0;
        const float scaled = (t * d) * 2;
        result[i] = scaled > 0 ? nv2a_rc_clamp(scaled, 0, 1) : 0;
    }
}

/* With flat colors and no sampled textures, every fragment has identical
 * inputs. Evaluate once per triangle without changing the combiner program. */
static inline int nv2a_rc_flat_color(const Nv2aCombiner *p,unsigned sample_mask,const float diffuse[4],const float specular[4],uint32_t *packed)
{
    if(sample_mask) return 0;
    const float empty[4][4]={{0,0,0,1},{0,0,0,1},{0,0,0,1},{0,0,0,1}};
    float result[4];nv2a_rc_run(p,empty,diffuse,specular,result);
    *packed=nv2a_rc_pack(result);return 1;
}
#endif
