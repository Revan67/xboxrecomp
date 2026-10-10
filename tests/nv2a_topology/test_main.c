#include "nv2a_primitive.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks;
static void expect(unsigned mode, unsigned count, unsigned n, const uint32_t *want)
{
    uint32_t got[3] = {99,99,99};
    int ok = nv2a_primitive_triangle(mode,count,n,got);
    if (ok != !!want || (want && memcmp(got,want,sizeof(got)))) {
        fprintf(stderr,"FAIL mode=%u count=%u triangle=%u got=%d:%u,%u,%u\n",
                mode,count,n,ok,got[0],got[1],got[2]);
        exit(1);
    }
    checks++;
}
int main(void)
{
    /* Raw register values deliberately literal: enum renumbering must fail. */
    const uint32_t list[][3] = {{0,1,2},{3,4,5}};
    const uint32_t strip[][3] = {{0,1,2},{2,1,3},{2,3,4},{4,3,5}};
    const uint32_t fan[][3] = {{0,1,2},{0,2,3},{0,3,4},{0,4,5}};
    const uint32_t quads[][3] = {{0,1,2},{0,2,3},{4,5,6},{4,6,7}};
    for(unsigned i=0;i<2;i++) expect(5,6,i,list[i]);
    for(unsigned i=0;i<4;i++) {
        expect(6,6,i,strip[i]); expect(7,6,i,fan[i]);
        expect(8,8,i,quads[i]); expect(9,6,i,strip[i]);
        expect(10,6,i,fan[i]);
    }
    for(unsigned mode=0;mode<=11;mode++) for(unsigned count=0;count<=12;count++) {
        unsigned tris=0;
        if(mode==5) tris=count/3;
        if((mode==6||mode==7||mode==10)&&count>=3) tris=count-2;
        if(mode==8) tris=(count/4)*2;
        if(mode==9&&count>=4) tris=(count/2-1)*2;
        expect(mode,count,tris,NULL);
        for(unsigned t=0;t<tris;t++) {
            uint32_t p[3];
            if(!nv2a_primitive_triangle(mode,count,t,p)||p[0]>=count||p[1]>=count||p[2]>=count)
                return 2;
            checks++;
        }
    }
    /* The strip rectangle must not become the old fan's bow-tie/overlap. */
    const int xy[4][2]={{0,0},{0,8},{8,0},{8,8}};
    int area=0;
    for(unsigned t=0;t<2;t++) {
        uint32_t p[3];nv2a_primitive_triangle(6,4,t,p);
        const int *a=xy[p[0]],*b=xy[p[1]],*c=xy[p[2]];
        int twice=(b[0]-a[0])*(c[1]-a[1])-(b[1]-a[1])*(c[0]-a[0]);
        if(twice!=-64) return 3;
        area+=twice;
    }
    if(area!=-128) return 4;
    printf("PASS: %u topology checks and full strip rectangle coverage\n",checks);
    return 0;
}
