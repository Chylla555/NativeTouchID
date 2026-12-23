//
// NativeTouchIDTPM.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// TPM 2.0 access (CRB or TIS FIFO) for the NativeTouchID UserClient.
//

#ifndef NTID_TPM_SERVICE_HPP
#define NTID_TPM_SERVICE_HPP

#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>

#include "NativeTouchIDShared.h"
#include "ntid_tpm_crb.h"
#include "ntid_tpm_tis.h"

class NativeTouchIDTPM : public IOService {
    OSDeclareDefaultStructors(NativeTouchIDTPM)

public:
    bool init(OSDictionary *dict = nullptr) override;
    void free() override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;

    IOReturn queryInfo(NativeTouchIDTPMInfoOut *out);
    IOReturn transceive(const NativeTouchIDTPMXferIo *in, NativeTouchIDTPMXferIo *out);

private:
    static uint8_t mmioRead8(void *ctx, uint32_t off);
    static void mmioWrite8(void *ctx, uint32_t off, uint8_t val);
    static uint32_t mmioRead32(void *ctx, uint32_t off);
    static void mmioWrite32(void *ctx, uint32_t off, uint32_t val);
    static void mmioUdelay(void *ctx, uint32_t usec);
    static void mmioCopyFrom(void *ctx, uint32_t off, void *dst, size_t len);
    static void mmioCopyTo(void *ctx, uint32_t off, const void *src, size_t len);

    static constexpr uint32_t kTransportNone = 0u;
    static constexpr uint32_t kTransportTIS = 1u;
    static constexpr uint32_t kTransportCRB = 2u;

    IOLock              *lock {nullptr};
    IOMemoryMap         *mmioMap {nullptr};
    volatile uint8_t    *mmioBase {nullptr};
    uint64_t             mmioPhys {0};
    uint64_t             mmioLen {0};
    ntid_tpm_probe_info_t probe {};
    ntid_tpm_crb_layout_t crbLayout {};
    uint32_t             transport {kTransportNone};
    bool                 ready {false};
    uint32_t             txCount {0};
    int32_t              lastErr {0};
};

#endif /* NTID_TPM_SERVICE_HPP */
