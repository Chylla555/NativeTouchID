//
// ntid_template_store.cpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#include "ntid_template_store.hpp"

#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uuid/uuid.h>

#include "ntid_cf_util.hpp"

static void ensureSecureDir(const char *path) {
    struct stat st {};
    if (stat(path, &st) != 0)
        mkdir(path, 0700);
    else
        chmod(path, 0700);
}

static BMUserProtectedConfigHalf defaultUserConfig() {
    BMUserProtectedConfigHalf cfg {};
    cfg.unlockEnabled = 1;
    cfg.identificationEnabled = 1;
    cfg.loginEnabled = 1;
    cfg.applePayEnabled = 1;
    return cfg;
}

static BMSystemProtectedConfigV2 defaultSystemConfig() {
    BMSystemProtectedConfigV2 cfg {};
    cfg.unlockTokenMaxLifetime = 172800U;
    cfg.biometryEnabled = 1;
    cfg.unlockEnabled = 1;
    cfg.identificationEnabled = 1;
    cfg.loginEnabled = 1;
    cfg.bioMatchLifespan = 172800;
    cfg.passcodeInputLifespan = 172800;
    return cfg;
}

static bool readWholeFile(const std::string &path, std::vector<uint8_t> &out) {
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0)
        return false;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 16 * 1024 * 1024) {
        ::close(fd);
        return false;
    }
    out.resize(static_cast<size_t>(st.st_size));
    size_t off = 0;
    while (off < out.size()) {
        ssize_t n = ::read(fd, out.data() + off, out.size() - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            ::close(fd);
            out.clear();
            return false;
        }
        if (n == 0)
            break;
        off += static_cast<size_t>(n);
    }
    ::close(fd);
    out.resize(off);
    return !out.empty();
}

static bool writeAll(int fd, const uint8_t *buf, size_t len) {
    size_t written = 0;
    while (written < len) {
        ssize_t n = ::write(fd, buf + written, len - written);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        written += static_cast<size_t>(n);
    }
    return true;
}

