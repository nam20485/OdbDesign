# Development Sequencing & Parallel Delegation Plan

**Date:** 2026-11-20
**Status:** Execution-sequencing analysis (lightweight) — complements, does not replace, the criteria plan
**Companion to:** [`test-coverage-and-evaluation-validation-plan.md`](test-coverage-and-evaluation-validation-plan.md) (the *what*) and [`release-readiness-checker-plan.md`](release-readiness-checker-plan.md) (the *measurement*)

This is the **how / when / in-what-order / what-runs-in-parallel** layer. The criteria plan
says what must be true; this says how to get there efficiently with parallel subagents.

**Acceptance criteria already exist** — every criterion in `release_readiness_criteria.json`
*is* a machine-checkable AC. A phase is "done" when its criteria pass
`release_readiness.py validate`. No separate phase-AC prose is needed.

---

## 1. Work items (the implementable units)

Criteria are grouped into deliverable work items. `U` = upstream OdbDesign, `C` = commercial
overlay, `X` = cross-cutting acceptance. Effort is rough single-engineer days.

| ID | Work item | Depends on | Lane | Est | Checker criteria it satisfies |
|---|---|---|---|---:|---|
| **U0** | M0 truthful coverage: exclude generated, initial+runtime capture, branch coverage, pin test data, `check_coverage.py`, inventory completeness | — | measurement | 3–4 | M0-01/02, enables SRC-01 |
| **U1** | M1 server test linkage: link `OdbDesignServerLib`, drop dup sources/codegen, re-enable batch tests, deterministic seams, test labels/manifest | — | server | 3–5 | M1-01/02/03 |
| **U2** | F004 fail-closed auth fix + real test | — | security | 1–2 | SEC-01/02 |
| **U3** | M2 real HTTP/external-process harness: REST route matrix, upload, auth, ETag/304 | U1, U2 | server | 5–7 | REST-01..04, SEC-03 |
| **U4** | M2 gRPC real-transport: feature streams, batch boundaries, health, contract | U1 | server | 3–5 | GRPC-01..04 |
| **U5** | M3 spec-driven parser suites (StepHdr/Features/EdaData/Components/Matrix/Netlist/MiscInfo/FileArchive) | U0 | parsers | 9–13 | M3-01/02 |
| **U6** | M4 cache/spool/product-model resilience + deterministic concurrency | U1, U5 | resilience | 5–7 | M4-01/02 |
| **U7** | M5 utilities/app-base/CLI/lifecycle tests | U0 | utils | 4–6 | M5-01 |
| **U8** | M6 residual closure + coverage gate + mutation/negative controls + 3-run repeatability | U0,U3,U4,U5,U6,U7 | closure | 4–6 | SRC-01..04 |
| **C0** | Commercial packaging repair + wire LicenseGuard/upstream tests + commercial coverage + secret-free CI | — | commercial | 2–4 + repair | PKG-01, C0-01/02 |
| **C1** | LicenseGuard boundaries + real signer round trips + clock seam | C0 | commercial | 3–5 | LIC-01/02 |
| **C2** | Commercial process/socket probes (license reject, loopback) — extends checker probes | C0, C1 | commercial | 3–5 | LIC-03, LOOP-01 |
| **C3** | Exact-package acceptance: checksum/GPG/SBOM/provenance, `OdbDesignConfig.cmake`, clean-VM SDK consumer, docs | C0, C2 | delivery | 4–7 | PKG-02/03, SDK-01, DOC-01 |
| **C4** | Proto reconciliation + .NET/Blazor samples + real round trips | C0 (samples); proto part: — | client | 4–7 | PROTO-01..03, DOTNET-01/02 |
| **X1** | External-process E2E acceptance harness (upload→load→read→stream→cancel→restart) | U3, U4, C0 | acceptance | 3–5 | E2E-01, RESTART-01, CONC-01 |
| **X2** | Evidence aggregator + `eval-plan.json` manifest + candidate binding | — | acceptance | 2–3 | EVID-01/02 |
| **X3** | Customer-corpus + performance rehearsal (named large designs + customer jobs) | X1, U8, customer data | acceptance | 3–5 + data | CORP-01/02, PERF-01/02 |
| **X4** | Image-digest + deployment acceptance (k3d/k3s, PVC restart) | C0, image publish | deployment | 2–4 | IMAGE-01, K8S-01 |

