# xiaomi-remote-filter

[![CI](https://github.com/mehdy76/xiaomi-remote-filter/actions/workflows/ci.yml/badge.svg)](https://github.com/mehdy76/xiaomi-remote-filter/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

A small user-mode driver (UMDF 2) that makes every button of the Xiaomi Bluetooth LE
remote `2717:32B2` readable on Windows 11, by any program, without an administrator.

The beta also gives access to its [microphone](#read-the-microphone-beta).

> **This is for developers.** The filter makes the buttons readable, but gives them no
> action: without a program that reads them, the remote does nothing in Windows.

## The problem

Paired with Windows, this remote looks broken: 3 of its 11 buttons give a wrong key, and
the other 8 give nothing.

The remote declares its key codes as a range that starts at `0x28`, both for the values and
for the keys. Windows ignores where the values start, and counts from 1: every code is
shifted by `0x27`.

| Button | Code sent | Code seen by Windows | Result |
|---|---|---|---|
| OK | `28` | `4F` | Right arrow |
| Home | `4A` | `71` | F22 |
| Microphone | `3E` | `65` | Menu |
| The 8 others | | | No key |

Windows also keeps the raw reports of keyboards to itself, so a program cannot correct this.

## The solution

The filter sits above `HidOverGatt`, Microsoft's driver for these devices, and changes four
bytes of the HID descriptor: the remote becomes a *consumer control* instead of a
*keyboard*. Windows shares the raw reports of consumer controls with every program.

```text
hidclass / mshidumdf        Windows
xiaomi-remote-filter        05 01 09 06 (keyboard) -> 05 0C 09 01 (consumer control)
HidOverGatt                 Windows
Bluetooth LE
```

A remote whose descriptor is not exactly the expected one is left as it is. The code is in
[driver/filter.c](driver/filter.c), and what concerns the microphone in
[driver/microphone.c](driver/microphone.c).

## Install

Needs Windows 11 x64. Secure Boot stays on, and test mode is not needed.

1. Download the archive of a release and extract it:
   - the [latest stable release](https://github.com/mehdy76/xiaomi-remote-filter/releases/latest), for the buttons only;
   - or a [beta](https://github.com/mehdy76/xiaomi-remote-filter/releases), for the microphone too. Betas have an odd second number, such as 1.1.0.
2. Read [Security](#security): the installation adds a certificate to this PC.
3. In PowerShell **as an administrator**, from the extracted folder:

```powershell
powershell -ExecutionPolicy Bypass -File .\install.ps1
```

To remove the filter and its certificate, and get the driver of Windows back:

```powershell
powershell -ExecutionPolicy Bypass -File .\uninstall.ps1
```

To update, uninstall, then install the new version.

## Read the buttons

Use [Raw Input](https://learn.microsoft.com/windows/win32/inputdev/raw-input) with the usage
page `0x0C` and the usage `0x01`. Each report has 9 bytes, and `CODE` is `00` on release:

```text
01 00 00 CODE 00 00 00 00 00
```

| Button | Code | Button | Code |
|---|---|---|---|
| OK | `28` | Power | `66` |
| Up | `52` | Home | `4A` |
| Down | `51` | Back | `F1` |
| Left | `50` | Microphone | `3E` |
| Right | `4F` | Volume up | `80` |
| | | Volume down | `81` |

[tools/listen.ps1](tools/listen.ps1) is a short example. It shows the reports for a minute:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\listen.ps1
```

## Read the microphone (beta)

> **Experimental.** Windows offers no documented way to receive this sound. The filter uses
> an internal interface of Windows, which an update may change. The microphone would then
> stop working; the filter is designed to keep the buttons working.

The remote only records while its microphone button is held. The filter adds a HID collection
with the usage page `0xFF00` and the usage `0x01`, which any program can open with
`CreateFile`, for reading and writing:

1. When the button `3E` goes down, send this feature report with `HidD_SetFeature`, 21 bytes
   in all. Before the button is down, the filter refuses it:

   ```text
   04 00 00 00 80 01 00 00 ... 00
   ```

2. Read the input reports with `ReadFile`, about 400 per second. Each has 22 bytes:

   ```text
   06 SEQUENCE PACKET (20 bytes)
   ```

   `SEQUENCE` starts from 0 with each recording, and wraps after 255: a gap means lost packets.
3. When the button is released, the filter stops the microphone. To stop it earlier, send the
   same feature report with `00` instead of `01`.

A packet holds 40 samples of IMA ADPCM, mono, 16 kHz, the high half of each byte first. The
predictor and the step index start from 0 with each recording. The sound is quiet: amplify it.

Ask for more buffers with `HidD_SetNumInputBuffers`, such as 512, and read on a thread of its
own. When Bluetooth is turned off, reads fail: open the collection again when it is back.

[tools/microphone.ps1](tools/microphone.ps1) is a complete example. It records to a WAV file:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\microphone.ps1 -Recordings 1
```

If the internal interface crashes the driver three times in a row, the filter stops using the
microphone, until Windows or the filter is updated.

## Security

Windows only installs signed drivers. This one has no paid certificate, so `install.ps1`:

1. creates a self-signed certificate on your PC, for code signing only, valid for a year;
2. trusts it for the whole PC (`Root` and `TrustedPublisher`);
3. signs the package, then destroys the private key at once.

Each PC has its own certificate, and nobody holds a key that your PC trusts. This is why the
package of a release is not signed: a key shared by all users would be a risk for them all.

The filter runs in user mode, not in the kernel, and connects to no network.

With the beta, any program on the PC can listen to the remote, but only while its microphone
button is held. The filter lets programs send nothing to the remote but the two commands above.

GitHub signs a proof that the archive of a release was built from this repository. To check
it with the [GitHub CLI](https://cli.github.com):

```powershell
gh attestation verify .\xiaomi-remote-filter-1.2.3.zip --repo mehdy76/xiaomi-remote-filter
```

## Tested

| | |
|---|---|
| Buttons, checked on one PC | Windows 11 26H2 with Secure Boot, remote firmware 1027: install, removal, the 11 buttons; a restart and pairing again (1.0.0); Bluetooth off then on (beta) |
| Microphone, checked on the same PC | 3 recordings of 8 to 10 seconds without a lost packet, one of them after Bluetooth off then on |
| Not checked | Sleep, a major update of Windows, other versions of Windows 11; a restart and pairing again with the beta; giving up the microphone after crashes |

## Build

Needs, from Microsoft, the Visual Studio 2022 Build Tools with C++, then the SDK and the WDK
10.0.26100:

```powershell
winget install Microsoft.VisualStudio.2022.BuildTools --override "--passive --wait --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64"
winget install Microsoft.WindowsSDK.10.0.26100
winget install Microsoft.WindowsWDK.10.0.26100
```

Then, which installs nothing:

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

The package is in `build\package`, where `install.ps1` finds it. Pushing a tag like `v1.2.3`
builds, tests and publishes a release, or a beta if the second number is odd.

## Another remote

The filter only accepts this model. For another one, change the hardware identifier in
[the INF](driver/xiaomi-remote-filter.inf) and the expected descriptor in the code. The filter
traces the descriptor it receives, with the ETW provider
`{5b0c7c0e-6b0b-4d0e-9c55-3d2c0b7e1a42}`.

## License

[MIT](LICENSE). Not affiliated with Xiaomi or Microsoft.
