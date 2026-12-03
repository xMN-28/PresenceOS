# Security and remote access

PresenceOS protects unattended desktop content from casual viewing and ordinary input. Use Windows lock for authentication backed by the operating system. PresenceOS never unlocks Windows, stores Windows credentials, modifies security policy, or installs a driver or service.

Quiet or motionless users can remain authenticated when the independent body detector and continuity checks agree. A rapid substitution by someone in similar clothing can evade body tracking if the camera never observes a break or contested assignment. Continuous face re-verification is disabled. Face identity and an RGB presentation classifier are both required during authentication. An optional randomized turn-and-return challenge handles some inconclusive results. The model and challenge have limits against photographs, video replay and other presentation attacks. Physical acceptance against those samples is pending for this camera.

Face templates, settings, recovery configuration, and history are stored locally using user-scoped DPAPI. Camera preview is published in memory only while the settings page has an active preview lease. Timing and status stay local. PresenceOS does not accumulate keyboard events or save raw camera frames. Processes running as the same Windows user share the local trust boundary and can inspect or tamper with app state.

## Windows and remote limitations

- **Windows security screen** remains available using the native secure attention sequence. The app attempts to forward **Win+L**, Task Manager, and standard accessibility shortcuts from its keyboard hook. Sign-out from the Windows security screen ends the user process and removes its windows.
- **Topmost overlays** cover the ordinary interactive desktop. Elevated windows, secure desktops, other topmost windows, independent flip or exclusive fullscreen, and game or window capture paths can behave differently.
- **Input hooks** handle ordinary mouse and keyboard messages. Raw input, accessibility tools, integrity differences, anti-cheat software, and remote injection can change what Windows delivers. Controllers are outside the hook. Windows can silently remove a low-level hook that times out.
- **Power off monitors** is a Windows request and is hardware-dependent. The app preserves topology, refresh, and orientation settings. The black overlay remains if the monitors wake. Display-off and display wake timing vary by monitor and connection.
- **Remote input and streaming** depend on client shortcut handling, host injection, and which surface the stream captures. Sunshine, Apollo, and Moonlight require separate end-to-end tests. Select black overlay for initial testing with virtual displays. Verify that a desktop stream shows black and that the recovery shortcut pauses protection before leaving the machine unattended. If the host supports sending Windows security actions, test that fallback too.
- **Camera sharing** depends on the driver and the application requesting exclusive access. PresenceOS backs off on known contention errors and suspends protection. A driver reporting an unexpected device or stream failure while protected can lead to a native Windows lock request.

References [Windows low-level keyboard hooks](https://learn.microsoft.com/en-us/windows/win32/winmsg/lowlevelkeyboardproc), [Windows session notifications](https://learn.microsoft.com/en-us/windows/win32/api/wtsapi32/nf-wtsapi32-wtsregistersessionnotification), [Windows DPAPI](https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptprotectdata).
