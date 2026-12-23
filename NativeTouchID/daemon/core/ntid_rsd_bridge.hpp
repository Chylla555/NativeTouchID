//
// ntid_rsd_bridge.hpp
// NativeTouchID
//
// Copyright © 2026 Chylla555. All rights reserved.
//
// T2 RemoteServiceDiscovery / RemoteXPC bridge used by remoted and
// iBridgeDiscovery to discover the virtual iBridge and expose
// com.apple.eos.BiometricKit to biometrickitd.
//

#ifndef NTID_RSD_BRIDGE_HPP
#define NTID_RSD_BRIDGE_HPP

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

class NTIDRsdBridge;

/*
 * Locate the iBridge AppleUSBNCMData IOEthernetInterface in IORegistry and return
 * its BSD interface name (for example en5) and interface index.
 */
bool ntid_find_bridge_interface(char *outName, size_t outCap, unsigned int *outIndex);

/*
 * Bring the hidden iBridge NCM interface up and add/remove the T2 link-local
 * host + peer IPv6 addresses required by MultiverseSupport/remoted.
 */
bool ntid_configure_bridge_addresses(const char *bsdName, bool add);

/*
 * Start the background RemoteXPC RSD listener on:
 *   - [fe80::aede:48ff:fe33:4455%enX]:59602 (Multiverse -> iBridge2,16 handshake)
 *   - [fe80::aede:48ff:fe00:1122%enX]:58783 (NCM fallback)
 * The com.apple.eos.BiometricKit service advertises Port 59610, which is served
 * by NTIDBridgeResponder on the same NCM interface.
 */
NTIDRsdBridge *ntid_rsd_bridge_start(const char *bsdName,
                                     unsigned int ifIndex,
                                     uint64_t uniqueChipId,
                                     bool verbose);
void ntid_rsd_bridge_stop(NTIDRsdBridge *bridge);

#endif /* NTID_RSD_BRIDGE_HPP */
