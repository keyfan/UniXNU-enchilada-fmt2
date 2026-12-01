/* SPDX-License-Identifier: MIT */
/* The decoder that turns the two GMU interrupt words into the names their masks
 * are written in. Pure text: no fakes, no clock, no registers. */
#include "NativeAdrenoGmuFault.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
#define SAME(actual,expected) do {const char *a_=(actual),*e_=(expected); \
    if(std::strcmp(a_,e_)!=0){std::fprintf(stderr,"line %d: \"%s\" != \"%s\"\n",__LINE__,a_,e_);std::exit(1);}}while(0)

int main()
{
    char text[NativeAdrenoGmuFaultTextBytes];
    /* The masks are Linux's: a6xx_gmu.c's A6XX_GMU_IRQ_MASK and A6XX_HFI_IRQ_MASK. */
    CHECK(NativeAdrenoGmuAoFatalMask==0x29u);
    CHECK(NativeAdrenoGmuCm3FatalMask==0x00800000u);
    /* An idle GMU says so in a word, not in an empty string. */
    CHECK(NativeAdrenoGmuAoFaultText(0u,text,sizeof(text))==4u);
    SAME(text,"none");
    CHECK(NativeAdrenoGmuCm3FaultText(0u,text,sizeof(text))==4u);
    SAME(text,"none");
    /* One bit at a time, then the whole mask in bit order. */
    CHECK(NativeAdrenoGmuAoFaultText(0x00000001u,text,sizeof(text))==13u);
    SAME(text,"watchdog-bite");
    CHECK(NativeAdrenoGmuAoFaultText(0x00000008u,text,sizeof(text))==11u);
    SAME(text,"fence-error");
    CHECK(NativeAdrenoGmuAoFaultText(0x00000020u,text,sizeof(text))==18u);
    SAME(text,"host-ahb-bus-error");
    CHECK(NativeAdrenoGmuAoFaultText(0x00000029u,text,sizeof(text))==44u);
    SAME(text,"watchdog-bite+fence-error+host-ahb-bus-error");
    CHECK(NativeAdrenoGmuCm3FaultText(0x00800000u,text,sizeof(text))==9u);
    SAME(text,"cm3-fault");
    /* A bit the mask does not name is reported as itself, never dropped. */
    CHECK(NativeAdrenoGmuAoFaultText(0x00000002u,text,sizeof(text))==18u);
    SAME(text,"unknown-0x00000002");
    CHECK(NativeAdrenoGmuCm3FaultText(0x00000001u,text,sizeof(text))==18u);
    SAME(text,"unknown-0x00000001");
    /* Named and unnamed bits in one word keep both halves. */
    CHECK(NativeAdrenoGmuAoFaultText(0x0000002bu,text,sizeof(text))==63u);
    SAME(text,"watchdog-bite+fence-error+host-ahb-bus-error+unknown-0x00000002");
    /* A refusal writes nothing and says it wrote nothing. */
    CHECK(NativeAdrenoGmuAoFaultText(1u,nullptr,sizeof(text))==0u);
    CHECK(NativeAdrenoGmuAoFaultText(1u,text,0u)==0u);
    CHECK(NativeAdrenoGmuCm3FaultText(1u,nullptr,sizeof(text))==0u);
    CHECK(NativeAdrenoGmuCm3FaultText(1u,text,0u)==0u);
    /* Truncation never runs past the buffer and stays terminated. */
    std::memset(text,'x',sizeof(text));
    CHECK(NativeAdrenoGmuAoFaultText(0x00000001u,text,8u)==7u);
    SAME(text,"watchdo");
    CHECK(text[7]=='\0');
    CHECK(text[8]=='x');
    std::memset(text,'x',sizeof(text));
    CHECK(NativeAdrenoGmuAoFaultText(0x00000001u,text,1u)==0u);
    CHECK(text[0]=='\0');
    CHECK(text[1]=='x');
    std::printf("PASS: the GMU fault words decode to watchdog-bite, fence-error, host-ahb-bus-error and cm3-fault, with unknown bits kept and every refusal bounded\n");
    return 0;
}
