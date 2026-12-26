//
// NativeTouchIDSPI.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#include "NativeTouchIDSPI.hpp"

#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <string.h>

#include <Headers/kern_util.hpp>
#include <Headers/kern_version.hpp>
#include <Headers/plugin_start.hpp>

#include "NativeTouchIDACPIResources.hpp"
#include "NativeTouchIDACPIGPIO.hpp"

namespace {

constexpr UInt32 kLpssBarSize = 0x1000U;
constexpr UInt32 kLpssInputClockHz = 100000000U;
constexpr UInt32 kDefaultSpiSpeedHz = 10000000U;

constexpr UInt32 kSspSscr0 = 0x00U;
constexpr UInt32 kSspSscr1 = 0x04U;
constexpr UInt32 kSspSssr = 0x08U;
constexpr UInt32 kSspSsdr = 0x10U;
constexpr UInt32 kSspSsto = 0x28U;
constexpr UInt32 kSspSspsp = 0x2CU;
constexpr UInt32 kSspSsitf = 0x44U;
constexpr UInt32 kSspSsirf = 0x48U;

constexpr UInt32 kSscr0DataSize8 = 0x07U;
constexpr UInt32 kSscr0Sse = 0x80U;
constexpr UInt32 kSscr1TftMask = 0xFU << 6;
constexpr UInt32 kSscr1RftMask = 0xFU << 10;
constexpr UInt32 kSscr1TxTresh32 = (32U - 1U) << 6;
constexpr UInt32 kSscr1RxTresh1 = (1U - 1U) << 10;
constexpr UInt32 kSscr1Thresholds =
    (kSscr1TxTresh32 & kSscr1TftMask) | (kSscr1RxTresh1 & kSscr1RftMask);
constexpr UInt32 kSspTxFifoThresholds = (56U - 1U) | ((32U - 1U) << 8);
constexpr UInt32 kSspTimeout = 1000U;

constexpr UInt32 kSssrRne = 1U << 3;
constexpr UInt32 kSssrBsy = 1U << 4;
constexpr UInt32 kSssrRor = 1U << 7;
constexpr UInt32 kSssrTflMask = 0xFU << 8;
constexpr UInt32 kSssrTint = 1U << 19;
constexpr UInt32 kSssrTur = 1U << 21;

constexpr UInt32 kPrivClock = 0x00U;
constexpr UInt32 kPrivResets = 0x04U;
constexpr UInt32 kPrivSsp = 0x20U;
constexpr UInt32 kPrivCsControl = 0x24U;
constexpr UInt32 kPrivClockGate = 0x38U;
constexpr UInt32 kPrivRemap = 0x40U;
constexpr UInt32 kPrivCaps = 0xFCU;

constexpr UInt32 kLpssResetFunc = 0x3U;
constexpr UInt32 kLpssResetIdma = 0x4U;
constexpr UInt32 kLpssClockEnable = 1U;
constexpr UInt32 kLpssClockUpdate = 1U << 31;
constexpr UInt32 kLpssCsSwMode = 1U << 0;
constexpr UInt32 kLpssCsHigh = 1U << 1;
constexpr UInt32 kLpssCsSelectMask = 0x3U << 8;
constexpr UInt32 kLpssSspDmaFinDisable = 1U << 0;
constexpr UInt32 kLpssCapsNoIdma = 1U << 8;
constexpr UInt32 kLpssClockGateMask = 0x3U;
constexpr UInt32 kLpssClockGateForceOn = 0x3U;

constexpr UInt32 kClearStatusBits = kSssrRor | kSssrTint;
constexpr UInt32 kRxPrefetchWindow = 16U;

UInt64 deadlineFromMilliseconds(UInt32 ms) {
    UInt64 deadline = 0;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    return deadline;
}

bool deadlineExpired(UInt64 deadline) {
    UInt64 now = 0;
    clock_get_uptime(&now);
    return now > deadline;
}

UInt32 transferTimeoutMs(uint32_t txLength, uint32_t rxLength, uint32_t speedHz) {
    const uint64_t bits = static_cast<uint64_t>(txLength + rxLength) * 8ULL;
    const uint64_t clockedMs = (bits * 1000ULL + speedHz - 1ULL) / speedHz;
    uint64_t timeoutMs = 100ULL + clockedMs * 4ULL;
    if (timeoutMs > 5000ULL)
        timeoutMs = 5000ULL;
    return static_cast<UInt32>(timeoutMs);
}

bool txFifoFull(UInt32 status) {
    return (status & kSssrTflMask) == kSssrTflMask;
}

bool readPciBar0Address(IOPCIDevice *pciDevice, uint64_t &addressOut) {
    const UInt32 barLow = pciDevice->configRead32(kIOPCIConfigBaseAddress0);
    if ((barLow & 1U) != 0U || barLow == 0U || barLow == 0xFFFFFFFFU)
        return false;

    uint64_t address = static_cast<uint64_t>(barLow & ~0xFU);
    if (((barLow >> 1) & 0x3U) == 0x2U) {
        const UInt32 barHigh =
            pciDevice->configRead32(static_cast<UInt8>(kIOPCIConfigBaseAddress0 + 4U));
        address |= static_cast<uint64_t>(barHigh) << 32;
    }
    if (address == 0U || address == 0xFFFFFFFFFFFFFFFFULL)
        return false;
    addressOut = address;
    return true;
}

bool deviceHasACPIID(IOACPIPlatformDevice *device, const char *id) {
    auto matches = [&](const char *key) {
        auto *data = OSDynamicCast(OSData, device->getProperty(key));
        return data && ntidACPIContainsID(data->getBytesNoCopy(), data->getLength(), id);
    };
    return matches("name") || matches("compatible");
}

bool deviceMatchesAnyID(IOACPIPlatformDevice *device, OSArray *ids) {
    if (!ids)
        return false;
    const unsigned count = ids->getCount();
    for (unsigned i = 0; i < count; ++i) {
        auto *hid = OSDynamicCast(OSString, ids->getObject(i));
        if (hid && deviceHasACPIID(device, hid->getCStringNoCopy()))
            return true;
    }
    return false;
}

bool matchConfiguredSensor(IOACPIPlatformDevice *device,
                           OSDictionary *sensors,
                           char *matchedID,
                           size_t matchedIDSize,
                           char *fallbackField,
                           size_t fallbackFieldSize) {
    if (!sensors)
        return false;
    OSCollectionIterator *iter = OSCollectionIterator::withCollection(sensors);
    if (!iter)
        return false;
    bool found = false;
    while (auto *key = OSDynamicCast(OSSymbol, iter->getNextObject())) {
        const char *acpiID = key->getCStringNoCopy();
        if (!acpiID || !acpiID[0] || !deviceHasACPIID(device, acpiID))
            continue;
        strlcpy(matchedID, acpiID, matchedIDSize);
        fallbackField[0] = 0;
        if (auto *entry = OSDynamicCast(OSDictionary, sensors->getObject(key))) {
            if (auto *field = OSDynamicCast(OSString, entry->getObject("FallbackResetField")))
                strlcpy(fallbackField, field->getCStringNoCopy(), fallbackFieldSize);
        }
        found = true;
        break;
    }
    iter->release();
    return found;
}

template <typename Match>
IOACPIPlatformDevice *copyUniqueChild(IOACPIPlatformDevice *bus, Match matches, bool exclusive = false) {
    OSIterator *iterator = bus->getChildIterator(gIOACPIPlane);
    if (!iterator)
        return nullptr;
    IOACPIPlatformDevice *found = nullptr;
    while (OSObject *obj = iterator->getNextObject()) {
        auto *child = OSDynamicCast(IOACPIPlatformDevice, obj);
        if (!child)
            continue;
        const bool match = matches(child);
        if (!match && !exclusive)
            continue;
        if (!match || found) {
            OSSafeReleaseNULL(found);
            break;
        }
        found = child;
        found->retain();
    }
    if (!iterator->isValid())
        OSSafeReleaseNULL(found);
    iterator->release();
    return found;
}

} // namespace

