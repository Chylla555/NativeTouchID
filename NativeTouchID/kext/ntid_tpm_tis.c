//
// ntid_tpm_tis.c
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// TPM 2.0 TIS FIFO transport, adapted from the measured VirtualT2 TPM layer.
//

#include "ntid_tpm_tis.h"
#include <string.h>

static inline uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static uint32_t tis_get_burst_count(const ntid_tpm_mmio_ops_t *ops) {
    uint32_t sts = ops->read32(ops->ctx, NTID_TPM_TIS_STS(0));
    return (sts >> 8) & 0xFFFFu;
}

static bool tis_wait_sts_bits(const ntid_tpm_mmio_ops_t *ops, uint8_t mask, uint8_t expect, uint32_t max_iters) {
    for (uint32_t i = 0; i < max_iters; ++i) {
        uint8_t sts = ops->read8(ops->ctx, NTID_TPM_TIS_STS(0));
        if ((sts & mask) == expect)
            return true;
        if (ops->udelay)
            ops->udelay(ops->ctx, 100);
    }
    return false;
}

static bool tis_request_locality0(const ntid_tpm_mmio_ops_t *ops) {
    uint8_t acc = ops->read8(ops->ctx, NTID_TPM_TIS_ACCESS(0));
    if ((acc & (NTID_TPM_ACCESS_VALID | NTID_TPM_ACCESS_ACTIVE_LOCALITY)) ==
        (NTID_TPM_ACCESS_VALID | NTID_TPM_ACCESS_ACTIVE_LOCALITY))
        return true;

    ops->write8(ops->ctx, NTID_TPM_TIS_ACCESS(0), NTID_TPM_ACCESS_REQUEST_USE);
    for (uint32_t i = 0; i < 5000u; ++i) {
        acc = ops->read8(ops->ctx, NTID_TPM_TIS_ACCESS(0));
        if ((acc & (NTID_TPM_ACCESS_VALID | NTID_TPM_ACCESS_ACTIVE_LOCALITY)) ==
            (NTID_TPM_ACCESS_VALID | NTID_TPM_ACCESS_ACTIVE_LOCALITY))
            return true;
        if (ops->udelay)
            ops->udelay(ops->ctx, 100);
    }
    return false;
}

static void tis_relinquish_locality0(const ntid_tpm_mmio_ops_t *ops) {
    ops->write8(ops->ctx, NTID_TPM_TIS_ACCESS(0), NTID_TPM_ACCESS_ACTIVE_LOCALITY);
}

int ntid_tpm_tis_probe(const ntid_tpm_mmio_ops_t *ops, ntid_tpm_probe_info_t *out) {
    if (!ops || !ops->read8 || !ops->read32 || !out)
        return -22;
    memset(out, 0, sizeof(*out));
    out->did_vid  = ops->read32(ops->ctx, NTID_TPM_TIS_DID_VID(0));
    out->rid      = ops->read8(ops->ctx, NTID_TPM_TIS_RID(0));
    out->intf_cap = ops->read32(ops->ctx, NTID_TPM_TIS_INTF_CAP(0));
    out->access0  = ops->read8(ops->ctx, NTID_TPM_TIS_ACCESS(0));
    if (out->did_vid == 0u || out->did_vid == 0xFFFFFFFFu)
        return -19;
    return 0;
}

