//
// ntid_sensor_registry.cpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#include "ntid_sensor_registry.hpp"

#include <stdio.h>

#include "elan7001/ntid_sensor_elan7001.hpp"

NTIDSensorRegistry &NTIDSensorRegistry::shared() {
    static NTIDSensorRegistry instance;
    return instance;
}

NTIDSensorRegistry::NTIDSensorRegistry() { registerBuiltInDrivers(); }

void NTIDSensorRegistry::registerBuiltInDrivers() {
    registerDriver(NTIDElan7001Sensor::staticDescriptor(),
                   []() { return std::make_unique<NTIDElan7001Sensor>(); });
}

void NTIDSensorRegistry::registerDriver(const NTIDSensorDescriptor &desc, Factory factory) {
    if (!desc.id || !factory)
        return;
    entries_.push_back({desc, std::move(factory)});
}

std::unique_ptr<INTIDSensorDriver> NTIDSensorRegistry::createByID(const std::string &driverID) const {
    for (const Entry &entry : entries_) {
        if (driverID == entry.desc.id)
            return entry.factory();
    }
    return nullptr;
}

std::unique_ptr<INTIDSensorDriver> NTIDSensorRegistry::autoSelect(std::string *selectedInfoOut) const {
    for (const Entry &entry : entries_) {
        auto driver = entry.factory();
        std::string detail;
        if (driver && driver->probe(&detail)) {
            if (selectedInfoOut)
                *selectedInfoOut = std::string(entry.desc.id) + " (" + detail + ")";
            return driver;
        }
    }
    return nullptr;
}

std::string NTIDSensorRegistry::formatSensorList() const {
    std::string out;
    for (const Entry &entry : entries_) {
        auto drv = entry.factory();
        std::string detail;
        const bool present = drv && drv->probe(&detail);
        char line[360];
        snprintf(line,
                 sizeof(line),
                 "%-12s service=%s present=%d caps=0x%x (%s)%s%s\n",
                 entry.desc.id,
                 entry.desc.serviceClass ? entry.desc.serviceClass : "none",
                 present ? 1 : 0,
                 entry.desc.capabilities,
                 entry.desc.displayName,
                 detail.empty() ? "" : " - ",
                 detail.c_str());
        out += line;
    }
    return out;
}