OSDefineMetaClassAndStructors(NativeTouchIDSPI, IOService)

IOService *NativeTouchIDSPI::probe(IOService *provider, SInt32 *score) {
    if (!ADDPR(startSuccess) || !provider || !OSDynamicCast(IOPCIDevice, provider))
        return nullptr;
    return IOService::probe(provider, score);
}

bool NativeTouchIDSPI::configurePci() {
    if (!pciDevice_)
        return false;

    pciCommandBefore_ = pciDevice_->configRead16(kIOPCIConfigCommand);
    bar0ConfigLow_ = pciDevice_->configRead32(kIOPCIConfigBaseAddress0);
    bar0ConfigHigh_ = pciDevice_->configRead32(kIOPCIConfigBaseAddress0 + 4U);

    pmCapabilityFound_ = false;
    pmCapabilityOffset_ = 0;
    pmcsrBefore_ = 0;
    pmcsrAfter_ = 0;

    IOByteCount capOffset = 0;
    if (pciDevice_->extendedFindPCICapability(kIOPCIPowerManagementCapability, &capOffset) &&
        capOffset != 0) {
        pmCapabilityFound_ = true;
        pmCapabilityOffset_ = static_cast<uint32_t>(capOffset);
        pmcsrBefore_ = pciDevice_->extendedConfigRead32(capOffset + 4U);
        const UInt32 d0Value =
            (pmcsrBefore_ & ~static_cast<UInt32>(kPCIPMCSPowerStateMask)) | kPCIPMCSPowerStateD0;
        if (d0Value != pmcsrBefore_) {
            pciDevice_->extendedConfigWrite32(capOffset + 4U, d0Value);
            IOSleep(10U);
        }
        pmcsrAfter_ = pciDevice_->extendedConfigRead32(capOffset + 4U);
    }

    (void)pciDevice_->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
    (void)pciDevice_->setBusMasterEnable(true);
    (void)pciDevice_->setMemoryEnable(true);
    pciCommandAfter_ = pciDevice_->configRead16(kIOPCIConfigCommand);

    return (pciCommandAfter_ & kIOPCICommandMemorySpace) != 0U;
}