static bool writeFileAtomically0600(const std::string &finalPath, const uint8_t *buf, size_t len) {
    std::string tmpPath = finalPath + ".tmp";
    int fd = ::open(tmpPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return false;
    bool ok = writeAll(fd, buf, len) && (::fchmod(fd, 0600) == 0) && (::fsync(fd) == 0);
    if (::close(fd) != 0)
        ok = false;
    if (!ok || ::rename(tmpPath.c_str(), finalPath.c_str()) != 0) {
        ::unlink(tmpPath.c_str());
        return false;
    }
    return true;
}

static constexpr uint8_t kNtidTemplateMagic[4] {'N', 'T', 'V', '1'};
static constexpr size_t kNtidTemplateHeaderLen = 4u + 1u + 3u + 16u;
static constexpr size_t kNtidTemplateTagLen = 32u;

static void deriveTemplateMacKey(const uint8_t key[32], uint8_t outKey[32]) {
    static const uint8_t kLabel[] = "ntid-template-mac-v1";
    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    CC_SHA256_Update(&ctx, kLabel, static_cast<CC_LONG>(sizeof(kLabel) - 1u));
    CC_SHA256_Update(&ctx, key, 32u);
    CC_SHA256_Final(outKey, &ctx);
    memset(&ctx, 0, sizeof(ctx));
}

static void computeTemplateTag(const uint8_t key[32],
                               const uint8_t *headerAndCipher,
                               size_t len,
                               uint8_t outTag[32]) {
    uint8_t macKey[32] {};
    deriveTemplateMacKey(key, macKey);
    CCHmac(kCCHmacAlgSHA256, macKey, sizeof(macKey), headerAndCipher, len, outTag);
    memset(macKey, 0, sizeof(macKey));
}

static bool constantTimeEqual(const uint8_t *a, const uint8_t *b, size_t len) {
    uint8_t diff = 0;
    for (size_t i = 0; i < len; i++)
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    return diff == 0;
}

static bool encryptTemplateBlob(const uint8_t key[32],
                                const std::vector<uint8_t> &plain,
                                std::vector<uint8_t> &out) {
    if (!key || plain.empty())
        return false;
    uint8_t iv[kCCBlockSizeAES128] {};
    arc4random_buf(iv, sizeof(iv));
    std::vector<uint8_t> cipher(plain.size() + kCCBlockSizeAES128);
    size_t moved = 0;
    CCCryptorStatus st = CCCrypt(kCCEncrypt,
                                 kCCAlgorithmAES,
                                 kCCOptionPKCS7Padding,
                                 key,
                                 kCCKeySizeAES256,
                                 iv,
                                 plain.data(),
                                 plain.size(),
                                 cipher.data(),
                                 cipher.size(),
                                 &moved);
    if (st != kCCSuccess || moved == 0u)
        return false;
    out.clear();
    out.reserve(kNtidTemplateHeaderLen + moved + kNtidTemplateTagLen);
    out.insert(out.end(), kNtidTemplateMagic, kNtidTemplateMagic + sizeof(kNtidTemplateMagic));
    out.push_back(1u);
    out.push_back(0u);
    out.push_back(0u);
    out.push_back(0u);
    out.insert(out.end(), iv, iv + sizeof(iv));
    out.insert(out.end(), cipher.begin(), cipher.begin() + static_cast<ptrdiff_t>(moved));
    uint8_t tag[kNtidTemplateTagLen] {};
    computeTemplateTag(key, out.data(), out.size(), tag);
    out.insert(out.end(), tag, tag + sizeof(tag));
    return true;
}

static bool decryptTemplateBlob(const uint8_t key[32],
                                const std::vector<uint8_t> &raw,
                                std::vector<uint8_t> &out) {
    if (!key || raw.size() <= kNtidTemplateHeaderLen + kNtidTemplateTagLen)
        return false;
    if (memcmp(raw.data(), kNtidTemplateMagic, sizeof(kNtidTemplateMagic)) != 0 || raw[4] != 1u)
        return false;
    const size_t signedLen = raw.size() - kNtidTemplateTagLen;
    uint8_t expectedTag[kNtidTemplateTagLen] {};
    computeTemplateTag(key, raw.data(), signedLen, expectedTag);
    if (!constantTimeEqual(expectedTag, raw.data() + signedLen, sizeof(expectedTag)))
        return false;
    const uint8_t *iv = raw.data() + 8u;
    const uint8_t *cipher = raw.data() + kNtidTemplateHeaderLen;
    size_t cipherLen = signedLen - kNtidTemplateHeaderLen;
    std::vector<uint8_t> plain(cipherLen + kCCBlockSizeAES128);
    size_t moved = 0;
    CCCryptorStatus st = CCCrypt(kCCDecrypt,
                                 kCCAlgorithmAES,
                                 kCCOptionPKCS7Padding,
                                 key,
                                 kCCKeySizeAES256,
                                 iv,
                                 cipher,
                                 cipherLen,
                                 plain.data(),
                                 plain.size(),
                                 &moved);
    if (st != kCCSuccess)
        return false;
    out.assign(plain.begin(), plain.begin() + static_cast<ptrdiff_t>(moved));
    return true;
}

static bool parseUIDKey(const void *keyObj, uint32_t &uidOut) {
    std::string keyStr;
    if (!cfGetString(keyObj, keyStr) || keyStr.empty())
        return false;
    char *end = nullptr;
    unsigned long long v = strtoull(keyStr.c_str(), &end, 10);
    if (!end || *end != '\0')
        return false;
    uidOut = static_cast<uint32_t>(v);
    return true;
}

static bool cfCopyDataExact(CFTypeRef obj, void *dst, size_t expectedLen) {
    if (!obj || CFGetTypeID(obj) != CFDataGetTypeID())
        return false;
    auto data = static_cast<CFDataRef>(obj);
    if (static_cast<size_t>(CFDataGetLength(data)) != expectedLen)
        return false;
    memcpy(dst, CFDataGetBytePtr(data), expectedLen);
    return true;
}

static void applyCatacombEntry(const void *key, const void *val, void *ctx) {
    auto *map = static_cast<std::unordered_map<uint32_t, std::vector<uint8_t>> *>(ctx);
    uint32_t uid = 0;
    uint8_t raw[16] {};
    if (parseUIDKey(key, uid) && cfCopyDataExact(val, raw, sizeof(raw)))
        (*map)[uid] = std::vector<uint8_t>(raw, raw + sizeof(raw));
}

static void applyUserConfigEntry(const void *key, const void *val, void *ctx) {
    auto *map = static_cast<std::unordered_map<uint32_t, BMUserProtectedConfigHalf> *>(ctx);
    uint32_t uid = 0;
    BMUserProtectedConfigHalf cfg {};
    if (parseUIDKey(key, uid) && cfCopyDataExact(val, &cfg, sizeof(cfg)))
        (*map)[uid] = cfg;
}

struct IdentityLoadContext {
    std::unordered_map<uint32_t, std::vector<NTIDStoredIdentity>> *map {nullptr};
    const std::string *activeDriverID {nullptr};
    bool migratedLegacy {false};
};

static void applyIdentityUserEntry(const void *key, const void *val, void *ctx) {
    auto *loadCtx = static_cast<IdentityLoadContext *>(ctx);
    uint32_t uid = 0;
    if (!parseUIDKey(key, uid) || !val || CFGetTypeID(val) != CFArrayGetTypeID())
        return;

    auto arr = static_cast<CFArrayRef>(val);
    CFIndex count = CFArrayGetCount(arr);
    auto &vec = (*loadCtx->map)[uid];
    for (CFIndex i = 0; i < count; i++) {
        CFTypeRef elem = CFArrayGetValueAtIndex(arr, i);
        if (!elem || CFGetTypeID(elem) != CFDictionaryGetTypeID())
            continue;
        auto dict = static_cast<CFDictionaryRef>(elem);
        NTIDStoredIdentity rec {};
        rec.uid = uid;
        if (!cfCopyDataExact(CFDictionaryGetValue(dict, CFSTR("uuid")), rec.uuid, sizeof(rec.uuid)))
            continue;

        std::string drv;
        if (cfGetString(CFDictionaryGetValue(dict, CFSTR("driver")), drv) && !drv.empty()) {
            rec.driverID = std::move(drv);
        } else if (!loadCtx->activeDriverID->empty()) {
            rec.driverID = *loadCtx->activeDriverID;
            loadCtx->migratedLegacy = true;
        }
        vec.push_back(std::move(rec));
    }
}

NTIDTemplateStore::NTIDTemplateStore(std::string activeDriverID)
    : activeDriverID_(std::move(activeDriverID)), sysCfg_(defaultSystemConfig()) {
    uuid_generate(deviceUUID_);
    uuid_generate(groupUUID_);
}

bool NTIDTemplateStore::matchesActiveDriver(const NTIDStoredIdentity &rec) const {
    return activeDriverID_.empty() || rec.driverID == activeDriverID_;
}

NTIDTemplateStore::~NTIDTemplateStore() {
    memset(storageKey_, 0, sizeof(storageKey_));
}

std::string NTIDTemplateStore::uuidToString(const uint8_t uuid[16]) {
    char str[37] {};
    uuid_unparse_upper(uuid, str);
    return std::string(str);
}

bool NTIDTemplateStore::load() {
    identitiesByUID_.clear();
    catacombByUID_.clear();
    userCfgByUID_.clear();
    sysCfg_ = defaultSystemConfig();

    std::vector<uint8_t> rawFile;
    if (!readWholeFile(NTID_STATE_FILE_PATH, rawFile))
        return false;

    CFRef<CFPropertyListRef> plist = cfDecodePlist(rawFile.data(), rawFile.size());
    if (!plist || CFGetTypeID(plist.get()) != CFDictionaryGetTypeID())
        return false;

    auto dict = static_cast<CFDictionaryRef>(plist.get());
    (void)cfCopyDataExact(CFDictionaryGetValue(dict, CFSTR("deviceUUID")), deviceUUID_, sizeof(deviceUUID_));
    (void)cfCopyDataExact(CFDictionaryGetValue(dict, CFSTR("groupUUID")), groupUUID_, sizeof(groupUUID_));
    (void)cfCopyDataExact(CFDictionaryGetValue(dict, CFSTR("systemConfig")), &sysCfg_, sizeof(sysCfg_));

    CFTypeRef cats = CFDictionaryGetValue(dict, CFSTR("catacombs"));
    if (cats && CFGetTypeID(cats) == CFDictionaryGetTypeID())
        CFDictionaryApplyFunction(static_cast<CFDictionaryRef>(cats), applyCatacombEntry, &catacombByUID_);

    CFTypeRef cfgs = CFDictionaryGetValue(dict, CFSTR("userConfigs"));
    if (cfgs && CFGetTypeID(cfgs) == CFDictionaryGetTypeID())
        CFDictionaryApplyFunction(static_cast<CFDictionaryRef>(cfgs), applyUserConfigEntry, &userCfgByUID_);

    IdentityLoadContext idCtx {&identitiesByUID_, &activeDriverID_, false};
    CFTypeRef ids = CFDictionaryGetValue(dict, CFSTR("identities"));
    if (ids && CFGetTypeID(ids) == CFDictionaryGetTypeID())
        CFDictionaryApplyFunction(static_cast<CFDictionaryRef>(ids), applyIdentityUserEntry, &idCtx);

    loadTemplatesFromDisk();
    if (idCtx.migratedLegacy)
        (void)saveMetadata();
    return true;
}

static std::string templatePathForUUID(const uint8_t uuid[16]) {
    return std::string(NTID_TEMPLATES_DIR_PATH) + "/" + NTIDTemplateStore::uuidToString(uuid) + ".vtm";
}

void NTIDTemplateStore::setStorageKey(const uint8_t key[32], bool valid) {
    if (valid && key) {
        memcpy(storageKey_, key, sizeof(storageKey_));
        storageKeyValid_ = true;
    } else {
        memset(storageKey_, 0, sizeof(storageKey_));
        storageKeyValid_ = false;
    }
}

bool NTIDTemplateStore::readTemplateBlobForUUID(const uint8_t uuid[16],
                                                 std::vector<uint8_t> &templateBlob,
                                                 bool &wasEncrypted) const {
    wasEncrypted = false;
    std::vector<uint8_t> raw;
    if (!readWholeFile(templatePathForUUID(uuid), raw))
        return false;
    if (raw.size() >= sizeof(kNtidTemplateMagic) &&
        memcmp(raw.data(), kNtidTemplateMagic, sizeof(kNtidTemplateMagic)) == 0) {
        wasEncrypted = true;
        if (!storageKeyValid_)
            return false;
        return decryptTemplateBlob(storageKey_, raw, templateBlob);
    }
    templateBlob = std::move(raw);
    return true;
}

void NTIDTemplateStore::loadTemplatesFromDisk() {
    for (auto &kv : identitiesByUID_) {
        for (NTIDStoredIdentity &rec : kv.second) {
            if (!matchesActiveDriver(rec))
                continue;
            bool wasEncrypted = false;
            if (readTemplateBlobForUUID(rec.uuid, rec.templateBlob, wasEncrypted)) {
                if (storageKeyValid_ && !wasEncrypted && !rec.templateBlob.empty())
                    (void)persistTemplateBlobForUUID(rec.uuid, rec.templateBlob);
            }
        }
    }
}

bool NTIDTemplateStore::saveMetadata() {
    ensureSecureDir(NTID_STATE_DIR_PATH);
    ensureSecureDir(NTID_TEMPLATES_DIR_PATH);

    CFRef<CFMutableDictionaryRef> idsDict = cfMutableDict();
    CFRef<CFMutableDictionaryRef> catsDict = cfMutableDict();
    CFRef<CFMutableDictionaryRef> cfgsDict = cfMutableDict();
    CFRef<CFMutableDictionaryRef> root = cfMutableDict(6);
    if (!idsDict || !catsDict || !cfgsDict || !root)
        return false;

    for (const auto &kv : identitiesByUID_) {
        if (kv.second.empty())
            continue;
        CFRef<CFMutableArrayRef> arr = cfMutableArray(static_cast<CFIndex>(kv.second.size()));
        if (!arr)
            return false;
        for (const NTIDStoredIdentity &rec : kv.second) {
            CFRef<CFMutableDictionaryRef> entry = cfMutableDict(2);
            CFRef<CFDataRef> uuidData = cfData(rec.uuid, sizeof(rec.uuid));
            if (!entry || !uuidData)
                return false;
            CFDictionarySetValue(entry.get(), CFSTR("uuid"), uuidData.get());
            if (!rec.driverID.empty()) {
                CFRef<CFStringRef> drvStr = cfString(rec.driverID);
                if (!drvStr)
                    return false;
                CFDictionarySetValue(entry.get(), CFSTR("driver"), drvStr.get());
            }
            CFArrayAppendValue(arr.get(), entry.get());
        }
        CFRef<CFStringRef> uidKey = cfString(std::to_string(kv.first));
        if (!uidKey)
            return false;
        CFDictionarySetValue(idsDict.get(), uidKey.get(), arr.get());
    }

    for (const auto &kv : catacombByUID_) {
        if (kv.second.size() != 16)
            continue;
        CFRef<CFStringRef> uidKey = cfString(std::to_string(kv.first));
        CFRef<CFDataRef> val = cfData(kv.second.data(), 16);
        if (!uidKey || !val)
            return false;
        CFDictionarySetValue(catsDict.get(), uidKey.get(), val.get());
    }

    for (const auto &kv : userCfgByUID_) {
        CFRef<CFStringRef> uidKey = cfString(std::to_string(kv.first));
        CFRef<CFDataRef> val = cfData(&kv.second, sizeof(kv.second));
        if (!uidKey || !val)
            return false;
        CFDictionarySetValue(cfgsDict.get(), uidKey.get(), val.get());
    }

    CFRef<CFDataRef> devData = cfData(deviceUUID_, sizeof(deviceUUID_));
    CFRef<CFDataRef> grpData = cfData(groupUUID_, sizeof(groupUUID_));
    CFRef<CFDataRef> sysData = cfData(&sysCfg_, sizeof(sysCfg_));
    if (!devData || !grpData || !sysData)
        return false;

    CFDictionarySetValue(root.get(), CFSTR("deviceUUID"), devData.get());
    CFDictionarySetValue(root.get(), CFSTR("groupUUID"), grpData.get());
    CFDictionarySetValue(root.get(), CFSTR("identities"), idsDict.get());
    CFDictionarySetValue(root.get(), CFSTR("catacombs"), catsDict.get());
    CFDictionarySetValue(root.get(), CFSTR("userConfigs"), cfgsDict.get());
    CFDictionarySetValue(root.get(), CFSTR("systemConfig"), sysData.get());

    std::vector<uint8_t> encoded;
    if (!cfEncodeBinaryPlist(root.get(), encoded))
        return false;
    return writeFileAtomically0600(NTID_STATE_FILE_PATH, encoded.data(), encoded.size());
}

bool NTIDTemplateStore::persistTemplateBlobForUUID(const uint8_t uuid[16], const std::vector<uint8_t> &templateBlob) {
    ensureSecureDir(NTID_STATE_DIR_PATH);
    ensureSecureDir(NTID_TEMPLATES_DIR_PATH);
    if (storageKeyValid_ && !templateBlob.empty()) {
        std::vector<uint8_t> encrypted;
        if (!encryptTemplateBlob(storageKey_, templateBlob, encrypted))
            return false;
        return writeFileAtomically0600(templatePathForUUID(uuid), encrypted.data(), encrypted.size());
    }
    return writeFileAtomically0600(templatePathForUUID(uuid), templateBlob.data(), templateBlob.size());
}

void NTIDTemplateStore::deleteTemplateFile(const uint8_t uuid[16]) { unlink(templatePathForUUID(uuid).c_str()); }

void NTIDTemplateStore::getCatacombUUID(uint32_t uid, uint8_t outUuid[16]) {
    auto it = catacombByUID_.find(uid);
    if (it == catacombByUID_.end() || it->second.size() != 16) {
        uint8_t raw[16];
        uuid_generate(raw);
        catacombByUID_[uid] = std::vector<uint8_t>(raw, raw + 16);
        saveMetadata();
        memcpy(outUuid, raw, 16);
        return;
    }
    memcpy(outUuid, it->second.data(), 16);
}

void NTIDTemplateStore::computeCatacombHash(uint32_t uid, uint8_t outHash[32]) {
    uint8_t catUuid[16];
    getCatacombUUID(uid, catUuid);

    CC_SHA256_CTX ctx;
    CC_SHA256_Init(&ctx);
    CC_SHA256_Update(&ctx, catUuid, 16);
    auto it = identitiesByUID_.find(uid);
    if (it != identitiesByUID_.end()) {
        for (const NTIDStoredIdentity &rec : it->second) {
            if (matchesActiveDriver(rec))
                CC_SHA256_Update(&ctx, rec.uuid, 16);
        }
    }
    CC_SHA256_Final(outHash, &ctx);
}

BMUserProtectedConfigHalf NTIDTemplateStore::userConfig(uint32_t uid) {
    auto it = userCfgByUID_.find(uid);
    if (it == userCfgByUID_.end())
        return defaultUserConfig();
    return it->second;
}

void NTIDTemplateStore::setUserConfig(uint32_t uid, const BMUserProtectedConfigHalf &cfg) {
    userCfgByUID_[uid] = cfg;
    saveMetadata();
}

void NTIDTemplateStore::setSystemConfig(const BMSystemProtectedConfigV2 &cfg) {
    sysCfg_ = cfg;
    saveMetadata();
}

std::vector<NTIDStoredIdentity *> NTIDTemplateStore::identitiesForUID(uint32_t uid) {
    std::vector<NTIDStoredIdentity *> out;
    auto it = identitiesByUID_.find(uid);
    if (it != identitiesByUID_.end()) {
        for (NTIDStoredIdentity &rec : it->second) {
            if (matchesActiveDriver(rec))
                out.push_back(&rec);
        }
    }
    return out;
}

std::vector<uint32_t> NTIDTemplateStore::enrolledUserIDs() const {
    std::vector<uint32_t> out;
    out.reserve(identitiesByUID_.size());
    for (const auto &kv : identitiesByUID_) {
        for (const NTIDStoredIdentity &rec : kv.second) {
            if (matchesActiveDriver(rec)) {
                out.push_back(kv.first);
                break;
            }
        }
    }
    return out;
}

NTIDStoredIdentity *NTIDTemplateStore::findIdentity(uint32_t uid, const uint8_t uuid[16]) {
    auto it = identitiesByUID_.find(uid);
    if (it == identitiesByUID_.end())
        return nullptr;
    for (NTIDStoredIdentity &rec : it->second) {
        if (matchesActiveDriver(rec) && memcmp(rec.uuid, uuid, 16) == 0)
            return &rec;
    }
    return nullptr;
}

std::vector<NTIDIdentityBlob> NTIDTemplateStore::identityBlobsForMatch(uint32_t uid) const {
    std::vector<NTIDIdentityBlob> out;
    auto appendVec = [this, &out](const std::vector<NTIDStoredIdentity> &vec) {
        for (const NTIDStoredIdentity &rec : vec) {
            if (!matchesActiveDriver(rec))
                continue;
            NTIDIdentityBlob entry {};
            entry.uid = rec.uid;
            memcpy(entry.uuid, rec.uuid, 16);
            entry.data = rec.templateBlob;
            out.push_back(std::move(entry));
        }
    };

    if (uid == 0xFFFFFFFFU) {
        for (const auto &kv : identitiesByUID_)
            appendVec(kv.second);
    } else {
        auto it = identitiesByUID_.find(uid);
        if (it != identitiesByUID_.end())
            appendVec(it->second);
    }
    return out;
}

size_t NTIDTemplateStore::identityCountForUID(uint32_t uid) const {
    auto it = identitiesByUID_.find(uid);
    if (it == identitiesByUID_.end())
        return 0;
    size_t count = 0;
    for (const NTIDStoredIdentity &rec : it->second) {
        if (matchesActiveDriver(rec))
            count++;
    }
    return count;
}

bool NTIDTemplateStore::addIdentity(uint32_t uid, const uint8_t uuid[16], const std::vector<uint8_t> &templateBlob) {
    if (!templateBlob.empty() && !persistTemplateBlobForUUID(uuid, templateBlob))
        return false;
    NTIDStoredIdentity rec {};
    rec.uid = uid;
    memcpy(rec.uuid, uuid, 16);
    rec.driverID = activeDriverID_;
    rec.templateBlob = templateBlob;
    identitiesByUID_[uid].push_back(std::move(rec));
    uint8_t tmpCat[16];
    getCatacombUUID(uid, tmpCat);
    return saveMetadata();
}

bool NTIDTemplateStore::updateIdentityBlob(uint32_t uid,
                                           const uint8_t uuid[16],
                                           const std::vector<uint8_t> &templateBlob) {
    NTIDStoredIdentity *rec = findIdentity(uid, uuid);
    if (!rec)
        return false;
    if (!templateBlob.empty() && !persistTemplateBlobForUUID(uuid, templateBlob))
        return false;
    rec->templateBlob = templateBlob;
    return true;
}

bool NTIDTemplateStore::removeIdentity(uint32_t uid, const uint8_t uuid[16]) {
    auto it = identitiesByUID_.find(uid);
    if (it == identitiesByUID_.end())
        return false;
    auto &vec = it->second;
    for (size_t i = 0; i < vec.size(); i++) {
        if (matchesActiveDriver(vec[i]) && memcmp(vec[i].uuid, uuid, 16) == 0) {
            deleteTemplateFile(uuid);
            vec.erase(vec.begin() + static_cast<ptrdiff_t>(i));
            if (vec.empty())
                identitiesByUID_.erase(it);
            saveMetadata();
            return true;
        }
    }
    return false;
}

void NTIDTemplateStore::removeUser(uint32_t uid) {
    auto it = identitiesByUID_.find(uid);
    if (it == identitiesByUID_.end())
        return;

    auto &vec = it->second;
    std::vector<NTIDStoredIdentity> kept;
    kept.reserve(vec.size());
    bool removedAny = false;
    for (NTIDStoredIdentity &rec : vec) {
        if (matchesActiveDriver(rec)) {
            deleteTemplateFile(rec.uuid);
            removedAny = true;
        } else {
            kept.push_back(std::move(rec));
        }
    }
    if (removedAny) {
        if (kept.empty())
            identitiesByUID_.erase(it);
        else
            vec = std::move(kept);
        saveMetadata();
    }
}

void NTIDTemplateStore::clearAll() {
    bool changed = false;
    for (auto it = identitiesByUID_.begin(); it != identitiesByUID_.end();) {
        auto &vec = it->second;
        std::vector<NTIDStoredIdentity> kept;
        for (NTIDStoredIdentity &rec : vec) {
            if (matchesActiveDriver(rec)) {
                deleteTemplateFile(rec.uuid);
                changed = true;
            } else {
                kept.push_back(std::move(rec));
            }
        }
        if (kept.empty())
            it = identitiesByUID_.erase(it);
        else {
            vec = std::move(kept);
            ++it;
        }
    }
    if (changed)
        saveMetadata();
}

std::string NTIDTemplateStore::formatIdentityList() const {
    std::string out;
    for (const auto &kv : identitiesByUID_) {
        size_t idx = 0;
        for (const NTIDStoredIdentity &rec : kv.second) {
            if (!matchesActiveDriver(rec))
                continue;
            char line[200];
            snprintf(line,
                     sizeof(line),
                     "uid=%u [%zu] %s driver=%s blob=%zuB\n",
                     kv.first,
                     idx++,
                     uuidToString(rec.uuid).c_str(),
                     rec.driverID.empty() ? "unknown" : rec.driverID.c_str(),
                     rec.templateBlob.size());
            out += line;
        }
    }
    return out.empty() ? "(no identities)\n" : out;
}
