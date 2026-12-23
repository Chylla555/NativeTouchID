//
// NativeTouchIDTPM.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// TPM 2.0 service attached to ACPI MSFT0101 (CRB) or IFX0785 (TIS FIFO).
//

#include "NativeTouchIDTPM.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSObject.h>
#include <libkern/c++/OSString.h>
#include <string.h>

OSDefineMetaClassAndStructors(NativeTouchIDTPM, IOService)

static bool objectMatchesHID(OSObject *obj, const char *hid) {
    if (!obj || !hid)
        return false;
    if (auto *str = OSDynamicCast(OSString, obj))
        return str->isEqualTo(hid);
    if (auto *data = OSDynamicCast(OSData, obj)) {
        size_t want = strlen(hid);
        if (data->getLength() < want)
            return false;
        const char *bytes = static_cast<const char *>(data->getBytesNoCopy());
        if (!bytes || memcmp(bytes, hid, want) != 0)
            return false;
        return data->getLength() == want || bytes[want] == '\0';
    }
    return false;
}

static bool providerMatchesHID(IOService *provider, const char *hid) {
    if (!provider || !hid)
        return false;
    if (const char *name = provider->getName()) {
        if (strcmp(name, hid) == 0)
            return true;
    }
    static const char *keys[] {"name", "_HID", "IOName", "compatible"};
    for (const char *key : keys) {
        if (objectMatchesHID(provider->getProperty(key), hid))
            return true;
    }
    return false;
}

bool NativeTouchIDTPM::init(OSDictionary *dict) {
    if (!IOService::init(dict))
        return false;
    lock = IOLockAlloc();
    if (!lock)
        return false;
    return true;
}

void NativeTouchIDTPM::free(void) {
    if (mmioMap) {
        mmioMap->release();
        mmioMap = nullptr;
        mmioBase = nullptr;
    }
    if (lock) {
        IOLockFree(lock);
        lock = nullptr;
    }
    IOService::free();
}

uint8_t NativeTouchIDTPM::mmioRead8(void *ctx, uint32_t off) {
    auto *self = static_cast<NativeTouchIDTPM *>(ctx);
    if (!self || !self->mmioBase || off >= self->mmioLen)
        return 0xFFu;
    return self->mmioBase[off];
}

void NativeTouchIDTPM::mmioWrite8(void *ctx, uint32_t off, uint8_t val) {
    auto *self = static_cast<NativeTouchIDTPM *>(ctx);
    if (!self || !self->mmioBase || off >= self->mmioLen)
        return;
    self->mmioBase[off] = val;
}

uint32_t NativeTouchIDTPM::mmioRead32(void *ctx, uint32_t off) {
    auto *self = static_cast<NativeTouchIDTPM *>(ctx);
    if (!self || !self->mmioBase || (off & 3u) != 0u || (uint64_t)off + 4u > self->mmioLen)
        return 0xFFFFFFFFu;
    return *reinterpret_cast<volatile uint32_t *>(self->mmioBase + off);
}

void NativeTouchIDTPM::mmioWrite32(void *ctx, uint32_t off, uint32_t val) {
    auto *self = static_cast<NativeTouchIDTPM *>(ctx);
    if (!self || !self->mmioBase || (off & 3u) != 0u || (uint64_t)off + 4u > self->mmioLen)
        return;
    *reinterpret_cast<volatile uint32_t *>(self->mmioBase + off) = val;
}

void NativeTouchIDTPM::mmioUdelay(void *ctx, uint32_t usec) {
    (void)ctx;
    IODelay(usec);
}

void NativeTouchIDTPM::mmioCopyFrom(void *ctx, uint32_t off, void *dst, size_t len) {
    auto *self = static_cast<NativeTouchIDTPM *>(ctx);
    auto *out = static_cast<uint8_t *>(dst);
    if (!self || !self->mmioBase || !out)
        return;
    for (size_t i = 0; i < len; ++i) {
        uint64_t pos = static_cast<uint64_t>(off) + i;
        out[i] = (pos < self->mmioLen) ? self->mmioBase[pos] : 0xFFu;
    }
}

void NativeTouchIDTPM::mmioCopyTo(void *ctx, uint32_t off, const void *src, size_t len) {
    auto *self = static_cast<NativeTouchIDTPM *>(ctx);
    const auto *in = static_cast<const uint8_t *>(src);
    if (!self || !self->mmioBase || !in)
        return;
    for (size_t i = 0; i < len; ++i) {
        uint64_t pos = static_cast<uint64_t>(off) + i;
        if (pos < self->mmioLen)
            self->mmioBase[pos] = in[i];
    }
}

static uint64_t descriptorSegmentBase(IOMemoryDescriptor *desc, uint64_t *outLen) {
    if (!desc)
        return 0;
    IOByteCount segLen = 0;
    const uint64_t seg = static_cast<uint64_t>(desc->getPhysicalSegment(0, &segLen, kIOMemoryMapperNone));
    if (outLen)
        *outLen = segLen ? static_cast<uint64_t>(segLen) : static_cast<uint64_t>(desc->getLength());
    return seg;
}