bool NativeTouchIDSPI::mapController() {
    if (!pciDevice_)
        return false;

    bar0ConfigLow_ = pciDevice_->configRead32(kIOPCIConfigBaseAddress0);
    bar0ConfigHigh_ = pciDevice_->configRead32(kIOPCIConfigBaseAddress0 + 4U);
    uint64_t configAddress = 0;
    const bool haveConfigAddress = readPciBar0Address(pciDevice_, configAddress);

    IODeviceMemory *deviceMemory =
        pciDevice_->getDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    if (!deviceMemory)
        deviceMemory = pciDevice_->getDeviceMemoryWithIndex(0);
    if (deviceMemory) {
        IOByteCount segLength = 0;
        IOPhysicalAddress address = static_cast<IOPhysicalAddress>(
            deviceMemory->getPhysicalSegment(0, &segLength, kIOMemoryMapperNone));
        if (!address)
            address = deviceMemory->getPhysicalAddress();
        const IOByteCount length = deviceMemory->getLength();
        if (haveConfigAddress && static_cast<uint64_t>(address) != configAddress) {
            SYSLOG("spi",
                   "IODeviceMemory BAR0 mismatch: memory=0x%llx config=0x%llx",
                   static_cast<unsigned long long>(address),
                   static_cast<unsigned long long>(configAddress));
        } else if (address != 0 && length >= kLpssBarSize) {
            barMap_ = deviceMemory->map(kIOMapAnywhere | kIOMapInhibitCache);
            if (barMap_) {
                barPhysical_ = static_cast<uint64_t>(address);
                barSize_ = static_cast<uint32_t>(length);
                mapSource_ = 1U;
            }
        }
    }

    if (!barMap_ && haveConfigAddress) {
        IOMemoryDescriptor *descriptor =
            IOMemoryDescriptor::withPhysicalAddress(configAddress, kLpssBarSize, kIODirectionNone);
        if (descriptor) {
            barMap_ = descriptor->map(kIOMapAnywhere | kIOMapInhibitCache);
            descriptor->release();
        }
        if (barMap_) {
            barPhysical_ = configAddress;
            barSize_ = kLpssBarSize;
            mapSource_ = 2U;
        }
    }

    if (!barMap_ || !barMap_->getVirtualAddress() || barMap_->getLength() < kLpssBarSize)
        return false;

    regs_ = reinterpret_cast<volatile UInt32 *>(barMap_->getVirtualAddress());
    return true;
}

bool NativeTouchIDSPI::start(IOService *provider) {
    pciDevice_ = OSDynamicCast(IOPCIDevice, provider);
    if (!pciDevice_)
        return false;
    if (!IOService::start(provider)) {
        SYSLOG("spi", "failed to start IOService superclass");
        pciDevice_ = nullptr;
        return false;
    }
    if (!ADDPR(startSuccess)) {
        stop(provider);
        return false;
    }

    vendorID_ = pciDevice_->configRead16(kIOPCIConfigVendorID);
    deviceID_ = pciDevice_->configRead16(kIOPCIConfigDeviceID);

    if (!pciDevice_->open(this)) {
        SYSLOG("spi", "failed to open IOPCIDevice provider");
        pciDevice_ = nullptr;
        IOService::stop(provider);
        return false;
    }
    pciOpened_ = true;
    providerOpenResult_ = 1U;

    if (!configurePci()) {
        SYSLOG("spi",
               "PCI configuration failed: open=%u cmd_before=0x%x cmd_after=0x%x pm_off=0x%x pmcsr_before=0x%x pmcsr_after=0x%x",
               providerOpenResult_,
               pciCommandBefore_,
               pciCommandAfter_,
               pmCapabilityOffset_,
               pmcsrBefore_,
               pmcsrAfter_);
        stop(provider);
        return false;
    }
    if (pmCapabilityFound_ && (pmcsrAfter_ & kPCIPMCSPowerStateMask) != kPCIPMCSPowerStateD0) {
        SYSLOG("spi",
               "PCI power state not D0: pm_off=0x%x pmcsr_before=0x%x pmcsr_after=0x%x",
               pmCapabilityOffset_,
               pmcsrBefore_,
               pmcsrAfter_);
    }

    if (!mapController()) {
        SYSLOG("spi", "failed to map LPSS SPI BAR0");
        stop(provider);
        return false;
    }

    transferLock_ = IOLockAlloc();
    if (!transferLock_) {
        stop(provider);
        return false;
    }

    if (configureAcpi()) {
        const bool resetAvailable = refreshResetState();
        SYSLOG("spi",
               "ACPI GPIO %s path=%s reset_pin=%u reset_pad=0x%06x reset=%s",
               acpi_.acpiID,
               acpi_.acpiPath,
               acpi_.outputPin == UINT16_MAX ? 0U : acpi_.outputPin,
               acpi_.resetPad == UINT32_MAX ? 0U : acpi_.resetPad,
               resetAvailable ? "available" : "unavailable");
    } else {
        SYSLOG("spi", "ACPI GPIO not configured; GPIO reset unavailable");
    }

    if (!initController()) {
        SYSLOG("spi", "failed to initialize LPSS SPI controller");
        stop(provider);
        return false;
    }

    setProperty("VersionInfo", kextVersion);
    setProperty("BARPhysical", barPhysical_, 64);
    setProperty("BARSize", barSize_, 32);
    setProperty("SPIClockHz", sspClockHz_, 32);
    setProperty("PCIVendorID", vendorID_, 32);
    setProperty("PCIDeviceID", deviceID_, 32);
    setProperty("ProviderOpenResult", providerOpenResult_, 32);
    setProperty("PCICommandBefore", pciCommandBefore_, 32);
    setProperty("PCICommandAfter", pciCommandAfter_, 32);
    setProperty("PMCapabilityOffset", pmCapabilityOffset_, 32);
    setProperty("PMCSRBefore", pmcsrBefore_, 32);
    setProperty("PMCSRAfter", pmcsrAfter_, 32);
    setProperty("BAR0ConfigLow", bar0ConfigLow_, 32);
    setProperty("BAR0ConfigHigh", bar0ConfigHigh_, 32);
    setProperty("MapSource", mapSource_, 32);
    if (acpi_.acpiID[0])
        setProperty("ACPIHardwareID", acpi_.acpiID);
    if (acpi_.acpiPath[0])
        setProperty("ACPIPath", acpi_.acpiPath);
    if (acpi_.outputPin != UINT16_MAX)
        setProperty("GPIOOutputPin", acpi_.outputPin, 32);
    if (acpi_.resetPad != UINT32_MAX)
        setProperty("GPIOResetPad", acpi_.resetPad, 32);
    setProperty("GPIOResetAvailable", (acpi_.flags & kNTIDSpiResetAvailable) != 0);
    registerService();
    return true;
}

