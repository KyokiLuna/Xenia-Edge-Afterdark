# Ranked implementation roadmap

## Current gate: combined HDD, local profiles, avatars and media

The Guide foundation's tested local Linux AppImage is accepted; see the
[release record](17559-gate-releases.md). The newly reported native Xbox Home
action is a shared launch regression to repair in this gate, not a reason to
discard the prior navigation/render/input evidence.

The user has expanded HDD work to include complete local profile creation and
repair, stock avatar creation/editing/rendering, native selectors, host media
viewing/playback (including H.264/AAC MP4), and both library surfaces. Follow the
[combined system contracts](17559-hdd-system-contracts.md). Live email/Gold/P2P,
XNA runtime and unrelated system/network applications remain later work.

During the media phase, extend **Install Content** to handle legacy cache-based
title updates for both games and apps. Verify the actual cache destination and
launch-time selection rules, including coexistence with content-directory
updates. Use internal copies of the Minecraft Xbox 360 Edition base game
and reported early TU1–TU6 set as read-only fixtures when available.
Identify each package from its metadata and demonstrate the matching game
or tutorial-world revision after restart. Keep fixture access, writable
installation and test state on the internal filesystem.

The Live gate will replace the stock Xbox Live network test with an Afterdark
connectivity test. From the emulated dashboard, verify that the emulator can
reach the replacement network and populate its dashboard tiles from a real
response. A failure should identify whether reachability or tile loading
failed. The test uses Afterdark services exclusively and belongs to the Live
gate. The HDD gate preserves stock sign-in consent and tests local profiles
through the original offline path.

Call of Duty: Ghosts DLC is a Live-gate compatibility case. Reproduce the
reported verification step with a named, supplied add-on and record its
package, title update and exact guest request. Establish whether the request
uses local package validation, Xbox Live entitlement, or a publisher service.
Implement the applicable shared contract in Afterdark and verify in-game access
to the add-on. The retained install-disc package and v17 title update are
separate inputs. A separate downloadable add-on is required for that test.

Before profile feature implementation, complete native achievements/notification
routing (game placement, native sound/look, automatic Xenia fallback) and remove
the replaced/fixed notification preferences. Continue this settings audit at
every subsystem boundary so unsupported or ineffective choices do not remain
in the application UI.

The current sequence is **combined HDD acceptance → first stable GitHub release
→ performance and system resources → Fake Live → remaining system apps →
network apps**. The phase table and Guide task list retain their historical
baseline scope.

## Next phase after the stable HDD release

Publish the finished HDD AppImage and matching `source.zip` as Afterdark's first
stable GitHub release. Start the dedicated performance and system-resource
pass after publication, before Live feature work. Use the published AppImage
as the Linux baseline and record its release tag and SHA-256. The targeted XNA,
XMA, GPU and CPU fidelity review and full HDD acceptance precede publication.

- Repeat matched cold and warmed runs covering dashboard idle, Guide and
  title transitions, native media playback, and game scenes. Include the
  Ghosts opening sequence, BO1 Multiplayer and Zombies at native resolution,
  and XNA gameplay where already functional. Separate shader warm-up from
  steady-state frame times when measuring progress toward BO1's 60 FPS target.
- Keep MangoHud off. Record the build, host and driver, settings, scene,
  shader/cache state and sampling method. Compare frame-time distributions,
  CPU/GPU time and utilization, process RAM, VRAM, disk I/O and cache growth.
  Capture idle, peak and post-teardown resource use across repeated
  Guide open/close and title launch/exit cycles. Measure Guide response from
  input to the first visible frame. Include any Afterdark helper processes in
  the resource totals. Separate instrumented diagnosis from clean timing runs.
- Use the measurements to prioritize CPU/JIT work, Vulkan submission and
  shader costs, XMA/audio underruns, and resource retention during title or
  Guide teardown. Audit recurring logging, captures, polling and helper work
  against the [console-fidelity policy](17559-console-fidelity-policy.md).
  Keep useful diagnostics available behind disabled-by-default guards.
- Preserve guest behavior and the 20 GiB project-filesystem reserve. Report
  matched before/after measurements, correctness and lifecycle regression
  results, and any unverified targets.

## Historical phase ranking and baseline boundaries

Baseline source: `b65dd2514a5fdb92a2d4fd7ccfce5fdd4d4647d1`.
The historical implementation order was **guide → HDD/storage → profiles →
avatars → XNA → Fake Live → remaining system apps → network apps**. Use the
current sequence above to schedule work. Repair shared prerequisites in the
phase that needs them.

Fake Live retains direct-only networking, no relays or mandatory port forwarding,
metadata-only discovery/signaling helpers, persistent accepted/blocked contacts,
sender-local queued messages, guide-originated invitations, parties and voice.
System and network apps keep the supplied binaries intact where possible; optional
local adapters remain limited to demonstrated obsolete protocols. Linux is the
current runtime host; native macOS acceptance remains required later.

