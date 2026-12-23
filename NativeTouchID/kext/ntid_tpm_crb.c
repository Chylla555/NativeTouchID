//
// ntid_tpm_crb.c
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// TPM 2.0 CRB transport (ACPI Start Method 7), matching the ASUS X1405ZA
// DSDT/MSFT0101 Intel PTT layout and the Linux tpm_crb polling sequence.
//

#include "ntid_tpm_crb.h"
#include <string.h>

#define NTID_TPM_CRB_TIMEOUT_MS       200u
#define NTID_TPM_CRB_CMD_TIMEOUT_MS   30000u
#define NTID_TPM_CRB_POLL_US          100u

static bool crb_wait_reg32(const ntid_tpm_mmio_ops_t *ops,
                           uint32_t off,
                           uint32_t mask,
                           uint32_t expect,
                           uint32_t timeout_ms) {
    uint32_t loops = timeout_ms * (1000u / NTID_TPM_CRB_POLL_US);
    for (uint32_t i = 0; i < loops; ++i) {
        if ((ops->read32(ops->ctx, off) & mask) == expect)
            return true;
        if (ops->udelay)
            ops->udelay(ops->ctx, NTID_TPM_CRB_POLL_US);
    }
    return (ops->read32(ops->ctx, off) & mask) == expect;
}

static bool crb_request_locality0(const ntid_tpm_mmio_ops_t *ops) {
    ops->write32(ops->ctx, NTID_TPM_CRB_LOC_CTRL, NTID_TPM_CRB_LOC_CTRL_REQUEST);
    return crb_wait_reg32(ops,
                          NTID_TPM_CRB_LOC_STATE,
                          NTID_TPM_CRB_LOC_READY_MASK,
                          NTID_TPM_CRB_LOC_READY_MASK,
                          NTID_TPM_CRB_TIMEOUT_MS);
}

static void crb_relinquish_locality0(const ntid_tpm_mmio_ops_t *ops) {
    ops->write32(ops->ctx, NTID_TPM_CRB_LOC_CTRL, NTID_TPM_CRB_LOC_CTRL_RELINQ);
    (void)crb_wait_reg32(ops,
                         NTID_TPM_CRB_LOC_STATE,
                         NTID_TPM_CRB_LOC_READY_MASK,
                         NTID_TPM_CRB_REG_VALID_STS,
                         NTID_TPM_CRB_TIMEOUT_MS);
}

static bool crb_cmd_ready(const ntid_tpm_mmio_ops_t *ops) {
    ops->write32(ops->ctx, NTID_TPM_CRB_CTRL_REQ, NTID_TPM_CRB_REQ_CMD_READY);
    return crb_wait_reg32(ops,
                          NTID_TPM_CRB_CTRL_REQ,
                          NTID_TPM_CRB_REQ_CMD_READY,
                          0u,
                          NTID_TPM_CRB_TIMEOUT_MS);
}

static void crb_go_idle(const ntid_tpm_mmio_ops_t *ops) {
    ops->write32(ops->ctx, NTID_TPM_CRB_CTRL_REQ, NTID_TPM_CRB_REQ_GO_IDLE);
    (void)crb_wait_reg32(ops,
                         NTID_TPM_CRB_CTRL_REQ,
                         NTID_TPM_CRB_REQ_GO_IDLE,
                         0u,
                         NTID_TPM_CRB_TIMEOUT_MS);
}

static bool crb_place_buffer(uint64_t mmio_phys,
                             uint64_t mmio_len,
                             uint64_t pa,
                             uint32_t *size_io,
                             uint32_t *out_off) {
    if (pa < mmio_phys || !size_io)
        return false;
    uint64_t rel = pa - mmio_phys;
    if (rel >= mmio_len || rel > 0xFFFFFFFFULL)
        return false;
    uint64_t avail = mmio_len - rel;
    uint32_t size = *size_io;
    if ((uint64_t)size > avail)
        size = (uint32_t)avail;
    if (size < 10u)
        return false;
    *size_io = size;
    if (out_off)
        *out_off = (uint32_t)rel;
    return true;
}