void NativeTouchIDSPI::stop(IOService *provider) {
    if (transferLock_) {
        IOLockLock(transferLock_);
        if (regs_) {
            writeReg(kSspSscr0, readReg(kSspSscr0) & ~kSscr0Sse);
            writePriv(kPrivCsControl, readPriv(kPrivCsControl) | kLpssCsHigh);
            OSSynchronizeIO();
        }
        IOLockUnlock(transferLock_);
    }
    OSSafeReleaseNULL(acpiScope_);
    OSSafeReleaseNULL(acpiSensor_);
    regs_ = nullptr;
    if (barMap_) {
        barMap_->release();
        barMap_ = nullptr;
    }
    if (transferLock_) {
        IOLockFree(transferLock_);
        transferLock_ = nullptr;
    }
    if (pciOpened_ && pciDevice_) {
        pciDevice_->close(this);
        pciOpened_ = false;
    }
    pciDevice_ = nullptr;
    IOService::stop(provider);
}

void NativeTouchIDSPI::free() {
    OSSafeReleaseNULL(acpiScope_);
    OSSafeReleaseNULL(acpiSensor_);
    if (barMap_) {
        barMap_->release();
        barMap_ = nullptr;
    }
    regs_ = nullptr;
    if (transferLock_) {
        IOLockFree(transferLock_);
        transferLock_ = nullptr;
    }
    if (pciOpened_ && pciDevice_) {
        pciDevice_->close(this);
        pciOpened_ = false;
    }
    pciDevice_ = nullptr;
    IOService::free();
}

UInt32 NativeTouchIDSPI::readReg(UInt32 offset) const {
    return regs_[offset >> 2];
}

void NativeTouchIDSPI::writeReg(UInt32 offset, UInt32 value) const {
    regs_[offset >> 2] = value;
}

UInt32 NativeTouchIDSPI::readPriv(UInt32 offset) const {
    return regs_[(0x200U + offset) >> 2];
}

void NativeTouchIDSPI::writePriv(UInt32 offset, UInt32 value) const {
    regs_[(0x200U + offset) >> 2] = value;
}

bool NativeTouchIDSPI::configureAcpi() {
    OSSafeReleaseNULL(acpiScope_);
    OSSafeReleaseNULL(acpiSensor_);
    memset(&acpi_, 0, sizeof(acpi_));
    acpi_.resetPad = UINT32_MAX;
    acpi_.outputPin = UINT16_MAX;
    acpi_.interruptPin = UINT16_MAX;
    acpi_.maxClockHz = kDefaultSpiSpeedHz;
    fallbackResetField_[0] = 0;

    auto *sensors = OSDynamicCast(OSDictionary, getProperty("NTIDSPISensors"));
    if (!sensors) {
        SYSLOG("spi", "ACPI GPIO unavailable: missing NTIDSPISensors property");
        return false;
    }
    auto *spi = OSDynamicCast(IOACPIPlatformDevice, pciDevice_->getProperty("acpi-device"));
    if (!spi) {
        SYSLOG("spi", "ACPI GPIO unavailable: no acpi-device on SPI controller");
        return false;
    }

    char matchedID[sizeof(acpi_.acpiID)] {};
    char resetField[sizeof(fallbackResetField_)] {};
    IOACPIPlatformDevice *sensor = copyUniqueChild(
        spi,
        [&](IOACPIPlatformDevice *dev) {
            return matchConfiguredSensor(dev, sensors, matchedID, sizeof(matchedID), resetField, sizeof(resetField));
        },
        true);
    if (!sensor || !matchedID[0]) {
        SYSLOG("spi", "ACPI GPIO unavailable: no matching fingerprint sensor child");
        if (sensor)
            sensor->release();
        return false;
    }
    acpiSensor_ = sensor;
    strlcpy(acpi_.acpiID, matchedID, sizeof(acpi_.acpiID));
    strlcpy(fallbackResetField_, resetField, sizeof(fallbackResetField_));

    auto *spiNode = sensor->getParentEntry(gIOACPIPlane);
    auto *bridge = spiNode ? spiNode->getParentEntry(gIOACPIPlane) : nullptr;
    auto *scope = bridge ? OSDynamicCast(IOACPIPlatformDevice, bridge->getParentEntry(gIOACPIPlane)) : nullptr;
    if (scope) {
        scope->retain();
        acpiScope_ = scope;
    }

    if (sensor->validateObject("_STA") == kIOReturnSuccess) {
        UInt32 status = 0;
        if (sensor->evaluateInteger("_STA", &status) != kIOReturnSuccess || (status & 3U) != 3U) {
            SYSLOG("spi", "ACPI fingerprint sensor _STA is disabled (0x%x)", status);
            return false;
        }
    }

    int length = sizeof(acpi_.acpiPath);
    if (!sensor->getPath(acpi_.acpiPath, &length, gIOACPIPlane)) {
        SYSLOG("spi", "ACPI fingerprint sensor path unavailable");
        acpi_.acpiPath[0] = 0;
    }

    OSObject *obj = nullptr;
    const IOReturn ret = sensor->evaluateObject("_CRS", &obj);
    auto *data = ret == kIOReturnSuccess ? OSDynamicCast(OSData, obj) : nullptr;
    auto *gpioIDs = OSDynamicCast(OSArray, getProperty("NTIDGPIOControllers"));
    auto *gpio = data && scope
                     ? copyUniqueChild(scope, [&](IOACPIPlatformDevice *dev) {
                           return deviceMatchesAnyID(dev, gpioIDs);
                       })
                     : nullptr;
    NTIDACPI::ResourceSources names {scope ? scope->getName(gIOACPIPlane) : nullptr,
                                     bridge ? bridge->getName(gIOACPIPlane) : nullptr,
                                     spiNode ? spiNode->getName(gIOACPIPlane) : nullptr,
                                     gpio ? gpio->getName(gIOACPIPlane) : nullptr};
    const auto *bytes = data ? static_cast<const uint8_t *>(data->getBytesNoCopy()) : nullptr;
    const bool valid = (ret != kIOReturnSuccess || bytes) &&
                       NTIDACPI::parseResources(bytes, data ? data->getLength() : 0, names, acpi_);
    if (gpio)
        gpio->release();
    OSSafeReleaseNULL(obj);
    if (!valid) {
        SYSLOG("spi", "ACPI _CRS parsing failed for %s", acpi_.acpiPath);
        return false;
    }
    if (!(acpi_.flags & kNTIDSpiAcpiFromCRS) && fallbackResetField_[0])
        (void)NTIDACPI::resolveFallbackResetPin(scope, fallbackResetField_, acpi_);
    else if (scope && acpi_.outputPin != UINT16_MAX) {
        UInt32 encoded = 0;
        if (NTIDACPI::resolveGPIOPad(scope, acpi_.outputPin, encoded))
            acpi_.resetPad = encoded;
    }
    return true;
}

