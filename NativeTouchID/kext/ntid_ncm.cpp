//
// ntid_ncm.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// Virtual iBridge NCM Ethernet controller (IOEthernetController whose
// OSMetaClass inherits from AppleUSBNCMData::gMetaClass) so stock remoted /
// MultiverseSupport discovers the virtual T2 iBridge bridge link.
//
// The IORegistry hierarchy and properties mirror MacBookPro16,2:
//   NativeTouchID
//     +- Apple T2 Controller
//          +- AppleUSBHostLegacyClient
//          +- AppleUSBCDCCompositeDevice
//          +- NCM Control -> AppleUSBNCMControl
//          +- NCM Data -> AppleUSBNCMData -> enX -> IONetworkStack
//

#include "ntid_ncm.hpp"

#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>

#define super IOEthernetController

namespace {

constexpr uint32_t kT2VendorID = 0x05ACu;
constexpr uint32_t kT2ProductID = 0x8233u;
constexpr uint32_t kT2LocationID = 0x80100000u;
constexpr uint32_t kT2BcdDevice = 0x0201u;

constexpr const char *kAppleUSBPluginUUID = "2d9786c6-9ef3-11d4-ad51-000a27052861";
constexpr const char *kAppleUSBDevicePluginUUID = "9dc7b780-9ec0-11d4-a54f-000a27052861";
constexpr const char *kIOUSBLibBundle = "IOUSBHostFamily.kext/Contents/PlugIns/IOUSBLib.bundle";

void setUSBEntitlements(IOService *node) {
    if (!node)
        return;
    OSArray *outer = OSArray::withCapacity(1);
    if (!outer)
        return;
    OSArray *inner = OSArray::withCapacity(2);
    if (!inner) {
        outer->release();
        return;
    }
    if (const OSString *usb = OSString::withCString("com.apple.developer.driverkit.transport.usb")) {
        inner->setObject(usb);
        usb->release();
    }
    if (const OSString *builtin = OSString::withCString("com.apple.developer.driverkit.builtin")) {
        inner->setObject(builtin);
        builtin->release();
    }
    outer->setObject(inner);
    inner->release();
    node->setProperty("IOServiceDEXTEntitlements", outer);
    outer->release();
}

void setIOUSBPlugInTypes(IOService *node, const char *uuid) {
    if (!node || !uuid)
        return;
    OSDictionary *dict = OSDictionary::withCapacity(1);
    if (!dict)
        return;
    if (const OSString *bundle = OSString::withCString(kIOUSBLibBundle)) {
        dict->setObject(uuid, bundle);
        bundle->release();
    }
    node->setProperty("IOCFPlugInTypes", dict);
    dict->release();
}

void setPowerManagementProperty(IOService *node,
                                uint32_t devicePowerState,
                                uint32_t currentPowerState,
                                uint32_t capabilityFlags,
                                uint32_t maxPowerState,
                                uint32_t driverPowerState) {
    if (!node)
        return;
    OSDictionary *pm = OSDictionary::withCapacity(5);
    if (!pm)
        return;
    struct Entry {
        const char *key;
        uint32_t value;
    } entries[] = {
        {"DevicePowerState", devicePowerState},
        {"CurrentPowerState", currentPowerState},
        {"CapabilityFlags", capabilityFlags},
        {"MaxPowerState", maxPowerState},
        {"DriverPowerState", driverPowerState},
    };
    for (const auto &entry : entries) {
        if (OSNumber *num = OSNumber::withNumber(entry.value, 32)) {
            pm->setObject(entry.key, num);
            num->release();
        }
    }
    node->setProperty("IOPowerManagement", pm);
    pm->release();
}

IOService *createT2Node(const char *name, IOService *parent) {
    if (!name || !parent)
        return nullptr;
    auto *node = new NativeTouchIDT2Node;
    if (!node)
        return nullptr;
    if (!node->init(nullptr)) {
        node->release();
        return nullptr;
    }
    node->setName(name);
    if (!node->attach(parent)) {
        node->release();
        return nullptr;
    }
    if (!node->start(parent)) {
        node->detach(parent);
        node->release();
        return nullptr;
    }
    return node;
}

void configureT2Controller(IOService *node) {
    node->setProperty("kUSBSerialNumberString", "0000000000000000");
    node->setProperty("USB Serial Number", "0000000000000000");
    node->setProperty("idVendor", kT2VendorID, 32);
    node->setProperty("idProduct", kT2ProductID, 32);
    node->setProperty("bcdDevice", kT2BcdDevice, 32);
    node->setProperty("bcdUSB", 0x0200u, 32);
    node->setProperty("bDeviceClass", static_cast<uint64_t>(0u), 32);
    node->setProperty("bDeviceSubClass", static_cast<uint64_t>(0u), 32);
    node->setProperty("bDeviceProtocol", static_cast<uint64_t>(0u), 32);
    node->setProperty("bNumConfigurations", 1u, 32);
    node->setProperty("bMaxPacketSize0", 64u, 32);
    node->setProperty("iManufacturer", 1u, 32);
    node->setProperty("iProduct", 2u, 32);
    node->setProperty("iSerialNumber", 3u, 32);
    node->setProperty("kUSBVendorString", "Apple Inc.");
    node->setProperty("kUSBProductString", "Apple T2 Controller");
    node->setProperty("USB Vendor Name", "Apple Inc.");
    node->setProperty("USB Product Name", "Apple T2 Controller");
    node->setProperty("USBSpeed", 3u, 32);
    node->setProperty("Device Speed", 2u, 32);
    node->setProperty("USB Address", 1u, 32);
    node->setProperty("kUSBAddress", 1u, 32);
    node->setProperty("kUSBCurrentConfiguration", 1u, 32);
    node->setProperty("USBPortType", 2u, 32);
    node->setProperty("locationID", kT2LocationID, 32);
    node->setProperty("Built-In", true);
    node->setProperty("non-removable", "yes");
    node->setProperty("UsbUserClientEntitlementRequired", "com.apple.ibridge.control");
    node->setProperty("IOClassNameOverride", "IOUSBDevice");
    setUSBEntitlements(node);
    setIOUSBPlugInTypes(node, kAppleUSBDevicePluginUUID);
}

void configureLegacyClient(IOService *node) {
    setPowerManagementProperty(node, 0u, 1u, 65536u, 2u, 1u);
}

void configureCDCComposite(IOService *node) {
    node->setProperty("IOProbeScore", 60000u, 32);
    node->setProperty("CFBundleIdentifier", "com.apple.driver.usb.cdc");
    node->setProperty("CFBundleIdentifierKernel", "com.apple.driver.usb.cdc");
    node->setProperty("IOProviderClass", "IOUSBHostDevice");
    node->setProperty("IOClass", "AppleUSBCDCCompositeDevice");
    node->setProperty("IOMatchCategory", "IODefaultMatchCategory");
    node->setProperty("bDeviceClass", static_cast<uint64_t>(0u), 32);
    node->setProperty("bDeviceSubClass", static_cast<uint64_t>(0u), 32);
    node->setProperty("bDeviceProtocol", static_cast<uint64_t>(0u), 32);
    node->setProperty("kUSBPreferredConfiguration", 1u, 32);
}

void configureUSBInterface(IOService *node,
                           const char *interfaceName,
                           uint32_t interfaceNumber,
                           uint32_t alternateSetting,
                           uint32_t interfaceClass,
                           uint32_t interfaceSubClass,
                           uint32_t interfaceProtocol,
                           uint32_t numEndpoints,
                           uint32_t interfaceStringIndex) {
    node->setProperty("USBSpeed", 3u, 32);
    node->setProperty("iInterface", interfaceStringIndex, 32);
    node->setProperty("bInterfaceProtocol", interfaceProtocol, 32);
    node->setProperty("bAlternateSetting", alternateSetting, 32);
    node->setProperty("idProduct", kT2ProductID, 32);
    node->setProperty("bcdDevice", kT2BcdDevice, 32);
    node->setProperty("USB Interface Name", interfaceName);
    node->setProperty("USB Product Name", "Apple T2 Controller");
    node->setProperty("locationID", kT2LocationID, 32);
    node->setProperty("bInterfaceClass", interfaceClass, 32);
    node->setProperty("bInterfaceSubClass", interfaceSubClass, 32);
    node->setProperty("USBPortType", 2u, 32);
    node->setProperty("kUSBString", interfaceName);
    node->setProperty("bInterfaceNumber", interfaceNumber, 32);
    node->setProperty("bConfigurationValue", 1u, 32);
    node->setProperty("USB Vendor Name", "Apple Inc.");
    node->setProperty("idVendor", kT2VendorID, 32);
    node->setProperty("bNumEndpoints", numEndpoints, 32);
    node->setProperty("USB Serial Number", "0000000000000000");
    node->setProperty("IOClassNameOverride", "IOUSBInterface");
    setUSBEntitlements(node);
    setIOUSBPlugInTypes(node, kAppleUSBPluginUUID);
}

void configureControlInterface(IOService *node) {
    configureUSBInterface(node, "NCM Control", 0u, 0u, 2u, 13u, 0u, 1u, 7u);
}

void configureNCMControlDriver(IOService *node) {
    node->setProperty("IOProbeScore", 59000u, 32);
    node->setProperty("CFBundleIdentifier", "com.apple.driver.usb.cdc.ncm");
    node->setProperty("CFBundleIdentifierKernel", "com.apple.driver.usb.cdc.ncm");
    node->setProperty("IOProviderClass", "IOUSBHostInterface");
    node->setProperty("IOClass", "AppleUSBNCMControl");
    node->setProperty("IOMatchCategory", "IODefaultMatchCategory");
    node->setProperty("bInterfaceClass", 2u, 32);
    node->setProperty("bInterfaceSubClass", 13u, 32);
    node->setProperty("bInterfaceProtocol", "*");
}

void configureDataInterface(IOService *node) {
    configureUSBInterface(node, "NCM Data", 1u, 1u, 10u, 0u, 1u, 2u, 8u);
    node->setProperty("Product Name", "Apple T2 Controller");
}

void tearDownNode(IOService **slot) {
    if (!slot || !*slot)
        return;
    IOService *node = *slot;
    *slot = nullptr;
    IOService *provider = node->getProvider();
    if (provider) {
        node->stop(provider);
        node->detach(provider);
    }
    node->release();
}

} // namespace

