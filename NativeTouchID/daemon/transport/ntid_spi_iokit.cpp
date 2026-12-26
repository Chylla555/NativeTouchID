//
// ntid_spi_iokit.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#include "ntid_spi_iokit.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>

namespace {

bool failWith(std::string *errorOut, const std::string &message) {
    if (errorOut)
        *errorOut = message;
    return false;
}

std::string formatIoReturn(const char *what, kern_return_t kr) {
    char buf[160];
    snprintf(buf, sizeof(buf), "%s failed (0x%x)", what, static_cast<unsigned>(kr));
    return buf;
}

const char *stageName(uint32_t stage) {
    switch (stage) {
    case kNTIDSpiStageNone:
        return "none";
    case kNTIDSpiStageFlush:
        return "flush";
    case kNTIDSpiStageConfigure:
        return "configure";
    case kNTIDSpiStageTxPhase:
        return "tx";
    case kNTIDSpiStageTxIdle:
        return "tx-idle";
    case kNTIDSpiStageRxPhase:
        return "rx";
    case kNTIDSpiStageRxIdle:
        return "rx-idle";
    case kNTIDSpiStageComplete:
        return "complete";
    default:
        return "unknown";
    }
}

std::string formatTransferFailure(const NtidSpiTransferOut &out,
                                  uint32_t txLength,
                                  uint32_t rxLength,
                                  const NtidSpiInfo *info) {
    char buf[768];
    int used = snprintf(buf,
                        sizeof(buf),
                        "SPI transfer failed (status=0x%x stage=%s tx=%u/%u rx_written=%u "
                        "rx_received=%u/%u sssr=0x%08x sscr0=0x%08x sscr1=0x%08x)",
                        static_cast<unsigned>(out.status),
                        stageName(out.stage),
                        out.txProgress,
                        txLength,
                        out.rxWritten,
                        out.rxReceived,
                        rxLength,
                        out.sssr,
                        out.sscr0,
                        out.sscr1);
    if (info && used > 0 && static_cast<size_t>(used) < sizeof(buf)) {
        snprintf(buf + used,
                 sizeof(buf) - static_cast<size_t>(used),
                 " bar=0x%llx clk=%uHz caps=0x%08x priv_clk=0x%08x priv_cs=0x%08x "
                 "pci_cmd=0x%04x pmcsr=0x%08x",
                 static_cast<unsigned long long>(info->barPhysical),
                 info->sspClockHz,
                 info->caps,
                 info->clockRegister,
                 info->csControlRegister,
                 info->pciCommand,
                 info->pmcsr);
    }
    return buf;
}

bool readRegistryU64(io_registry_entry_t service, CFStringRef key, uint64_t &out) {
    CFTypeRef value = IORegistryEntryCreateCFProperty(service, key, kCFAllocatorDefault, 0);
    if (!value)
        return false;
    bool ok = false;
    if (CFGetTypeID(value) == CFNumberGetTypeID()) {
        int64_t number = 0;
        if (CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberSInt64Type, &number)) {
            out = static_cast<uint64_t>(number);
            ok = true;
        }
    }
    CFRelease(value);
    return ok;
}

} // namespace

NTIDSpiIokit::~NTIDSpiIokit() { close(); }

bool NTIDSpiIokit::servicePresent(std::string *detailOut) {
    CFMutableDictionaryRef matching = IOServiceMatching(NTID_SPI_SERVICE_NAME);
    if (!matching)
        return false;
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, matching);
    if (service == IO_OBJECT_NULL)
        return false;

    if (detailOut) {
        uint64_t barPhysical = 0;
        uint64_t clockHz = 0;
        (void)readRegistryU64(service, CFSTR("BARPhysical"), barPhysical);
        (void)readRegistryU64(service, CFSTR("SPIClockHz"), clockHz);
        char buf[160];
        snprintf(buf,
                 sizeof(buf),
                 "SPI service %s bar=0x%llx ssp_clock=%lluHz",
                 NTID_SPI_SERVICE_NAME,
                 static_cast<unsigned long long>(barPhysical),
                 static_cast<unsigned long long>(clockHz));
        *detailOut = buf;
    }
    IOObjectRelease(service);
    return true;
}

