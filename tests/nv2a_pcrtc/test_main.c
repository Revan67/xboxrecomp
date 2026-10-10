/* Synthetic registers and native instructions only; no game binary required. */
#include <windows.h>
#include <stdio.h>
#include "nv2a_pcrtc.h"
#include "nv2a_store_decode.h"
static int failures, checks;
#define CHECK(v) do { checks++; if (!(v)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #v); } } while (0)
static void decode_tests(void)
{
    uint64_t regs[16], value;
    unsigned width, length;
    for (int i=0;i<16;i++) regs[i]=0x123456789ABC0100ull+i;
    const uint8_t reg32[]={0x44,0x89,0x8C,0x24,0x00,0x01,0x00,0x00};
    const uint8_t sib[]={0xC7,0x04,0x25,0x00,0x01,0x60,0xFD,1,0,0,0};
    const uint8_t high8[]={0x88,0x20};
    const uint8_t low8[]={0x40,0x88,0x20};
    const uint8_t word[]={0x66,0xC7,0x40,0x10,0x34,0x12};
    const uint8_t wide[]={0x48,0xC7,0x00,0xFF,0xFF,0xFF,0xFF};
    const uint8_t rmw[]={0x83,0x08,1};
    const uint8_t badgroup[]={0xC7,0x08,1,0,0,0};
    CHECK(nv2a_decode_store(reg32,sizeof reg32,regs,&value,&width,&length));
    CHECK(width==4 && length==sizeof reg32 && value==regs[9]);
    for (unsigned i=0;i<sizeof reg32;i++) CHECK(!nv2a_decode_store(reg32,i,regs,&value,&width,&length));
    CHECK(nv2a_decode_store(sib,sizeof sib,regs,&value,&width,&length));
    CHECK(width==4 && length==sizeof sib && value==1);
    CHECK(nv2a_decode_store(high8,sizeof high8,regs,&value,&width,&length));
    CHECK(width==1 && (uint8_t)value==1);
    CHECK(nv2a_decode_store(low8,sizeof low8,regs,&value,&width,&length));
    CHECK(width==1 && (uint8_t)value==4);
    CHECK(nv2a_decode_store(word,sizeof word,regs,&value,&width,&length));
    CHECK(width==2 && length==sizeof word && value==0x1234);
    CHECK(nv2a_decode_store(wide,sizeof wide,regs,&value,&width,&length));
    CHECK(width==8 && length==sizeof wide && value==UINT64_MAX);
    CHECK(!nv2a_decode_store(rmw,sizeof rmw,regs,&value,&width,&length));
    CHECK(!nv2a_decode_store(badgroup,sizeof badgroup,regs,&value,&width,&length));
}
int main(void)
{
    decode_tests();
    CHECK(nv2a_poll_ack_mask(0x100,0xFFFFFFFFu,1)==~((1u<<24)|(1u<<12)));
    CHECK(nv2a_poll_ack_mask(0x600100,0xFFFFFFFFu,1)==0);
    CHECK(nv2a_poll_ack_mask(0x100410,0x10000u,1)==0x10000u);
    CHECK(nv2a_poll_ack_mask(0x100,0xFFFFFFFFu,0)==0xFFFFFFFFu);
    CHECK(nv2a_poll_ack_mask(0x600100,0xFFFFFFFFu,0)==0xFFFFFFFFu);
    for (int cycle=0;cycle<2;cycle++) {
        uint8_t *base=xbox_Nv2aCreateAperture(0,0x01000000);
        CHECK(base!=NULL);
        if (!base) return 1;
        volatile uint32_t *intr=(volatile uint32_t *)(base+0x600100);
        volatile uint32_t *enable=(volatile uint32_t *)(base+0x600140);
        volatile uint32_t *master=(volatile uint32_t *)(base+0x100);
        volatile uint32_t *start=(volatile uint32_t *)(base+0x600800);
        CHECK(xbox_Nv2aPcrtcActive());
        CHECK(!xbox_Nv2aRaiseVblank()); /* disabled source still latches */
        CHECK(*intr==1 && !(*master&(1u<<24)));
        *enable=1;
        CHECK(*master&(1u<<24));
        *intr=0;
        CHECK(*intr==1 && (*master&(1u<<24)));
        *intr=2;
        CHECK(*intr==1);
        *master |= 1u<<12;
        *intr=1;
        CHECK(*intr==0 && !(*master&(1u<<24)) && (*master&(1u<<12)));
        for (unsigned i=0;i<10000;i++) {
            CHECK(xbox_Nv2aRaiseVblank());
            InterlockedAnd((volatile LONG *)master,
                           ~nv2a_poll_ack_mask(0x100,0xFFFFFFFFu,1));
            CHECK(*intr==1 && (*master&(1u<<24)));
            *intr=1;
            CHECK(*intr==0 && !(*master&(1u<<24)));
        }
        *start=0x12345000;
        CHECK(*start==0x12345000);
        *(volatile uint8_t *)(base+0x600801)=0xAB;
        CHECK(*start==0x1234AB00);
        CHECK(xbox_Nv2aRaiseVblank());
        *(volatile uint8_t *)intr=1;
        CHECK(*intr==0);
        CHECK(xbox_Nv2aRaiseVblank());
        *enable=0;
        CHECK(*intr==1 && !(*master&(1u<<24)));
        xbox_Nv2aDestroyAperture();
        CHECK(!xbox_Nv2aPcrtcActive());
    }
    printf("%d checks, %d failures\n",checks,failures);
    return failures ? 1 : 0;
}