OSDefineMetaClassAndStructors(NativeTouchIDT2Node, IOService)

NativeTouchIDNCM::MetaClass NativeTouchIDNCM::gMetaClass;
const OSMetaClass * const NativeTouchIDNCM::metaClass = &NativeTouchIDNCM::gMetaClass;
const OSMetaClass * const NativeTouchIDNCM::superClass = &AppleUSBNCMData::gMetaClass;

NativeTouchIDNCM::NativeTouchIDNCM(const OSMetaClass *meta) : IOEthernetController(meta) {}
NativeTouchIDNCM::~NativeTouchIDNCM() {}
const OSMetaClass *NativeTouchIDNCM::getMetaClass() const { return &gMetaClass; }
NativeTouchIDNCM::MetaClass::MetaClass()
    : OSMetaClass("NativeTouchIDNCM", NativeTouchIDNCM::superClass, sizeof(NativeTouchIDNCM)) {}
OSObject *NativeTouchIDNCM::MetaClass::alloc() const { return new NativeTouchIDNCM; }
NativeTouchIDNCM::NativeTouchIDNCM() : IOEthernetController(&gMetaClass) { gMetaClass.instanceConstructed(); }
void *NativeTouchIDNCM::operator new(size_t size) { return OSObject::operator new(size); }
void NativeTouchIDNCM::operator delete(void *mem, size_t size) { OSObject::operator delete(mem, size); }

