# PresenceOS

PresenceOS is a Windows 11 x64 tray utility that tracks your presence through a local RGB webcam. It conceals your displays and suppresses ordinary desktop input when the authenticated person leaves. Applications continue running while the screen is covered.

> PresenceOS provides a privacy screen, not a Windows security boundary. Use **Win+L** when you need operating-system authentication.

## Install and enroll

1. Build the installer from source using the steps below, then run `dist/PresenceOS-0.2.1-x64.msi`, then open **PresenceOS** from Start. Installation is per user. The MSI is unsigned. Existing enrolled templates and settings can be reused.
2. Open **Camera & seating**. Select the camera, check the orientation, and draw a rectangle that covers where your head normally moves. Leave enough room to lean, look down, and stretch. Save the camera settings.
3. Open **Face enrollment**, select **Start enrollment**, and capture each of the six requested views. Keep your shoulders visible and use your normal room lighting. If a sample fails, follow the on-screen feedback.
4. Use **Test recognition** from **Camera & seating**. Check recognition while facing your main monitor and when glancing toward the camera.
5. Open **Recovery & remote**, choose a recovery key and repeat count, then test a soft lock while you are at the computer. The default sequence is five presses of the period key. Try the alternate shortcut, **Ctrl+Alt+F12**, on a separate test.

The authentication state, current display mode, and process measurements are shown on **Overview**. The configuration window can close while the engine runs in the tray. Suspend it using **Pause protection**. An emergency recovery also pauses protection until you explicitly resume.

## Recovery

- If the screen is black, return to the calibrated seat and look toward the camera. Allow a moment for Windows to wake powered-off monitors.
- If the privacy screen asks you to turn your head, follow the direction and then face the camera again. The optional prompt appears when passive liveness is inconclusive.
- To pause through soft lock, press the configured key consecutively with roughly a second or less between presses. The alternate shortcut is **Ctrl+Alt+F12**.
- **Ctrl+Alt+Delete** opens Windows security options using a physical keyboard. From there, choose **Lock** and sign back in through Windows. Signing out from that screen ends the PresenceOS process. Use your remote host’s supported security-screen control if the client provides one.
- If the remote client fails to deliver recovery keys, use physical host access when available. Black overlay mode leaves the display powered and is the appropriate first test with Sunshine, Apollo, Moonlight, or a virtual display.
- If the camera is busy, close the application using it and select **Retry camera** from the tray. For access-denied errors, review Windows **Settings → Privacy & security → Camera** and allow desktop apps to use the camera.
- If mute remains active after a process crash, reopen PresenceOS so it can retry endpoint restoration, or unmute the affected output in Windows. If the endpoint was unplugged, reconnect it first.
- If face samples are unreadable, re-enroll. If settings are unreadable, protection starts paused. Review saved defaults before resuming.

Use **Win+L** for Windows authentication when leaving for an extended period. Read [Security and remote access](docs/security.md) before relying on webcam recovery.

## Build and package

Install Visual Studio 2022 or Build Tools with **Desktop development with C++**, the Windows SDK, CMake 3.24 or newer, and 7-Zip. From PowerShell in this repository:

```powershell
.\scripts\build.ps1 -Package
.\scripts\build.ps1 -CameraTest
```

`scripts/setup.ps1` retrieves pinned dependencies and ONNX weights over HTTPS and checks their published or pinned digests. The package includes the model notices, app-local C++ runtime libraries, and the self-contained WinUI settings app. The native Release engine and its dependencies are laid out in `dist/PresenceOS-V2`. Keep its companion directories and binaries together. Normal operation makes no online requests.

`scripts/benchmark.ps1` records Windows process CPU and working-set samples. [Validation and performance](docs/validation.md) contains the hardware checklist and instructions for comparing repeatable benchmark runs. [Architecture](docs/architecture.md) covers the session state machine and model sources.

## Uninstall

Remove **PresenceOS** under Windows **Settings → Apps → Installed apps**. The installer stops the engine and removes the binaries, shortcut, and startup registration. Windows profile data is retained for reinstalls. To erase biometric data, use **Delete samples** in the enrollment page before uninstalling. For full profile removal, exit the app and remove the `PresenceOS` directory in `%LOCALAPPDATA%` after confirming any audio endpoint was restored.