---

## 2. Parallel dependency graph

Edges point from prerequisite → dependent. Nodes in the same horizontal band have no
mutual dependency and can be delegated to **parallel subagents**.

```mermaid
flowchart LR
    subgraph W1["Wave 1 — foundations (all parallel, no deps)"]
        U0["U0 coverage truth"]
        U1["U1 server linkage"]
        U2["U2 F004 fix"]
        C0["C0 packaging repair"]
        C4p["C4 proto reconcile"]
        X2["X2 evidence aggregator"]
    end

    subgraph W2["Wave 2 — behavior suites (parallel)"]
        U3["U3 REST/HTTP harness"]
        U4["U4 gRPC transport"]
        U5["U5 parser suites"]
        U7["U7 utils/CLI"]
        C1["C1 LicenseGuard"]
        C3s["C3 SDK config"]
    end

    subgraph W3["Wave 3 — resilience + integration"]
        U6["U6 cache/spool/concurrency"]
        C2["C2 license/socket probes"]
        X1["X1 E2E harness"]
        C4s["C4 .NET samples"]
    end

    subgraph W4["Wave 4 — closure + acceptance"]
        U8["U8 coverage gate + closure"]
        C3v["C3 clean-VM acceptance"]
        X3["X3 corpus + perf"]
        X4["X4 image/deploy"]
    end

    DONE(["validate --profile eval = READY"])

    U1 --> U3
    U2 --> U3
    U1 --> U4
    U0 --> U5
    U0 --> U7
    C0 --> C1
    C0 --> C3s
    U1 --> U6
    U5 --> U6
    C0 --> C2
    C1 --> C2
    U3 --> X1
    U4 --> X1
    C0 --> X1
    C4p --> C4s
    C0 --> C4s
    X1 --> C4s
    U0 --> U8
    U3 --> U8
    U4 --> U8
    U5 --> U8
    U6 --> U8
    U7 --> U8
    C0 --> C3v
    C2 --> C3v
    C3s --> C3v
    X1 --> X3
    U8 --> X3
    C0 --> X4
    U8 --> DONE
    C3v --> DONE
    C4s --> DONE
    X1 --> DONE
    X3 --> DONE
    X4 --> DONE
    X2 --> DONE
```

---

## 3. Waves = parallel subagent delegation batches

Each wave is a set of work items with **no intra-wave dependency**, so they can run as
concurrent subagents. A wave starts when its prerequisites (prior wave) are merged.

| Wave | Parallel subagents | Gate to advance |
|---|---|---|
| **1 — Foundations** | U0 · U1 · U2 · C0 · C4(proto) · X2 — **up to 6 concurrent** | coverage denominator real; server tests link real lib; F004 fixed; commercial package green; protos reconciled; aggregator skeleton |
| **2 — Behavior suites** | U3 · U4 · U5 · U7 · C1 · C3(SDK config) — **up to 6 concurrent** | real REST/gRPC suites pass; parser suites pass; LicenseGuard boundaries pass |
| **3 — Resilience + integration** | U6 · C2 · X1 · C4(samples) — **up to 4 concurrent** | cache/spool/concurrency green; license/socket probes green; E2E harness works; samples run |
| **4 — Closure + acceptance** | U8 · C3(clean-VM) · X3 · X4 — **up to 4 concurrent** | `validate --profile eval` READY |

**Max useful parallelism ≈ 6 subagents** in Waves 1–2, tapering to 4. Beyond that, items
share files or prerequisites and would conflict rather than speed up.

---

## 4. Critical path

The longest dependency chain sets the minimum calendar duration (assuming each wave's
items run in parallel):

```
U1 → U3 → X1 → X3 → DONE        (upstream server → E2E → customer corpus)
U1 → U4 → U6 → U8 → DONE        (upstream server → resilience → coverage gate)
C0 → C1 → C2 → C3v → DONE       (commercial packaging → license → probes → clean-VM)
```

These three chains are roughly equal length (~4 waves). **U1 and C0 are the two pivotal
unblockers** — almost everything downstream waits on one of them. Start U1 and C0 first and
staff them strongest; they gate the most parallel work.