bool NativeTouchIDBridgeTopology::start(IOService *provider, bool t2Active) {
    (void)t2Active;
    stop();
    if (!provider)
        return false;

    mRoot = createT2Node("Apple T2 Controller", provider);
    if (!mRoot)
        goto fail;
    configureT2Controller(mRoot);
    mRoot->registerService();

    mLegacy = createT2Node("AppleUSBHostLegacyClient", mRoot);
    if (!mLegacy)
        goto fail;
    configureLegacyClient(mLegacy);
    mLegacy->registerService();

    mComposite = createT2Node("AppleUSBCDCCompositeDevice", mRoot);
    if (!mComposite)
        goto fail;
    configureCDCComposite(mComposite);
    mComposite->registerService();

    mControlIf = createT2Node("NCM Control", mRoot);
    if (!mControlIf)
        goto fail;
    configureControlInterface(mControlIf);
    mControlIf->registerService();

    mControlDriver = createT2Node("AppleUSBNCMControl", mControlIf);
    if (!mControlDriver)
        goto fail;
    configureNCMControlDriver(mControlDriver);
    mControlDriver->registerService();

    mDataIf = createT2Node("NCM Data", mRoot);
    if (!mDataIf)
        goto fail;
    configureDataInterface(mDataIf);
    mDataIf->registerService();

    mController = new NativeTouchIDNCM;
    if (!mController)
        goto fail;
    if (!mController->init(nullptr)) {
        mController->release();
        mController = nullptr;
        goto fail;
    }
    mController->setName("AppleUSBNCMData");
    if (!mController->attach(mDataIf) || !mController->start(mDataIf)) {
        if (mController->getProvider())
            mController->detach(mDataIf);
        mController->release();
        mController = nullptr;
        goto fail;
    }
    return true;

fail:
    stop();
    return false;
}

