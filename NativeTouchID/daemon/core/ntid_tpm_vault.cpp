//
// ntid_tpm_vault.cpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// TPM 2.0 backed template-store key vault and anti-rollback counter.
// Command marshaling follows the measured VirtualT2 TPM vault layout.
//

#include "ntid_tpm_vault.hpp"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>

#define NTID_TPM2_ST_NO_SESSIONS        0x8001u
#define NTID_TPM2_ST_SESSIONS           0x8002u
#define NTID_TPM2_SE_POLICY             0x01u
#define NTID_TPM2_SE_TRIAL              0x03u

#define NTID_TPM2_CC_NV_DEFINE_SPACE    0x0000012Au
#define NTID_TPM2_CC_CREATE_PRIMARY     0x00000131u
#define NTID_TPM2_CC_NV_INCREMENT       0x00000134u
#define NTID_TPM2_CC_NV_READ            0x0000014Eu
#define NTID_TPM2_CC_CREATE             0x00000153u
#define NTID_TPM2_CC_LOAD               0x00000157u
#define NTID_TPM2_CC_UNSEAL             0x0000015Eu
#define NTID_TPM2_CC_FLUSH_CONTEXT      0x00000165u
#define NTID_TPM2_CC_NV_READ_PUBLIC     0x00000169u
#define NTID_TPM2_CC_START_AUTH_SESS    0x00000176u
#define NTID_TPM2_CC_GET_RANDOM         0x0000017Bu
#define NTID_TPM2_CC_POLICY_PCR         0x0000017Fu
#define NTID_TPM2_CC_POLICY_GET_DIGEST  0x00000189u

#define NTID_TPM_RH_OWNER               0x40000001u
#define NTID_TPM_RH_NULL                0x40000007u
#define NTID_TPM_RS_PW                  0x40000009u
#define NTID_TPM_ALG_SHA256             0x000Bu
#define NTID_TPM_ALG_ECC                0x0023u
#define NTID_TPM_ALG_AES                0x0006u
#define NTID_TPM_ALG_CFB                0x0043u
#define NTID_TPM_ALG_KEYEDHASH          0x0008u
#define NTID_TPM_ALG_NULL               0x0010u
#define NTID_TPM_ECC_NIST_P256          0x0003u

#define NTID_TPM_VAULT_MAX_BLOB         512u
#define NTID_TPM_VAULT_MAX_XFER         NTID_TPM_MAX_XFER /* 1024 */
#define NTID_TPM_NV_ATTR_COMMON         ((1u << 1) | (1u << 2) | (1u << 17) | (1u << 18))
#define NTID_TPM_NV_ATTR_COUNTER        (NTID_TPM_NV_ATTR_COMMON | (1u << 4))

struct NTIDSealedBlob {
    uint32_t magic;
    uint32_t version;
    uint32_t pcrMask;
    uint32_t privLen;
    uint32_t pubLen;
    uint8_t policyDigest[32];
    uint8_t privBuf[NTID_TPM_VAULT_MAX_BLOB];
    uint8_t pubBuf[NTID_TPM_VAULT_MAX_BLOB];
};