bool NativeTouchIDSPI::refreshResetState() {
    bool available = false;
    if (acpiScope_ && acpi_.resetPad != UINT32_MAX && acpi_.outputPin != UINT16_MAX) {
        OSNumber *pad = OSNumber::withNumber(acpi_.resetPad, 32);
        if (pad) {
            available = NTIDACPI::canPulseReset(acpiScope_, pad, acpi_.outputPin);
            pad->release();
        }
    }
    if (available)
        acpi_.flags |= kNTIDSpiResetAvailable;
    else
        acpi_.flags &= static_cast<uint8_t>(~kNTIDSpiResetAvailable);
    return available;
}

IOReturn NativeTouchIDSPI::resetGpio(uint32_t flags, uint32_t pulseMs) {
    if ((flags & ~static_cast<uint32_t>(kNTIDSpiResetActiveHigh)) != 0U ||
        pulseMs == 0U || pulseMs > kNTIDSpiResetMaxPulseMs)
        return kIOReturnBadArgument;
    if (!transferLock_)
        return kIOReturnNotReady;
    IOLockLock(transferLock_);
    IOReturn ret = kIOReturnNotPermitted;
    if (refreshResetState()) {
        OSNumber *pad = OSNumber::withNumber(acpi_.resetPad, 32);
        if (pad) {
            ret = NTIDACPI::pulseReset(acpiScope_,
                                       pad,
                                       acpi_.outputPin,
                                       (flags & kNTIDSpiResetActiveHigh) != 0U,
                                       pulseMs);
            pad->release();
        } else {
            ret = kIOReturnNoMemory;
        }
    }
    if (ret != kIOReturnSuccess)
        SYSLOG("spi", "GPIO reset failed (0x%x) pin=%u pad=0x%06x", ret, acpi_.outputPin, acpi_.resetPad);
    IOLockUnlock(transferLock_);
    return ret;
}

bool NativeTouchIDSPI::initController() {
    if (!regs_)
        return false;

    writePriv(kPrivResets, 0U);
    writePriv(kPrivResets, kLpssResetFunc | kLpssResetIdma);
    OSSynchronizeIO();

    writePriv(kPrivRemap, static_cast<UInt32>(barPhysical_ & 0xFFFFFFFFULL));
    OSSynchronizeIO();
    writePriv(kPrivRemap + 4U, static_cast<UInt32>(barPhysical_ >> 32));
    OSSynchronizeIO();

    const UInt32 caps = readPriv(kPrivCaps);
    if ((caps & kLpssCapsNoIdma) == 0U)
        writePriv(kPrivSsp, kLpssSspDmaFinDisable);

    UInt32 clockRegister = readPriv(kPrivClock);
    const UInt32 m = (clockRegister >> 1) & 0x7FFFU;
    const UInt32 n = (clockRegister >> 16) & 0x7FFFU;
    if (m == 0U || n == 0U) {
        sspClockHz_ = kLpssInputClockHz;
    } else {
        sspClockHz_ = static_cast<UInt32>(
            (static_cast<uint64_t>(kLpssInputClockHz) * m) / n);
    }
    if (sspClockHz_ == 0U)
        return false;
    clockRegister |= kLpssClockEnable | kLpssClockUpdate;
    writePriv(kPrivClock, clockRegister);
    OSSynchronizeIO();

    UInt32 cs = readPriv(kPrivCsControl);
    cs &= ~kLpssCsSelectMask;
    cs |= kLpssCsSwMode | kLpssCsHigh;
    writePriv(kPrivCsControl, cs);

    writeReg(kSspSscr0, readReg(kSspSscr0) & ~kSscr0Sse);
    writeReg(kSspSsirf, 0U);
    writeReg(kSspSsitf, kSspTxFifoThresholds);
    writeReg(kSspSsto, kSspTimeout);
    writeReg(kSspSspsp, 0U);
    writeReg(kSspSscr1, kSscr1Thresholds);
    writeReg(kSspSscr0, (2U << 8) | kSscr0DataSize8);
    writeReg(kSspSssr, kClearStatusBits);
    OSSynchronizeIO();
    return true;
}