bool NTIDSpiIokit::open(std::string *errorOut, bool readOnly) {
    close();
    CFMutableDictionaryRef matching = IOServiceMatching(NTID_SPI_SERVICE_NAME);
    if (!matching)
        return failWith(errorOut, "failed to create IOKit matching dictionary");
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, matching);
    if (service == IO_OBJECT_NULL)
        return failWith(errorOut, "NativeTouchIDSPI not found");

    const uint32_t clientType = readOnly ? NTID_SPI_USER_CLIENT_TYPE_INFO : NTID_SPI_USER_CLIENT_TYPE;
    io_connect_t connect = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(service, mach_task_self(), clientType, &connect);
    IOObjectRelease(service);
    if (kr != KERN_SUCCESS || connect == IO_OBJECT_NULL)
        return failWith(errorOut, formatIoReturn("IOServiceOpen(NativeTouchIDSPI)", kr));

    if (readOnly) {
        connect_ = connect;
        readOnly_ = true;
        return true;
    }

    mach_vm_address_t address = 0;
    mach_vm_size_t size = 0;
    kr = IOConnectMapMemory64(connect, 0, mach_task_self(), &address, &size, kIOMapAnywhere);
    if (kr != KERN_SUCCESS || address == 0 || size < NTID_SPI_SHARED_SIZE) {
        if (kr == KERN_SUCCESS && address != 0)
            (void)IOConnectUnmapMemory64(connect, 0, mach_task_self(), address);
        IOServiceClose(connect);
        return failWith(errorOut, formatIoReturn("IOConnectMapMemory64", kr));
    }

    connect_ = connect;
    shared_ = reinterpret_cast<uint8_t *>(address);
    sharedSize_ = size;
    readOnly_ = false;
    return true;
}

void NTIDSpiIokit::close() {
    if (shared_ && connect_ != IO_OBJECT_NULL) {
        (void)IOConnectUnmapMemory64(connect_,
                                     0,
                                     mach_task_self(),
                                     reinterpret_cast<mach_vm_address_t>(shared_));
    }
    shared_ = nullptr;
    sharedSize_ = 0;
    readOnly_ = false;
    if (connect_ != IO_OBJECT_NULL) {
        IOServiceClose(connect_);
        connect_ = IO_OBJECT_NULL;
    }
}

bool NTIDSpiIokit::getInfo(NtidSpiInfo &infoOut, std::string *errorOut) {
    if (!isOpen())
        return failWith(errorOut, "SPI service is not open");
    memset(&infoOut, 0, sizeof(infoOut));
    size_t size = sizeof(infoOut);
    kern_return_t kr = IOConnectCallStructMethod(connect_, kNTIDSpiMethodGetInfo, nullptr, 0, &infoOut, &size);
    if (kr != KERN_SUCCESS)
        return failWith(errorOut, formatIoReturn("NativeTouchIDSPI getInfo", kr));
    if (size < sizeof(infoOut))
        return failWith(errorOut, "NativeTouchIDSPI getInfo returned short data");
    return true;
}

bool NTIDSpiIokit::formatInfo(const NtidSpiInfo &info, std::string &out) {
    char buf[1024];
    snprintf(buf,
             sizeof(buf),
             "abi=%u pci=%04x:%04x bar=0x%llx size=0x%x ssp_clock=%uHz "
             "caps=0x%08x resets=0x%08x ssp=0x%08x cs=0x%08x gate=0x%08x "
             "remap=0x%08x%08x clock=0x%08x sscr0=0x%08x sscr1=0x%08x sssr=0x%08x "
             "transfers=%u errors=%u last_status=0x%x last_stage=%s "
             "last_sssr=0x%08x last_tx=%u last_rx_written=%u last_rx_received=%u "
             "pci_open=%u map=%u pci_cmd_before=0x%04x pci_cmd_after=0x%04x pci_cmd=0x%04x "
             "pm_off=0x%x pmcsr_before=0x%08x pmcsr_after=0x%08x pmcsr=0x%08x "
             "bar0_cfg=0x%08x%08x",
             info.abiVersion,
             info.vendorID,
             info.deviceID,
             static_cast<unsigned long long>(info.barPhysical),
             info.barSize,
             info.sspClockHz,
             info.caps,
             info.resetsRegister,
             info.sspRegister,
             info.csControlRegister,
             info.clockGateRegister,
             info.remapHigh,
             info.remapLow,
             info.clockRegister,
             info.sscr0,
             info.sscr1,
             info.sssr,
             info.transferCount,
             info.errorCount,
             info.lastTransferStatus,
             stageName(info.lastTransferStage),
             info.lastTransferSssr,
             info.lastTxProgress,
             info.lastRxWritten,
             info.lastRxReceived,
             info.providerOpenResult,
             info.mapSource,
             info.pciCommandBefore,
             info.pciCommandAfter,
             info.pciCommand,
             info.pmCapabilityOffset,
             info.pmcsrBefore,
             info.pmcsrAfter,
             info.pmcsr,
             info.bar0ConfigHigh,
             info.bar0ConfigLow);
    out = buf;
    char extra[512];
    snprintf(extra,
             sizeof(extra),
             " acpi=%s path=%s acpi_flags=0x%02x max_clock=%u cs=%u mode=%u "
             "reset_pad=0x%06x output_pin=%u irq_pin=%u reset=%s",
             info.acpi.acpiID[0] ? info.acpi.acpiID : "?",
             info.acpi.acpiPath[0] ? info.acpi.acpiPath : "?",
             static_cast<unsigned>(info.acpi.flags),
             info.acpi.maxClockHz,
             static_cast<unsigned>(info.acpi.chipSelect),
             static_cast<unsigned>(info.acpi.spiMode),
             info.acpi.resetPad == UINT32_MAX ? 0U : info.acpi.resetPad,
             info.acpi.outputPin == UINT16_MAX ? 0U : info.acpi.outputPin,
             info.acpi.interruptPin == UINT16_MAX ? 0U : info.acpi.interruptPin,
             (info.acpi.flags & kNTIDSpiResetAvailable) ? "available" : "unavailable");
    out += extra;
    return true;
}

