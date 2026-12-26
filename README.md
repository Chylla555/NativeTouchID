# NativeTouchID

A [Lilu](https://github.com/acidanthera/Lilu) plugin providing native macOS Touch ID support for third-party fingerprint sensors on macOS, with a host daemon for the ELAN7001 (`eFSA80SC`) fingerprint sensor over Intel LPSS SPI.

> [!WARNING]
> Unlike Apple's Touch ID, NativeTouchID runs fingerprint matching and stores templates on the host under `/var/db/NativeTouchID` (`root`, `0700`/`0600`) without a hardware Secure Enclave, so it cannot protect against a compromised `root` account or unencrypted offline disk access. Enabling **FileVault** is strongly recommended.
>
> The T2 / iBridge and class-9 keybag paths are host-side spoofs; no physical Apple T2 chip or Secure Enclave is used. Lock-screen Touch ID unlock works after the initial password login.
>
> This project is provided as-is for convenience and interoperability. Use it at your own risk, and do not rely on it for high-security environments.

#### Screenshots

![Touch ID Setup-1](Assets/Setup-1.png) ![Touch ID Setup-2](Assets/Setup-2.png) ![Touch ID Settings, sudo Prompt, and Sensor Status](Assets/overview.png)

| Add Fingerprint | Passwords | Passkey |
| :---: | :---: | :---: |
| ![Add Fingerprint](Assets/add-fingerprint.png) | ![Unlock Passwords with Touch ID](Assets/passwords.png) | ![Microsoft Edge Passkey](Assets/passkey.png) |

#### Compatibility

NativeTouchID is compatible with macOS Ventura 13 up to macOS Tahoe 26.

Supported fingerprint sensors:

| Driver | Sensor | Interface | Notes |
|---|---|---|---|
| `elan7001` | ELAN `ELAN7001` / `eFSA80SC` (80×80 press-mode) | Intel LPSS SPI (`NativeTouchIDSPI`) | Match-on-Host (SIGFM) |

#### Boot Arguments
- `-ntidoff` to disable NativeTouchID
- `-ntiddbg` to enable debug logging (Debug builds)
- `-ntidbeta` to enable loading on unsupported macOS versions

#### Build

Requirements: macOS with Xcode installed, `x86_64` target.

```sh
./Tools/build.sh          # Release
./Tools/build.sh debug    # Debug
```

The build produces:

- `build/<Config>/NativeTouchID/NativeTouchID.kext`
- `build/<Config>/ntidd/ntidd`
- `build/<Config>/ntidctl/ntidctl`
- `build/<Config>/sigfm/libsigfm.a`

Verify the software matcher pipeline without hardware:

```sh
./build/Release/ntidd/ntidd --sensor elan7001 --tool self-test
```

#### Installation

1. Add `NativeTouchID.kext` to OpenCore `Kernel -> Add` **after** `Lilu.kext`, then reboot.
2. Install the matching daemon **after** rebooting:
   ```sh
   ./Tools/install_daemon.sh
   ```
   Pass `--debug` to log daemon output to `/var/log/ntidd.log`. The SPI user-client ABI is versioned, so a daemon built against a different kext ABI fails its SPI version check and cannot open the sensor.

   Confirm the services are present:
   ```sh
   ioreg -l -w0 -r -c NativeTouchIDSPI
   ioreg -l -w0 -r -c NativeTouchID
   ```
3. Add your fingerprints in **System Settings -> Touch ID & Password**.
4. Optionally enable Touch ID for `sudo`:
   ```sh
   ./Tools/enable_sudo_touchid.sh
   ```
   Manual equivalent:
   ```sh
   sed "s/^#auth/auth/" /etc/pam.d/sudo_local.template | sudo tee /etc/pam.d/sudo_local
   ```
   Test with `sudo -k && sudo -v` so cached `sudo` credentials are cleared first.
5. Check daemon and sensor status:
   ```sh
   sudo ntidctl status
   sudo ntidctl sensors
   sudo ntidctl list
   ```

To uninstall, run `./Tools/uninstall_daemon.sh` (add `--purge` to also delete saved fingerprints and `/var/log/ntidd.log`). This does not remove `NativeTouchID.kext` from OpenCore.

#### Daemon Scripts

- `Tools/install_daemon.sh [--debug]` installs `/usr/local/libexec/ntidd`, `/usr/local/bin/ntidctl`, and `/Library/LaunchDaemons/com.lzhoang2801.ntidd.plist`, then starts the launchd service. `--debug` adds `--verbose` and redirects output to `/var/log/ntidd.log`.
- `Tools/enable_sudo_touchid.sh [--enable|--disable|--status]` manages the `pam_tid.so` entry in `/etc/pam.d/sudo_local`.
- `Tools/uninstall_daemon.sh [--purge]` stops and unregisters the service and removes the daemon files. Fingerprint templates and logs are preserved unless `--purge` is passed.

#### Windows Hello PSK Helper

`Tools/decrypt_psk.bat` is included in release packages for Windows Hello dual-boot setups that supply a DPAPI-sealed PSK blob (`<sensor>.dpapi`). It is not required by the ELAN7001 sensor.

1. Copy the exported `<sensor>.dpapi` file and `decrypt_psk.bat` to the Windows installation that configured Windows Hello.
2. Run `decrypt_psk.bat` as Administrator. It requests elevation if needed, decrypts each `.dpapi` blob in the same folder, and writes the matching `.psk` file as 64 hexadecimal characters.
3. Copy the generated `.psk` file back to the macOS installer folder.

The batch file uses only built-in Windows PowerShell, DPAPI, and Task Scheduler components; it creates a temporary restricted work directory under `%ProgramData%` and removes the scheduled task and temporary files afterward.

#### Diagnostics

If the sensor is not detected or enrollment fails, collect macOS-side diagnostics:

```sh
./Tools/collect_logs.sh
sudo ./Tools/collect_logs.sh --out ~/path/to/logs
```
The SPI transfer path reports stage, FIFO progress, `SSSR`/`SSCR0`/`SSCR1`, and PCI command/PMCSR state on failure. `NativeTouchIDSPI` opens its `IOPCIDevice` provider before writing config space, forces PCI PMCSR to D0 for LPSS controllers left in D3 by firmware, then enables memory decode. It exposes the BAR address, PCI config/PMCSR diagnostics, clock, LPSS capabilities, last transfer trace, and ACPI GPIO reset metadata through `NtidSpiInfo`; `ntidd --probe-only --sensor elan7001` uses a privileged read-only info client so it can print that snapshot even while `ntidd` holds the exclusive SPI data path. When the fingerprint ACPI device exposes a reset `GpioIo` resource, the kext parses `_CRS`, resolves the GPIO pad through `GPCL`, and pulses the reset line through the platform GPIO AML methods before sensor initialization.

#### Driver Notes

- **T2 coprocessor spoof:** after the daemon publishes the iBridge bridge, the kext installs a live `/efi/platform` property shim returning `apple-coprocessor-version = 0x20000` without modifying the physical device tree during early boot. The kext exposes the Apple T2 iBridge USB/NCM hierarchy (`Apple T2 Controller` with `AppleUSBCDCCompositeDevice`, `NCM Control`/`AppleUSBNCMControl`, and `NCM Data`/`AppleUSBNCMData`); the virtual NCM controller (`NativeTouchIDNCM`, MAC `ac:de:48:00:11:22`) advertises the original T2 identity (`idVendor 0x05ac`, `idProduct 0x8233`, `USBPortType 2`, 100 Mbps NCM medium and packet filters). `ntidd` finds the `AppleUSBNCMData` interface by its stock `IOModel=iBridge` registry signature and serves the RemoteXPC/RSD handshake (`iBridge2,16`, bridgeOS `24P6010`) on the NCM link so `remoted` discovers it and `biometrickitd` connects to the BridgeXPC endpoint on port `59610`. The daemon nudges `remoted`/`biometrickitd` once after publishing and refreshes `coreauthd` so `BiometryType` updates. BridgeXPC/EOS advertises `getBridgeVersion = 2` and bridgeOS `24P6010`. The macOS-assigned NCM BSD interface name (for example `en2`) is discovered dynamically and is not hardcoded.
- **Lock-screen verification:** the T2 spoof has no SEP endpoint, so `LAVerifySEP` validates the `coreauthd` ref key through AppleKeyStore's software class-9 key. Stock AppleKeyStore masks class-9 while the user keybag is locked; the kext keeps the class-9 lock mask enabled in software mode so native `verifySEP` signing can complete while locked. This is a host-side spoof and does not provide Secure Enclave security.
- **Sensor initialization:** optional ACPI GPIO hardware reset when available, software reset, 80×80 eFSA80SC identification, two-page HV calibration, background capture.
- **Press capture:** finger-down/up detection with debounce, 120 ms settle, up to 3 captures gated on local ridge quality, 90° rotation, background subtraction, percentile normalization, and 7-tap Gaussian smoothing.
- **Matching:** SIGFM with a minimum of 25 keypoints and threshold 40; optional aligned NCC fallback at 0.55; up to 16 stored samples per enrolled identity.
- **Enrollment:** 8 accepted samples per finger; extend-enroll and adaptive updates append samples up to the 16-sample cap.
- **Daemon options:** `--opt ncc-fallback=0` disables the aligned NCC fallback.

#### Layout

- `NativeTouchID/kext` – `NativeTouchID.kext`: T2 ACM/EOS bridge core, virtual iBridge NCM controller, and `NativeTouchIDSPI` / `NtidSpiUserClient`
- `NativeTouchID/daemon` – `ntidd` (BridgeXPC responder, template store, ELAN7001 SPI sensor driver, SIGFM matcher) and `ntidctl`
- `Dependencies/sigfm` – SIGFM matcher source (LGPL-2.1-or-later, see `COPYING`)
- `Dependencies/opencv` – minimal x86_64 static OpenCV 4.10.0 (`core`, `imgproc`, `features2d`, `flann`)
- `Tools` – build, install, uninstall, sudo Touch ID setup, diagnostic collection, and Windows Hello PSK helper scripts

#### Credits
- [Apple](https://www.apple.com) for macOS
- [lzhoang2801](https://github.com/lzhoang2801) / [NativeTouchID](https://github.com/lzhoang2801/NativeTouchID)
- [vit9696](https://github.com/vit9696) / [Lilu](https://github.com/acidanthera/Lilu)
- SIGFM authors (Matthieu Charette, Natasha England-Elbro, Timur Mangliev) and libfprint
- ELAN SPI protocol reference from the Linux ELAN SPI driver (Matthew Mirvish) and libfprint-sigfm
- OpenCV 4.10.0
