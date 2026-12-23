//
// kern_eos.cpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#include "kern_eos.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/random.h>
#include <sys/sysctl.h>

#include "ntid_ncm.hpp"

NativeTouchIDEOS gNTIDEOS;

static constexpr uint32_t kEOSCoprocessorVersionT2 = 0x00020000U;

/*
 * Expose the virtual bridge's boot session UUID as kern.bridge.bootsessionuuid.
 * biometrickitd compares this sysctl against Handshake["Properties"]["BootSessionUUID"]
 * to detect bridge (re)boots; XNU's kern.bridge node exists but has an empty,
 * read-only child list, so redirect oid_arg1 to a writable list (same method
 * verified in VirtualT2 on x86_64 macOS 26.x).
 */
SYSCTL_DECL(_kern);
static struct sysctl_oid_list sysctl__ntid_bridge_children = SLIST_HEAD_INITIALIZER(sysctl__ntid_bridge_children);
static struct sysctl_oid *gKernBridgeOid = nullptr;
static void *gOrigBridgeChildren = nullptr;
static char gBridgeBootSessionUUID[37] = "00000000-0000-4000-8000-000000000000";
static bool gBridgeSysctlRegistered = false;

SYSCTL_STRING(_ntid_bridge, OID_AUTO, bootsessionuuid, CTLFLAG_RD | CTLFLAG_LOCKED,
              gBridgeBootSessionUUID, sizeof(gBridgeBootSessionUUID),
              "NativeTouchID virtual bridge boot session UUID");

static inline void ntidWriteRoPtr(void *dst, void *val) {
    uint64_t rflags = 0;
    uint64_t cr0 = 0;
    __asm__ volatile(
        "pushfq\n\t"
        "popq %0\n\t"
        "cli\n\t"
        "movq %%cr0, %1\n\t"
        "movq %1, %%rax\n\t"
        "andq $~0x10000, %%rax\n\t"
        "movq %%rax, %%cr0\n\t"
        "movq %3, (%2)\n\t"
        "movq %1, %%cr0\n\t"
        "pushq %0\n\t"
        "popfq\n\t"
        : "=&r"(rflags), "=&r"(cr0)
        : "r"(dst), "r"(val)
        : "rax", "memory");
}

static struct sysctl_oid *ntidFindKernBridgeOid() {
    struct sysctl_oid *oid = nullptr;
    SLIST_FOREACH(oid, &sysctl__kern_children, oid_link) {
        if (oid && oid->oid_name &&
            strcmp(oid->oid_name, "bridge") == 0 &&
            (oid->oid_kind & CTLTYPE) == CTLTYPE_NODE &&
            oid->oid_arg1 != nullptr) {
            return oid;
        }
    }
    return nullptr;
}

static bool registerBridgeBootSessionSysctl() {
    if (gBridgeSysctlRegistered)
        return true;
    struct sysctl_oid *bridgeOid = ntidFindKernBridgeOid();
    if (!bridgeOid) {
        SYSLOG("eos-ntid", "existing XNU kern.bridge node not found in sysctl__kern_children");
        return false;
    }

    auto *origList = static_cast<struct sysctl_oid_list *>(bridgeOid->oid_arg1);
    if (origList != &sysctl__ntid_bridge_children) {
        gKernBridgeOid = bridgeOid;
        gOrigBridgeChildren = bridgeOid->oid_arg1;
        sysctl__ntid_bridge_children = *origList;
        ntidWriteRoPtr(&bridgeOid->oid_arg1, &sysctl__ntid_bridge_children);
    }

    uint8_t u[16];
    read_random(u, sizeof(u));
    u[6] = static_cast<uint8_t>((u[6] & 0x0Fu) | 0x40u); /* RFC 4122 version 4 */
    u[8] = static_cast<uint8_t>((u[8] & 0x3Fu) | 0x80u); /* RFC 4122 variant 1 */
    snprintf(gBridgeBootSessionUUID,
             sizeof(gBridgeBootSessionUUID),
             "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
             u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7],
             u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);

    sysctl__ntid_bridge_bootsessionuuid.oid_parent = &sysctl__ntid_bridge_children;
    sysctl_register_oid(&sysctl__ntid_bridge_bootsessionuuid);

    bool found = false;
    struct sysctl_oid *child = nullptr;
    SLIST_FOREACH(child, &sysctl__ntid_bridge_children, oid_link) {
        if (child == &sysctl__ntid_bridge_bootsessionuuid) {
            found = true;
            break;
        }
    }
    gBridgeSysctlRegistered = found;
    SYSLOG("eos-ntid", "kern.bridge.bootsessionuuid = %s (attached=%d)",
           gBridgeBootSessionUUID, found ? 1 : 0);
    return found;
}