void NativeTouchIDSPI::drainRx() {
    for (UInt32 i = 0; i < 64U; i++) {
        const UInt32 status = readReg(kSspSssr);
        if (status == 0xFFFFFFFFU || (status & kSssrRne) == 0U)
            break;
        (void)readReg(kSspSsdr);
    }
}

void NativeTouchIDSPI::snapshotRegisters(NtidSpiTransferOut *out) {
    if (!out || !regs_)
        return;
    out->sscr0 = readReg(kSspSscr0);
    out->sscr1 = readReg(kSspSscr1);
    out->sssr = readReg(kSspSssr);
}

void NativeTouchIDSPI::setChipSelect(bool asserted) {
    UInt32 cs = readPriv(kPrivCsControl);
    cs &= ~kLpssCsSelectMask;
    if (asserted)
        cs &= ~kLpssCsHigh;
    else
        cs |= kLpssCsHigh;
    writePriv(kPrivCsControl, cs);

    const UInt32 gate = readPriv(kPrivClockGate);
    if ((gate & kLpssClockGateMask) != kLpssClockGateForceOn) {
        writePriv(kPrivClockGate, (gate & ~kLpssClockGateMask) | kLpssClockGateForceOn);
        writePriv(kPrivClockGate, gate & ~kLpssClockGateMask);
    }
    OSSynchronizeIO();
}

