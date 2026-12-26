//
// NativeTouchIDSPI.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#ifndef NTID_SPI_SERVICE_HPP
#define NTID_SPI_SERVICE_HPP

#include <Headers/kern_util.hpp>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/acpi/IOACPIPlatformDevice.h>

#include "NativeTouchIDSpiShared.h"

class EXPORT NativeTouchIDSPI : public IOService {
    OSDeclareDefaultStructors(NativeTouchIDSPI)

public:
    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

    IOReturn transfer(const uint8_t *tx,
                      uint32_t txLength,
                      uint8_t *rx,
                      uint32_t rxLength,
                      uint32_t speedHz,
                      NtidSpiTransferOut *out);
    void copyInfo(NtidSpiInfo *out);
    IOReturn resetGpio(uint32_t flags, uint32_t pulseMs);

private:
    bool configurePci();
    bool mapController();
    bool configureAcpi();
    bool refreshResetState();
    bool initController();
    IOReturn transferLocked(const uint8_t *tx,
                            uint32_t txLength,
                            uint8_t *rx,
                            uint32_t rxLength,
                            uint32_t speedHz,
                            NtidSpiTransferOut *out);
    IOReturn flushFifo(UInt64 deadline, NtidSpiTransferOut *out);
    IOReturn waitIdle(UInt64 deadline, NtidSpiTransferOut *out);
    IOReturn waitTransmitComplete(uint32_t txLength,
                                  uint32_t &discarded,
                                  UInt64 deadline,
                                  NtidSpiTransferOut *out);
    IOReturn transmitPhase(const uint8_t *tx,
                           uint32_t txLength,
                           uint32_t &discarded,
                           UInt64 deadline,
                           NtidSpiTransferOut *out);
    IOReturn receivePhase(uint8_t *rx, uint32_t rxLength, UInt64 deadline, NtidSpiTransferOut *out);
    void drainRx();
    void setChipSelect(bool asserted);
    void snapshotRegisters(NtidSpiTransferOut *out);

    UInt32 readReg(UInt32 offset) const;
    void writeReg(UInt32 offset, UInt32 value) const;
    UInt32 readPriv(UInt32 offset) const;
    void writePriv(UInt32 offset, UInt32 value) const;

    IOPCIDevice *pciDevice_ {nullptr};
    IOMemoryMap *barMap_ {nullptr};
    volatile UInt32 *regs_ {nullptr};
    IOLock *transferLock_ {nullptr};
    uint64_t barPhysical_ {0};
    uint32_t barSize_ {0};
    uint32_t vendorID_ {0};
    uint32_t deviceID_ {0};
    uint32_t sspClockHz_ {0};
    uint32_t lastTransferStatus_ {0};
    uint32_t transferCount_ {0};
    uint32_t errorCount_ {0};
    bool pciOpened_ {false};
    bool pmCapabilityFound_ {false};
    uint32_t providerOpenResult_ {0};
    uint32_t pciCommandBefore_ {0};
    uint32_t pciCommandAfter_ {0};
    uint32_t pmCapabilityOffset_ {0};
    uint32_t pmcsrBefore_ {0};
    uint32_t pmcsrAfter_ {0};
    uint32_t bar0ConfigLow_ {0};
    uint32_t bar0ConfigHigh_ {0};
    uint32_t mapSource_ {0};
    IOACPIPlatformDevice *acpiScope_ {nullptr};
    IOACPIPlatformDevice *acpiSensor_ {nullptr};
    char fallbackResetField_ [32] {};
    NtidSpiAcpiInfo acpi_ {};
    NtidSpiTransferOut lastTrace_ {};
};

#endif
