//
// ntid_power_monitor.hpp
// NativeTouchID
//
// Copyright © 2026 lzhoang2801. All rights reserved.
//

#ifndef NTID_POWER_MONITOR_HPP
#define NTID_POWER_MONITOR_HPP

#include <IOKit/IOKitLib.h>
#include <dispatch/dispatch.h>
#include <functional>

class NTIDPowerMonitor {
public:
    NTIDPowerMonitor() = default;
    ~NTIDPowerMonitor();

    NTIDPowerMonitor(const NTIDPowerMonitor &) = delete;
    NTIDPowerMonitor &operator=(const NTIDPowerMonitor &) = delete;

    bool start(std::function<void()> onWillSleep, std::function<void()> onHasPoweredOn);
    void stop();

private:
    static void powerCallback(void *refCon, io_service_t service, natural_t messageType, void *messageArgument);

    io_connect_t rootPort_ {IO_OBJECT_NULL};
    IONotificationPortRef notifyPort_ {nullptr};
    io_object_t notifier_ {IO_OBJECT_NULL};
    dispatch_queue_t queue_ {nullptr};
    std::function<void()> onWillSleep_;
    std::function<void()> onHasPoweredOn_;
};

#endif
