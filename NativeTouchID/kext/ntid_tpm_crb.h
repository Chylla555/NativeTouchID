//
// ntid_tpm_crb.h
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// TPM 2.0 Command Response Buffer (CRB) transport for ACPI MSFT0101 (Start Method 7).
//

#ifndef NTID_TPM_CRB_H
#define NTID_TPM_CRB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ntid_tpm_tis.h"

#ifdef __cplusplus
extern "C" {
#endif

/* TCG PC Client Platform TPM Profile (PTP) - CRB layout. */
#define NTID_TPM_CRB_LOC_STATE          0x0000u
#define NTID_TPM_CRB_LOC_CTRL           0x0008u
#define NTID_TPM_CRB_LOC_STS            0x000Cu
#define NTID_TPM_CRB_INTF_ID_LO         0x0030u
#define NTID_TPM_CRB_INTF_ID_HI         0x0034u
#define NTID_TPM_CRB_CTRL_REQ           0x0040u
#define NTID_TPM_CRB_CTRL_STS           0x0044u
#define NTID_TPM_CRB_CTRL_CANCEL        0x0048u
#define NTID_TPM_CRB_CTRL_START         0x004Cu
#define NTID_TPM_CRB_CTRL_INT_ENABLE    0x0050u
#define NTID_TPM_CRB_CTRL_INT_STS       0x0054u
#define NTID_TPM_CRB_CTRL_CMD_SIZE      0x0058u
#define NTID_TPM_CRB_CTRL_CMD_LADDR     0x005Cu
#define NTID_TPM_CRB_CTRL_CMD_HADDR     0x0060u
#define NTID_TPM_CRB_CTRL_RSP_SIZE      0x0064u
#define NTID_TPM_CRB_CTRL_RSP_LADDR     0x0068u
#define NTID_TPM_CRB_CTRL_RSP_HADDR     0x006Cu

#define NTID_TPM_CRB_LOC_CTRL_REQUEST   0x00000001u
#define NTID_TPM_CRB_LOC_CTRL_RELINQ    0x00000002u
#define NTID_TPM_CRB_LOC_ASSIGNED       0x00000002u
#define NTID_TPM_CRB_REG_VALID_STS      0x00000080u
#define NTID_TPM_CRB_LOC_READY_MASK     (NTID_TPM_CRB_LOC_ASSIGNED | NTID_TPM_CRB_REG_VALID_STS)

#define NTID_TPM_CRB_REQ_CMD_READY      0x00000001u
#define NTID_TPM_CRB_REQ_GO_IDLE        0x00000002u

#define NTID_TPM_CRB_STS_ERROR          0x00000001u
#define NTID_TPM_CRB_START_INVOKE       0x00000001u

#define NTID_TPM_CRB_DID_VID            0x0F00u
#define NTID_TPM_CRB_RID                0x0F04u

typedef struct ntid_tpm_crb_layout {
    uint64_t cmd_pa;
    uint64_t rsp_pa;
    uint32_t cmd_size;
    uint32_t rsp_size;
    uint32_t cmd_off;   /* offset inside the mapped MMIO window */
    uint32_t rsp_off;   /* offset inside the mapped MMIO window */
    uint32_t intf_id_lo;
    uint32_t intf_id_hi;
} ntid_tpm_crb_layout_t;

int ntid_tpm_crb_probe(const ntid_tpm_mmio_ops_t *ops,
                       uint64_t mmio_phys,
                       uint64_t mmio_len,
                       ntid_tpm_crb_layout_t *out_layout,
                       ntid_tpm_probe_info_t *out_probe);

int ntid_tpm_crb_transceive(const ntid_tpm_mmio_ops_t *ops,
                            const ntid_tpm_crb_layout_t *layout,
                            const uint8_t *cmd,
                            size_t cmd_len,
                            uint8_t *resp,
                            size_t resp_cap,
                            size_t *out_resp_len);

#ifdef __cplusplus
}
#endif

#endif /* NTID_TPM_CRB_H */