static void unregisterBridgeBootSessionSysctl() {
    if (!gBridgeSysctlRegistered)
        return;
    sysctl_unregister_oid(&sysctl__ntid_bridge_bootsessionuuid);
    if (gKernBridgeOid && gOrigBridgeChildren) {
        ntidWriteRoPtr(&gKernBridgeOid->oid_arg1, gOrigBridgeChildren);
        gKernBridgeOid = nullptr;
        gOrigBridgeChildren = nullptr;
    }
    gBridgeSysctlRegistered = false;
}

/*
 * VirtualT2-style live /efi/platform coprocessor-version shim. Keeping the
 * physical EDT property untouched lets AppleKeyStore and AppleCredentialManager
 * finish booting in software mode, while post-boot clients (remoted, authd,
 * biometrickitd, System Information) see a T2 coprocessor (0x20000).
 */
static constexpr size_t kSlotCopyPropCStrPlane = 35u;
static constexpr size_t kSlotCopyPropOSSym     = 91u;
static constexpr size_t kSlotCopyPropOSStr     = 92u;
static constexpr size_t kSlotCopyPropCStr      = 93u;

using fn_copy_prop_cstr_t       = OSObject *(*)(const IORegistryEntry *, const char *);
using fn_copy_prop_osstr_t      = OSObject *(*)(const IORegistryEntry *, const OSString *);
using fn_copy_prop_ossym_t      = OSObject *(*)(const IORegistryEntry *, const OSSymbol *);
using fn_copy_prop_cstr_plane_t = OSObject *(*)(const IORegistryEntry *, const char *, const IORegistryPlane *, IOOptionBits);

static IORegistryEntry          *gPlatformEntry = nullptr;
static void                    **gPlatformOrigVptr = nullptr;
static void                    **gPlatformHookAlloc = nullptr;
static size_t                    gPlatformHookAllocSize = 0;
static fn_copy_prop_cstr_t       gOrigCopyPropCStr = nullptr;
static fn_copy_prop_osstr_t      gOrigCopyPropOSStr = nullptr;
static fn_copy_prop_ossym_t      gOrigCopyPropOSSym = nullptr;
static fn_copy_prop_cstr_plane_t gOrigCopyPropCStrPlane = nullptr;
static bool                      gCoprocessorShimActive = false;

static OSObject *makeT2CoprocessorData() {
    uint32_t ver = kEOSCoprocessorVersionT2;
    return OSData::withBytes(&ver, sizeof(ver));
}

static OSObject *hookCopyPropCStr(const IORegistryEntry *self, const char *key) {
    if (key && strcmp(key, "apple-coprocessor-version") == 0)
        return makeT2CoprocessorData();
    return gOrigCopyPropCStr ? gOrigCopyPropCStr(self, key) : nullptr;
}

static OSObject *hookCopyPropOSStr(const IORegistryEntry *self, const OSString *key) {
    if (key && key->isEqualTo("apple-coprocessor-version"))
        return makeT2CoprocessorData();
    return gOrigCopyPropOSStr ? gOrigCopyPropOSStr(self, key) : nullptr;
}

static OSObject *hookCopyPropOSSym(const IORegistryEntry *self, const OSSymbol *key) {
    if (key && key->isEqualTo("apple-coprocessor-version"))
        return makeT2CoprocessorData();
    return gOrigCopyPropOSSym ? gOrigCopyPropOSSym(self, key) : nullptr;
}

