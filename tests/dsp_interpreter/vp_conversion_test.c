/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "vp_shadow_conversion.h"
#include <stdio.h>
static unsigned checks;
#define CHECK(x) do { ++checks;if(!(x)) { fprintf(stderr,"line %u: %s\n",__LINE__,#x);return 1; } } while(0)
int main(void)
{
    uint32_t word=0x123456;
    CHECK(!vp_shadow_word(NAN,&word)&&word==0x123456);
    CHECK(!vp_shadow_word(INFINITY,&word)&&word==0x123456);
    CHECK(!vp_shadow_word(0,NULL));
    CHECK(vp_shadow_word(0,&word)&&word==0);
    CHECK(vp_shadow_word(0.5f,&word)&&word==0x400000);
    CHECK(vp_shadow_word(-0.5f,&word)&&word==0xc00000);
    CHECK(vp_shadow_word(1,&word)&&word==0x7fffff);
    CHECK(vp_shadow_word(-1,&word)&&word==0x800000);
    CHECK(vp_shadow_word(2,&word)&&word==0x7fffff);
    CHECK(vp_shadow_word(-2,&word)&&word==0x800000);
    CHECK(vp_shadow_word(0.5f/8388608,&word)&&word==1);
    CHECK(vp_shadow_word(-0.5f/8388608,&word)&&word==0xffffff);
    for(int i=-32768;i<32768;++i) {
        CHECK(vp_shadow_word(i/32768.0f,&word));
        CHECK(word==((uint32_t)(i*256)&0xffffff));
    }
    printf("VP conversion: %u checks passed; model only\n",checks);return 0;
}