bool NativeTouchIDTPM::start(IOService *provider) {
    if (!IOService::start(provider) || !provider)
        return false;

    IODeviceMemory *deviceMemory = provider->getDeviceMemoryWithIndex(0);
    uint64_t deviceSegLen = 0;
    uint64_t devicePhysSeg = descriptorSegmentBase(deviceMemory, &deviceSegLen);
    uint64_t devicePhysRaw = deviceMemory ? static_cast<uint64_t>(deviceMemory->getPhysicalAddress()) : 0u;
    uint64_t deviceLen = deviceMemory ? static_cast<uint64_t>(deviceMemory->getLength()) : 0u;

    // Map the TPM register page uncached. On systems with AppleVTD active,
    // getPhysicalAddress()/getPhysicalSegment(0) with default options can
    // return an IOVA (e.g. 0x200000) instead of the CPU physical BAR address.
    // kIOMemoryMapperNone returns the untranslated physical address.
    if (deviceMemory) {
        mmioMap = deviceMemory->map(kIOMapAnywhere | kIOMapInhibitCache);
    }
    if (!mmioMap) {
        mmioMap = provider->mapDeviceMemoryWithIndex(0, kIOMapAnywhere | kIOMapInhibitCache);
    }
    if (!mmioMap) {
        SYSLOG("tpm-ntid", "mapDeviceMemoryWithIndex(0) failed");
        return false;
    }
    mmioBase = reinterpret_cast<volatile uint8_t *>(mmioMap->getVirtualAddress());
    IOByteCount mapSegLen = 0;
    uint64_t mapPhysSeg = static_cast<uint64_t>(mmioMap->getPhysicalSegment(0, &mapSegLen, kIOMemoryMapperNone));
    uint64_t mapPhysRaw = static_cast<uint64_t>(mmioMap->getPhysicalAddress());
    mmioLen = deviceLen ? deviceLen : (mapSegLen ? static_cast<uint64_t>(mapSegLen) : static_cast<uint64_t>(mmioMap->getLength()));
    if (!mmioBase || mmioLen < 0x1000u) {
        SYSLOG("tpm-ntid", "invalid MMIO map len=0x%llx", static_cast<unsigned long long>(mmioLen));
        mmioMap->release();
        mmioMap = nullptr;
        mmioBase = nullptr;
        return false;
    }
    SYSLOG("tpm-ntid",
           "MMIO mapped len=0x%llx candidates: seg=0x%llx raw=0x%llx mapSeg=0x%llx mapRaw=0x%llx (deviceLen=0x%llx mapLen=0x%llx)",
           static_cast<unsigned long long>(mmioLen),
           static_cast<unsigned long long>(devicePhysSeg),
           static_cast<unsigned long long>(devicePhysRaw),
           static_cast<unsigned long long>(mapPhysSeg),
           static_cast<unsigned long long>(mapPhysRaw),
           static_cast<unsigned long long>(deviceLen),
           static_cast<unsigned long long>(mmioMap->getLength()));

    ntid_tpm_mmio_ops_t ops {
        this, mmioRead8, mmioWrite8, mmioRead32, mmioWrite32, mmioUdelay, mmioCopyFrom, mmioCopyTo
    };

    bool isMSFT = providerMatchesHID(provider, "MSFT0101");
    bool isIFX = providerMatchesHID(provider, "IFX0785");
    int rc = -19;

    if (isMSFT || !isIFX) {
        uint64_t candidates[4] {
            devicePhysSeg,
            mapPhysSeg,
            devicePhysRaw,
            mapPhysRaw,
        };
        int lastRc = -19;
        for (size_t i = 0; i < arrsize(candidates); i++) {
            uint64_t cand = candidates[i];
            if (!cand)
                continue;
            bool duplicate = false;
            for (size_t j = 0; j < i; j++) {
                if (candidates[j] == cand)
                    duplicate = true;
            }
            if (duplicate)
                continue;
            ntid_tpm_probe_info_t candProbe {};
            rc = ntid_tpm_crb_probe(&ops, cand, mmioLen, &crbLayout, &candProbe);
            if (rc == 0) {
                mmioPhys = cand;
                probe = candProbe;
                transport = kTransportCRB;
                SYSLOG("tpm-ntid",
                       "CRB probe ok: base=0x%llx control=0x%llx cmd=0x%llx/%u rsp=0x%llx/%u intf_id=0x%08x:%08x",
                       static_cast<unsigned long long>(mmioPhys),
                       static_cast<unsigned long long>(mmioPhys + 0x40u),
                       static_cast<unsigned long long>(crbLayout.cmd_pa),
                       crbLayout.cmd_size,
                       static_cast<unsigned long long>(crbLayout.rsp_pa),
                       crbLayout.rsp_size,
                       crbLayout.intf_id_hi,
                       crbLayout.intf_id_lo);
                break;
            }
            lastRc = rc;
            probe = candProbe;
        }
        if (transport != kTransportCRB) {
            rc = lastRc;
            SYSLOG("tpm-ntid",
                   "CRB probe failed rc=%d len=0x%llx did_vid=0x%08x loc=0x%08x req=0x%08x sts=0x%08x "
                   "cmd=0x%llx/%u rsp=0x%llx/%u (base candidates seg=0x%llx raw=0x%llx mapSeg=0x%llx mapRaw=0x%llx)",
                   rc,
                   static_cast<unsigned long long>(mmioLen),
                   probe.did_vid,
                   probe.crb_loc_state,
                   probe.crb_ctrl_req,
                   probe.crb_ctrl_sts,
                   static_cast<unsigned long long>(probe.crb_cmd_pa),
                   probe.crb_cmd_size,
                   static_cast<unsigned long long>(probe.crb_rsp_pa),
                   probe.crb_rsp_size,
                   static_cast<unsigned long long>(devicePhysSeg),
                   static_cast<unsigned long long>(devicePhysRaw),
                   static_cast<unsigned long long>(mapPhysSeg),
                   static_cast<unsigned long long>(mapPhysRaw));
        }
    }

    if (transport == kTransportNone && (isIFX || !isMSFT)) {
        rc = ntid_tpm_tis_probe(&ops, &probe);
        if (rc == 0) {
            transport = kTransportTIS;
        } else {
            SYSLOG("tpm-ntid", "TIS probe failed rc=%d did_vid=0x%08x", rc, probe.did_vid);
        }
    }

    if (transport == kTransportNone) {
        mmioMap->release();
        mmioMap = nullptr;
        mmioBase = nullptr;
        return false;
    }

    ready = true;
    setProperty("TPM_DID_VID", static_cast<uint64_t>(probe.did_vid), 32);
    setProperty("TPM_MMIO_Phys", mmioPhys, 64);
    setProperty("TPMTransport", transport == kTransportCRB ? "CRB" : "TIS");
    setProperty("TPMStartMethod", transport == kTransportCRB ? 7u : 6u, 32);
    registerService();
    SYSLOG("tpm-ntid",
           "attached %s transport phys=0x%llx len=0x%llx did_vid=0x%08x rid=0x%02x cap=0x%08x",
           transport == kTransportCRB ? "CRB (ACPI start method 7)" : "TIS FIFO (ACPI start method 6)",
           static_cast<unsigned long long>(mmioPhys),
           static_cast<unsigned long long>(mmioLen),
           probe.did_vid,
           probe.rid,
           probe.intf_cap);
    return true;
}