void NativeTouchIDBridgeTopology::stop() {
    if (mController) {
        NativeTouchIDNCM *controller = mController;
        mController = nullptr;
        IOService *provider = controller->getProvider();
        if (provider) {
            controller->stop(provider);
            controller->detach(provider);
        }
        controller->release();
    }
    tearDownNode(&mControlDriver);
    tearDownNode(&mControlIf);
    tearDownNode(&mDataIf);
    tearDownNode(&mComposite);
    tearDownNode(&mLegacy);
    tearDownNode(&mRoot);
}

bool NativeTouchIDNCM::init(OSDictionary *dict) {
    if (!super::init(dict))
        return false;
    mNetIf = nullptr;
    mMediumDict = nullptr;
    mActiveMedium = nullptr;
    mEnabled = false;
    mPublished = false;
    mT2Active = true;
    bzero(mNcmSizePad, sizeof(mNcmSizePad));
    /* Standard Apple iBridge T2 internal NCM link-local MAC (ac:de:48:00:11:22). */
    mMac.bytes[0] = 0xAC;
    mMac.bytes[1] = 0xDE;
    mMac.bytes[2] = 0x48;
    mMac.bytes[3] = 0x00;
    mMac.bytes[4] = 0x11;
    mMac.bytes[5] = 0x22;
    return true;
}

void NativeTouchIDNCM::free(void) {
    if (mMediumDict) {
        mMediumDict->release();
        mMediumDict = nullptr;
    }
    mActiveMedium = nullptr;
    super::free();
}