int ntid_tpm_crb_probe(const ntid_tpm_mmio_ops_t *ops,
                       uint64_t mmio_phys,
                       uint64_t mmio_len,
                       ntid_tpm_crb_layout_t *out_layout,
                       ntid_tpm_probe_info_t *out_probe) {
    if (!ops || !ops->read8 || !ops->write8 || !ops->read32 || !ops->write32 || !out_layout)
        return -22;
    memset(out_layout, 0, sizeof(*out_layout));
    if (out_probe)
        memset(out_probe, 0, sizeof(*out_probe));
    if (mmio_len < 0x100u)
        return -22;

    if (out_probe) {
        out_probe->did_vid = ops->read32(ops->ctx, NTID_TPM_CRB_DID_VID);
        out_probe->rid = ops->read8(ops->ctx, NTID_TPM_CRB_RID);
        out_probe->intf_cap = ops->read32(ops->ctx, NTID_TPM_CRB_INTF_ID_LO);
    }

    uint32_t locState = ops->read32(ops->ctx, NTID_TPM_CRB_LOC_STATE);
    if (out_probe)
        out_probe->crb_loc_state = locState;
    if (locState == 0xFFFFFFFFu)
        return -19;

    if (!crb_request_locality0(ops))
        return -16;

    int rc = 0;
    if (!crb_cmd_ready(ops)) {
        rc = -60;
        goto out_relinquish;
    }

    uint32_t cmd_size = ops->read32(ops->ctx, NTID_TPM_CRB_CTRL_CMD_SIZE);
    uint32_t cmd_lo   = ops->read32(ops->ctx, NTID_TPM_CRB_CTRL_CMD_LADDR);
    uint32_t cmd_hi   = ops->read32(ops->ctx, NTID_TPM_CRB_CTRL_CMD_HADDR);
    uint32_t rsp_size = ops->read32(ops->ctx, NTID_TPM_CRB_CTRL_RSP_SIZE);
    uint32_t rsp_lo   = ops->read32(ops->ctx, NTID_TPM_CRB_CTRL_RSP_LADDR);
    uint32_t rsp_hi   = ops->read32(ops->ctx, NTID_TPM_CRB_CTRL_RSP_HADDR);

    uint64_t cmd_pa = ((uint64_t)cmd_hi << 32) | (uint64_t)cmd_lo;
    uint64_t rsp_pa = ((uint64_t)rsp_hi << 32) | (uint64_t)rsp_lo;
    uint32_t cmd_off = 0, rsp_off = 0;

    if (out_probe) {
        out_probe->crb_ctrl_req = ops->read32(ops->ctx, NTID_TPM_CRB_CTRL_REQ);
        out_probe->crb_ctrl_sts = ops->read32(ops->ctx, NTID_TPM_CRB_CTRL_STS);
        out_probe->crb_cmd_size = cmd_size;
        out_probe->crb_cmd_pa = cmd_pa;
        out_probe->crb_rsp_size = rsp_size;
        out_probe->crb_rsp_pa = rsp_pa;
    }

    if (!crb_place_buffer(mmio_phys, mmio_len, cmd_pa, &cmd_size, &cmd_off) ||
        !crb_place_buffer(mmio_phys, mmio_len, rsp_pa, &rsp_size, &rsp_off)) {
        rc = -22;
        goto out_idle;
    }

    out_layout->cmd_pa = cmd_pa;
    out_layout->rsp_pa = rsp_pa;
    out_layout->cmd_size = cmd_size;
    out_layout->rsp_size = rsp_size;
    out_layout->cmd_off = cmd_off;
    out_layout->rsp_off = rsp_off;
    out_layout->intf_id_lo = ops->read32(ops->ctx, NTID_TPM_CRB_INTF_ID_LO);
    out_layout->intf_id_hi = ops->read32(ops->ctx, NTID_TPM_CRB_INTF_ID_HI);

    if (out_probe) {
        out_probe->intf_cap = out_layout->intf_id_lo;
        out_probe->access0 = ops->read8(ops->ctx, NTID_TPM_CRB_LOC_STATE);
    }

out_idle:
    crb_go_idle(ops);
out_relinquish:
    crb_relinquish_locality0(ops);
    return rc;
}

int ntid_tpm_crb_transceive(const ntid_tpm_mmio_ops_t *ops,
                            const ntid_tpm_crb_layout_t *layout,
                            const uint8_t *cmd,
                            size_t cmd_len,
                            uint8_t *resp,
                            size_t resp_cap,
                            size_t *out_resp_len) {
    if (!ops || !ops->read32 || !ops->write32 || !ops->copy_from || !ops->copy_to ||
        !layout || !cmd || !resp || !out_resp_len)
        return -22;
    *out_resp_len = 0u;
    if (cmd_len < 10u || cmd_len > NTID_TPM_TIS_MAX_XFER || cmd_len > layout->cmd_size || resp_cap < 10u)
        return -22;
    if (layout->rsp_size < 10u)
        return -22;

    if (!crb_request_locality0(ops))
        return -16;

    int rc = 0;
    if (!crb_cmd_ready(ops)) {
        rc = -60;
        goto out_relinquish;
    }

    ops->write32(ops->ctx, NTID_TPM_CRB_CTRL_CANCEL, 0u);
    ops->copy_to(ops->ctx, layout->cmd_off, cmd, cmd_len);
    __sync_synchronize();
    ops->write32(ops->ctx, NTID_TPM_CRB_CTRL_START, NTID_TPM_CRB_START_INVOKE);

    if (!crb_wait_reg32(ops,
                        NTID_TPM_CRB_CTRL_START,
                        NTID_TPM_CRB_START_INVOKE,
                        0u,
                        NTID_TPM_CRB_CMD_TIMEOUT_MS)) {
        rc = -60;
        goto out_idle;
    }

    if (ops->read32(ops->ctx, NTID_TPM_CRB_CTRL_STS) & NTID_TPM_CRB_STS_ERROR) {
        rc = -5;
        goto out_idle;
    }

    uint8_t hdr[8] = {0};
    ops->copy_from(ops->ctx, layout->rsp_off, hdr, sizeof(hdr));
    uint32_t expected = ((uint32_t)hdr[2] << 24) |
                        ((uint32_t)hdr[3] << 16) |
                        ((uint32_t)hdr[4] << 8) |
                        (uint32_t)hdr[5];
    size_t max_resp = resp_cap;
    if (max_resp > layout->rsp_size)
        max_resp = layout->rsp_size;
    if (max_resp > NTID_TPM_TIS_MAX_XFER)
        max_resp = NTID_TPM_TIS_MAX_XFER;
    if (expected < 10u || expected > max_resp) {
        rc = -90;
        goto out_idle;
    }

    ops->copy_from(ops->ctx, layout->rsp_off, resp, expected);
    *out_resp_len = expected;

out_idle:
    crb_go_idle(ops);
out_relinquish:
    crb_relinquish_locality0(ops);
    return rc;
}