IOReturn NativeTouchIDSPI::flushFifo(UInt64 deadline, NtidSpiTransferOut *out) {
    UInt32 spins = 0;
    for (;;) {
        drainRx();
        const UInt32 status = readReg(kSspSssr);
        if (out)
            out->sssr = status;
        if (status == 0xFFFFFFFFU)
            return kIOReturnNotResponding;
        if ((status & kSssrBsy) == 0U)
            break;
        if (++spins >= 256U) {
            spins = 0;
            if (deadlineExpired(deadline))
                return kIOReturnTimeout;
        }
    }
    writeReg(kSspSssr, kClearStatusBits);
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDSPI::waitIdle(UInt64 deadline, NtidSpiTransferOut *out) {
    UInt32 spins = 0;
    for (;;) {
        drainRx();
        const UInt32 status = readReg(kSspSssr);
        if (out)
            out->sssr = status;
        if (status == 0xFFFFFFFFU)
            return kIOReturnNotResponding;
        if ((status & kSssrRor) != 0U)
            return kIOReturnOverrun;
        if ((status & kSssrTur) != 0U)
            return kIOReturnUnderrun;
        if ((status & kSssrRne) != 0U) {
            spins = 0;
            continue;
        }
        if ((status & kSssrBsy) == 0U)
            return kIOReturnSuccess;
        if (++spins >= 256U) {
            spins = 0;
            if (deadlineExpired(deadline))
                return kIOReturnTimeout;
        }
    }
}

IOReturn NativeTouchIDSPI::waitTransmitComplete(uint32_t txLength,
                                               uint32_t &discarded,
                                               UInt64 deadline,
                                               NtidSpiTransferOut *out) {
    UInt32 spins = 0;
    for (;;) {
        bool progress = false;
        const UInt32 status = readReg(kSspSssr);
        if (out)
            out->sssr = status;
        if (status == 0xFFFFFFFFU)
            return kIOReturnNotResponding;
        if ((status & kSssrRor) != 0U)
            return kIOReturnOverrun;
        if ((status & kSssrTur) != 0U)
            return kIOReturnUnderrun;
        if ((status & kSssrRne) != 0U) {
            (void)readReg(kSspSsdr);
            if (discarded < txLength)
                discarded++;
            progress = true;
        }
        if (discarded >= txLength && (status & kSssrBsy) == 0U)
            return kIOReturnSuccess;
        if (progress) {
            spins = 0;
        } else if (++spins >= 256U) {
            spins = 0;
            if (deadlineExpired(deadline))
                return kIOReturnTimeout;
        }
    }
}

IOReturn NativeTouchIDSPI::transmitPhase(const uint8_t *tx,
                                       uint32_t txLength,
                                       uint32_t &discarded,
                                       UInt64 deadline,
                                       NtidSpiTransferOut *out) {
    uint32_t sent = 0;
    UInt32 spins = 0;
    while (sent < txLength) {
        bool progress = false;

        for (;;) {
            const UInt32 status = readReg(kSspSssr);
            if (out)
                out->sssr = status;
            if (status == 0xFFFFFFFFU)
                return kIOReturnNotResponding;
            if ((status & kSssrRor) != 0U)
                return kIOReturnOverrun;
            if ((status & kSssrTur) != 0U)
                return kIOReturnUnderrun;
            if ((status & kSssrRne) == 0U)
                break;
            (void)readReg(kSspSsdr);
            if (discarded < txLength)
                discarded++;
            progress = true;
        }

        for (;;) {
            const UInt32 status = readReg(kSspSssr);
            if (out)
                out->sssr = status;
            if (status == 0xFFFFFFFFU)
                return kIOReturnNotResponding;
            if ((status & kSssrRor) != 0U)
                return kIOReturnOverrun;
            if ((status & kSssrTur) != 0U)
                return kIOReturnUnderrun;
            if (sent >= txLength || txFifoFull(status))
                break;
            writeReg(kSspSsdr, tx[sent++]);
            if (out)
                out->txProgress = sent;
            progress = true;
        }

        if (sent >= txLength)
            break;
        if (progress) {
            spins = 0;
        } else if (++spins >= 256U) {
            spins = 0;
            if (deadlineExpired(deadline))
                return kIOReturnTimeout;
        }
    }
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDSPI::receivePhase(uint8_t *rx,
                                      uint32_t rxLength,
                                      UInt64 deadline,
                                      NtidSpiTransferOut *out) {
    uint32_t written = 0;
    uint32_t received = 0;
    UInt32 spins = 0;

    while (received < rxLength) {
        bool progress = false;

        for (;;) {
            const UInt32 status = readReg(kSspSssr);
            if (out)
                out->sssr = status;
            if (status == 0xFFFFFFFFU)
                return kIOReturnNotResponding;
            if ((status & kSssrRor) != 0U)
                return kIOReturnOverrun;
            if ((status & kSssrTur) != 0U)
                return kIOReturnUnderrun;
            if ((status & kSssrRne) == 0U || received >= rxLength)
                break;
            rx[received++] = static_cast<uint8_t>(readReg(kSspSsdr));
            if (out)
                out->rxReceived = received;
            progress = true;
        }

        if (received >= rxLength)
            break;

        for (;;) {
            const UInt32 status = readReg(kSspSssr);
            if (out)
                out->sssr = status;
            if (status == 0xFFFFFFFFU)
                return kIOReturnNotResponding;
            if ((status & kSssrRor) != 0U)
                return kIOReturnOverrun;
            if ((status & kSssrTur) != 0U)
                return kIOReturnUnderrun;
            if (written >= rxLength || written >= received + kRxPrefetchWindow ||
                txFifoFull(status))
                break;
            writeReg(kSspSsdr, 0U);
            written++;
            if (out)
                out->rxWritten = written;
            progress = true;
        }

        if (received >= rxLength)
            break;
        if (progress) {
            spins = 0;
        } else if (++spins >= 256U) {
            spins = 0;
            if (deadlineExpired(deadline))
                return kIOReturnTimeout;
        }
    }
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDSPI::transferLocked(const uint8_t *tx,
                                        uint32_t txLength,
                                        uint8_t *rx,
                                        uint32_t rxLength,
                                        uint32_t speedHz,
                                        NtidSpiTransferOut *out) {
    uint32_t speed = speedHz ? speedHz : kDefaultSpiSpeedHz;
    if (speed > sspClockHz_)
        speed = sspClockHz_;
    if (speed < 1000U)
        return kIOReturnBadArgument;

    uint32_t divisor = (sspClockHz_ + speed - 1U) / speed;
    if (divisor == 0U)
        divisor = 1U;
    uint32_t scr = divisor - 1U;
    if (scr > 0xFFFU)
        scr = 0xFFFU;

    const UInt64 deadline = deadlineFromMilliseconds(transferTimeoutMs(txLength, rxLength, speed));
    IOReturn result = kIOReturnSuccess;
    bool csAsserted = false;
    bool configured = false;

    if (out)
        out->stage = kNTIDSpiStageFlush;
    result = flushFifo(deadlineFromMilliseconds(20U), out);
    if (result != kIOReturnSuccess)
        goto done;

    setChipSelect(true);
    csAsserted = true;

    if (out)
        out->stage = kNTIDSpiStageConfigure;
    writeReg(kSspSscr0, readReg(kSspSscr0) & ~kSscr0Sse);
    writeReg(kSspSsirf, 0U);
    writeReg(kSspSsitf, kSspTxFifoThresholds);
    writeReg(kSspSsto, kSspTimeout);
    writeReg(kSspSspsp, 0U);
    writeReg(kSspSscr1, kSscr1Thresholds);
    writeReg(kSspSssr, kClearStatusBits);
    writeReg(kSspSscr0, (scr << 8) | kSscr0DataSize8);
    writeReg(kSspSscr0, (scr << 8) | kSscr0DataSize8 | kSscr0Sse);
    configured = true;
    OSSynchronizeIO();

    if (txLength > 0U) {
        uint32_t discarded = 0;
        if (out)
            out->stage = kNTIDSpiStageTxPhase;
        result = transmitPhase(tx, txLength, discarded, deadline, out);
        if (result != kIOReturnSuccess)
            goto done;
        if (out)
            out->stage = kNTIDSpiStageTxIdle;
        result = waitTransmitComplete(txLength, discarded, deadline, out);
        if (result != kIOReturnSuccess)
            goto done;
    }

    if (rxLength > 0U) {
        drainRx();
        if (out)
            out->stage = kNTIDSpiStageRxPhase;
        result = receivePhase(rx, rxLength, deadline, out);
        if (result != kIOReturnSuccess)
            goto done;
        if (out)
            out->stage = kNTIDSpiStageRxIdle;
        result = waitIdle(deadline, out);
        if (result != kIOReturnSuccess)
            goto done;
    }

    if (out)
        out->stage = kNTIDSpiStageComplete;
    result = kIOReturnSuccess;

done:
    if (out)
        out->status = static_cast<int32_t>(result);
    if (configured) {
        writeReg(kSspSscr0, readReg(kSspSscr0) & ~kSscr0Sse);
        if (result != kIOReturnSuccess) {
            writeReg(kSspSsto, 0U);
            for (UInt32 i = 0; i < 64U; i++) {
                if ((readReg(kSspSssr) & kSssrRne) == 0U)
                    break;
                (void)readReg(kSspSsdr);
            }
        }
        writeReg(kSspSssr, kClearStatusBits);
    }
    if (csAsserted)
        setChipSelect(false);
    if (out)
        snapshotRegisters(out);
    OSSynchronizeIO();
    return result;
}

IOReturn NativeTouchIDSPI::transfer(const uint8_t *tx,
                                  uint32_t txLength,
                                  uint8_t *rx,
                                  uint32_t rxLength,
                                  uint32_t speedHz,
                                  NtidSpiTransferOut *out) {
    if (out)
        memset(out, 0, sizeof(*out));
    if (!transferLock_)
        return kIOReturnNotReady;
    if (txLength > NTID_SPI_XFER_CAPACITY || rxLength > NTID_SPI_XFER_CAPACITY)
        return kIOReturnBadArgument;
    if ((txLength > 0U && !tx) || (rxLength > 0U && !rx))
        return kIOReturnBadArgument;

    IOLockLock(transferLock_);
    if (!regs_) {
        IOLockUnlock(transferLock_);
        return kIOReturnNotReady;
    }
    if (readReg(kSspSssr) == 0xFFFFFFFFU && configurePci())
        (void)initController();
    const IOReturn result = transferLocked(tx, txLength, rx, rxLength, speedHz, out);
    if (out) {
        out->status = static_cast<int32_t>(result);
        lastTrace_ = *out;
    }
    lastTransferStatus_ = static_cast<uint32_t>(result);
    transferCount_++;
    if (result != kIOReturnSuccess)
        errorCount_++;
    IOLockUnlock(transferLock_);
    return result;
}

void NativeTouchIDSPI::copyInfo(NtidSpiInfo *out) {
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    out->abiVersion = NTID_SPI_ABI_VERSION;
    out->vendorID = vendorID_;
    out->deviceID = deviceID_;
    out->barSize = barSize_;
    out->barPhysical = barPhysical_;
    out->sspClockHz = sspClockHz_;
    out->providerOpenResult = providerOpenResult_;
    out->pciCommandBefore = pciCommandBefore_;
    out->pciCommandAfter = pciCommandAfter_;
    out->pmCapabilityOffset = pmCapabilityOffset_;
    out->pmcsrBefore = pmcsrBefore_;
    out->pmcsrAfter = pmcsrAfter_;
    out->bar0ConfigLow = bar0ConfigLow_;
    out->bar0ConfigHigh = bar0ConfigHigh_;
    out->mapSource = mapSource_;
    if (pciDevice_) {
        out->pciCommand = pciDevice_->configRead16(kIOPCIConfigCommand);
        if (pmCapabilityFound_)
            out->pmcsr = pciDevice_->extendedConfigRead32(pmCapabilityOffset_ + 4U);
    }

    if (!transferLock_ || !regs_) {
        out->lastTransferStatus = lastTransferStatus_;
        out->transferCount = transferCount_;
        out->errorCount = errorCount_;
        out->acpi = acpi_;
        return;
    }

    IOLockLock(transferLock_);
    (void)refreshResetState();
    out->acpi = acpi_;
    out->lastTransferStatus = lastTransferStatus_;
    out->transferCount = transferCount_;
    out->errorCount = errorCount_;
    out->lastTransferStage = lastTrace_.stage;
    out->lastTransferSssr = lastTrace_.sssr;
    out->lastTransferSscr0 = lastTrace_.sscr0;
    out->lastTransferSscr1 = lastTrace_.sscr1;
    out->lastTxProgress = lastTrace_.txProgress;
    out->lastRxWritten = lastTrace_.rxWritten;
    out->lastRxReceived = lastTrace_.rxReceived;
    out->caps = readPriv(kPrivCaps);
    out->clockRegister = readPriv(kPrivClock);
    out->resetsRegister = readPriv(kPrivResets);
    out->sspRegister = readPriv(kPrivSsp);
    out->csControlRegister = readPriv(kPrivCsControl);
    out->clockGateRegister = readPriv(kPrivClockGate);
    out->remapLow = readPriv(kPrivRemap);
    out->remapHigh = readPriv(kPrivRemap + 4U);
    out->sscr0 = readReg(kSspSscr0);
    out->sscr1 = readReg(kSspSscr1);
    out->sssr = readReg(kSspSssr);
    IOLockUnlock(transferLock_);
}
