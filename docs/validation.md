# V2 validation and performance

## 0.2.1 hotfix

The release includes the WinUI application resource index as `fluent/resources.pri`. The previous publish output omitted it, which let the process create its window but failed when WinUI first loaded the dashboard's control styles. The active-desktop synthetic test exercises the ordinary WinUI startup and message loop.

On the active Windows desktop, 0.2.1 passed window startup, navigation, pause and resume, synthetic preview, preview shutdown, closing to tray, and reopening the existing engine. The Brio 100 also delivered 640 × 480 frames through the native camera path with the workstation unoccupied.

Tracking retries missed detections in the recent trusted body region and recognizes top-clipped body boxes with overlapping area and compatible torso appearance. The existing absence tolerance still applies. The regression tests cover both recovery after an interrupted detection and rejection of a differently dressed bystander in the same area. Live standing and restoration with the enrolled user remain separate checks.

## Software and synthetic tests

- Session tests cover face-free trusted monitoring, changing body boxes, a larger second person, temporary body occlusion, departure while another person remains, identity replacement, track-specific authentication, spoof and inconclusive evidence rejection, and recovery. Face-to-body association tests require a smaller face to keep its own track and reject overlaps that are too close to resolve.
- Vision smoke tests load and execute all four ONNX models. Trusted-mode iterations verify that the model flags show body inference only. These tests use generated pixels.
- An offline test using a [public-domain NASA portrait](https://scikit-image.org/docs/0.23.x/api/skimage.data.html#skimage.data.astronaut) produced a person detection after the portrait was cropped below the subject's head. The detector ran without any facial inference. This one offline view does not establish webcam or live tracking performance.
- WinUI checked single selection, display-mode dropdown, number inputs, toggle and slider creation in forced dark and light themes. It also checked pause, resume, preview shutdown, and leaving the engine running when the settings window closed. Interactive visual review on the active desktop remains pending.
- The isolated privacy-surface test creates its own desktop and verifies overlay placement, input hook installation, topology rebuild, and teardown. It leaves the active desktop, monitor power, and audio alone.

Run the local software checks without webcam access:

```powershell
.\scripts\build.ps1
.\build\Release\PresenceOSProtectionTests.exe
.\build\Release\PresenceOSDesktopTests.exe --synthetic (Resolve-Path .\dist\PresenceOS-V2).Path
```

The desktop test launches on a separate desktop with a generated video source. The production webcam path is available via the explicit `--camera` option for a supervised test. An engine launched with `--diagnostic` uses generated frames and skips profile writes. Do not use diagnostic mode for real protection.

## Measured on the development host

| Scenario | V1 | V2 |
|---|---:|---:|
| Synthetic full CPU inference, including first inference | 59.5 ms (three models) | 78.3 ms (four models) |
| Body processing on a generated empty scene | 32.0 ms for MediaPipe network only | 44.9 ms including NanoDet preparation and decoding |
| Multi-person association, eight simulated tracks | No multi-person tracker | 0.003 ms per update |
| Settings preview, isolated synthetic source | — | 1.17–1.22% mean engine CPU, 64.5 MiB engine, 4.88 FPS |
| Separate WinUI process during that synthetic preview | — | 157–161 MiB working set |

The V1 live setup preview measured 1.54% mean CPU and 87.33 MiB engine working set at about 4.87 FPS. The prior in-use dashboard readings of 0.93% CPU, 99 MB, 2.8 FPS, and 290 ms were user observations. A matched V2 live-camera or gaming run remains pending. The detector timing comparison includes more preprocessing and decoding on the V2 side.

## Physical acceptance

- Enroll using the actual workstation and Brio camera. While trusted, look behind you, cover your face with both hands, look down, lean back, and stand with your head above the frame. Confirm the same green ID remains assigned while sufficient body evidence is visible.
- With a second person nearby, move them closer, have them pass behind and in front, and remain seated together. Then leave while they remain. Confirm soft lock, verify an unknown person cannot restore it, and return with the other person still visible.
- Test passive liveness on live frontal and side-angle faces, plus smartphone-displayed and printed photos and video replay. Repeat at different light levels. Test the optional turn prompt while the desktop is covered. Benchmark restoration latency and record false rejections. These presentation tests have not been performed on the workstation.
- Verify both display modes on the ultrawide and portrait displays, including mixed DPI, topology change, and unexpected wake. Repeat with physical input, remote input, and the alternate emergency shortcut.
- Verify audio state across lock and restoration, endpoint changes, and crash recovery. Confirm that downloading, training, and other background applications continue.
- Check Win+L, Windows unlock, sleep, resume, camera contention and disconnect, Explorer restart, UI closure, automatic startup, and shutdown.
- With each of Sunshine, Apollo, and Moonlight, check a real and a virtual monitor, injected keyboard and mouse, privacy behavior, and recovery. Repeat in both display modes.
- Compare gaming on and off using the same repeatable scene, resolution and render settings. Report mean FPS, 1% lows, and frame-time percentiles over multiple runs.

Use `scripts/benchmark.ps1 -Seconds 60 -Scenario Trusted -Output .\trusted.csv` for process CPU and working-set measurements. Record the settings process separately and keep the UI closed during baseline gaming runs.