void NativeTouchIDNCM::publishBridgeProperties() {
    const uint32_t pid = mT2Active ? kT2ProductID : 0x1904u;
    const uint32_t portType = mT2Active ? 2u : 0u;

    setProperty("IOClass", "AppleUSBNCMData");
    setProperty("CFBundleIdentifier", "com.apple.driver.usb.cdc.ncm");
    setProperty("CFBundleIdentifierKernel", "com.apple.driver.usb.cdc.ncm");
    setProperty("IOProviderClass", "IOUSBHostInterface");
    setProperty("IOMatchCategory", "IODefaultMatchCategory");
    setProperty("IOProbeScore", 60000u, 32);
    setProperty("IOModel", "iBridge");
    setProperty("IOVendor", "USB NCM");
    setProperty("IORevision", "");
    setProperty("Product Name", "iBridge");
    setProperty("idVendor", kT2VendorID, 32);
    setProperty("idProduct", pid, 32);
    setProperty("bcdDevice", kT2BcdDevice, 32);
    setProperty("USBPortType", portType, 32);
    setProperty("USB Serial Number", "0000000000000000");
    setProperty("locationID", kT2LocationID, 32);
    setProperty("HiddenInterface", true);
    setProperty("NetworkInterfaceFlags", static_cast<uint64_t>(0u), 32);
    setProperty("IOFeatures", static_cast<uint64_t>(0u), 32);
    setProperty("bInterfaceClass", 10u, 32);
    setProperty("bInterfaceSubClass", static_cast<uint64_t>(0u), 32);
    setProperty("bInterfaceProtocol", 1u, 32);
    setProperty("InputRecordCount", 5u, 32);
    setProperty("OutputRecordCount", 5u, 32);
    setProperty("InputSizeMax", 12144u, 32);
    setProperty("InputSize", 12288u, 32);
    setProperty("OutputSizeMax", 12144u, 32);
    setProperty("OutputSize", 12144u, 32);
    setProperty("DatagramSizeMax", 1514u, 32);
    setProperty("DatagramOutputCountMax", 8u, 32);
    setProperty("DatagramOutputCount", 7u, 32);
    setProperty("DatagramOutputCountCalculatedMax", 7u, 32);
    if (OSData *macData = OSData::withBytes(mMac.bytes, sizeof(mMac.bytes))) {
        setProperty("IOMACAddress", macData);
        macData->release();
    }
}

bool NativeTouchIDNCM::start(IOService *provider) {
    if (!super::start(provider))
        return false;

    publishBridgeProperties();

    mMediumDict = OSDictionary::withCapacity(5);
    if (!mMediumDict)
        return false;
    IONetworkMedium *autoMed = IONetworkMedium::medium(kIOMediumEthernetAuto, 0);
    IONetworkMedium *tenMed = IONetworkMedium::medium(
        kIOMediumEthernet10BaseT | kIOMediumOptionFullDuplex, 10000000ULL);
    IONetworkMedium *hundredMed = IONetworkMedium::medium(
        kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex, 100000000ULL);
    IONetworkMedium *noneMed = IONetworkMedium::medium(kIOMediumEthernetNone, 0);
    IONetworkMedium *gigeMed = IONetworkMedium::medium(
        kIOMediumEthernet1000BaseT | kIOMediumOptionFullDuplex, 1000000000ULL);
    if (autoMed)
        IONetworkMedium::addMedium(mMediumDict, autoMed);
    if (tenMed)
        IONetworkMedium::addMedium(mMediumDict, tenMed);
    if (hundredMed)
        IONetworkMedium::addMedium(mMediumDict, hundredMed);
    if (noneMed)
        IONetworkMedium::addMedium(mMediumDict, noneMed);
    if (gigeMed)
        IONetworkMedium::addMedium(mMediumDict, gigeMed);
    mActiveMedium = hundredMed;
    publishMediumDictionary(mMediumDict);
    if (autoMed)
        setSelectedMedium(autoMed);
    if (mActiveMedium) {
        /* Keep the link inactive until the daemon publishes the EOS bridge so
         * MultiverseSupport never races an unbound BSD interface. */
        setLinkStatus(kIONetworkLinkValid, nullptr, 0);
    }
    if (autoMed)
        autoMed->release();
    if (tenMed)
        tenMed->release();
    if (hundredMed)
        hundredMed->release();
    if (noneMed)
        noneMed->release();
    if (gigeMed)
        gigeMed->release();

    if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&mNetIf), false) || !mNetIf) {
        SYSLOG("eos-ntid", "NativeTouchIDNCM attachInterface failed");
        return false;
    }
    /* The internal T2 iBridge NCM link is built-in on MacBookPro16,2. */
    mNetIf->setProperty("IOBuiltin", true);
    publishBridgeProperties();
    mNetIf->registerService();

    registerService();
    SYSLOG("eos-ntid",
           "published hidden iBridge AppleUSBNCMData interface (idVendor=0x05ac idProduct=0x%04x portType=%u link=inactive)",
           kT2ProductID,
           2u);
    return true;
}

