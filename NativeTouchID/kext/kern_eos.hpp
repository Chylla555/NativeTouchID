//
// kern_eos.hpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef KERN_EOS_HPP
#define KERN_EOS_HPP

#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <stdint.h>

#include "NativeTouchIDShared.h"

class NativeTouchIDNCM;
class NativeTouchIDBridgeTopology;

class NativeTouchIDEOS {
public:
    void init();
    void shutdown();

    bool startBridgeInterface(IOService *provider);
    bool ensureCoprocessorProperty();
    IOReturn publishBridgeNub(IOService *provider, const NativeTouchIDEOSBridgeIn &config);
    IOReturn unpublishBridgeNub();

    bool isCoprocessorPropertySet() const;
    bool isCoprocessorPropertySpoofed() const;
    bool isNubPublished() const;
    void copyBridgeInterface(char *outBuf, size_t outSize) const;

private:
    IOLock *lock {nullptr};
    NativeTouchIDBridgeTopology *bridgeTopology {nullptr};
    NativeTouchIDNCM *bridgeController {nullptr};
    char activeBsdName[NTID_IF_NAME_MAX] {};
    bool coprocessorPropertySet {false};
    bool coprocessorPropertySpoofed {false};
    bool nubPublished {false};
};

extern NativeTouchIDEOS gNTIDEOS;

#endif
