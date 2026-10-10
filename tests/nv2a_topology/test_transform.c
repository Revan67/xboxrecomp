#include "nv2a_fixed_transform.h"
#include <stdio.h>
#include <string.h>
static int close_to(float a, float b) { return fabsf(a-b)<0.0001f; }
int main(void)
{
    /* Non-square viewport, translated coordinates, and z != 1: the narrow
     * old normalized-coordinate heuristic must not define this transform. */
    float m[16]={576,0,0,0, 0,448,0,0, 0,0,1,0, 0,0,0,1};
    float viewport[4]={32,16,0,0},p[4]={0,0,0.1f,1},out[4];
    unsigned cases=0;
    for(unsigned y=0;y<=16;y++)for(unsigned x=0;x<=16;x++) {
        p[0]=x/16.0f;p[1]=y/16.0f;
        if(!nv2a_fixed_position(m,viewport,p,out)||
            !close_to(out[0],32+36.0f*x)||!close_to(out[1],16+28.0f*y)||
            !close_to(out[2],0.1f)||!close_to(out[3],1))return 1;
        cases++;
    }
    /* Asymmetric rows expose accidental transpose and duplicate scale. */
    float asymmetric[16]={1,2,3,4, 5,6,7,8, 9,10,11,12, 0,0,0,2};
    float sample[4]={1,2,3,1};
    if(!nv2a_fixed_position(asymmetric,viewport,sample,out)||
       !close_to(out[0],41)||!close_to(out[1],39)||!close_to(out[2],37)||!close_to(out[3],2))return 2;
    asymmetric[15]=0;
    if(nv2a_fixed_position(asymmetric,viewport,sample,out))return 3;
    asymmetric[15]=-1;
    if(nv2a_fixed_position(asymmetric,viewport,sample,out))return 4;
    asymmetric[15]=1;asymmetric[0]=NAN;
    if(nv2a_fixed_position(asymmetric,viewport,sample,out))return 5;
    float identity[16]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    float zero[4]={0},fractional[4]={0.1f,-0.1f,0,1};
    if(!nv2a_fixed_position(identity,zero,fractional,out)||
        !close_to(out[0],0.0625f)||!close_to(out[1],-0.0625f))return 6;
    printf("PASS: %u fixed-function grid cases, row order, perspective divide and invalid inputs\n",cases);
    return 0;
}
