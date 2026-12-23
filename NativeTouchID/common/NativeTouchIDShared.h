//
// NativeTouchIDShared.h
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef NATIVE_TOUCHID_SHARED_H
#define NATIVE_TOUCHID_SHARED_H

#include <stdint.h>

#define NTID_SERVICE_NAME "NativeTouchID"
#define NTID_USER_CLIENT_TYPE 0x4E544944U
#define NTID_ABI_VERSION 4U

#define NTID_MAX_ACM_CONTEXT_LEN 64U
#define NTID_UUID_LEN 16U
#define NTID_DB_HASH_LEN 32U
#define NTID_IF_NAME_MAX 16U
#define NTID_TPM_MAX_XFER 1024U
#define NTID_TPM_VAULT_PATH "/var/db/NativeTouchID/tpm_storage.blob"

enum NativeTouchIDMethod : uint32_t {
    kNTIDMethodGetStatus = 0,
    kNTIDMethodSetAvailability = 1,
    kNTIDMethodGrantMatchCredential = 2,
    kNTIDMethodPublishEOSBridge = 3,
    kNTIDMethodUnpublishEOSBridge = 4,
    kNTIDMethodGetTPMInfo = 5,
    kNTIDMethodTPMTransceive = 6,
    kNTIDMethodCount
};

enum NativeTouchIDStatusFlags : uint32_t {
    kNTIDStatusACMPatched = 1U << 0,
    kNTIDStatusACMSymbolsReady = 1U << 1,
    kNTIDStatusBiometryEnabled = 1U << 2,
    kNTIDStatusEOSPropertySet = 1U << 3,
    kNTIDStatusEOSNubPublished = 1U << 4,
    kNTIDStatusTPMPresent = 1U << 5
};

struct NativeTouchIDStatusOut {
    uint32_t abiVersion;
    uint32_t flags;
    uint32_t matchGrantCount;
    uint32_t lastAcmError;
    char bridgeInterface[NTID_IF_NAME_MAX];
    uint32_t tpmPresent;
    uint32_t tpmDidVid;
    uint32_t tpmTxCount;
};

struct NativeTouchIDTPMInfoOut {
    uint32_t present;
    uint32_t didVid;
    uint32_t intfCap;
    uint8_t rid;
    uint8_t access0;
    uint8_t reserved[2];
    uint64_t mmioPhys;
    uint64_t mmioLen;
    uint32_t txCount;
    int32_t lastError;
    uint32_t transport; /* 0=none, 1=TIS FIFO, 2=CRB */
    uint32_t reserved2;
};

struct NativeTouchIDTPMXferIo {
    uint32_t len;
    int32_t status;
    uint8_t data[NTID_TPM_MAX_XFER];
};

struct NativeTouchIDAvailabilityIn {
    uint32_t available;
    uint32_t biometryType;
};

struct NativeTouchIDMatchGrantIn {
    uint32_t acmContextLength;
    uint32_t matchFlags;
    uint8_t acmContext[NTID_MAX_ACM_CONTEXT_LEN];
    uint8_t identityUUID[NTID_UUID_LEN];
    uint8_t keybagUUID[NTID_UUID_LEN];
    uint8_t catacombUUID[NTID_UUID_LEN];
    uint8_t dbHash[NTID_DB_HASH_LEN];
    uint32_t userID;
};

struct NativeTouchIDEOSBridgeIn {
    uint8_t macAddress[6];
    uint8_t reserved[2];
    char bsdName[NTID_IF_NAME_MAX];
};

#endif
