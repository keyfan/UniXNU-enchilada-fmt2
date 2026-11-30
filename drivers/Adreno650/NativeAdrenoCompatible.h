/* SPDX-License-Identifier: MIT */
/* One place that answers "does this platform node name me?". The old guards
 * searched the raw "compatible" bytes for a prefix, so the GPU guard accepted
 * "qcom,adreno-gmu-630.2" and "qcom,adreno-smmu" as "qcom,adreno": every one
 * of the three services would have claimed any of the three nodes. The names
 * are a NUL-separated list (what IODTCompareNubName compares, see
 * iokit/Kernel/IODeviceTreeSupport.cpp:915-992), so a comparison walks the
 * list and compares whole strings. */
#ifndef NATIVE_ADRENO_COMPATIBLE_H
#define NATIVE_ADRENO_COMPATIBLE_H

#include <IOKit/IOService.h>
#include <string.h>

static inline bool adrenoCompatibleIs(IOService *provider,const char *wanted)
{
    if(!provider || !wanted) return false;
    OSObject *property=provider->getProperty("compatible");
    if(!property) return false;
    if(OSString *string=OSDynamicCast(OSString,property))
        return string->isEqualTo(wanted);
    OSData *data=OSDynamicCast(OSData,property);
    if(!data || !data->getBytesNoCopy() || !data->getLength()) return false;
    const char *text=static_cast<const char *>(data->getBytesNoCopy());
    const size_t length=data->getLength();
    const size_t wanted_length=strlen(wanted);
    for(size_t at=0;at<length;) {
        const size_t span=strnlen(text+at,length-at);
        if(span==wanted_length && memcmp(text+at,wanted,span)==0) return true;
        at+=span+1;
    }
    return false;
}

#endif /* NATIVE_ADRENO_COMPATIBLE_H */
