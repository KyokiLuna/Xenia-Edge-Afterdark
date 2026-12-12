# HDD gate upstream review, December 3, 2026

Upstream `edge` was checked at [`45810b1115`](https://github.com/has207/xenia-edge/commit/45810b1115c2886518d20265ebb87371d9fa8dad), following the previous review of `948ccbb86c`. The two histories share `b112994238`. The remote side has 124 commits after that ancestor, including replacements for the three commits on the old side. The host thread/APC and alertable-wait replacements match the previously reviewed patches. The debugger, pause and savestate removal was revised and remains deferred with that group. This review preceded R11 runtime qualification.

| Upstream change | Decision | Reason and required evidence |
| --- | --- | --- |
| [ZArchive modified time](https://github.com/has207/xenia-edge/commit/4f8b8adf5392855b4e7f3074d2a50907069f1961) | Deferred | It assigns host archive metadata to guest entries after a separate pathname lookup. A port should establish time from the same admitted archive and retain a predictable fallback when metadata is unavailable. An HDD content or installed-resource failure has not been tied to this change. |
| [Shared CA bundle locations](https://github.com/has207/xenia-edge/commit/265558c2e62c80c2dd451e64f3ee8b797684fdae) | Deferred | The patch centralizes path strings for a host download consumer. R11's wx curl downloader still needs packaged TLS trust and dependency validation. Guest HTTPS is a later service change. |
| [CPU fault handling](https://github.com/has207/xenia-edge/commit/0eca97ae17), [pooled native Task scheduling](https://github.com/has207/xenia-edge/commit/810fceeb2e), GPU vblank, resolve, writeback and trace fixes | Deferred | These alter shared CPU, scheduler, audio or rendering assumptions relevant to native Guide, media and profile work. Review them in the ordered CPU/XMA/GPU fidelity pass with matching producer and teardown tests. A performance improvement for BO1 remains unmeasured. |
| [Nostr signaling](https://github.com/has207/xenia-edge/commit/cb28901dcd), [ICE game transport](https://github.com/has207/xenia-edge/commit/76bbb496a5), [UPnP mappings](https://github.com/has207/xenia-edge/commit/4111d88de6) and session discovery | Deferred | The inspected room code sends game data through `juice_send` and configures STUN. Metadata signaling is eligible for the Live gate. Direct-only behavior still needs selected-candidate verification, relay candidate policy, tested failure reporting and validation that port forwarding stays optional. |
| [Automatic LAN friendship](https://github.com/has207/xenia-edge/commit/a8d3070374) | Excluded | Afterdark requires a shared code, a request, explicit acceptance, blocking and durable mutual friendship. LAN discovery alone cannot establish a friendship. |
| [Live-enabled new profiles](https://github.com/has207/xenia-edge/commit/796ccba81b43d0e806388aeac193bf23df2f1f80) and [dashboard offline suppression](https://github.com/has207/xenia-edge/commit/d5aa249ebb0f7c4c710bb3bad8ca96d17e5338d0) | Excluded | The first changes ordinary local profile creation. The second hardcodes a disconnected DASH logon response and suppresses its connection-change notification. Afterdark's local profile creation and eventual dashboard network test and tile population use separate service contracts. |
| [Friends window](https://github.com/has207/xenia-edge/commit/aff10a8b9d), presence, invitations and stats | Deferred | Review useful service behavior when the native Guide friends list and consent model exist. The host friends window cannot replace the requested native surface. |
| CI retry and per-platform publishing | Deferred | Review against Afterdark's release checksums, staged dependency closure and separate stable gate releases. |

The changed-path comparison found ZArchive timestamps in VFS. It found no new native Avatar Editor, content installer or stock console playback implementation in this range. Review the live upstream head again before closing the gate.

## Follow-up at `84cebe4e04`

The next remote check and GitHub comparison found three commits, all in GPU
code, after `45810b1115`. The ordered renderer fidelity review will cover
[Vulkan MSAA sample positions](https://github.com/has207/xenia-edge/commit/f4ab5f9227906b0b61e86d2df4c22d3e907d522e),
[render-target ownership and scissor bounds](https://github.com/has207/xenia-edge/commit/9f4e129f38f5f93f33d2934a0cd94c0aa3dc80a7),
and [unwritten alpha scaling](https://github.com/has207/xenia-edge/commit/84cebe4e0436f621012b4d50b5b549fe7202f6d8).
All three are deferred pending validation of backend behavior, range
ownership and the coordinated shader ABI. The delta contains no storage,
input, native media or packaging changes. Reproduction evidence is under
`upstream-edge-increment-84cebe4-v1`.

## December 10 follow-up

The public `edge` ref points to [`5a7caa9672`](https://github.com/has207/xenia-edge/commit/5a7caa9672e59a03edc2091f0820d740e6988a5e), 74 commits after the previous tip. The changed-path review found no changes under VFS, the content and avatar exports, or the packaging workflows in this interval.

| Upstream change | Disposition |
| --- | --- |
| [XStorageEnumerate](https://github.com/has207/xenia-edge/commit/a6bd0c72259b4babbaf0dd5f56ea37aed07b5592) | Excluded from the HDD gate. This is an XLiveBase request that returns an empty server-side enumeration. The local folder-backed storage catalog is a separate producer. |
| [XamAlloc out-of-memory result](https://github.com/has207/xenia-edge/commit/057c0b54e989a058cc15ad9ab1b29c56dfacd0eb) | Deferred. The Afterdark fallback still returns success after a null heap allocation in this path. The native SYSTEM consumer uses the stock XAM entry. Verify the paired host allocator paths and their caller-visible failure result before integrating the correction. |
| [Per-process thread IDs](https://github.com/has207/xenia-edge/commit/40c07f869be77bd2b246ab9fa865f70935798aac) | Deferred. The changes affect native callback and process teardown identity. Test them with the fork’s retained SYSTEM and TITLE ownership. |
| [Texture ownership over native resolves](https://github.com/has207/xenia-edge/commit/830e3acf7b3c) and [pipeline waits for vertex memexport](https://github.com/has207/xenia-edge/commit/022ce9e0567e3e21cc1ae44eb1d25570e7b9e32c) | Deferred to the ordered GPU review. Resolve handling may bear on stock video, and memexport waits bear on BO1. Neither has been tested against those Afterdark scenarios. |

Other Live, matchmaking and networking changes remain for the Live gate. The renderer, CPU, patch handling, and debug UI changes receive their own review with real consumers. No upstream patch was integrated in this pass.

## December 12 checkpoint review

GitHub and the upstream Git ref both report
[`c6918a28095`](https://github.com/has207/xenia-edge/commit/c6918a28095ea1d9222d8f9d86cd7ea52f02fa24).
The [range since December 10](https://github.com/has207/xenia-edge/compare/5a7caa9672e59a03edc2091f0820d740e6988a5e...c6918a28095ea1d9222d8f9d86cd7ea52f02fa24)
contains 15 commits across 57 paths. The relevant storage changes affect
kernel I/O ordering and volatile registers. The interval contains no VFS,
installed package, avatar, media provider, or packaging workflow changes.

| Change | Decision for the checkpoint |
| --- | --- |
| [File completion ordering](https://github.com/has207/xenia-edge/commit/b5d0e98bb90f187f77f12a4a81741053cb21f9fe) | Deferred. Upstream serializes status publication and the file/event signals against the next request's resets. Afterdark owns publication, APC and file/event delivery as separate observed steps. The overlapping reset race remains a candidate. Exercise reused file and event handles through normal and canceled completion, and check wait/APC order against the native contract before adapting it. A process-wide lock across arbitrary completion callbacks needs its own justification. |
| [File I/O volatile registers](https://github.com/has207/xenia-edge/commit/c6918a28095ea1d9222d8f9d86cd7ea52f02fa24) | Deferred. The corpus records zero in `r0`, `r4`, and `r5`, and a nonzero low word in `r6` for the measured synchronous calls. It measures neither the exact `r6` value nor globally increasing order. Reuse the corpus to check successful and rejected calls through Afterdark's shared I/O completion, including pending reads and writes, before adding any runtime state. |
| `4bc9e1f93`, `b307ce7d9`, `2e60ed311` | Deferred to GPU ownership review. They cover command processing during stop, wait signal lifetime, and when the trace writer closes. Verify the ordered stop on a retained native SYSTEM frame owner and a guest title owning GPU work. |
| `49f7b298d`, `94f5defc1`, `c2f5f84db`, `628f12e11`, `5a26a71ea`, `441953de6`, `52ec7d11c` | Deferred to the ordered GPU review. These change submission, depth comparison, texture reloads, resolve primitive selection, memexport range and routing, and flat interpolation. The real consumers are stock presentation, duplicate texture handling, and the intended game workloads. |
| [Expanded guest-crash reports](https://github.com/has207/xenia-edge/commit/cddbdab104f25a33aa8465d436ab40c3f8cd094d) | Deferred. The change adds guest memory, stack and host state capture to crash reporting. An opt-in targeted capture would require a specific diagnostic case and verification of the read ranges at teardown. |
| `10cdce95e`, [upstream Edge icon](https://github.com/has207/xenia-edge/commit/7ca9583c4514ed7783565a50f3f35d29c28c2e4b) | Excluded. The independent fork has its own release documentation and Afterdark artwork. |

No commits in this interval were integrated. The finished gate needs a
fresh head check after the integrated runtime tests and packaging.

## December 12 checkpoint follow-up

At 16:51 UTC the public `edge` ref was `2307bf73154da0819ccbc4e54b83ce1e6a9e48fc`.
The one-commit delta changes only the README link for the upstream Discord.
Excluded because Afterdark maintains independent community and release
documentation. Source, dependency and packaging revisions are unaffected.
[Upstream comparison](https://github.com/has207/xenia-edge/compare/c6918a28095ea1d9222d8f9d86cd7ea52f02fa24...2307bf73154da0819ccbc4e54b83ce1e6a9e48fc)