void NativeTouchIDTPM::stop(IOService *provider) {
    if (lock)
        IOLockLock(lock);
    ready = false;
    if (mmioMap) {
        mmioMap->release();
        mmioMap = nullptr;
        mmioBase = nullptr;
    }
    if (lock)
        IOLockUnlock(lock);
    IOService::stop(provider);
}

IOReturn NativeTouchIDTPM::queryInfo(NativeTouchIDTPMInfoOut *out) {
    if (!out)
        return kIOReturnBadArgument;
    if (lock)
        IOLockLock(lock);
    memset(out, 0, sizeof(*out));
    out->present = ready ? 1u : 0u;
    out->didVid = probe.did_vid;
    out->intfCap = probe.intf_cap;
    out->rid = probe.rid;
    out->access0 = ready
        ? (transport == kTransportCRB ? mmioRead8(this, NTID_TPM_CRB_LOC_STATE)
                                       : mmioRead8(this, NTID_TPM_TIS_ACCESS(0)))
        : 0u;
    out->mmioPhys = mmioPhys;
    out->mmioLen = mmioLen;
    out->txCount = txCount;
    out->lastError = lastErr;
    out->transport = transport;
    if (lock)
        IOLockUnlock(lock);
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDTPM::transceive(const NativeTouchIDTPMXferIo *in, NativeTouchIDTPMXferIo *out) {
    if (!in || !out)
        return kIOReturnBadArgument;
    memset(out, 0, sizeof(*out));
    if (in->len < 10u || in->len > NTID_TPM_MAX_XFER) {
        out->status = -22;
        return kIOReturnBadArgument;
    }

    if (lock)
        IOLockLock(lock);
    if (!ready || !mmioBase) {
        out->status = -19;
        if (lock)
            IOLockUnlock(lock);
        return kIOReturnNotReady;
    }

    ntid_tpm_mmio_ops_t ops {
        this, mmioRead8, mmioWrite8, mmioRead32, mmioWrite32, mmioUdelay, mmioCopyFrom, mmioCopyTo
    };
    size_t respLen = 0;
    int rc = -19;
    if (transport == kTransportCRB) {
        rc = ntid_tpm_crb_transceive(&ops,
                                     &crbLayout,
                                     in->data,
                                     in->len,
                                     out->data,
                                     sizeof(out->data),
                                     &respLen);
    } else if (transport == kTransportTIS) {
        rc = ntid_tpm_tis_transceive(&ops, in->data, in->len, out->data, sizeof(out->data), &respLen);
    }
    out->len = static_cast<uint32_t>(respLen);
    out->status = rc;
    lastErr = rc;
    if (rc == 0)
        txCount++;
    if (lock)
        IOLockUnlock(lock);
    return (rc == 0) ? kIOReturnSuccess : kIOReturnIOError;
}