static inline void w16(uint8_t *p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

static inline void w32(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

static inline uint16_t r16(const uint8_t *p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

static inline uint32_t r32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

static inline uint64_t r64(const uint8_t *p) {
    return (static_cast<uint64_t>(r32(p)) << 32) | static_cast<uint64_t>(r32(p + 4));
}

/* Append empty password auth session (PWAP, 13 bytes on the wire):
 * authorizationSize(4)=9 + sessionHandle(4) + nonceCaller(2)=0 +
 * sessionAttributes(1)=0 + hmac(2)=0. */
static size_t append_pwap_session(uint8_t *buf, size_t off) {
    w32(buf + off, 9u); off += 4u;
    w32(buf + off, NTID_TPM_RS_PW); off += 4u;
    w16(buf + off, 0u); off += 2u;
    buf[off++] = 0x00u;
    w16(buf + off, 0u); off += 2u;
    return off;
}

static size_t append_policy_session(uint8_t *buf, size_t off, uint32_t sessHandle) {
    w32(buf + off, 9u); off += 4u;
    w32(buf + off, sessHandle); off += 4u;
    w16(buf + off, 0u); off += 2u;
    buf[off++] = 0x01u; /* continueSession = 1 so we flush explicitly */
    w16(buf + off, 0u); off += 2u;
    return off;
}

static int run_tpm(NTIDKernelClient &client,
                   const uint8_t *cmd,
                   size_t cmdLen,
                   uint8_t *resp,
                   size_t respCap,
                   size_t *respLen,
                   uint32_t *tpmRcOut) {
    if (!cmd || !resp || cmdLen < 10u || cmdLen > NTID_TPM_VAULT_MAX_XFER || respCap < 10u) {
        if (tpmRcOut)
            *tpmRcOut = 0xFFFFFFFFu;
        return -22;
    }
    NativeTouchIDTPMXferIo in {};
    in.len = static_cast<uint32_t>(cmdLen);
    memcpy(in.data, cmd, cmdLen);

    NativeTouchIDTPMXferIo out {};
    IOReturn kr = client.tpmTransceive(in, out);
    if (kr != kIOReturnSuccess || out.status != 0 || out.len < 10u || out.len > sizeof(out.data)) {
        if (tpmRcOut)
            *tpmRcOut = 0xFFFFFFFFu;
        return -5;
    }
    size_t rlen = out.len;
    if (rlen > respCap) {
        if (tpmRcOut)
            *tpmRcOut = 0xFFFFFFFFu;
        return -105;
    }
    memcpy(resp, out.data, rlen);
    uint32_t trc = r32(resp + 6u);
    if (tpmRcOut)
        *tpmRcOut = trc;
    if (respLen)
        *respLen = rlen;
    return (trc == 0u) ? 0 : -5;
}

static int tpm_flush_context(NTIDKernelClient &client, uint32_t handle) {
    uint8_t cmd[14];
    uint8_t resp[32];
    w16(cmd + 0, NTID_TPM2_ST_NO_SESSIONS);
    w32(cmd + 2, 14u);
    w32(cmd + 6, NTID_TPM2_CC_FLUSH_CONTEXT);
    w32(cmd + 10, handle);
    return run_tpm(client, cmd, sizeof(cmd), resp, sizeof(resp), nullptr, nullptr);
}

static int nv_read_public(NTIDKernelClient &client, uint32_t nvIndex, uint32_t *tpmRc) {
    uint8_t cmd[14];
    uint8_t resp[256];
    w16(cmd + 0, NTID_TPM2_ST_NO_SESSIONS);
    w32(cmd + 2, 14u);
    w32(cmd + 6, NTID_TPM2_CC_NV_READ_PUBLIC);
    w32(cmd + 10, nvIndex);
    return run_tpm(client, cmd, sizeof(cmd), resp, sizeof(resp), nullptr, tpmRc);
}

static int nv_define_space(NTIDKernelClient &client,
                           uint32_t nvIndex,
                           uint32_t attributes,
                           uint16_t dataSize,
                           uint32_t *tpmRc) {
    uint8_t cmd[128];
    uint8_t resp[64];
    memset(cmd, 0, sizeof(cmd));
    size_t off = 10u;
    w32(cmd + off, NTID_TPM_RH_OWNER); off += 4u;
    off = append_pwap_session(cmd, off);
    w16(cmd + off, 0u); off += 2u; /* auth TPM2B_AUTH = empty */

    /* TPM2B_NV_PUBLIC: size(2) + nvIndex(4) + nameAlg(2) + attrs(4) +
     * authPolicy(2=0) + dataSize(2) = 16 bytes including outer size. */
    w16(cmd + off, 14u); off += 2u;
    w32(cmd + off, nvIndex); off += 4u;
    w16(cmd + off, NTID_TPM_ALG_SHA256); off += 2u;
    w32(cmd + off, attributes); off += 4u;
    w16(cmd + off, 0u); off += 2u;
    w16(cmd + off, dataSize); off += 2u;

    w16(cmd + 0, NTID_TPM2_ST_SESSIONS);
    w32(cmd + 2, static_cast<uint32_t>(off));
    w32(cmd + 6, NTID_TPM2_CC_NV_DEFINE_SPACE);
    return run_tpm(client, cmd, off, resp, sizeof(resp), nullptr, tpmRc);
}

static int nv_read(NTIDKernelClient &client,
                   uint32_t nvIndex,
                   uint16_t size,
                   uint16_t offset,
                   uint8_t *outBuf,
                   size_t outCap,
                   size_t *outLen,
                   uint32_t *tpmRc) {
    uint8_t cmd[64];
    uint8_t resp[256];
    memset(cmd, 0, sizeof(cmd));
    size_t off = 10u;
    w32(cmd + off, NTID_TPM_RH_OWNER); off += 4u;
    w32(cmd + off, nvIndex); off += 4u;
    off = append_pwap_session(cmd, off);
    w16(cmd + off, size); off += 2u;
    w16(cmd + off, offset); off += 2u;

    w16(cmd + 0, NTID_TPM2_ST_SESSIONS);
    w32(cmd + 2, static_cast<uint32_t>(off));
    w32(cmd + 6, NTID_TPM2_CC_NV_READ);

    size_t rlen = 0;
    int rc = run_tpm(client, cmd, off, resp, sizeof(resp), &rlen, tpmRc);
    if (rc != 0)
        return rc;
    if (rlen < 16u)
        return -22;
    uint16_t dlen = r16(resp + 14u);
    if (16u + dlen > rlen || dlen > outCap)
        return -105;
    memcpy(outBuf, resp + 16u, dlen);
    if (outLen)
        *outLen = dlen;
    return 0;
}

static int nv_increment(NTIDKernelClient &client, uint32_t nvIndex, uint32_t *tpmRc) {
    uint8_t cmd[64];
    uint8_t resp[64];
    memset(cmd, 0, sizeof(cmd));
    size_t off = 10u;
    w32(cmd + off, NTID_TPM_RH_OWNER); off += 4u;
    w32(cmd + off, nvIndex); off += 4u;
    off = append_pwap_session(cmd, off);

    w16(cmd + 0, NTID_TPM2_ST_SESSIONS);
    w32(cmd + 2, static_cast<uint32_t>(off));
    w32(cmd + 6, NTID_TPM2_CC_NV_INCREMENT);
    return run_tpm(client, cmd, off, resp, sizeof(resp), nullptr, tpmRc);
}

bool ntid_tpm_get_random(NTIDKernelClient &client, uint8_t *out, size_t len, uint32_t *tpmRcOut) {
    if (!out || len == 0u)
        return false;
    size_t filled = 0u;
    while (filled < len) {
        uint16_t chunk = static_cast<uint16_t>((len - filled) > 32u ? 32u : (len - filled));
        uint8_t cmd[12];
        uint8_t resp[64];
        w16(cmd + 0, NTID_TPM2_ST_NO_SESSIONS);
        w32(cmd + 2, 12u);
        w32(cmd + 6, NTID_TPM2_CC_GET_RANDOM);
        w16(cmd + 10, chunk);

        size_t rlen = 0;
        uint32_t trc = 0;
        int rc = run_tpm(client, cmd, sizeof(cmd), resp, sizeof(resp), &rlen, &trc);
        if (rc != 0) {
            if (tpmRcOut)
                *tpmRcOut = trc;
            return false;
        }
        if (rlen < 12u) {
            if (tpmRcOut)
                *tpmRcOut = 0xFFFFFFFFu;
            return false;
        }
        uint16_t got = r16(resp + 10u);
        if (got == 0u || 12u + got > rlen) {
            if (tpmRcOut)
                *tpmRcOut = 0xFFFFFFFFu;
            return false;
        }
        size_t copy = got < (len - filled) ? got : (len - filled);
        memcpy(out + filled, resp + 12u, copy);
        filled += copy;
    }
    if (tpmRcOut)
        *tpmRcOut = 0;
    return true;
}

bool ntid_tpm_nv_ensure_and_read(NTIDKernelClient &client, uint64_t *outCounter, uint32_t *tpmRcOut) {
    uint32_t trc = 0;
    int rc = nv_read_public(client, NTID_TPM_NV_COUNTER, &trc);
    if (rc != 0) {
        rc = nv_define_space(client, NTID_TPM_NV_COUNTER, NTID_TPM_NV_ATTR_COUNTER, 8u, &trc);
        if (rc != 0) {
            if (tpmRcOut)
                *tpmRcOut = trc;
            return false;
        }
        /* A counter must be incremented once before its first successful read. */
        rc = nv_increment(client, NTID_TPM_NV_COUNTER, &trc);
        if (rc != 0) {
            if (tpmRcOut)
                *tpmRcOut = trc;
            return false;
        }
    }

    uint8_t buf[8] {};
    size_t got = 0;
    rc = nv_read(client, NTID_TPM_NV_COUNTER, 8u, 0u, buf, sizeof(buf), &got, &trc);
    if (tpmRcOut)
        *tpmRcOut = trc;
    if (rc != 0 || got != 8u)
        return false;
    if (outCounter)
        *outCounter = r64(buf);
    return true;
}

bool ntid_tpm_nv_increment(NTIDKernelClient &client, uint64_t *outCounter, uint32_t *tpmRcOut) {
    uint32_t trc = 0;
    int rc = nv_increment(client, NTID_TPM_NV_COUNTER, &trc);
    if (rc != 0) {
        if (tpmRcOut)
            *tpmRcOut = trc;
        return false;
    }
    return ntid_tpm_nv_ensure_and_read(client, outCounter, tpmRcOut);
}

/* ---- Primary ECC NIST P-256 storage root key (SRK) ---- */
static int create_primary_srk(NTIDKernelClient &client, uint32_t *outHandle, uint32_t *tpmRc) {
    uint8_t cmd[256];
    uint8_t resp[512];
    memset(cmd, 0, sizeof(cmd));
    size_t off = 10u;
    w32(cmd + off, NTID_TPM_RH_OWNER); off += 4u;
    off = append_pwap_session(cmd, off);

    /* inSensitive: size=4, userAuth(2=0), data(2=0) */
    w16(cmd + off, 4u); off += 2u;
    w16(cmd + off, 0u); off += 2u;
    w16(cmd + off, 0u); off += 2u;

    /* inPublic: ECC P-256 restricted decrypt storage key (TCG SRK L-1). */
    uint8_t pub[64];
    size_t p = 0;
    w16(pub + p, NTID_TPM_ALG_ECC); p += 2u;
    w16(pub + p, NTID_TPM_ALG_SHA256); p += 2u;
    /* fixedTPM|fixedParent|sensitiveDataOrigin|userWithAuth|noDA|restricted|decrypt */
    w32(pub + p, 0x00030472u); p += 4u;
    w16(pub + p, 0u); p += 2u;
    w16(pub + p, NTID_TPM_ALG_AES); p += 2u;
    w16(pub + p, 128u); p += 2u;
    w16(pub + p, NTID_TPM_ALG_CFB); p += 2u;
    w16(pub + p, NTID_TPM_ALG_NULL); p += 2u;
    w16(pub + p, NTID_TPM_ECC_NIST_P256); p += 2u;
    w16(pub + p, NTID_TPM_ALG_NULL); p += 2u;
    w16(pub + p, 0u); p += 2u;
    w16(pub + p, 0u); p += 2u;

    w16(cmd + off, static_cast<uint16_t>(p)); off += 2u;
    memcpy(cmd + off, pub, p); off += p;

    w16(cmd + off, 0u); off += 2u;
    w32(cmd + off, 0u); off += 4u;

    w16(cmd + 0, NTID_TPM2_ST_SESSIONS);
    w32(cmd + 2, static_cast<uint32_t>(off));
    w32(cmd + 6, NTID_TPM2_CC_CREATE_PRIMARY);

    size_t rlen = 0;
    int rc = run_tpm(client, cmd, off, resp, sizeof(resp), &rlen, tpmRc);
    if (rc != 0 || rlen < 14u)
        return (rc != 0) ? rc : -5;
    *outHandle = r32(resp + 10u);
    return 0;
}

static int start_auth_session(NTIDKernelClient &client,
                              uint8_t sessionType,
                              uint32_t *outSess,
                              uint32_t *tpmRc) {
    uint8_t cmd[64];
    uint8_t resp[128];
    memset(cmd, 0, sizeof(cmd));
    size_t off = 10u;
    w32(cmd + off, NTID_TPM_RH_NULL); off += 4u;
    w32(cmd + off, NTID_TPM_RH_NULL); off += 4u;
    w16(cmd + off, 16u); off += 2u;
    memset(cmd + off, 0x33, 16u); off += 16u;
    w16(cmd + off, 0u); off += 2u;
    cmd[off++] = sessionType;
    w16(cmd + off, NTID_TPM_ALG_NULL); off += 2u;
    w16(cmd + off, NTID_TPM_ALG_SHA256); off += 2u;

    w16(cmd + 0, NTID_TPM2_ST_NO_SESSIONS);
    w32(cmd + 2, static_cast<uint32_t>(off));
    w32(cmd + 6, NTID_TPM2_CC_START_AUTH_SESS);

    size_t rlen = 0;
    int rc = run_tpm(client, cmd, off, resp, sizeof(resp), &rlen, tpmRc);
    if (rc != 0 || rlen < 14u)
        return (rc != 0) ? rc : -5;
    *outSess = r32(resp + 10u);
    return 0;
}

static int policy_pcr_current(NTIDKernelClient &client,
                              uint32_t sessHandle,
                              uint32_t pcrMask,
                              uint32_t *tpmRc) {
    uint8_t cmd[64];
    uint8_t resp[64];
    memset(cmd, 0, sizeof(cmd));
    size_t off = 10u;
    w32(cmd + off, sessHandle); off += 4u;
    w16(cmd + off, 0u); off += 2u; /* empty pcrDigest -> TPM reads live PCRs */
    w32(cmd + off, 1u); off += 4u;
    w16(cmd + off, NTID_TPM_ALG_SHA256); off += 2u;
    cmd[off++] = 3u;
    cmd[off++] = static_cast<uint8_t>(pcrMask & 0xFFu);
    cmd[off++] = static_cast<uint8_t>((pcrMask >> 8) & 0xFFu);
    cmd[off++] = static_cast<uint8_t>((pcrMask >> 16) & 0xFFu);

    w16(cmd + 0, NTID_TPM2_ST_NO_SESSIONS);
    w32(cmd + 2, static_cast<uint32_t>(off));
    w32(cmd + 6, NTID_TPM2_CC_POLICY_PCR);
    return run_tpm(client, cmd, off, resp, sizeof(resp), nullptr, tpmRc);
}

static int policy_get_digest(NTIDKernelClient &client,
                             uint32_t sessHandle,
                             uint8_t outDigest[32],
                             uint32_t *tpmRc) {
    uint8_t cmd[14];
    uint8_t resp[64];
    w16(cmd + 0, NTID_TPM2_ST_NO_SESSIONS);
    w32(cmd + 2, 14u);
    w32(cmd + 6, NTID_TPM2_CC_POLICY_GET_DIGEST);
    w32(cmd + 10, sessHandle);

    size_t rlen = 0;
    int rc = run_tpm(client, cmd, sizeof(cmd), resp, sizeof(resp), &rlen, tpmRc);
    if (rc != 0 || rlen < 44u)
        return (rc != 0) ? rc : -5;
    if (r16(resp + 10u) != 32u)
        return -22;
    memcpy(outDigest, resp + 12u, 32u);
    return 0;
}

static int seal_secret_pcr(NTIDKernelClient &client,
                           uint32_t pcrMask,
                           const uint8_t *secret,
                           size_t secretLen,
                           NTIDSealedBlob *outBlob,
                           uint32_t *tpmRc) {
    if (!secret || secretLen == 0u || secretLen > 128u || !outBlob || pcrMask == 0u)
        return -22;
    memset(outBlob, 0, sizeof(*outBlob));

    uint32_t trialSess = 0;
    int rc = start_auth_session(client, NTID_TPM2_SE_TRIAL, &trialSess, tpmRc);
    if (rc != 0)
        return rc;
    rc = policy_pcr_current(client, trialSess, pcrMask, tpmRc);
    if (rc == 0)
        rc = policy_get_digest(client, trialSess, outBlob->policyDigest, tpmRc);
    (void)tpm_flush_context(client, trialSess);
    if (rc != 0)
        return rc;

    uint32_t srk = 0;
    rc = create_primary_srk(client, &srk, tpmRc);
    if (rc != 0)
        return rc;

    uint8_t cmd[512];
    uint8_t resp[1024];
    memset(cmd, 0, sizeof(cmd));
    size_t off = 10u;
    w32(cmd + off, srk); off += 4u;
    off = append_pwap_session(cmd, off);

    uint16_t sensSize = static_cast<uint16_t>(4u + secretLen);
    w16(cmd + off, sensSize); off += 2u;
    w16(cmd + off, 0u); off += 2u;
    w16(cmd + off, static_cast<uint16_t>(secretLen)); off += 2u;
    memcpy(cmd + off, secret, secretLen); off += secretLen;

    uint8_t pub[64];
    size_t p = 0;
    w16(pub + p, NTID_TPM_ALG_KEYEDHASH); p += 2u;
    w16(pub + p, NTID_TPM_ALG_SHA256); p += 2u;
    w32(pub + p, 0x00000412u); p += 4u; /* fixedTPM|fixedParent|noDA */
    w16(pub + p, 32u); p += 2u;
    memcpy(pub + p, outBlob->policyDigest, 32u); p += 32u;
    w16(pub + p, NTID_TPM_ALG_NULL); p += 2u;
    w16(pub + p, 0u); p += 2u;

    w16(cmd + off, static_cast<uint16_t>(p)); off += 2u;
    memcpy(cmd + off, pub, p); off += p;

    w16(cmd + off, 0u); off += 2u;
    w32(cmd + off, 0u); off += 4u;

    w16(cmd + 0, NTID_TPM2_ST_SESSIONS);
    w32(cmd + 2, static_cast<uint32_t>(off));
    w32(cmd + 6, NTID_TPM2_CC_CREATE);

    size_t rlen = 0;
    rc = run_tpm(client, cmd, off, resp, sizeof(resp), &rlen, tpmRc);
    (void)tpm_flush_context(client, srk);
    if (rc != 0)
        return rc;
    if (rlen < 18u)
        return -22;

    size_t roff = 14u;
    uint16_t privSz = r16(resp + roff); roff += 2u;
    if (privSz == 0u || privSz > NTID_TPM_VAULT_MAX_BLOB || roff + privSz + 2u > rlen)
        return -105;
    memcpy(outBlob->privBuf, resp + roff, privSz); roff += privSz;

    uint16_t pubSz = r16(resp + roff); roff += 2u;
    if (pubSz == 0u || pubSz > NTID_TPM_VAULT_MAX_BLOB || roff + pubSz > rlen)
        return -105;
    memcpy(outBlob->pubBuf, resp + roff, pubSz);

    outBlob->magic = NTID_TPM_BLOB_MAGIC;
    outBlob->version = 1u;
    outBlob->pcrMask = pcrMask;
    outBlob->privLen = privSz;
    outBlob->pubLen = pubSz;
    return 0;
}

static int unseal_secret_pcr(NTIDKernelClient &client,
                             const NTIDSealedBlob *blob,
                             uint8_t *outSecret,
                             size_t outCap,
                             size_t *outLen,
                             uint32_t *tpmRc) {
    if (!blob || blob->magic != NTID_TPM_BLOB_MAGIC ||
        blob->privLen == 0u || blob->privLen > NTID_TPM_VAULT_MAX_BLOB ||
        blob->pubLen == 0u || blob->pubLen > NTID_TPM_VAULT_MAX_BLOB ||
        !outSecret || !outLen) {
        return -22;
    }

    uint32_t srk = 0, obj = 0, sess = 0;
    int rc = create_primary_srk(client, &srk, tpmRc);
    if (rc != 0)
        return rc;

    uint8_t cmd[1024];
    uint8_t resp[512];
    memset(cmd, 0, sizeof(cmd));
    size_t off = 10u;
    w32(cmd + off, srk); off += 4u;
    off = append_pwap_session(cmd, off);
    if (off + 4u + blob->privLen + blob->pubLen > sizeof(cmd)) {
        (void)tpm_flush_context(client, srk);
        return -105;
    }
    w16(cmd + off, static_cast<uint16_t>(blob->privLen)); off += 2u;
    memcpy(cmd + off, blob->privBuf, blob->privLen); off += blob->privLen;
    w16(cmd + off, static_cast<uint16_t>(blob->pubLen)); off += 2u;
    memcpy(cmd + off, blob->pubBuf, blob->pubLen); off += blob->pubLen;

    w16(cmd + 0, NTID_TPM2_ST_SESSIONS);
    w32(cmd + 2, static_cast<uint32_t>(off));
    w32(cmd + 6, NTID_TPM2_CC_LOAD);

    size_t rlen = 0;
    rc = run_tpm(client, cmd, off, resp, sizeof(resp), &rlen, tpmRc);
    if (rc != 0 || rlen < 14u) {
        (void)tpm_flush_context(client, srk);
        return (rc != 0) ? rc : -5;
    }
    obj = r32(resp + 10u);

    rc = start_auth_session(client, NTID_TPM2_SE_POLICY, &sess, tpmRc);
    if (rc == 0)
        rc = policy_pcr_current(client, sess, blob->pcrMask, tpmRc);

    if (rc == 0) {
        off = 10u;
        w32(cmd + off, obj); off += 4u;
        off = append_policy_session(cmd, off, sess);
        w16(cmd + 0, NTID_TPM2_ST_SESSIONS);
        w32(cmd + 2, static_cast<uint32_t>(off));
        w32(cmd + 6, NTID_TPM2_CC_UNSEAL);

        rlen = 0;
        rc = run_tpm(client, cmd, off, resp, sizeof(resp), &rlen, tpmRc);
        if (rc == 0 && rlen >= 16u) {
            uint16_t dlen = r16(resp + 14u);
            if (16u + dlen <= rlen && dlen <= outCap) {
                memcpy(outSecret, resp + 16u, dlen);
                *outLen = dlen;
            } else {
                rc = -105;
            }
        }
    }

    if (sess)
        (void)tpm_flush_context(client, sess);
    if (obj)
        (void)tpm_flush_context(client, obj);
    (void)tpm_flush_context(client, srk);
    return rc;
}

static bool write_blob_atomic(const char *path, const NTIDSealedBlob &blob) {
    mkdir("/var/db/NativeTouchID", 0700);
    chmod("/var/db/NativeTouchID", 0700);
    std::string tmp = std::string(path) + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return false;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(&blob);
    size_t off = 0;
    bool ok = true;
    while (off < sizeof(blob)) {
        ssize_t n = ::write(fd, p + off, sizeof(blob) - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ok = false;
            break;
        }
        if (n == 0) {
            ok = false;
            break;
        }
        off += static_cast<size_t>(n);
    }
    ok = ok && (::fchmod(fd, 0600) == 0) && (::fsync(fd) == 0);
    if (::close(fd) != 0)
        ok = false;
    if (!ok || ::rename(tmp.c_str(), path) != 0) {
        ::unlink(tmp.c_str());
        return false;
    }
    return true;
}

static bool read_blob(const char *path, NTIDSealedBlob &blob) {
    int fd = ::open(path, O_RDONLY);
    if (fd < 0)
        return false;
    uint8_t *p = reinterpret_cast<uint8_t *>(&blob);
    size_t off = 0;
    bool ok = true;
    while (off < sizeof(blob)) {
        ssize_t n = ::read(fd, p + off, sizeof(blob) - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ok = false;
            break;
        }
        if (n == 0) {
            ok = (off == sizeof(blob));
            break;
        }
        off += static_cast<size_t>(n);
    }
    ::close(fd);
    return ok && off == sizeof(blob);
}

bool ntid_tpm_ensure_storage_key(NTIDKernelClient &client, uint8_t outKey[32], NTIDTPMVaultStatus *status) {
    if (!outKey)
        return false;
    if (status)
        *status = NTIDTPMVaultStatus {};
    NativeTouchIDTPMInfoOut info {};
    if (client.getTPMInfo(info) != kIOReturnSuccess || !info.present) {
        if (status) {
            status->present = false;
            status->lastError = -ENODEV;
        }
        return false;
    }
    if (status) {
        status->present = true;
        status->didVid = info.didVid;
    }

    NTIDSealedBlob blob {};
    uint32_t trc = 0;
    if (read_blob(NTID_TPM_VAULT_PATH, blob)) {
        size_t slen = 0;
        int rc = unseal_secret_pcr(client, &blob, outKey, 32u, &slen, &trc);
        memset(&blob, 0, sizeof(blob));
        if (rc == 0 && slen == 32u) {
            if (status) {
                status->storageKeyReady = true;
                status->lastTpmRc = trc;
            }
            return true;
        }
        memset(outKey, 0, 32u);
        if (status) {
            status->lastTpmRc = trc;
            status->lastError = -EIO;
        }
        return false;
    }

    if (!ntid_tpm_get_random(client, outKey, 32u, &trc)) {
        if (status) {
            status->lastTpmRc = trc;
            status->lastError = -EIO;
        }
        return false;
    }
    int sealRc = seal_secret_pcr(client, (1u << 7), outKey, 32u, &blob, &trc);
    if (sealRc != 0) {
        memset(outKey, 0, 32u);
        if (status) {
            status->lastTpmRc = trc;
            status->lastError = sealRc;
        }
        return false;
    }
    bool wrote = write_blob_atomic(NTID_TPM_VAULT_PATH, blob);
    memset(&blob, 0, sizeof(blob));
    if (!wrote) {
        memset(outKey, 0, 32u);
        if (status) {
            status->lastTpmRc = trc;
            status->lastError = -EIO;
        }
        return false;
    }
    if (status) {
        status->storageKeyReady = true;
        status->storageKeyCreated = true;
        status->lastTpmRc = trc;
    }
    return true;
}
