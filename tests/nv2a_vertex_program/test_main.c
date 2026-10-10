#include <stdio.h>
#include <stdlib.h>
#include "nv2a_vertex_program.h"
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);exit(1); } } while(0)
/* Synthetic assembler. No game instructions or resources in the fixture. */
static void instruction(Nv2aVertexProgram *p, unsigned pc, unsigned mac,
                        unsigned ilu, unsigned dest, unsigned mask,
                        unsigned v, unsigned c, unsigned amux, unsigned bmux,
                        unsigned cmux, unsigned areg, unsigned creg,
                        unsigned temp, unsigned mmask, unsigned imask, int final)
{
    uint32_t *t=p->code[pc];p->valid[pc]=15;
    t[1]=(mac<<21)|(ilu<<25)|(v<<9)|(c<<13)|0x1b;
    t[2]=(amux<<26)|(areg<<28)|(bmux<<11)|(0x1b<<17)|(0x1b<<2)|(creg>>2);
    t[3]=(cmux<<28)|((creg&3)<<30)|(temp<<20)|(mmask<<24)|(imask<<16)|
          (mask<<12)|0x800|(dest<<3)|(final?1:0);
}
int main(void)
{
    Nv2aVertexProgram p={0};Nv2aVertexOutput out;float in[16][4]={{0}};
    /* Upload acceptance drives renderer diagnostics, not just state writes.
     * Every supported aligned upload must be consumed; adjacent unrelated
     * methods remain available to the rest of the renderer's dispatcher. */
    Nv2aVertexProgram upload_probe={0};
    CHECK(nv2a_vp_upload(&upload_probe,0x1e9c,0));
    CHECK(nv2a_vp_upload(&upload_probe,0x1ea0,0));
    CHECK(nv2a_vp_upload(&upload_probe,0x1ea4,0));
    for(unsigned method=0xb00;method<0xc00;method+=4)
        CHECK(nv2a_vp_upload(&upload_probe,method,0));
    for(unsigned method=0xa20;method<0xa30;method+=4)
        CHECK(nv2a_vp_upload(&upload_probe,method,0));
    for(unsigned method=0xaf0;method<0xb00;method+=4)
        CHECK(nv2a_vp_upload(&upload_probe,method,0));
    const unsigned unrelated_methods[]={0xa1c,0xa30,0xaec,0xc00,0x1e94,0x1e98,0x1ea8};
    for(unsigned i=0;i<sizeof(unrelated_methods)/sizeof(unrelated_methods[0]);++i)
        CHECK(!nv2a_vp_upload(&upload_probe,unrelated_methods[i],0));
    /* MOV position, DP3-generated coordinates, arbitrary register numbers. */
    instruction(&p,0,1,0,0,15,0,0,2,2,2,0,0,0,0,0,0);
    instruction(&p,1,5,0,9,8,0,117,2,3,2,0,0,0,0,0,0);
    instruction(&p,2,5,0,9,4,0,118,2,3,2,0,0,0,0,0,1);
    p.constants[117][0]=.125f;p.constants[118][1]=.25f;
    for(unsigned x=0;x<=16;++x)for(unsigned y=0;y<=16;++y){
        in[0][0]=(float)x;in[0][1]=(float)y;in[0][2]=0;in[0][3]=1;
        CHECK(nv2a_vp_run(&p,in,&out));
        CHECK(out.reg[0][0]==x && out.reg[0][1]==y && out.reg[0][3]==1);
        CHECK(out.reg[9][0]==x*.125f && out.reg[9][1]==y*.25f && out.mask[9]==12);
    }
    /* Swizzles/negation and masks preserve components. */
    p.start=0;p.code[0][1]=(1u<<21)|0x1b|0x100;
    p.code[0][2]=2u<<26;p.code[0][3]=0xf800|1;
    CHECK(nv2a_vp_run(&p,in,&out) && out.reg[0][0]==-16);
    /* Paired multiply/RCC reads the old R12.w before position write, and ILU
     * must write R1 even when the shared temporary field names another reg. */
    memset(&p,0,sizeof(p));
    instruction(&p,0,1,0,0,15,0,0,2,2,2,0,0,0,0,0,0);
    instruction(&p,1,2,3,0,14,0,27,1,3,1,12,12,10,0,8,0);
    p.code[1][2]=(p.code[1][2]&~(255u<<2))|(255u<<2); /* C = R12.wwww */
    instruction(&p,2,4,0,0,14,0,28,1,1,3,12,0,10,0,0,1);
    p.code[2][2]&=~(255u<<17);p.code[2][2]|=1u<<13; /* B = R1.xxxx */
    p.constants[27][0]=2;p.constants[27][1]=3;p.constants[27][2]=4;
    p.constants[28][0]=10;p.constants[28][1]=20;p.constants[28][2]=30;
    in[0][0]=8;in[0][1]=6;in[0][2]=4;in[0][3]=2;
    CHECK(nv2a_vp_run(&p,in,&out));
    CHECK(out.reg[0][0]==18 && out.reg[0][1]==29 && out.reg[0][2]==38 && out.reg[0][3]==2);
    /* Reserved viewport methods update constants 58/59, independently of
     * explicit constant uploads; stream slots advance after component W. */
    uint32_t bits;float value=123.5f;memcpy(&bits,&value,4);
    CHECK(nv2a_vp_upload(&p,0xaf0,bits) && p.constants[58][0]==value);
    CHECK(nv2a_vp_upload(&p,0xa24,bits) && p.constants[59][1]==value);
    nv2a_vp_upload(&p,0x1ea4,191);
    for(unsigned j=0;j<4;++j)nv2a_vp_upload(&p,0xb80+4*j,bits);
    CHECK(p.constant_load==192 && p.constants[191][3]==value);
    for(unsigned j=0;j<4;++j)nv2a_vp_upload(&p,0xb80+4*j,bits);
    CHECK(p.constant_load==193);
    p.valid[0]=7;CHECK(!nv2a_vp_run(&p,in,&out));p.valid[0]=15;
    p.code[0][3]&=~0x800u;CHECK(!nv2a_vp_run(&p,in,&out));p.code[0][3]|=0x800u;
    p.start=136;CHECK(!nv2a_vp_run(&p,in,&out));p.start=0;
    p.code[0][1]|=7u<<25;CHECK(!nv2a_vp_run(&p,in,&out));
    CHECK(nv2a_vp_multiply(0,INFINITY)==0);
    CHECK(nv2a_vp_multiply(NAN,0)==0);
    /* EXP writes (2^floor(x), frac(x), 2^x, 1), including negative inputs. */
    memset(&p,0,sizeof(p));
    instruction(&p,0,0,5,0,15,0,0,2,2,2,0,0,0,0,0,1);
    p.code[0][3]|=4; /* Route ILU, not inactive MAC, to the output. */
    for(int n=-32;n<=32;++n) {
        in[0][0]=n*.25f;
        CHECK(nv2a_vp_run(&p,in,&out));
        CHECK(out.reg[0][0]==exp2f(floorf(in[0][0])));
        CHECK(out.reg[0][1]==in[0][0]-floorf(in[0][0]));
        CHECK(fabsf(out.reg[0][2]-exp2f(in[0][0]))<1e-6f && out.reg[0][3]==1);
    }
    /* ARL followed by indirect constant MOV: floor, not truncation, and no
     * added epsilon near a boundary. Upper/lower bank bounds are checked. */
    memset(&p,0,sizeof(p));
    instruction(&p,0,13,0,0,0,0,0,2,0,0,0,0,0,0,0,0);
    instruction(&p,1,1,0,0,15,0,96,3,0,0,0,0,0,0,0,1);
    p.code[1][3]|=2;
    for(unsigned i=0;i<192;++i) for(unsigned j=0;j<4;++j) p.constants[i][j]=(float)i+j*.125f;
    const float addresses[]={-96,-95.25f,-1.25f,-.0001f,0,.9999f,1,94.75f,95};
    for(unsigned i=0;i<sizeof(addresses)/sizeof(addresses[0]);++i) {
        in[0][0]=addresses[i];
        CHECK(nv2a_vp_run(&p,in,&out));
        CHECK(out.reg[0][0]==96+floorf(addresses[i]));
    }
    in[0][0]=-96.01f;CHECK(!nv2a_vp_run(&p,in,&out));
    in[0][0]=96;CHECK(!nv2a_vp_run(&p,in,&out));
    in[0][0]=NAN;CHECK(!nv2a_vp_run(&p,in,&out));
    in[0][0]=INFINITY;CHECK(!nv2a_vp_run(&p,in,&out));
    /* Paired ARL/ILU must read constants with the old address and update A0
     * only afterwards. ARL's unused B mux is deliberately zero. */
    instruction(&p,0,13,1,3,15,0,96,2,0,3,0,0,0,0,0,0);
    p.code[0][3]|=2|4;in[0][0]=2;
    CHECK(nv2a_vp_run(&p,in,&out));
    CHECK(out.reg[3][0]==96 && out.reg[0][0]==98);
    printf("%u vertex-program checks passed\n",checks);
    return 0;
}
