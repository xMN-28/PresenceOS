# Architecture

PresenceOS runs under the signed-in Windows user. The engine is native C++20 and Win32. Media Foundation supplies RGB32 frames asynchronously. OpenCV DNN runs the ONNX models on the CPU. The separate Windows App SDK WinUI 3 settings process uses Mica Alt, system theme preferences, native controls, and per-monitor DPI awareness. Closing it releases the process. Minimizing it disables refresh and preview rendering.

The engine window thread owns the session machine, tray, overlay surfaces, and effect transitions. A dedicated message thread runs input hooks while soft locked so camera, audio, or settings work cannot stall them. The camera worker owns the Media Foundation source and inference models. Commands pass through same-account, same-session window messaging. A user-only memory mapping publishes status and a bounded preview. Camera observations carry a configuration generation so a result from before a pause, power transition, or configuration change cannot establish trust. No inference queue accumulates.

## Session and effects

| State | Camera and inference | Desktop effects and next event |
|---|---|---|
| Starting / enrollment needed | Off by default. Person and face detection up to 5 FPS on a visible setup page. | Desktop available. Start guided enrollment. |
| Enrolling | Person detector, face detector, alignment, quality checks, and embeddings. | Six explicitly captured samples. Cancel or close the page to discard incomplete enrollment. |
| Waiting for your face | Body detection, eligible face detection and identity matching, and liveness for possible matches. | Three consecutive identity and liveness matches for one track spanning at least 160 ms establish trust. |
| Trusted session active | Body detection and multi-person tracking at 3 FPS by default or 2 FPS in gaming mode. | No overlay, input hook, or audio lease. The body can move outside the seating region. |
| Checking presence | Raises body-tracking rate and evaluates available faces only if body continuity cannot settle the session. | Brief uncontested lost detections can recover. Ambiguous reassociation requires fresh identity and liveness. Loss reaching the configured absence tolerance triggers soft lock. |
| Privacy screen active | Camera at up to 4 FPS for detection and return authentication. | All monitor rectangles covered. Ordinary keyboard and mouse input suppressed where supported. Optional mute and monitor power-off. |
| Verifying returning user | Associated face, quality checks, and embeddings at the authentication cap. | Protection persists until three consistent matches or recovery. |
| Restoring | Transient. | Wake monitors when requested, remove surfaces and hooks, release the audio lease, then establish the trusted session. |
| Paused | Camera and models released. | Desktop available. Manual or emergency pause is remembered across Windows lock and restart. |
| Windows locked / suspended | Camera and models released. | Temporary effects removed. On unlock or resume, restart authentication if protection was enabled. |
| Camera unavailable | Camera released. | Ordinary contention suspends protection. Retry starts at 5 seconds and backs off to 120 seconds. An explicit retry is available. |
| Error | Camera and models released. | Unexpected capture or effect failure during an active protected session requests Windows lock. The next protection attempt requires fresh authentication. |

Inference uses a single below-normal-priority worker with adaptive scheduling based on runtime latency and a configurable FPS cap. Capture requests are issued one sample at a time. In V1, the person model predicted a face/head box as its regression anchor, and the decoder rejected it when the predicted head left the frame. The tracker filtered those results through the seating region, treated multiple seated heads as ambiguity, and periodically checked face similarity. These coupled visibility and proximity with continued trust.

V2 decodes an independent COCO person class at three scales, with aspect-ratio-preserving preprocessing. The tracker associates each detection with at most one persistent track using position, velocity, overlap, and a central body appearance histogram. An assignment competing with another person's track stops unattended recovery. The seating region helps enrollment and ranks otherwise eligible faces during authentication. Face detection, recognition, and presentation classification are off during stable tracking, even when the preview is open.

Soft-lock restoration requires both identity and presentation evidence on the same track across three frames. The MobileNetV3 passive classifier is run only for plausible identity matches. Strong rejections reset challenge evidence for the affected track. If configured, an inconclusive result above the minimum passive score can start a randomly directed turn-and-return challenge. The challenge requires the nose landmark's motion to differ from the projection of the eye and mouth landmarks onto a single plane. It also requires consistent associated identity evidence and has a bounded lifetime.

The engine journals changes to the default render endpoint’s mute bit before it mutes it. A short-lived companion process watches the engine while an audio lease is active and attempts restoration after a crash. Endpoint journals contain IDs only for endpoints the app attempted to mute. The journal is retried during the next app launch if audio restoration remains pending.

## Dependencies and model sources

| Dependency | Choice | License |
|---|---|---|
| Vision | [OpenCV 4.13.0](https://github.com/opencv/opencv/releases/tag/4.13.0) CPU backend | Apache 2.0 and included third-party notices |
| Face detection | [YuNet March 2023](https://github.com/opencv/opencv_zoo/tree/48b10fa505aeb51fbd127fc60a5c660040e823b7/models/face_detection_yunet) | MIT |
| Face embedding | [SFace December 2021 INT8](https://github.com/opencv/opencv_zoo/tree/48b10fa505aeb51fbd127fc60a5c660040e823b7/models/face_recognition_sface) | Apache 2.0 |
| Person detection | [NanoDet Plus 416 block-quantized](https://github.com/opencv/opencv_zoo/tree/48b10fa505aeb51fbd127fc60a5c660040e823b7/models/object_detection_nanodet) | Apache 2.0 |
| Passive liveness | [Open Model Zoo anti-spoof-mn3](https://github.com/openvinotoolkit/open_model_zoo/tree/c46b2497349e59b86cbed4ea91da43787792ac13/models/public/anti-spoof-mn3) | MIT for the original model |
| Settings UI | [Windows App SDK](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/unpackage-winui-app) 1.8.260921001, self-contained .NET 8 | Microsoft distribution terms |
| Packaging | [WiX 3.14.1](https://github.com/wixtoolset/wix3/releases/tag/wix3141rtm) | Microsoft Reciprocal License |

SFace embeddings use cosine similarity and the V1 default identity threshold remains 0.46. The passive liveness score and face match score are separate measurements. The model thresholds are starting values that require testing under the camera angle and lighting conditions in which the application will be used.