void NativeTouchIDNCM::stop(IOService *provider) {
    if (mNetIf) {
        detachInterface(mNetIf, true);
        mNetIf->release();
        mNetIf = nullptr;
    }
    super::stop(provider);
}

IOReturn NativeTouchIDNCM::enable(IONetworkInterface *netif) {
    (void)netif;
    mEnabled = true;
    if (mPublished)
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, mActiveMedium, 100000000ULL);
    else
        setLinkStatus(kIONetworkLinkValid, nullptr, 0);
    if (IOOutputQueue *q = getOutputQueue()) {
        q->setCapacity(64);
        q->start();
    }
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDNCM::disable(IONetworkInterface *netif) {
    (void)netif;
    mEnabled = false;
    if (IOOutputQueue *q = getOutputQueue()) {
        q->stop();
        q->flush();
    }
    setLinkStatus(kIONetworkLinkValid, nullptr, 0);
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDNCM::getHardwareAddress(IOEthernetAddress *addrP) {
    if (!addrP)
        return kIOReturnBadArgument;
    *addrP = mMac;
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDNCM::setPromiscuousMode(bool active) {
    (void)active;
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDNCM::setMulticastMode(bool active) {
    (void)active;
    return kIOReturnSuccess;
}

IOReturn NativeTouchIDNCM::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    (void)addrs;
    (void)count;
    return kIOReturnSuccess;
}

UInt32 NativeTouchIDNCM::outputPacket(mbuf_t m, void *param) {
    (void)param;
    if (m)
        freePacket(m);
    return kIOReturnOutputSuccess;
}

IOOutputQueue *NativeTouchIDNCM::createOutputQueue(void) {
    return IOBasicOutputQueue::withTarget(this, 64);
}

const OSString *NativeTouchIDNCM::newVendorString(void) const {
    return OSString::withCString("USB NCM");
}

const OSString *NativeTouchIDNCM::newModelString(void) const {
    /* Must return "iBridge" so IOEthernetController::publishProperties() sets
     * IOModel="iBridge", matching MultiverseSupport/remoted bridge discovery. */
    return OSString::withCString("iBridge");
}

const OSString *NativeTouchIDNCM::newRevisionString(void) const {
    return OSString::withCString("");
}

bool NativeTouchIDNCM::willTerminate(IOService *provider, IOOptionBits options) {
    return super::willTerminate(provider, options);
}

IOReturn NativeTouchIDNCM::configureReport(IOReportChannelList *channels,
                                           IOReportConfigureAction action,
                                           void *result,
                                           void *destination) {
    return super::configureReport(channels, action, result, destination);
}

IOReturn NativeTouchIDNCM::updateReport(IOReportChannelList *channels,
                                        IOReportUpdateAction action,
                                        void *result,
                                        void *destination) {
    return super::updateReport(channels, action, result, destination);
}

IOService *NativeTouchIDNCM::probe(IOService *provider, SInt32 *score) {
    return super::probe(provider, score);
}

IOReturn NativeTouchIDNCM::powerStateWillChangeTo(IOPMPowerFlags capabilities,
                                                  unsigned long stateNumber,
                                                  IOService *whatDevice) {
    return super::powerStateWillChangeTo(capabilities, stateNumber, whatDevice);
}

IOReturn NativeTouchIDNCM::powerStateDidChangeTo(IOPMPowerFlags capabilities,
                                                 unsigned long stateNumber,
                                                 IOService *whatDevice) {
    return super::powerStateDidChangeTo(capabilities, stateNumber, whatDevice);
}

UInt32 NativeTouchIDNCM::getFeatures(void) const {
    return super::getFeatures();
}

IOReturn NativeTouchIDNCM::setHardwareAddress(const void *addr, UInt32 addrBytes) {
    return super::setHardwareAddress(addr, addrBytes);
}

IOReturn NativeTouchIDNCM::setMaxPacketSize(UInt32 maxSize) {
    return super::setMaxPacketSize(maxSize);
}

IOReturn NativeTouchIDNCM::getMaxPacketSize(UInt32 *maxSize) const {
    return super::getMaxPacketSize(maxSize);
}

IOReturn NativeTouchIDNCM::getPacketFilters(const OSSymbol *group, UInt32 *filters) const {
    IOReturn ret = super::getPacketFilters(group, filters);
    if (ret == kIOReturnSuccess && filters)
        *filters |= kIOPacketFilterMulticastAll;
    return ret;
}

bool NativeTouchIDNCM::configureInterface(IONetworkInterface *netif) {
    return super::configureInterface(netif);
}

void NativeTouchIDNCM::setBridgeIdentity(bool t2Active) {
    mT2Active = t2Active;
    publishBridgeProperties();
    SYSLOG("eos-ntid",
           "iBridge AppleUSBNCMData identity -> %s (idProduct=0x%04x USBPortType=%u)",
           t2Active ? "internal T2 bridge" : "external bridge",
           t2Active ? kT2ProductID : 0x1904u,
           t2Active ? 2u : 0u);
}

void NativeTouchIDNCM::setBridgePublished(bool published) {
    mPublished = published;
    if (published && mEnabled)
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, mActiveMedium, 100000000ULL);
    else
        setLinkStatus(kIONetworkLinkValid, nullptr, 0);
    SYSLOG("eos-ntid",
           "iBridge NCM bridge link %s (enabled=%d)",
           published ? "active" : "inactive",
           mEnabled ? 1 : 0);
}

void NativeTouchIDNCM::_RESERVEDIONetworkController2(void) {
    /* Slot 327 = AppleUSBNCMData::outputStart; return 0 in eax. */
    __asm__ volatile("xorl %%eax, %%eax" ::: "eax");
}

void NativeTouchIDNCM::ntidNcmSlot394_dataReadComplete(void *param, IOReturn status, UInt32 remaining) {
    (void)param;
    (void)status;
    (void)remaining;
}

void NativeTouchIDNCM::ntidNcmSlot395_dataWriteComplete(void *param, IOReturn status, UInt32 remaining) {
    (void)param;
    (void)status;
    (void)remaining;
}

void NativeTouchIDNCM::ntidNcmSlot396_zlpWriteComplete(void *param, IOReturn status, UInt32 remaining) {
    (void)param;
    (void)status;
    (void)remaining;
}

IOReturn NativeTouchIDNCM::ntidNcmSlot397_transmitRecord(void *rec) {
    (void)rec;
    return kIOReturnUnsupported;
}

IOReturn NativeTouchIDNCM::ntidNcmSlot398_transmitZLP(void) {
    return kIOReturnUnsupported;
}

IOReturn NativeTouchIDNCM::ntidNcmSlot399_armRead(void *rec) {
    (void)rec;
    return kIOReturnUnsupported;
}