int ntid_tpm_tis_transceive(const ntid_tpm_mmio_ops_t *ops,
                            const uint8_t *cmd,
                            size_t cmd_len,
                            uint8_t *resp,
                            size_t resp_cap,
                            size_t *out_resp_len) {
    if (!ops || !ops->read8 || !ops->write8 || !ops->read32 || !cmd || !resp || !out_resp_len)
        return -22;
    *out_resp_len = 0u;
    if (cmd_len < 10u || cmd_len > NTID_TPM_TIS_MAX_XFER || resp_cap < 10u)
        return -22;

    if (!tis_request_locality0(ops))
        return -16;

    int rc = 0;

    ops->write8(ops->ctx, NTID_TPM_TIS_STS(0), NTID_TPM_STS_COMMAND_READY);
    if (!tis_wait_sts_bits(ops, NTID_TPM_STS_COMMAND_READY, NTID_TPM_STS_COMMAND_READY, 5000u)) {
        rc = -60;
        goto out_relinquish;
    }

    size_t sent = 0u;
    while (sent + 1u < cmd_len) {
        uint32_t burst = 0u;
        for (uint32_t t = 0; t < 2000u; ++t) {
            burst = tis_get_burst_count(ops);
            if (burst > 0u)
                break;
            if (ops->udelay)
                ops->udelay(ops->ctx, 100);
        }
        if (burst == 0u) {
            rc = -60;
            goto out_abort;
        }
        size_t chunk = (cmd_len - 1u) - sent;
        if (chunk > burst)
            chunk = burst;
        for (size_t i = 0; i < chunk; ++i)
            ops->write8(ops->ctx, NTID_TPM_TIS_DATA_FIFO(0), cmd[sent + i]);
        sent += chunk;
    }

    if (!tis_wait_sts_bits(ops, NTID_TPM_STS_VALID | NTID_TPM_STS_EXPECT,
                           NTID_TPM_STS_VALID | NTID_TPM_STS_EXPECT, 2000u)) {
        rc = -5;
        goto out_abort;
    }
    ops->write8(ops->ctx, NTID_TPM_TIS_DATA_FIFO(0), cmd[cmd_len - 1u]);

    if (!tis_wait_sts_bits(ops, NTID_TPM_STS_VALID | NTID_TPM_STS_EXPECT,
                           NTID_TPM_STS_VALID, 2000u)) {
        rc = -5;
        goto out_abort;
    }

    ops->write8(ops->ctx, NTID_TPM_TIS_STS(0), NTID_TPM_STS_GO);

    if (!tis_wait_sts_bits(ops, NTID_TPM_STS_VALID | NTID_TPM_STS_DATA_AVAIL,
                           NTID_TPM_STS_VALID | NTID_TPM_STS_DATA_AVAIL, 20000u)) {
        rc = -60;
        goto out_abort;
    }

    size_t got = 0u;
    while (got < 10u) {
        uint32_t burst = tis_get_burst_count(ops);
        if (burst == 0u) {
            if (ops->udelay)
                ops->udelay(ops->ctx, 100);
            burst = tis_get_burst_count(ops);
            if (burst == 0u) {
                rc = -60;
                goto out_abort;
            }
        }
        size_t chunk = 10u - got;
        if (chunk > burst)
            chunk = burst;
        for (size_t i = 0; i < chunk; ++i)
            resp[got + i] = ops->read8(ops->ctx, NTID_TPM_TIS_DATA_FIFO(0));
        got += chunk;
    }

    uint32_t expected_len = get_be32(resp + 2u);
    if (expected_len < 10u || expected_len > resp_cap || expected_len > NTID_TPM_TIS_MAX_XFER) {
        rc = -90;
        goto out_abort;
    }

    while (got < expected_len) {
        if (!tis_wait_sts_bits(ops, NTID_TPM_STS_VALID | NTID_TPM_STS_DATA_AVAIL,
                               NTID_TPM_STS_VALID | NTID_TPM_STS_DATA_AVAIL, 5000u)) {
            rc = -60;
            goto out_abort;
        }
        uint32_t burst = tis_get_burst_count(ops);
        if (burst == 0u) {
            if (ops->udelay)
                ops->udelay(ops->ctx, 100);
            continue;
        }
        size_t chunk = expected_len - got;
        if (chunk > burst)
            chunk = burst;
        for (size_t i = 0; i < chunk; ++i)
            resp[got + i] = ops->read8(ops->ctx, NTID_TPM_TIS_DATA_FIFO(0));
        got += chunk;
    }

    *out_resp_len = expected_len;

out_abort:
    ops->write8(ops->ctx, NTID_TPM_TIS_STS(0), NTID_TPM_STS_COMMAND_READY);
out_relinquish:
    tis_relinquish_locality0(ops);
    return rc;
}