`X3` additionally waits on **customer data** (external dependency) — request the representative
and largest designs early so it isn't the late blocker.

---

## 5. Delegation safety — shared-file contention

Parallel subagents editing the **same file** will conflict. The main contention point:

- **`OdbDesignTests/CMakeLists.txt`** is touched by U1 (refactor), then U3/U4/U5/U6/U7 (each
  adds test sources). **Sequence U1 first** (it owns the refactor), then let Wave-2 agents add
  *separate test files*; coordinate the CMake edits (one agent owns CMake wiring, or split into
  per-suite `.cmake` includes so additions don't collide).
  **Done 2026-12-02 ([#662](https://github.com/nam20485/OdbDesign/pull/662)):** the per-workstream
  includes exist. A workstream registers its tests in its own `OdbDesignTests/cmake/<workstream>.cmake`
  (`target_sources`), never in the `add_executable` list. Wave 2's three PRs conflicted in that list
  on every base-merge; later waves will not.
- **`scripts/release_readiness.py` / registry**: C2 extends probes; X2 builds the aggregator.
  Give the checker engine a single owner per wave to avoid merge churn; C2/X2 add evaluators
  against a stable interface.
- **Commercial `CMakeLists.txt` / package workflow**: C0 owns the repair; C1/C3 add tests/steps
  after C0 lands.
- **Protos**: C4(proto) reconciles canonical + client copies; do this in Wave 1 before any
  client sample work (C4 samples) so samples generate from the settled graph.

Rule of thumb: **one owner per shared file per wave**; partition by separate files/targets
wherever possible so subagents are truly independent.

---

## 6. How this drives the checker

- Each work item lists the checker criteria it satisfies (§1). When a subagent finishes an
  item, its criteria move from `pending`/`blocked` toward `pass`.
- Run `release_readiness.py report` between waves to see the frontier advance and confirm
  the next wave's prerequisites are actually green before delegating it.
- `validate --profile eval` is the final Wave-4 gate; `--profile production` adds K8S/upgrade
  hardening (X4 production scope + later soak/chaos items not in this eval graph).

---

## 7. Suggested kickoff

Delegate **Wave 1** now as parallel subagents: U0, U1, U2, C0, C4(proto), X2.
Staff U1 and C0 strongest (critical-path unblockers). Request customer corpus data in
parallel so X3 isn't blocked later. Re-run the checker after Wave 1 merges to confirm the
Wave-2 frontier is unblocked, then delegate Wave 2.

---

## 8. Parked / later-phase (NOT in the eval graph)

- **Client↔server version gating (handshake).** DEFERRED to production hardening (user
  directive 2026-11-20: KISS / later phase). No mechanism exists today (no version RPC,
  interceptor, or REST versioning). Not an eval blocker because the eval ships clients +
  server **version-locked together** (C4 synced them). When built: a `protocol_version` +
  `GetServerInfo` RPC + gRPC metadata interceptor (`FAILED_PRECONDITION`) + REST `426 Upgrade
  Required`, with a declared supported-range policy. Cheap precursor worth doing first:
  **`buf breaking`** in CI against the last released proto descriptor to catch *accidental*
  wire breaks (the field-number reuse that caused the current drift). Root discipline:
  protobuf additive-only evolution + `reserve` removed tags.

---

## 9. Closure wave — driven by the measured gap (added 2026-12-03, awaiting go/no-go)

**Where the number is.** At `f81e731e` on this PR's branch, with U5 and U6 included (only test changes followed): handwritten lines **84.71%** (8401 of 9917), functions 84.8% (974 of 1149), branches 46.3% (10169 of 21972) (CI coverage lane, run 47265031451). Before U6, at the head of [U5](https://github.com/nam20485/OdbDesign/pull/662) (`08d0a6f8`), the same lane measured 81.52% (8084 of 9917), so U6 recovered 317 lines. 90% means 8926 lines: **525 more**. The table below counts misses per file from that lane's raw `coverage.info`.

**Where the missed lines are** (all 1,516 missed at that head; 525 of them must be covered to reach 90%):

| Area | Missed | Largest files |
|---|---|---|
| REST controllers (`OdbDesignServer/Controllers`) | 332 | `FileModelController` 236 (three route handlers never called, each with its route lambda: the two attribute-list routes and the POST `/filemodels` upload), `FileUploadController` 56, `DesignsController` 34 |
| File-model parsers (`OdbDesignLib/FileModel/Design`) | 538 | `EdaDataFile` 125, `FeaturesFile` 104, `FileArchive` 48, `StandardFontsFile` 46, `ComponentHeightTracer` 42, `ToolsFile` 36, `ComponentsFile` 33, `AttrListFile` 26, `NetlistFile` 19. Mostly error paths, plus 18 of the tree's 26 deleting destructors of objects that are never destroyed. The tracer's 42 are its constructor's environment-variable parsing, the unused `getCompKey`, and the bodies of three log helpers that the U6 suite only calls with the gate closed |
| Server services (`OdbDesignServer/Services`) | 158 | `OdbDesignServiceImpl` 101, `DesignStreamWalker` 37, `StreamSpoolCache` 12 |
| `OdbDesignLib/App` | 101 | `DesignCache` 73 (two functions never called, `LogFailedStateRecordError` and `ResyncLruEstimate`), `OdbAppBase` 16 |
| CLI and app hosts (`OdbDesignApp/`, and `OdbDesignServer/` outside the two directories above) | 149 | `OdbDesignApp.cpp` 63 (0%), `OdbServerAppBase` 35, `OdbDesignServerApp` 29, `GrpcServiceConfig` 22 |
| Product model, Utils, everything else | 238 | `Design.cpp` 57, `libarchive_extract` 39, `Utf8Sanitizer` 23, `ArchiveExtractor` 23, `WorkQueueLoopThread.h` 20 |

**Proposed workstreams.** Four agents, one worktree and one CMake fragment each, as in Wave 2, landing together as one PR after U6 so that the strict up-to-date rule costs one approval round instead of four.

| ID | Workstream | Target (lines) | What the tests do | Prerequisite |
|---|---|---|---|---|
| **V1** | REST surface | +250 | Extend U3's real-HTTP harness to call every registered route of every controller, including the handlers no test calls today (the two attribute-list routes, the POST `/filemodels` upload handler) and their error branches | U3 ([#661](https://github.com/nam20485/OdbDesign/pull/661)) |
| **V2** | gRPC service branches | +150 | Real-transport calls for the uncovered branches of `OdbDesignServiceImpl`, `DesignStreamWalker` and the remaining services: failure paths, batch boundaries, cancellation | U4 ([#659](https://github.com/nam20485/OdbDesign/pull/659)), U6 |
| **V3** | app hosts as real processes | +110 | Run the real `OdbDesignApp` and server binaries through their argument and lifecycle paths under coverage, so their own counters are captured. The pipeline's initial + runtime capture is what should make this work; confirm with one test before building the suite | none |
| **V4** | file-model remainder | +200 | The `FileArchive` suite that U5 lists and deferred (load and save paths, extraction failures), and error-path suites for the parsers listed above | U5 ([#662](https://github.com/nam20485/OdbDesign/pull/662)) |
| **V5** | shared parsed-design fixture | CI time | One parse of each real design per suite (`SetUpTestSuite`), usable by V1–V4 and by the existing suites. The coverage lane's test phase takes 40 minutes for 770 tests because most tests re-parse a design, at about 13 seconds each in that build | none |

**Arithmetic.** U6 was estimated at +250 here and measured +317, which leaves 525 to find. V1 to V4 target 710 in total (250 + 150 + 110 + 200): 525 of them reaches 90.0%, all of them 91.9% (9111 of 9917). Targets will not all be met in full. What remains is code that cannot execute in a test: the never-destroyed objects' deleting destructors (26) and the no-op `Save()` methods (plan §5.8).

**Decisions for you.**

1. Go or no-go for this wave, as one PR after U6.
2. Dead code in the product model: `Design::BuildVias()` is defined and never called, and the calls to `BuildNoneNet()` and `BreakSinglePinNets()` are commented out in `Design::Build` (`Design.cpp:139-140`). Delete them, or wire them in? Deleting is the cheaper and more honest option unless they are planned work.
3. Lines that cannot execute (about 100): exclude them from the denominator with a documented list, as M0 did for generated code, or keep them in and accept a ceiling about one point lower?