static OSObject *hookCopyPropCStrPlane(const IORegistryEntry *self,
                                       const char *key,
                                       const IORegistryPlane *plane,
                                       IOOptionBits options) {
    if (key && strcmp(key, "apple-coprocessor-version") == 0)
        return makeT2CoprocessorData();
    return gOrigCopyPropCStrPlane ? gOrigCopyPropCStrPlane(self, key, plane, options) : nullptr;
}

static bool installT2CoprocessorShim() {
    if (gCoprocessorShimActive)
        return true;

    IORegistryEntry *plat = IORegistryEntry::fromPath("/efi/platform", gIODTPlane);
    if (!plat) {
        SYSLOG("eos-ntid", "failed to locate /efi/platform in IODeviceTree");
        return false;
    }
    if (plat->getMetaClass() != IOService::metaClass) {
        SYSLOG("eos-ntid", "/efi/platform MetaClass is not plain IOService; skipping vtable shim");
        plat->release();
        return false;
    }

    void **orig_vptr = *reinterpret_cast<void ***>(plat);
    if (!orig_vptr) {
        plat->release();
        return false;
    }
    size_t n = 0;
    while (n < 512u && orig_vptr[n] != nullptr)
        n++;
    if (n < 240u || n > 340u ||
        !orig_vptr[kSlotCopyPropCStr] ||
        !orig_vptr[kSlotCopyPropOSStr] ||
        !orig_vptr[kSlotCopyPropOSSym] ||
        !orig_vptr[kSlotCopyPropCStrPlane]) {
        SYSLOG("eos-ntid", "unexpected IOService vtable length %zu; skipping T2 shim", n);
        plat->release();
        return false;
    }

    size_t total_slots = n + 3u;
    void **copy = static_cast<void **>(IOMalloc(total_slots * sizeof(void *)));
    if (!copy) {
        plat->release();
        return false;
    }
    memcpy(copy, orig_vptr - 2, total_slots * sizeof(void *));

    gOrigCopyPropCStr      = reinterpret_cast<fn_copy_prop_cstr_t>(orig_vptr[kSlotCopyPropCStr]);
    gOrigCopyPropOSStr     = reinterpret_cast<fn_copy_prop_osstr_t>(orig_vptr[kSlotCopyPropOSStr]);
    gOrigCopyPropOSSym     = reinterpret_cast<fn_copy_prop_ossym_t>(orig_vptr[kSlotCopyPropOSSym]);
    gOrigCopyPropCStrPlane = reinterpret_cast<fn_copy_prop_cstr_plane_t>(orig_vptr[kSlotCopyPropCStrPlane]);

    void **new_vptr = copy + 2;
    new_vptr[kSlotCopyPropCStr]      = reinterpret_cast<void *>(&hookCopyPropCStr);
    new_vptr[kSlotCopyPropOSStr]     = reinterpret_cast<void *>(&hookCopyPropOSStr);
    new_vptr[kSlotCopyPropOSSym]     = reinterpret_cast<void *>(&hookCopyPropOSSym);
    new_vptr[kSlotCopyPropCStrPlane] = reinterpret_cast<void *>(&hookCopyPropCStrPlane);

    gPlatformEntry = plat;
    gPlatformOrigVptr = orig_vptr;
    gPlatformHookAlloc = copy;
    gPlatformHookAllocSize = total_slots * sizeof(void *);
    __atomic_store_n(reinterpret_cast<void ***>(plat), new_vptr, __ATOMIC_RELEASE);
    gCoprocessorShimActive = true;
    SYSLOG("eos-ntid", "installed live /efi/platform T2 coprocessor shim (%zu slots)", n);
    return true;
}

static void restoreT2CoprocessorShim() {
    if (!gCoprocessorShimActive)
        return;
    if (gPlatformEntry && gPlatformOrigVptr)
        __atomic_store_n(reinterpret_cast<void ***>(gPlatformEntry), gPlatformOrigVptr, __ATOMIC_RELEASE);
    if (gPlatformEntry)
        gPlatformEntry->release();
    if (gPlatformHookAlloc)
        IOFree(gPlatformHookAlloc, gPlatformHookAllocSize);
    gPlatformEntry = nullptr;
    gPlatformOrigVptr = nullptr;
    gPlatformHookAlloc = nullptr;
    gPlatformHookAllocSize = 0;
    gCoprocessorShimActive = false;
    SYSLOG("eos-ntid", "restored /efi/platform original vtable");
}