BO1 performance measurements belong to the post-release pass. A common GPU
correctness bug is pulled forward only if it blocks acceptance of the current
system phase.

Every completed gate also requires an up-to-date upstream comparison and a
tested local Linux AppImage for downtime testing, with reasons for any changes
we defer or retain differently. The [gate release contract](17559-gate-releases.md)
defines the required artifact, provenance, upstream decisions and acceptance.
The current Guide release disposition is recorded above and in the gate policy;
the earlier keyboard-only checkpoint was not a gate release.

BO1 has a correctness gate within its track: resolve reproduced GPU memexport
readback completion failures before accepting a performance improvement.
Both no-overlay Kino samples overlap those failures. Array's empty-match sample
has no new failures in its measured interval, but loading did, so it is not a
complete correctness pass. The staging-slot eviction/submission hypothesis
needs a targeted trace and regression coverage before a fix is proposed.

| Phase | Work package | Evidence and first boundary | Acceptance for implementation |
| --- | --- | --- | --- |
| 1 | Native dashboard guide and remaining XUI paths | The fallback's matched single/two-controller menu cycle passes. The installed HUD now executes registration and two initialize/close/destroy cycles while preserving the title; unresolved gamer-card/XUI dependencies prevent functional native-guide acceptance. Follow-on controller navigation and return-home checks are tracked in the [guide report](17559-guide.md). | Complete fallback navigation/modal handoffs and trace native scene/resource loading, system graphics ownership, compositing, notifications and return to game. Complete the shared keyboard during this phase. Registration ownership and DPC context now have separate common interfaces; existing GPU work retains its legacy policy. Establish native XAM allocator/object ownership, then shared/light-device recording and system-command-buffer retirement/composition. A real guest D3D device and XUI drawing context remain prerequisites; do not reset the title ring or infer submission ownership from registration metadata. Prefer native guide when available; use the same backend state in the host fallback. |
| 2 | HDD and folder-backed storage | The dashboard enumerates HDD categories; XAM has only one writable content device. MU mounting adds a VFS alias without a matching XAM content device. | Unify device registration, identity, capacity, ownership and VFS routing for folder-backed devices; enumerate disposable content and validate native copy/move/delete plus restart persistence. Preserve existing package/profile bytes. |
| 3 | Persistent profiles, gamer pictures and saves | Local Account reload and two-user sign-in pass, but dashboard storage labels a profile Corrupted/0 KB. Zero/missing sidecars and unresolved XamProfileLoadAccountInfo provide concrete leads. | Establish the guest corrupt-label branch, validate metadata before accepting raw headers, and support valid enumeration, create/sign-in/out, settings, gamer pictures and per-user saves across restarts. Keep loose-profile compatibility and native storage operations consistent. |
| 4 | Avatar resources and common image/package APIs | Editor draws its selection screen without models; `XamPngDecode`/indexed-XEX package lookup are unresolved and avatar assets return placeholder sizes/results. | Trace actual guest calls, implement correct buffers/sizes and installed asset resolution, then create/edit/save/reload/render an avatar in editor/dashboard/game paths. Retain asynchronous completion and profile ownership; enable initialization only after underlying operations work. |
| 5 | XNA managed-package launch and runtime resolution | The pinned 4.0.21021.0 launcher update and native HostLoader load were observed on the installed-package path. Both CastleMiner titles returned Code 3 before gameplay. Baby Maker Extreme and Uncraft Me ! have verified package identities and need runtime coverage. | Exercise the installed-package route, GameInfo and virtual IDs, package mounts, launch data and managed runtime entry for all four titles. Reach gameplay and verify the saved player avatar in both CastleMiner games and Baby Maker Extreme. Use Uncraft Me ! for the separate gameplay rendering and controller case. See the [XNA update reference](17559-xna-update-reference.md) and [controller checklist](17559-controller-checklist.md#xna-launcher-game-coverage). |
| 6.1 | Coherent local Live compatibility service | Local Live eligibility coexists with disconnected XLIVEBASE; social APIs have independent placeholders. | Introduce one per-profile state model for sign-in eligibility, actual connectivity, contacts, blocks and notifications. Guest APIs and both UIs observe the same state. Service/token failures remain accurate; local identity is not represented as authenticated Microsoft service access. |
| 6.2 | Automatic direct discovery and authenticated pairing | Signed DNS/Pkarr and DHT lookup are candidates, not a verified full signaling arrangement. | A bounded two-peer spike proves entered code, fresh address lookup, request, accept/block, authenticated direct negotiation and automatic reconnect without player setup. Helpers carry metadata only; messages/voice/game packets never use a relay. Produce an explicit unavailable result when direct checks fail. If no existing permitted metadata arrangement satisfies the requirement, report that unmet prerequisite before committing to a transport/UI design. |
| 6.3 | Friends, presence and queued text | Friends enumerate empty, friendship checks remain false, and no shared remote social store exists. | Persist mutually accepted contacts and blocking; expire/recover online state; deliver typed messages directly with sender-local pending/delivered state and restart-safe deduplication. Blocked peers cannot send presence, messages or invitations. Test with two isolated identities, then independent internet peers. |
| 6.4 | Generalized sessions and game invitations | `XSession`, secure associations and System Link transport are reusable; accepted-invite info and remote publication/search are missing. | Publish/join/leave compatible sessions and carry a guide friend-list invite through notification, acceptance, title launch and join. Validate Minecraft, Cloning Clyde, Doritos Crash Course, N+, Small Arms and BO1, then both XNA games after prerequisites. Keep title-specific publisher services classified separately. Rotastic remains a local regression target. |
| 6.5 | Parties and voice | Party calls can return success without delivery; voice creation denies access and reports no microphone/headset. | Implement party membership, invites, leave/teardown, voice capture/playback, mute/block and party-versus-game routing through measured guest contracts. Exercise reconnect and privacy boundaries; remote audio quality requires a second independent peer. |
| 7 | Remaining system apps and dashboard XUI | System files install and match the USB archive; selected dashboard pages render. Full scene coverage and system-title handoff remain incomplete. | Exercise installed system utilities and remaining dashboard scenes on the completed storage/profile/avatar/XNA/Live foundations. Verify notifications, settings, resources, focus, launch/return and persistence using the common guide and services. |
| 8.1 | POSIX HTTP/HTTPS backend | `xhttp_host_posix.cc` fails request operations; host connectivity succeeds. | Implement the existing `HostRequest` contract using an upstream-compatible native dependency. Verify trusted/invalid certificates, DNS/connection/TLS errors, headers, redirects, streaming upload/read, authentication retry, cancellation and guest callback ordering on Linux; require later macOS validation. Assess libcurl before adding a new TLS stack. |
| 8.2 | Legacy app service compatibility | HTTPS transport currently blocks meaningful end-to-end service assessment. | Capture actual app endpoints/auth/media behavior after transport works. Keep supplied app binaries intact where possible; use an optional local protocol adapter only for demonstrated obsolete-service incompatibilities. Prove browsing/playback separately from transport and catalog unsupported services. |
| 9 | BO1 correctness gate and performance | Kino and private Array scene entry work. External no-overlay guest-present samples give 27.03/22.90 for Kino and 35.97 for empty Array, with the correctness limits above. Storage-picker input and utility-drive/cache lifecycle also need follow-up. No matching installed/fetched performance patch is available. | First resolve memexport readback/submission failures and preserve rendering correctness. Then repeat warmed 1280x720 scenes, measure CPU/GPU work and frame distributions without builds or injected overlays, identify the dominant bottleneck and make common emulator fixes with regression checks. Target 60 FPS; report remaining misses and avoid title-ID hacks. |

## Historical Guide phase task list

1. The host fallback's controller routing and Linux repaint repair now pass
   repeated Guide/B cycles and return-to-title input checks. Full keyboard/mouse,
   macOS and broader game coverage remain separate validation. See the
   [guide implementation record](17559-guide.md).
2. Complete ordinary shared keyboard entry and guest completion/input handoff.
   Run the installed XAM CPU-object diagnostic separately from rendering; keep
   native string-table/allocator families consistent. Follow the
   [native XUI and keyboard record](17559-native-xui.md).
3. Connect shared/light-device recording to system-command publication, actual
   GPU retirement, title-state restoration and composition. Establish a native
   guide milestone with real pixels before claiming native support.
4. Validate dashboard and game invocation, repeated open/close, user-slot routing,
   failure fallback and uninterrupted game continuation using isolated state.

A fallback repair does not complete native guide support. Profile/friend/invite
panels in the guide gain their real behavior as their underlying phases land;
phase one must route them through common interfaces and handle unavailable
services accurately.

## Contribution boundaries

- Preserve independently reproduced evidence and small, bisectable subsystem
  changes. Existing profile and game state must remain recoverable.
- Keep assets, personal logs, profile identifiers, private keys, supplied system
  binaries, game binaries and decompilation outside tracked source.
- Use public information, supplied software and existing console-derived fixtures;
  no XDK-derived information or new console observations are claimed.
- Review added dependency licenses and native packaging requirements. Windows
  development/acceptance is outside this fork's requested scope.
- Maintain this as an independent public fork. GitHub releases provide a tested
  AppImage and matching source.zip; upstream merge requests are not planned.

See [baseline evidence](17559-baseline.md), the
[architecture map](17559-architecture.md) and
[manual acceptance checklist](17559-controller-checklist.md).