bool NTIDSpiIokit::reset(bool activeHigh, uint32_t pulseMs, uint32_t settleMs, std::string *errorOut) {
    if (!isOpen())
        return failWith(errorOut, "SPI service is not open");
    if (readOnly_)
        return failWith(errorOut, "SPI service is open read-only");
    NtidSpiInfo info {};
    std::string infoErr;
    if (!getInfo(info, &infoErr))
        return failWith(errorOut, infoErr);
    if (!(info.acpi.flags & kNTIDSpiResetAvailable))
        return failWith(errorOut, "GPIO reset unavailable");
    if (pulseMs == 0 || pulseMs > kNTIDSpiResetMaxPulseMs)
        return failWith(errorOut, "GPIO reset pulse out of range");
    NtidSpiResetIn in {};
    in.flags = activeHigh ? kNTIDSpiResetActiveHigh : 0U;
    in.pulseMs = pulseMs;
    size_t outSize = 0;
    kern_return_t kr = IOConnectCallStructMethod(connect_, kNTIDSpiMethodReset, &in, sizeof(in), nullptr, &outSize);
    if (kr != KERN_SUCCESS)
        return failWith(errorOut, formatIoReturn("NativeTouchIDSPI reset", kr));
    if (settleMs)
        usleep(settleMs * 1000U);
    return true;
}

bool NTIDSpiIokit::transfer(const uint8_t *tx,
                            uint32_t txLength,
                            uint8_t *rx,
                            uint32_t rxLength,
                            uint32_t speedHz,
                            std::string *errorOut) {
    if (!isOpen())
        return failWith(errorOut, "SPI service is not open");
    if (readOnly_ || !shared_)
        return failWith(errorOut, "SPI service is open read-only");
    if (txLength > NTID_SPI_XFER_CAPACITY || rxLength > NTID_SPI_XFER_CAPACITY)
        return failWith(errorOut, "SPI transfer exceeds shared buffer capacity");
    if ((txLength > 0 && !tx) || (rxLength > 0 && !rx))
        return failWith(errorOut, "SPI transfer has null buffer");

    uint8_t *txBase = shared_ + NTID_SPI_TX_OFFSET;
    uint8_t *rxBase = shared_ + NTID_SPI_RX_OFFSET;
    if (txLength > 0)
        memcpy(txBase, tx, txLength);
    if (rxLength > 0)
        memset(rxBase, 0, rxLength);

    NtidSpiTransferIn in {};
    in.txLength = txLength;
    in.rxLength = rxLength;
    in.speedHz = speedHz;
    in.flags = NTID_SPI_XFER_FLAG_NONE;

    NtidSpiTransferOut out {};
    out.rxLength = rxLength;
    size_t outSize = sizeof(out);
    kern_return_t kr = IOConnectCallStructMethod(connect_, kNTIDSpiMethodTransfer, &in, sizeof(in), &out, &outSize);

    NtidSpiInfo info {};
    bool haveInfo = false;
    if (kr != KERN_SUCCESS || outSize < sizeof(out) || out.status != 0) {
        std::string infoErr;
        haveInfo = getInfo(info, &infoErr);
        if (kr != KERN_SUCCESS)
            out.status = static_cast<int32_t>(kr);
        if (haveInfo && out.stage == kNTIDSpiStageNone && info.lastTransferStage != kNTIDSpiStageNone) {
            out.stage = info.lastTransferStage;
            out.sssr = info.lastTransferSssr;
            out.sscr0 = info.lastTransferSscr0;
            out.sscr1 = info.lastTransferSscr1;
            out.txProgress = info.lastTxProgress;
            out.rxWritten = info.lastRxWritten;
            out.rxReceived = info.lastRxReceived;
        }
    }

    if (kr != KERN_SUCCESS) {
        return failWith(errorOut,
                        formatTransferFailure(out, txLength, rxLength, haveInfo ? &info : nullptr));
    }
    if (outSize < sizeof(out)) {
        return failWith(errorOut, "NativeTouchIDSPI transfer returned short result structure");
    }
    if (out.status != 0) {
        return failWith(errorOut,
                        formatTransferFailure(out, txLength, rxLength, haveInfo ? &info : nullptr));
    }
    if (rxLength > 0)
        memcpy(rx, rxBase, rxLength);
    return true;
}
