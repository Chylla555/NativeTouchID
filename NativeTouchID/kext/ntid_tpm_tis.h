//
// ntid_tpm_tis.h
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// Minimal TPM 2.0 TIS FIFO transport used by NativeTouchIDTPM.
//

#ifndef NTID_TPM_TIS_H
#define NTID_TPM_TIS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* TCG PC Client Platform TPM Profile (PTP) - TIS FIFO (ACPI Start Method 6). */
#define NTID_TPM_TIS_ACCESS(loc)         (((uint32_t)(loc) << 12) + 0x0000u)
#define NTID_TPM_TIS_INT_ENABLE(loc)     (((uint32_t)(loc) << 12) + 0x0008u)
#define NTID_TPM_TIS_INTF_CAP(loc)       (((uint32_t)(loc) << 12) + 0x0014u)
#define NTID_TPM_TIS_STS(loc)            (((uint32_t)(loc) << 12) + 0x0018u)
#define NTID_TPM_TIS_DATA_FIFO(loc)      (((uint32_t)(loc) << 12) + 0x0024u)
#define NTID_TPM_TIS_DID_VID(loc)        (((uint32_t)(loc) << 12) + 0x0F00u)
#define NTID_TPM_TIS_RID(loc)            (((uint32_t)(loc) << 12) + 0x0F04u)

#define NTID_TPM_ACCESS_VALID            0x80u
#define NTID_TPM_ACCESS_ACTIVE_LOCALITY  0x20u
#define NTID_TPM_ACCESS_REQUEST_USE      0x02u

#define NTID_TPM_STS_VALID               0x80u
#define NTID_TPM_STS_COMMAND_READY       0x40u
#define NTID_TPM_STS_GO                  0x20u
#define NTID_TPM_STS_DATA_AVAIL          0x10u
#define NTID_TPM_STS_EXPECT              0x08u

#define NTID_TPM_TIS_MAX_XFER            1024u

typedef struct ntid_tpm_mmio_ops {
    void    *ctx;
    uint8_t  (*read8)(void *ctx, uint32_t off);
    void     (*write8)(void *ctx, uint32_t off, uint8_t val);
    uint32_t (*read32)(void *ctx, uint32_t off);
    void     (*write32)(void *ctx, uint32_t off, uint32_t val);
    void     (*udelay)(void *ctx, uint32_t usec);
    void     (*copy_from)(void *ctx, uint32_t off, void *dst, size_t len);
    void     (*copy_to)(void *ctx, uint32_t off, const void *src, size_t len);
} ntid_tpm_mmio_ops_t;

typedef struct ntid_tpm_probe_info {
    uint32_t did_vid;
    uint8_t  rid;
    uint8_t  access0;
    uint32_t intf_cap;
    /* CRB diagnostics captured even when probe rejects the buffer layout. */
    uint32_t crb_loc_state;
    uint32_t crb_ctrl_req;
    uint32_t crb_ctrl_sts;
    uint32_t crb_cmd_size;
    uint64_t crb_cmd_pa;
    uint32_t crb_rsp_size;
    uint64_t crb_rsp_pa;
} ntid_tpm_probe_info_t;

int ntid_tpm_tis_probe(const ntid_tpm_mmio_ops_t *ops, ntid_tpm_probe_info_t *out);
int ntid_tpm_tis_transceive(const ntid_tpm_mmio_ops_t *ops,
                            const uint8_t *cmd,
                            size_t cmd_len,
                            uint8_t *resp,
                            size_t resp_cap,
                            size_t *out_resp_len);

#ifdef __cplusplus
}
#endif

#endif /* NTID_TPM_TIS_H */
