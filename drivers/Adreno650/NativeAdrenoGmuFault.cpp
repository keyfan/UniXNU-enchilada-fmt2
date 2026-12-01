/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoGmuFault.h"

namespace {
struct Entry {
    uint32_t bit;
    const char *name;
};

/* The bits A6XX_GMU_IRQ_MASK names (a6xx_gmu_xml.h: WDOG_BITE, FENCE_ERR,
 * HOST_AHB_BUS_ERROR), in increasing bit order so the text is stable. */
constexpr Entry AoEntries[]={
    {0x00000001u,"watchdog-bite"},
    {0x00000008u,"fence-error"},
    {0x00000020u,"host-ahb-bus-error"},
};

/* A6XX_HFI_IRQ_MASK names exactly one bit. */
constexpr Entry Cm3Entries[]={
    {1u<<23,"cm3-fault"},
};

/* No libc here: the kernel compiles this file freestanding, so the few string
 * operations are written out rather than reached for. */
void append(char *text,size_t capacity,size_t &used,const char *source)
{
    for(size_t i=0;source[i]!='\0'&&used+1u<capacity;++i)
        text[used++]=source[i];
    text[used]='\0';
}

void append_hex8(char *text,size_t capacity,size_t &used,uint32_t value)
{
    const char digits[]="0123456789abcdef";
    append(text,capacity,used,"unknown-0x");
    for(int shift=28;shift>=0;shift-=4) {
        if(used+1u>=capacity)
            break;
        text[used++]=digits[(value>>shift)&0xfu];
    }
    text[used]='\0';
}

size_t render(uint32_t status,const Entry *entries,size_t count,char *out,size_t bytes)
{
    if(!out||!bytes)
        return 0;
    char text[256];
    size_t used=0;
    text[0]='\0';
    uint32_t named=0;
    bool first=true;
    for(size_t i=0;i<count;++i) {
        if(!(status&entries[i].bit))
            continue;
        named|=entries[i].bit;
        if(!first)
            append(text,sizeof(text),used,"+");
        append(text,sizeof(text),used,entries[i].name);
        first=false;
    }
    const uint32_t rest=status&~named;
    if(rest) {
        if(!first)
            append(text,sizeof(text),used,"+");
        append_hex8(text,sizeof(text),used,rest);
        first=false;
    }
    if(first)
        append(text,sizeof(text),used,"none");
    const size_t copied=used<bytes-1?used:bytes-1;
    for(size_t i=0;i<copied;++i)
        out[i]=text[i];
    out[copied]='\0';
    return copied;
}
} /* namespace */

size_t NativeAdrenoGmuAoFaultText(uint32_t status,char *out,size_t bytes)
{
    return render(status,AoEntries,sizeof(AoEntries)/sizeof(AoEntries[0]),out,bytes);
}

size_t NativeAdrenoGmuCm3FaultText(uint32_t status,char *out,size_t bytes)
{
    return render(status,Cm3Entries,sizeof(Cm3Entries)/sizeof(Cm3Entries[0]),out,bytes);
}
