//
// ntid_template_store.hpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef NTID_TEMPLATE_STORE_HPP
#define NTID_TEMPLATE_STORE_HPP

#include <stdint.h>
#include <string>
#include <unordered_map>
#include <vector>

#include "bm_wire.h"
#include "../sensors/ntid_sensor.hpp"

#define NTID_STATE_DIR_PATH "/var/db/NativeTouchID"
#define NTID_STATE_FILE_PATH "/var/db/NativeTouchID/state.plist"
#define NTID_TEMPLATES_DIR_PATH "/var/db/NativeTouchID/templates"

struct NTIDStoredIdentity {
    uint32_t uid {0};
    uint8_t uuid[16] {};
    std::string driverID;
    std::vector<uint8_t> templateBlob;
};

class NTIDTemplateStore {
public:
    explicit NTIDTemplateStore(std::string activeDriverID = {});
    ~NTIDTemplateStore();

    bool load();
    bool saveMetadata();
    void setStorageKey(const uint8_t key[32], bool valid);
    bool storageKeyValid() const { return storageKeyValid_; }

    const uint8_t *deviceUUID() const { return deviceUUID_; }
    const uint8_t *groupUUID() const { return groupUUID_; }

    void getCatacombUUID(uint32_t uid, uint8_t outUuid[16]);
    void computeCatacombHash(uint32_t uid, uint8_t outHash[32]);

    BMUserProtectedConfigHalf userConfig(uint32_t uid);
    void setUserConfig(uint32_t uid, const BMUserProtectedConfigHalf &cfg);
    BMSystemProtectedConfigV2 systemConfig() const { return sysCfg_; }
    void setSystemConfig(const BMSystemProtectedConfigV2 &cfg);

    std::vector<NTIDStoredIdentity *> identitiesForUID(uint32_t uid);
    std::vector<uint32_t> enrolledUserIDs() const;
    NTIDStoredIdentity *findIdentity(uint32_t uid, const uint8_t uuid[16]);
    std::vector<NTIDIdentityBlob> identityBlobsForMatch(uint32_t uid) const;
    size_t identityCountForUID(uint32_t uid) const;

    bool addIdentity(uint32_t uid, const uint8_t uuid[16], const std::vector<uint8_t> &templateBlob);
    bool updateIdentityBlob(uint32_t uid, const uint8_t uuid[16], const std::vector<uint8_t> &templateBlob);
    bool removeIdentity(uint32_t uid, const uint8_t uuid[16]);
    void removeUser(uint32_t uid);
    void clearAll();

    std::string formatIdentityList() const;

    static std::string uuidToString(const uint8_t uuid[16]);

private:
    bool matchesActiveDriver(const NTIDStoredIdentity &rec) const;
    void loadTemplatesFromDisk();
    bool persistTemplateBlobForUUID(const uint8_t uuid[16], const std::vector<uint8_t> &templateBlob);
    bool readTemplateBlobForUUID(const uint8_t uuid[16], std::vector<uint8_t> &templateBlob, bool &wasEncrypted) const;
    void deleteTemplateFile(const uint8_t uuid[16]);

    std::string activeDriverID_;
    uint8_t storageKey_[32] {};
    bool storageKeyValid_ {false};
    uint8_t deviceUUID_[16] {};
    uint8_t groupUUID_[16] {};
    std::unordered_map<uint32_t, std::vector<NTIDStoredIdentity>> identitiesByUID_;
    std::unordered_map<uint32_t, std::vector<uint8_t>> catacombByUID_;
    std::unordered_map<uint32_t, BMUserProtectedConfigHalf> userCfgByUID_;
    BMSystemProtectedConfigV2 sysCfg_ {};
};

#endif