void NativeTouchIDEOS::init() {
    if (!lock)
        lock = IOLockAlloc();
    if (lock)
        SYSLOG("eos-ntid", "EOS bridge monitor initialized");
    else
        SYSLOG("eos-ntid", "failed to allocate EOS bridge lock");
}

bool NativeTouchIDEOS::startBridgeInterface(IOService *provider) {
    if (!provider)
        return false;

    if (lock)
        IOLockLock(lock);
    NativeTouchIDNCM *existing = bridgeController;
    if (lock)
        IOLockUnlock(lock);
    if (existing)
        return true;

    auto *topology = new NativeTouchIDBridgeTopology;
    if (!topology)
        return false;
    if (!topology->start(provider, true) || !topology->controller()) {
        SYSLOG("eos-ntid", "failed to create virtual iBridge USB/NCM hierarchy");
        topology->stop();
        delete topology;
        return false;
    }
    NativeTouchIDNCM *ncm = topology->controller();

    if (lock)
        IOLockLock(lock);
    if (!bridgeController) {
        bridgeTopology = topology;
        bridgeController = ncm;
    } else {
        existing = ncm;
    }
    if (lock)
        IOLockUnlock(lock);

    if (existing) {
        topology->stop();
        delete topology;
        return true;
    }
    SYSLOG("eos-ntid", "virtual iBridge USB/NCM hierarchy created (link inactive until publish)");
    return true;
}

void NativeTouchIDEOS::shutdown() {
    unregisterBridgeBootSessionSysctl();
    restoreT2CoprocessorShim();
    if (lock)
        IOLockLock(lock);
    NativeTouchIDBridgeTopology *topology = bridgeTopology;
    NativeTouchIDNCM *ncm = bridgeController;
    bridgeTopology = nullptr;
    bridgeController = nullptr;
    coprocessorPropertySet = false;
    coprocessorPropertySpoofed = false;
    nubPublished = false;
    memset(activeBsdName, 0, sizeof(activeBsdName));
    if (lock)
        IOLockUnlock(lock);

    if (topology) {
        topology->stop();
        delete topology;
    } else if (ncm) {
        IOService *prov = ncm->getProvider();
        if (prov) {
            ncm->stop(prov);
            ncm->detach(prov);
        }
        ncm->release();
    }
}

bool NativeTouchIDEOS::ensureCoprocessorProperty() {
    if (isCoprocessorPropertySet()) {
        DBGLOG("eos-ntid", "T2 coprocessor property already published");
        return true;
    }

    IORegistryEntry *platform = IORegistryEntry::fromPath("/efi/platform", gIODTPlane);
    if (!platform) {
        SYSLOG("eos-ntid", "failed to locate /efi/platform in IODeviceTree");
        return false;
    }

    OSObject *existing = platform->copyProperty("apple-coprocessor-version");
    if (existing) {
        OSData *existingData = OSDynamicCast(OSData, existing);
        uint32_t existingVal = 0;
        if (existingData && existingData->getLength() == sizeof(uint32_t))
            memcpy(&existingVal, existingData->getBytesNoCopy(), sizeof(uint32_t));
        existing->release();

        if (existingVal == kEOSCoprocessorVersionT2) {
            if (lock) {
                IOLockLock(lock);
                coprocessorPropertySet = true;
                coprocessorPropertySpoofed = false;
                IOLockUnlock(lock);
            } else {
                coprocessorPropertySet = true;
                coprocessorPropertySpoofed = false;
            }
            SYSLOG("eos-ntid", "apple-coprocessor-version already T2 (0x%x)", existingVal);
            platform->release();
            return true;
        }
    }
    platform->release();

    if (!installT2CoprocessorShim())
        return false;
    (void)registerBridgeBootSessionSysctl();

    if (lock) {
        IOLockLock(lock);
        coprocessorPropertySet = true;
        coprocessorPropertySpoofed = true;
        IOLockUnlock(lock);
    } else {
        coprocessorPropertySet = true;
        coprocessorPropertySpoofed = true;
    }
    SYSLOG("eos-ntid", "live T2 coprocessor spoof active (0x%x), physical /efi/platform left untouched",
           kEOSCoprocessorVersionT2);
    return true;
}

