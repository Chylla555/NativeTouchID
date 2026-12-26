//
// ntid_spi_iokit.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//

#ifndef NTID_SPI_IOKIT_HPP
#define NTID_SPI_IOKIT_HPP

#include <IOKit/IOKitLib.h>
#include <stdint.h>
#include <string>

#include "NativeTouchIDSpiShared.h"

class NTIDSpiIokit {
public:
    NTIDSpiIokit() = default;
    ~NTIDSpiIokit();

    NTIDSpiIokit(const NTIDSpiIokit &) = delete;
    NTIDSpiIokit &operator=(const NTIDSpiIokit &) = delete;

    static bool servicePresent(std::string *detailOut = nullptr);

    bool open(std::string *errorOut = nullptr, bool readOnly = false);
    void close();
    bool isOpen() const { return connect_ != IO_OBJECT_NULL && (readOnly_ || shared_ != nullptr); }

    bool getInfo(NtidSpiInfo &infoOut, std::string *errorOut = nullptr);
    static bool formatInfo(const NtidSpiInfo &info, std::string &out);
    bool reset(bool activeHigh, uint32_t pulseMs, uint32_t settleMs = 0, std::string *errorOut = nullptr);
    bool transfer(const uint8_t *tx,
                  uint32_t txLength,
                  uint8_t *rx,
                  uint32_t rxLength,
                  uint32_t speedHz = 0,
                  std::string *errorOut = nullptr);

private:
    io_connect_t connect_ {IO_OBJECT_NULL};
    uint8_t *shared_ {nullptr};
    mach_vm_size_t sharedSize_ {0};
    bool readOnly_ {false};
};

#endif
