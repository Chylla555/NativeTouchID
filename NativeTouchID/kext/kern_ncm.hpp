//
// ntid_ncm.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// Virtual iBridge NCM Ethernet controller used to expose the T2 bridge link
// to MultiverseSupport / remoted on macOS 26.x.
//

#ifndef KERN_NCM_HPP
#define KERN_NCM_HPP

#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOBasicOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#pragma clang diagnostic pop

/*
 * Forward-reference AppleUSBNCMData::gMetaClass from com.apple.driver.usb.cdc.ncm
 * (verified in BootKernelExtensions.kc on macOS 26.7.x:
 *  AppleUSBNCMData directly subclasses IOEthernetController with classSize = 0x808).
 * The kext declares com.apple.driver.usb.cdc.ncm as an OSBundleLibraries dependency
 * so the symbol is resolved before NativeTouchID loads.
 */
class AppleUSBNCMData {
public:
    class MetaClass : public OSMetaClass {
    public:
        virtual OSObject *alloc() const override;
    };
    static MetaClass gMetaClass;
};

/*
 * Lightweight registry node used to expose the virtual iBridge USB/NCM
 * hierarchy around NativeTouchIDNCM. Properties and names mirror the
 * MacBookPro16,2 T2 iBridge tree (Apple T2 Controller, AppleUSBCDCCompositeDevice,
 * NCM Control/AppleUSBNCMControl, NCM Data).
 */
class NativeTouchIDT2Node : public IOService {
    OSDeclareDefaultStructors(NativeTouchIDT2Node)
};

class NativeTouchIDNCM;

/*
 * Owns the full virtual hierarchy:
 *   Apple T2 Controller
 *     +- AppleUSBHostLegacyClient
 *     +- AppleUSBCDCCompositeDevice
 *     +- NCM Control -> AppleUSBNCMControl
 *     +- NCM Data -> AppleUSBNCMData (NativeTouchIDNCM) -> enX -> IONetworkStack
 */
class NativeTouchIDBridgeTopology {
public:
    bool start(IOService *provider, bool t2Active);
    void stop();
    NativeTouchIDNCM *controller() const { return mController; }

private:
    IOService *mRoot {nullptr};
    IOService *mLegacy {nullptr};
    IOService *mComposite {nullptr};
    IOService *mControlIf {nullptr};
    IOService *mControlDriver {nullptr};
    IOService *mDataIf {nullptr};
    NativeTouchIDNCM *mController {nullptr};
};

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
class NativeTouchIDNCM : public IOEthernetController {
    OSDeclareDefaultStructors(NativeTouchIDNCM)

public:
    static void *operator new(size_t size);
    static void operator delete(void *mem, size_t size);

    /* Every IOEthernetController/IONetworkController/IOService slot overridden by AppleUSBNCMData */
    virtual bool init(OSDictionary *dict = nullptr) override;
    virtual void free(void) override;
    virtual bool willTerminate(IOService *provider, IOOptionBits options) override;
    virtual IOReturn configureReport(IOReportChannelList *channels, IOReportConfigureAction action, void *result, void *destination) override;
    virtual IOReturn updateReport(IOReportChannelList *channels, IOReportUpdateAction action, void *result, void *destination) override;
    virtual IOService *probe(IOService *provider, SInt32 *score) override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual IOReturn powerStateWillChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;
    virtual IOReturn powerStateDidChangeTo(IOPMPowerFlags capabilities, unsigned long stateNumber, IOService *whatDevice) override;

    virtual UInt32   getFeatures(void) const override;
    virtual const OSString *newVendorString(void) const override;
    virtual const OSString *newModelString(void) const override;
    virtual const OSString *newRevisionString(void) const override;
    virtual IOReturn setHardwareAddress(const void *addr, UInt32 addrBytes) override;
    virtual IOReturn setMaxPacketSize(UInt32 maxSize) override;
    virtual IOReturn getMaxPacketSize(UInt32 *maxSize) const override;
    virtual IOReturn getPacketFilters(const OSSymbol *group, UInt32 *filters) const override;

    virtual IOReturn enable(IONetworkInterface *netif) override;
    virtual IOReturn disable(IONetworkInterface *netif) override;
    virtual bool     configureInterface(IONetworkInterface *netif) override;
    virtual IOReturn getHardwareAddress(IOEthernetAddress *addrP) override;
    virtual IOReturn setMulticastMode(bool active) override;
    virtual IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
    virtual IOReturn setPromiscuousMode(bool active) override;
    virtual UInt32   outputPacket(mbuf_t m, void *param) override;
    virtual IOOutputQueue *createOutputQueue(void) override;
    /* Slot 327: AppleUSBNCMData overrides _RESERVEDIONetworkController2 as outputStart().
     * Overriding it locally prevents the vtable reference from resolving to
     * AppleUSBNCMData::outputStart (which dereferences USB pipes). */
    virtual void     _RESERVEDIONetworkController2(void) override;

    /* Live bridge state: link stays down until the daemon publishes the EOS bridge. */
    void setBridgeIdentity(bool t2Active);
    void setBridgePublished(bool published);
    bool isBridgePublished() const { return mPublished; }

    /* Trailing virtual slots matching __ZTV15AppleUSBNCMData (400 entries). */
    virtual void     ntidNcmSlot394_dataReadComplete(void *param, IOReturn status, UInt32 remaining);
    virtual void     ntidNcmSlot395_dataWriteComplete(void *param, IOReturn status, UInt32 remaining);
    virtual void     ntidNcmSlot396_zlpWriteComplete(void *param, IOReturn status, UInt32 remaining);
    virtual IOReturn ntidNcmSlot397_transmitRecord(void *rec);
    virtual IOReturn ntidNcmSlot398_transmitZLP(void);
    virtual IOReturn ntidNcmSlot399_armRead(void *rec);

private:
    void publishBridgeProperties();

    IOEthernetInterface *mNetIf;
    OSDictionary        *mMediumDict;
    IONetworkMedium     *mActiveMedium;
    IOEthernetAddress    mMac;
    bool                 mEnabled;
    bool                 mPublished;
    bool                 mT2Active;
    /* Pad sizeof(NativeTouchIDNCM) above measured AppleUSBNCMData classSize (0x808) */
    uint8_t              mNcmSizePad[2048];
};
#pragma clang diagnostic pop

#endif /* NTID_NCM_HPP */
