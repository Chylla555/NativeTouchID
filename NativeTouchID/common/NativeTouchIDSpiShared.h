//
// NativeTouchIDSpiShared.h
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#ifndef NTID_SPI_SHARED_H
#define NTID_SPI_SHARED_H

#include <stdint.h>

#define NTID_SPI_SERVICE_NAME "NativeTouchIDSPI"
#define NTID_SPI_USER_CLIENT_TYPE 0x4E545350U
/* Privileged read-only info client used by --probe-only while ntidd owns the data path. */
#define NTID_SPI_USER_CLIENT_TYPE_INFO 0x4E545351U
#define NTID_SPI_ABI_VERSION 3U

#define NTID_SPI_XFER_CAPACITY 32768U
#define NTID_SPI_SHARED_SIZE (NTID_SPI_XFER_CAPACITY * 2U)
#define NTID_SPI_TX_OFFSET 0U
#define NTID_SPI_RX_OFFSET NTID_SPI_XFER_CAPACITY

enum NtidSpiMethod : uint32_t {
    kNTIDSpiMethodGetInfo = 0,
    kNTIDSpiMethodTransfer = 1,
    kNTIDSpiMethodCount
};

struct NtidSpiInfo {
    uint32_t abiVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t barSize;
    uint64_t barPhysical;
    uint32_t caps;
    uint32_t clockRegister;
    uint32_t resetsRegister;
    uint32_t sspRegister;
    uint32_t csControlRegister;
    uint32_t clockGateRegister;
    uint32_t remapLow;
    uint32_t remapHigh;
    uint32_t sscr0;
    uint32_t sscr1;
    uint32_t sssr;
    uint32_t sspClockHz;
    uint32_t lastTransferStatus;
    uint32_t transferCount;
    uint32_t errorCount;
    uint32_t lastTransferStage;
    uint32_t lastTransferSssr;
    uint32_t lastTransferSscr0;
    uint32_t lastTransferSscr1;
    uint32_t lastTxProgress;
    uint32_t lastRxWritten;
    uint32_t lastRxReceived;
    uint32_t providerOpenResult;
    uint32_t pciCommandBefore;
    uint32_t pciCommandAfter;
    uint32_t pciCommand;
    uint32_t pmCapabilityOffset;
    uint32_t pmcsrBefore;
    uint32_t pmcsrAfter;
    uint32_t pmcsr;
    uint32_t bar0ConfigLow;
    uint32_t bar0ConfigHigh;
    uint32_t mapSource;
};

struct NtidSpiTransferIn {
    uint32_t txLength;
    uint32_t rxLength;
    uint32_t speedHz;
    uint32_t flags;
};

struct NtidSpiTransferOut {
    uint32_t rxLength;
    uint32_t stage;
    int32_t status;
    uint32_t sssr;
    uint32_t sscr0;
    uint32_t sscr1;
    uint32_t txProgress;
    uint32_t rxWritten;
    uint32_t rxReceived;
};

enum NtidSpiTransferStage : uint32_t {
    kNTIDSpiStageNone = 0,
    kNTIDSpiStageFlush = 1,
    kNTIDSpiStageConfigure = 2,
    kNTIDSpiStageTxPhase = 3,
    kNTIDSpiStageTxIdle = 4,
    kNTIDSpiStageRxPhase = 5,
    kNTIDSpiStageRxIdle = 6,
    kNTIDSpiStageComplete = 7,
};

#define NTID_SPI_XFER_FLAG_NONE 0U

#endif