IOReturn NativeTouchIDEOS::publishBridgeNub(IOService *provider, const NativeTouchIDEOSBridgeIn &config) {
    if (!provider || !lock) {
        SYSLOG("eos-ntid", "publishBridgeNub invalid arguments: provider=%d lock=%d",
               provider ? 1 : 0, lock ? 1 : 0);
        return kIOReturnBadArgument;
    }

    bool t2Active = true;
    if (!ensureCoprocessorProperty()) {
        t2Active = false;
        SYSLOG("eos-ntid",
               "publishBridgeNub proceeding without T2 coprocessor shim; using external bridge identity");
    }

    if (!startBridgeInterface(provider)) {
        SYSLOG("eos-ntid", "publishBridgeNub failed: NCM bridge interface unavailable");
        return kIOReturnNoDevice;
    }

    IOLockLock(lock);
    NativeTouchIDNCM *ncm = bridgeController;
    if (ncm)
        ncm->retain();
    IOLockUnlock(lock);
    if (!ncm) {
        SYSLOG("eos-ntid", "publishBridgeNub failed: NCM controller missing");
        return kIOReturnNoDevice;
    }

    ncm->setBridgeIdentity(t2Active);
    ncm->setBridgePublished(true);

    IOLockLock(lock);
    nubPublished = true;
    if (config.bsdName[0] != '\0')
        strlcpy(activeBsdName, config.bsdName, sizeof(activeBsdName));
    IOLockUnlock(lock);

    SYSLOG("eos-ntid",
           "published iBridge T2 NCM bridge: interface=%s t2=%d coprocessorSet=%d",
           config.bsdName[0] != '\0' ? config.bsdName : "(driver-assigned)",
           t2Active ? 1 : 0,
           isCoprocessorPropertySet() ? 1 : 0);
    ncm->release();
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDEOS::unpublishBridgeNub() {
    if (!lock) {
        SYSLOG("eos-ntid", "unpublishBridgeNub failed: lock unavailable");
        return kIOReturnNotReady;
    }

    IOLockLock(lock);
    NativeTouchIDNCM *ncm = bridgeController;
    bool wasPublished = nubPublished;
    char previousBsdName[NTID_IF_NAME_MAX] {};
    strlcpy(previousBsdName, activeBsdName, sizeof(previousBsdName));
    if (ncm)
        ncm->retain();
    nubPublished = false;
    memset(activeBsdName, 0, sizeof(activeBsdName));
    IOLockUnlock(lock);

    if (ncm) {
        if (wasPublished)
            ncm->setBridgePublished(false);
        ncm->release();
        SYSLOG("eos-ntid", "unpublished iBridge T2 NCM bridge: interface=%s", previousBsdName);
    } else {
        DBGLOG("eos-ntid", "unpublishBridgeNub: no NCM controller");
    }
    return kIOReturnSuccess;
}

bool NativeTouchIDEOS::isCoprocessorPropertySet() const {
    if (!lock)
        return coprocessorPropertySet;
    IOLockLock(lock);
    bool set = coprocessorPropertySet;
    IOLockUnlock(lock);
    return set;
}

bool NativeTouchIDEOS::isCoprocessorPropertySpoofed() const {
    if (!lock)
        return coprocessorPropertySpoofed;
    IOLockLock(lock);
    bool spoofed = coprocessorPropertySpoofed;
    IOLockUnlock(lock);
    return spoofed;
}

bool NativeTouchIDEOS::isNubPublished() const {
    if (!lock)
        return false;
    IOLockLock(lock);
    bool published = nubPublished;
    IOLockUnlock(lock);
    return published;
}

void NativeTouchIDEOS::copyBridgeInterface(char *outBuf, size_t outSize) const {
    if (!outBuf || outSize == 0)
        return;
    outBuf[0] = '\0';
    if (!lock)
        return;
    IOLockLock(lock);
    strlcpy(outBuf, activeBsdName, outSize);
    IOLockUnlock(lock);
}
