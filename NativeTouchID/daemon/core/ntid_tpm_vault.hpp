//
// ntid_tpm_vault.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// TPM 2.0 backed template-store key vault and anti-rollback counter.
//

#ifndef NTID_TPM_VAULT_HPP
#define NTID_TPM_VAULT_HPP

#include <stddef.h>
#include <stdint.h>

#include "NativeTouchIDShared.h"
#include "ntid_kernel_client.hpp"

#define NTID_TPM_BLOB_MAGIC 0x4E54534BU /* 'NTSK' */
#define NTID_TPM_NV_COUNTER 0x01500001U

struct NTIDTPMVaultStatus {
    bool present {false};
    bool storageKeyReady {false};
    bool storageKeyCreated {false};
    uint32_t didVid {0};
    uint32_t lastTpmRc {0};
    int lastError {0};
};

bool ntid_tpm_get_random(NTIDKernelClient &client, uint8_t *out, size_t len, uint32_t *tpmRcOut = nullptr);
bool ntid_tpm_ensure_storage_key(NTIDKernelClient &client, uint8_t outKey[32], NTIDTPMVaultStatus *status = nullptr);
bool ntid_tpm_nv_ensure_and_read(NTIDKernelClient &client, uint64_t *outCounter, uint32_t *tpmRcOut = nullptr);
bool ntid_tpm_nv_increment(NTIDKernelClient &client, uint64_t *outCounter, uint32_t *tpmRcOut = nullptr);

#endif /* NTID_TPM_VAULT_HPP */
