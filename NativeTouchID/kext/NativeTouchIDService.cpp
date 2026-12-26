//
// NativeTouchIDService.cpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#include "NativeTouchIDService.hpp"

#include <Headers/kern_version.hpp>
#include <Headers/plugin_start.hpp>

#include "kern_acm.hpp"
#include "kern_eos.hpp"

OSDefineMetaClassAndStructors(NativeTouchIDBootstrap, IOService)

OSDefineMetaClassAndStructors(NativeTouchID, IOService)

IOService *NativeTouchID::probe(IOService *provider, SInt32 *score) {
    setProperty("VersionInfo", kextVersion);
    IOService *service = IOService::probe(provider, score);
    return ADDPR(startSuccess) ? service : nullptr;
}

bool NativeTouchID::start(IOService *provider) {
    if (!IOService::start(provider)) {
        SYSLOG("service", "failed to start IOService superclass");
        return false;
    }
    if (!ADDPR(startSuccess))
        return false;

    registerService();
    // The T2 coprocessor shim is intentionally installed later, by the daemon
    // when it publishes the iBridge EOS bridge. That keeps AppleKeyStore and
    // AppleCredentialManager in software mode during early boot. The virtual
    // NCM controller is created now with its link down; publishBridgeNub brings
    // the link up after the daemon has bound the RSD/BridgeXPC listeners.
    if (!gNTIDEOS.startBridgeInterface(this))
        SYSLOG("service", "failed to create virtual iBridge NCM interface");
    DBGLOG("service", "NativeTouchID service registered");
    return true;
}

void NativeTouchID::stop(IOService *provider) {
    gNTIDEOS.unpublishBridgeNub();
    gNTIDEOS.shutdown();
    (void)gNTIDACM.setBiometryAvailability(1U, false);
    IOService::stop(provider);
}
