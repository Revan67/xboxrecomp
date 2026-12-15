#include <stdio.h>
#include <math.h>
#include "nv2a_combiner.h"
static unsigned checks,failures;
#define CHECK(x) do{++checks;if(!(x)){++failures;fprintf(stderr,"line %d: %s\n",__LINE__,#x);}}while(0)
static uint32_t inputs(unsigned a,unsigned b,unsigned c,unsigned d){return(a<<24)|(b<<16)|(c<<8)|d;}
static Nv2aCombiner base(void)
{
    Nv2aCombiner p={0};nv2a_rc_upload(&p,0x1e60,1);return p;
}
int main(void)
{
    float t[4][4]={{.2f,.4f,.6f,.8f},{.1f,.3f,.5f,.7f},{0},{0}},d[4]={.5f,.5f,.5f,.5f},spec[4]={0},out[4];
    for(unsigned i=0;i<256;++i) {
        float rgba[4];uint32_t word=nv2a_rc_ay8((uint8_t)i);
        CHECK((word&255)==i && ((word>>8)&255)==i && ((word>>16)&255)==i && (word>>24)==i);
        nv2a_rc_unpack(word,rgba);CHECK(nv2a_rc_pack(rgba)==word);
    }
    Nv2aCombiner p=base();p.shader=1;
    p.rgb_in[0]=inputs(8,4,0,0);p.rgb_out[0]=12<<4;
    p.alpha_in[0]=inputs(0x18,0x14,0,0);p.alpha_out[0]=12<<4;
    CHECK(nv2a_rc_valid(&p));nv2a_rc_run(&p,t,d,spec,out);
    CHECK(fabsf(out[0]-.1f)<1e-6f && fabsf(out[2]-.3f)<1e-6f && fabsf(out[3]-.4f)<1e-6f);
    /* RGB and alpha read pre-stage r0; RGB blue-to-alpha cannot feed alpha. */
    p.rgb_in[0]=inputs(8,0x20,0,0);p.rgb_out[0]=(12<<4)|0x80000;
    p.alpha_in[0]=inputs(0x1c,0x20,0,0);
    nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[3]-.8f)<1e-6f);
    float r[16][4]={{0}};r[8][0]=.25f;
    const float expect[8]={.25f,.75f,-.5f,.5f,-.25f,.25f,.25f,-.25f};
    for(unsigned i=0;i<8;++i) CHECK(fabsf(nv2a_rc_input(r,8|(i<<5),0,0)-expect[i])<1e-6f);
    r[8][0]=-.25f;CHECK(nv2a_rc_input(r,8,0,0)==0);CHECK(nv2a_rc_input(r,0xc8,0,0)==-.25f);
    const unsigned maps[6]={0,8,0x10,0x18,0x20,0x30};
    const float mapped[6]={.25f,-.25f,.5f,-.5f,1,.125f};
    for(unsigned i=0;i<6;++i) CHECK(fabsf(nv2a_rc_map(.25f,maps[i])-mapped[i])<1e-6f);
    CHECK(nv2a_rc_map(3,0)==1 && nv2a_rc_map(-3,0)==-1);
    /* Upload routing and bounds do not splice stages or constants. */
    p=base();
    for(unsigned s=0;s<8;++s) {
        CHECK(nv2a_rc_upload(&p,0x260+s*4,0x100+s) && p.alpha_in[s]==0x100+s);
        CHECK(nv2a_rc_upload(&p,0xac0+s*4,0x200+s) && p.rgb_in[s]==0x200+s);
        CHECK(nv2a_rc_upload(&p,0xaa0+s*4,0x300+s) && p.alpha_out[s]==0x300+s);
        CHECK(nv2a_rc_upload(&p,0x1e40+s*4,0x400+s) && p.rgb_out[s]==0x400+s);
        CHECK(nv2a_rc_upload(&p,0xa80+s*4,0xff000080) && fabsf(p.constants[s][1][2]-128/255.0f)<1e-6f);
    }
    CHECK(!nv2a_rc_upload(&p,0xae0,0));CHECK(!nv2a_rc_upload(&p,0x25c,0));
    CHECK(nv2a_rc_upload(&p,0x28c,0x201c80) && p.final[1]==0x201c80);
    CHECK(nv2a_rc_upload(&p,0x1e24,0xff204060) && fabsf(p.constants[8][1][0]-32/255.0f)<1e-6f);
    p=base();p.rgb_in[0]=inputs(8,0x20,9,0x20);p.rgb_out[0]=12<<8;
    nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[1]-.7f)<1e-6f);
    p.rgb_out[0]|=0x2000;
    nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[0]-1)<1e-6f); /* dot(T0,1)+T1 */
    p=base();p.shader=1;p.rgb_in[0]=inputs(8,0x20,9,0x20);p.rgb_out[0]=(12<<8)|0x4000;
    p.control|=0x100;nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[0]-.1f)<1e-6f);
    t[0][3]=.2f;nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[0]-.2f)<1e-6f);
    /* Two stages, unique versus shared C0. */
    p=base();p.control=0x1002;p.rgb_in[0]=inputs(1,0x20,0,0);p.rgb_out[0]=12<<4;
    p.rgb_in[1]=inputs(12,1,0,0);p.rgb_out[1]=12<<4;
    nv2a_rc_upload(&p,0xa60,0xff808080);nv2a_rc_upload(&p,0xa64,0xff404040);
    nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[0]-(128.0f*64/(255*255)))<1e-6f);
    p.control=2;nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[0]-(128.0f*128/(255*255)))<1e-6f);
    /* Final: A*B+(1-A)*C+D, independent final constants and alpha channel. */
    p=base();p.control=0;p.final[0]=inputs(4,8,9,0);p.final[1]=inputs(0,0,0x18,0);
    CHECK(nv2a_rc_valid(&p));nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[0]-.15f)<1e-6f && fabsf(out[3]-.2f)<1e-6f);
    p.final[0]=inputs(0,0,0,1);nv2a_rc_upload(&p,0x1e20,0xff123456);
    nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[0]-18/255.0f)<1e-6f);
    p.final[0]=inputs(0,0,0,15);p.final[1]=inputs(8,9,0x20,0);
    nv2a_rc_run(&p,t,d,spec,out);CHECK(fabsf(out[2]-.3f)<1e-6f && out[3]==1);
    p=base();p.control=9;CHECK(!nv2a_rc_valid(&p));p=base();p.shader=2;CHECK(!nv2a_rc_valid(&p));
    p=base();p.rgb_out[0]=1;CHECK(!nv2a_rc_valid(&p));p=base();p.rgb_in[0]=inputs(6,0,0,0);CHECK(!nv2a_rc_valid(&p));
    p=base();p.rgb_out[0]=0x28000;CHECK(!nv2a_rc_valid(&p));p=base();p.alpha_out[0]=0x2000;CHECK(!nv2a_rc_valid(&p));
    p=base();p.final[0]=inputs(0x40,0,0,0);CHECK(!nv2a_rc_valid(&p));
    /* Hoisting only flat, texture-free input sets must match the unhoisted
     * evaluator exactly. Any active texture prohibits the optimization. */
    p=base();p.rgb_in[0]=inputs(4,0x20,0,0);p.rgb_out[0]=12<<4;
    p.alpha_in[0]=inputs(0x14,0x20,0,0);p.alpha_out[0]=12<<4;
    const float empty[4][4]={{0,0,0,1},{0,0,0,1},{0,0,0,1},{0,0,0,1}};
    for(unsigned i=0;i<256;++i) {
        uint32_t packed;nv2a_rc_unpack(i*0x01010101u,d);
        CHECK(nv2a_rc_flat_color(&p,0,d,spec,&packed));
        nv2a_rc_run(&p,empty,d,spec,out);CHECK(packed==nv2a_rc_pack(out));
    }
    uint32_t unused;CHECK(!nv2a_rc_flat_color(&p,4,d,spec,&unused));
    p=base();p.shader=1;
    p.rgb_in[0]=inputs(8,4,0,0);p.alpha_in[0]=inputs(0x18,0x14,0,0);
    p.rgb_out[0]=p.alpha_out[0]=0x00010c00;
    p.final[0]=inputs(0,0,0,12);p.final[1]=inputs(0,0,0x1c,0x80);
    CHECK(nv2a_rc_valid(&p) && nv2a_rc_is_double_modulate(&p));
    const float edge[]={-INFINITY,-1,-0.0f,0,.125f,.5f,1,2,INFINITY,NAN};
    for(unsigned i=0;i<sizeof(edge)/sizeof(edge[0]);++i)
        for(unsigned j=0;j<sizeof(edge)/sizeof(edge[0]);++j) {
            float fast[4];
            for(unsigned c=0;c<4;++c) {t[0][c]=edge[i];d[c]=edge[j];}
            nv2a_rc_run(&p,t,d,spec,out);
            nv2a_rc_double_modulate(t[0],d,fast);
            CHECK(memcmp(out,fast,sizeof(fast))==0);
        }
    p.rgb_out[0]^=0x10000;
    CHECK(!nv2a_rc_is_double_modulate(&p));
    printf("%u combiner checks; %u failures\n",checks,failures);return failures?1:0;
}
