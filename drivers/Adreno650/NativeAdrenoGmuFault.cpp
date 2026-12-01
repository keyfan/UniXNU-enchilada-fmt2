/* SPDX-License-Identifier: MIT */
#include "NativeAdrenoGmuFault.h"

#include <cstdio>
#include <cstring>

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
        const int wrote=std::snprintf(text+used,sizeof(text)-used,"%s%s",first?"":"+",entries[i].name);
        if(wrote>0&&static_cast<size_t>(wrote)<sizeof(text)-used)
            used+=static_cast<size_t>(wrote);
        first=false;
    }
    const uint32_t rest=status&~named;
    if(rest) {
        const int wrote=std::snprintf(text+used,sizeof(text)-used,"%sunknown-0x%08x",first?"":"+",rest);
        if(wrote>0&&static_cast<size_t>(wrote)<sizeof(text)-used)
            used+=static_cast<size_t>(wrote);
        first=false;
    }
    if(first)
        std::snprintf(text,sizeof(text),"none");
    const size_t length=std::strlen(text);
    const size_t copied=length<bytes-1?length:bytes-1;
    std::memcpy(out,text,copied);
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
