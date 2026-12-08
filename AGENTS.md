# AGENTS.md - Coding Agent Instructions for OdbDesign

## Project Overview

OdbDesign is a C++ library for parsing and working with ODB++ design files (PCB manufacturing format). It uses CMake for building, vcpkg for dependency management, and GoogleTest for testing.

---

## Branching & Merge Flow

- **Default branch:** `development`
- **Integration branch:** `nam20485` — every feature branch is cut **from `nam20485`** and its PR targets **`nam20485`** as the base.
- **Feature branch naming:** `nam/<feature>` (e.g. `nam/argocd`, `nam/unified-clang-build`).

Merge flow (left to right):

```text
nam/<feature>  →  nam20485  →  development (default)  →  staging  →  main  →  release
```

- CI triggers (CMake multi-platform, code coverage, dependency review, Docker publish) are configured for `["development", "staging", "main", "release", "nam20485"]`; pushes to `nam/*` feature branches are NOT built — only PRs gate those (see `.github/workflows/cmake-multi-platform.yml`).
- `release` is fed from `main`; the release workflow fires on `repository_dispatch`.
- `production` is a **defunct legacy branch** — abandoned, absent from every CI trigger list, and not part of the flow. Do not promote to it, merge from it, or treat its contents as current.

### Merge method

**All merges are merge commits — `gh pr merge --merge`. Never squash and never rebase any PR, on any branch pair** (`nam/<feature>` → `nam20485` included).

- Rebase is fine only on a private, never-pushed branch. Once commits are published, merge them; rewriting published commits desyncs the merge base for everyone downstream.
- Squash is prohibited everywhere (directive 2026-09-10; the earlier "squash + delete-branch" allowance for feature PRs is revoked). Squash leaves no patch-equivalent commits behind, so the source branch reads as permanently unmerged and downstream merge bases desync — the same failure shape as the April 2026 replay described below.
- **Enforced server-side since 2026-09-10:** all three rulesets set `pull_request.allowed_merge_methods: ["merge"]` (read from the rulesets API 2026-12-08) — the merge-method dropdown offers nothing else on any base, and repo policy is the same either way: always merge. Per the ruleset history: `169324` (development) still allowed squash and rebase in its 2026-09-06 version and was merge-only by 2026-09-10; `169360` (main/release/staging/production) has been merge-only since 2026-09-08; `186765` (nam20485) carried the merge-only rule from 2026-09-10, dropped it on 2026-09-12, and has carried it again since 2026-11-20 (an earlier note here, verified 2026-11-08, recorded its absence — correct at that date). **UI trap to know:** GitHub's "Update branch" split-button on an out-of-date PR offers "Update with rebase" in its dropdown — that is a rebase (it rewrites the PR branch server-side and force-pushes; commits get committer `GitHub <noreply@github.com>`). It is disabled by the merge-only ruleset on the bases above, but never use it anywhere: always click **"Update branch"** (merge). If a PR branch is rewritten anyway, remote is canonical — verify `git diff origin/<branch> <local>` is empty and `git cherry` shows no unique `+` commits before resetting local to remote.

**Do not re-add `required_linear_history` to ruleset `169360`** (covers `main`, `release`, `staging`, `production`). It rejects merge commits while that same ruleset's `pull_request.allowed_merge_methods` permits only `["merge"]` — an unsatisfiable pair that makes those four branches unmergeable through any PR, leaving hand-rebase plus admin force-push as the only route in. That is what happened in April 2026: ~270 of `development`'s commits were replayed onto `main` with new SHAs, so the branches reported ~320 ahead / ~500 behind each other while `git cherry` showed 259 of them were patch-identical. It also dragged the merge base back to 2025-07-08, making a later real merge cost 148 conflicted files. Removed 2026-09-08, when `main` and `release` were re-baselined onto `development` (rollback tags: `backup/main-pre-rebaseline-20260908`, `backup/release-pre-rebaseline-20260908`).

Required checks differ per branch — check before waiting on CI:

| Branch | Ruleset | Required status checks |
|---|---|---|
| `nam20485` | `186765` | `Codacy Static Code Analysis`, `CodeQL`, `Analyze (actions)`, `Analyze (c-cpp)`, `Analyze (javascript-typescript)`, `dependency-review`, `Codacy Coverage Variation`, `Codacy Diff Coverage` — **no CMake builds**; `strict: true`. `Codacy Coverage Variation` and `Codacy Diff Coverage` are posted by Codacy after the `Linux Coverage` job finishes, several minutes after everything else — not missing, just late. Also enforces (non-check rules, verified via the rulesets API 2026-12-08): a pull request rule (see below), CodeQL code scanning (high+ security, errors), code quality (errors), code coverage ≥60% with max drop 5 |
| `development` | `169324` | `CMake-Multi-Platform-Build` × 3 — `(windows-2022, x64-release)`, `(ubuntu-24.04, linux-dynamic-release)`, `(macos-15, macos-release)` — plus `Generate-Submit-SBOM`, `Codacy Static Code Analysis`, `dependency-review`; `strict: true`. Also enforces (non-check rules, verified via the rulesets API 2026-12-08): a pull request rule (see below), CodeQL code scanning (high+ security, errors), code quality (errors), code coverage ≥60% with max drop 70 |
| `main`, `release`, `staging`, `production` | `169360` | Same three `CMake-Multi-Platform-Build` legs as `development`, plus `Generate-Submit-SBOM`, `Codacy Static Code Analysis`, `dependency-review` **and `Docker-Build-and-Publish`**; `strict: true`. Also enforces (non-check rules, verified via the rulesets API 2026-12-08): a pull request rule (see below), CodeQL code scanning (high+ security, errors), code quality (errors), code coverage ≥70% with max drop 70 |

Two requirements on `169360` were unsatisfiable and were removed on 2026-09-08 — do not reintroduce either:

1. **`required_linear_history`** — see above; it contradicted `allowed_merge_methods: ["merge"]`.
2. **Required check `CMake-Multi-Platform-Build (ubuntu-24.04, linux-release)`** — no workflow produces that context. The matrix switched to `linux-dynamic-release` because the `linux-release` preset loads two protobuf copies and SIGABRTs (see `docs/completed/linux-dynamic-release-plan.md`). Verified against the 25 most recent CMake runs on every branch: all 21 that spawned the job reported `linux-dynamic-release`, zero reported `linux-release`. With `strict_required_status_checks_policy: true` the context stayed permanently "expected", so PRs could never satisfy required checks. Renamed to `(ubuntu-24.04, linux-dynamic-release)`.

`169360` requires 1 approval with `require_code_owner_review` and `require_last_push_approval`, which a solo maintainer cannot satisfy on their own PR (the last pusher is always the author) — that was why promotions needed `--admin`. **All three rulesets carry a `pull_request` rule** (read from the rulesets API 2026-12-08; most recent changes in the ruleset history: `186765` 2026-11-23, `169324` and `169360` 2026-11-28). An earlier version of this note said those review requirements had been removed from every ruleset on 2026-11-01 (verified via the rulesets API 2026-11-08); the ruleset version history (read 2026-12-08) does not bear that out: `169324` and `169360` carry a `pull_request` rule in every retained version (back to 2026-09-06 and 2026-09-08 respectively), each requiring an approving review and approval of the most recent push by someone other than the pusher — and `169360` code-owner review as well — including in their 2026-11-01 versions. Only `186765`'s `pull_request` rule was removed (2026-09-12) and re-added (2026-11-20).

| Ruleset | Approvals | Code-owner review | Also required |
|---|---|---|---|
| `169324` development | 1 | no | merge only; stale approvals dismissed on push; review threads resolved; the most recent push approved by someone other than the pusher |
| `169360` main/release/staging/production | 1 | **yes** | same |
| `186765` nam20485 | 0 | no | same. With the count at 0, the ruleset still requires approval of the most recent push by someone other than the pusher (`require_last_push_approval: true`), and the merge box asked for one on 2026-12-02: "At least 1 approving review is required by reviewers with write access" and "New changes require approval from someone other than the last pusher". Every PR merged into `nam20485` since 2026-12-02 has carried an approving review from an account other than the one that pushed its last commit: [#661](https://github.com/nam20485/OdbDesign/pull/661), [#660](https://github.com/nam20485/OdbDesign/pull/660) and [#662](https://github.com/nam20485/OdbDesign/pull/662) approved by `intelagentone`, [#672](https://github.com/nam20485/OdbDesign/pull/672) approved by `nam20485` and pushed by `at-autobot` (read from the PR and workflow-run APIs 2026-12-08). The five PRs merged on 2026-11-21 after the rule returned ([#663](https://github.com/nam20485/OdbDesign/pull/663) to [#667](https://github.com/nam20485/OdbDesign/pull/667)) carry no approving review. The ruleset version in force that day already required one (`require_last_push_approval: true` in its version of 2026-11-20, read from the ruleset history 2026-12-08), so they can only have been merged through the administrator bypass — the practice the no-`--admin` directive below ended |

In every case the approval must come from someone other than the last pusher, so the account that pushed cannot satisfy it; in practice the approval comes from `intelagentone`. The last-push rule means **every push resets it**: push first, then get the approval (an approval followed by a push is dismissed). **Never `--admin`** (user directive, November 2026). Each ruleset lists one bypass actor, the repository-admin role with mode `always` (read from the rulesets API 2026-12-08), so nothing in them stops an administrator from merging a PR that fails a rule: they hold through this directive, not through enforcement. For `169360`, code-owner review on top of the non-pusher rule means a PR to those four branches cannot be pushed by `@nam20485`, the only owner in `.github/CODEOWNERS`: the author cannot approve their own PR, so no code-owner approval exists. Such a PR has to be pushed by another account (not yet exercised by a promotion).

An approval from `intelagentone` can also arm auto-merge on the PR (`autoMergeRequest`, method merge — it was armed on https://github.com/nam20485/OdbDesign/pull/660 from 2026-11-23 until it was turned off on 2026-12-02). With auto-merge armed and required checks green, the approval merges the PR instantly. Check `autoMergeRequest` and run `gh pr merge <n> --disable-auto` before asking for an approval that must not merge yet.

For docs- or workflow-YAML-only changes the C++ builds cannot detect a regression; `Analyze (actions)` is the applicable check for workflow edits. `gh pr merge --merge` is the pragmatic route in that case (never `--admin`: the approval described above is the route). Note `tag.gpgsign = true` locally and `required_signatures` is on every ruleset, so commits must be signed — and scripted `git tag` blocks on a passphrase prompt without a TTY (use `git update-ref refs/tags/...` for lightweight tags).




---

## Build Commands

### Prerequisites

- CMake 3.21+
- vcpkg (set `VCPKG_ROOT` environment variable)
- C++17 compiler (MSVC, GCC, or Clang)

### Configure (Linux)

```bash
cmake --preset linux-debug             # Debug build
cmake --preset linux-dynamic-release   # Release build (main Linux release; shared protobuf/gRPC)
```

### Configure (Windows)

```bash
cmake --preset x64-debug        # Debug build
cmake --preset x64-release      # Release build
```

### Build

```bash
cmake --build --preset linux-debug
cmake --build --preset linux-dynamic-release
cmake --build --preset x64-release
```

### Clean Build

```bash
cmake --build --preset linux-debug --clean-first
```

---

## Test Commands

### Run All Tests

```bash
ctest --preset linux-debug
ctest --preset linux-dynamic-release
ctest --preset x64-debug
```

### Run Single Test

```bash
# Using ctest with test name pattern
ctest --preset linux-debug -R <TestName>

# Example: Run specific test
ctest --preset linux-debug -R BasicAssertions
ctest --preset linux-debug -R Test_DesignOdb

# Run tests with verbose output
ctest --preset linux-debug -R <TestName> -V

# Run test executable directly
./out/build/linux-debug/OdbDesignTests/OdbDesignTests --gtest_filter=<TestSuite>.<TestName>

# Example: Run single test directly
./out/build/linux-debug/OdbDesignTests/OdbDesignTests --gtest_filter=TestTest.BasicAssertions
./out/build/linux-debug/OdbDesignTests/OdbDesignTests --gtest_filter=FileArchiveLoadFixture.Test_SampleDesign*
```

### Run Tests in Parallel

```bash
ctest --preset linux-debug -j$(nproc)
```

---

## Linting & Static Analysis

- The project uses SonarLint integration via `compile_commands.json`
- Compilation database is generated automatically by CMake (`CMAKE_EXPORT_COMPILE_COMMANDS ON`)
- Compiler warnings enabled: `-Wall -Wextra -Wpedantic` (GCC/Clang), `/W4` (MSVC)

---

## Code Style Guidelines

### Naming Conventions

| Element | Convention | Example |
|---------|-----------|---------|
| Classes/Structs | PascalCase | `Design`, `FileArchive`, `NetRecord` |
| Functions/Methods | PascalCase | `GetNets()`, `ParseFileModel()`, `BuildNets()` |
| Member variables | m_ prefix + camelCase | `m_name`, `m_pFileModel`, `m_netsByName` |
| Local variables | camelCase | `pNetRecord`, `componentNumber` |
| Constants | SCREAMING_SNAKE_CASE or inline static | `NONE_NET_NAME`, `COMMENT_TOKEN` |
| Namespaces | PascalCase, nested | `Odb::Lib::ProductModel`, `Odb::Test` |
| Enums | PascalCase for enum, UPPER for values | `BoardSide::Top`, `Polarity::Positive` |
| Type aliases | PascalCase + typedef | `Vector`, `StringMap` |

### File Organization

```
OdbDesign/
├── OdbDesignLib/           # Main library
│   ├── FileModel/          # File parsing models
│   │   └── Design/         # ODB++ design file parsers
│   ├── ProductModel/       # High-level design objects
│   ├── App/                # Application utilities (cache, routes)
│   └── protoc/             # Protocol buffer definitions
├── OdbDesignServer/        # gRPC + REST server (Crow for REST, grpc Services/)
├── OdbDesignApp/           # CLI application
├── OdbDesignTests/         # Test suite
│   └── Fixtures/           # Test fixtures
└── Utils/                  # Shared utilities
```

### Header Files

```cpp
#pragma once  // Always use #pragma once, not include guards

// Includes: relative paths from component root
#include "../odbdesign_export.h"
#include <string>
#include <memory>
#include <vector>

namespace Odb::Lib::ProductModel
{
    class ODBDESIGN_EXPORT Design : public IProtoBuffable<Protobuf::ProductModel::Design>
    {
        // ...
    };
}
```

### Implementation Files

```cpp
#include "Design.h"  // Own header first
#include "Package.h"
#include "Logger.h"
#include "../enums.h"
#include <memory>

namespace Odb::Lib::ProductModel
{
    // Implementation...
}
```

### Include Order

1. Corresponding header (e.g., `Design.cpp` includes `"Design.h"` first)
2. Project headers (relative paths)
3. System/STL headers (`<string>`, `<vector>`, `<memory>`)
4. External library headers (`<gtest/gtest.h>`)

### Smart Pointers

- Use `std::shared_ptr` for shared ownership
- Use `std::unique_ptr` for exclusive ownership
- Use `std::make_shared` and `std::make_unique`

```cpp
auto pDesign = std::make_shared<Design>();
auto pMessage = std::make_unique<Protobuf::ProductModel::Design>();
```

### Error Handling

- Return `bool` for success/failure in parsing/building methods
- Use `nullptr` checks for pointer parameters
- Use custom `parse_error` exception for file parsing errors

```cpp
bool Design::Build(std::shared_ptr<FileModel::Design::FileArchive> pFileModel)
{
    if (pFileModel == nullptr) return false;
    // ...
}

// Parsing errors
throw_parse_error(m_path, line, token, lineNumber);
```

### Const Correctness

- Mark getters as `const`
- Use `const auto&` for iterating over collections

```cpp
const Net::Vector& GetNets() const;
const std::string& GetName() const;

for (const auto& pNet : m_nets) { /* ... */ }
```

### Type Definitions

Define `Vector` and `StringMap` typedefs for container types:

```cpp
typedef std::vector<std::shared_ptr<Design>> Vector;
typedef std::map<std::string, std::shared_ptr<Design>> StringMap;
```

### Constants

Use `constexpr inline static` for class constants:

```cpp
constexpr inline static const char* NONE_NET_NAME = "$NONE$";
constexpr inline static bool CLIP_FILEMODEL_AFTER_BUILD = false;
```

### MANDATORY: protobuf Maps — iteration-only access (issue #599)

**Never call `find()`, `at()`, `count()`, `operator[]`, `contains()`, `erase(key)`, or `insert` on a `google::protobuf::Map`.** Under the vcpkg `x64-linux-dynamic` layout each DSO carries its own absl hash seed (`kSeed` exists separately in the exe, `libOdbDesign.so`, `libre2.so`, `libgpr.so`, and `libprotobuf.so`'s hidden copy), so a Map insert performed in one DSO and a hashed lookup performed in another can miss each other and mint duplicate keys — the StepHdr `find()` flake (#599). Use iteration-based (hash-free) lookups instead. (Structural alternatives exist — e.g. full static linking of absl+protobuf+libOdbDesign into each final binary — but the hash-free fix is the adopted one; revisit only if real `find()` semantics are ever needed.)

---

## Testing Patterns

### MANDATORY: No grep-style pseudo-validation (user directive 2026-11-07, reinforced 2026-11-20)

# 🚫🚫🚫 NO FAKE TESTS. NO GREP-STYLE "COVERAGE". NO SIMULATED WORKFLOWS. EVER. 🚫🚫🚫

**NEVER write or accept a test, CI verification step, or self-check whose assertion is "this string exists in this file/config/log" used as proof that a runtime behavior works. THIS APPLIES EVERYWHERE: unit tests, integration tests, CI workflow steps, POCs, and agent self-verification. NO EXCEPTIONS!!!!!**

**A TEST THAT DOES NOT EXERCISE PRODUCTION CODE AND ASSERT A REAL OUTCOME IS NOT A TEST. IT IS A LIE THAT INFLATES COVERAGE AND HIDES RISK. DELETE IT. DO NOT WRITE IT. DO NOT ACCEPT IT IN REVIEW!!!!!**

- A grep-style check validates the *description* of the wiring, not the wiring. It has ZERO power to observe an HTTP round-trip, an exit code, a build result, or a restored artifact.
- EVERY validation MUST exercise the real code path and assert on real outcomes: run the actual command and check its exit code, do a write-then-read-back round-trip, compare produced artifacts, or query the external system's state through its API.
- **STRING PRESENCE IS NEVER PROOF OF RUNTIME BEHAVIOR!!!!!** Finding `"foo"` in a file does not mean `foo` ran, worked, served a request, parsed a design, or returned the right bytes.
- **DO NOT name a test `Integration`, `Performance`, `ErrorHandling`, `Workflow`, `Stress`, or `Concurrency` unless it ACTUALLY integrates production components, measures production performance, or exercises production error/concurrency paths. A misleading name on a fake test is doubly banned!!!!!**
- If a true end-to-end round-trip is genuinely impossible in a given context, the check MUST be labeled partial in its own output — NEVER presented as verification.

#### ❌ BANNED — real examples DELETED from this repo on 2026-11-20 (do NOT reintroduce these patterns):

```cpp
// ❌ BANNED: "integration workflow" that only checks files exist + sleeps. Parses NOTHING.
EXPECT_TRUE(std::filesystem::exists(designPath));   // ← this is NOT "the design loaded"
EXPECT_GT(std::filesystem::file_size(designPath), 0);
std::this_thread::sleep_for(std::chrono::milliseconds(10));  // ← "simulated processing" = LIE

// ❌ BANNED: a local simulate function stood in for the real product pipeline.
ProcessingResult simulateDataProcessing(const std::filesystem::path& p) { /* sleeps, returns size */ }
EXPECT_TRUE(result.success);   // ← proves the SIMULATION ran, not OdbDesign

// ❌ BANNED: create a corrupt file, then NEVER feed it to OdbDesign.
auto corrupt = TestUtils::createManagedTempFile("corrupted data", ".tgz");
EXPECT_TRUE(std::filesystem::exists(corrupt->path()));  // ← the parser was never invoked!

// ❌ BANNED: "performance test" benchmarking the STL, not the product.
std::vector<char> buffer(1024*1024); benchmarkFunction([&]{ return buffer.size(); }, 50);
EXPECT_LT(vectorAllocTime.count(), 50000);  // ← measures std::vector, NOT OdbDesign

// ❌ BANNED: grep a config/source for a string and call the wiring "verified".
EXPECT_NE(configText.find("ClearTextPassword"), std::string::npos);  // ← proves nothing runs
```

#### ✅ REQUIRED — what a real test looks like:

```cpp
// ✅ REAL: parse an actual design and assert actual parsed values.
auto pDesign = cache->GetDesign("designodb_rigidflex");
ASSERT_NE(pDesign, nullptr);
EXPECT_EQ(pDesign->GetSteps().size(), expectedStepCount);   // independent expected value

// ✅ REAL: write through the API, then read back and compare bytes/fields.
auto status = stub->Upload(&ctx, req, &resp);
ASSERT_TRUE(status.ok());
EXPECT_EQ(ReadFileBytes(storedPath), uploadedBytes);        // round-trip, not existence

// ✅ REAL: run the process and assert its exit code + that no socket opened.
int rc = RunServerWithExpiredLicense(...);
EXPECT_EQ(rc, 1);
EXPECT_FALSE(IsPortListening(restPort));                    // real behavior, real outcome

// ✅ REAL: stream over gRPC and compare reassembled content to the monolith.
ASSERT_TRUE(stream.ok());
EXPECT_EQ(reassembledBytes, monolithicBytes);               // wire equivalence
```

**Legitimate string assertions are FINE** when the string IS the product's output (e.g. a formatter, `Utf8Sanitizer`, ETag generation, serialized JSON, log output when logging is the behavior under test). The ban is on string-presence used as a SUBSTITUTE for exercising runtime behavior — not on asserting real output.

- Canonical incident #1 (why this rule exists): the "Verify NuGet Feed Credentials (Non-Windows)" CI step grepped `nuget.generated.config` for `ClearTextPassword`/`defaultPushSource` and passed on every run while every actual feed write had been failing for 9 months ("Account has reached its billing limit", surfaced only as a non-fatal nuget warning). The grep provided false confidence and hid the outage. Fixed in #618 (2026-11-08) with a real push-then-restore round-trip tripwire.
- Canonical incident #2 (2026-11-20 purge): `IntegrationTests.cpp`, `PerformanceTests.cpp`, and `EnhancedTests.cpp` were DELETED entirely — every test simulated workflows, benchmarked the STL, or checked file existence while asserting nothing about OdbDesign. They inflated the test count and (via fixtures) coverage while providing ZERO assurance. **DO NOT RECREATE THEM. Real replacement suites are tracked in `docs/plan/test-coverage-and-evaluation-validation-plan/`.**

### Registering New Test Files

New test sources are **not** added to the `add_executable(OdbDesignTests …)` list in `OdbDesignTests/CMakeLists.txt`. Every workstream edits that list at once, so parallel branches conflicted in it on every base-merge. Each workstream registers its files in its own fragment instead, `OdbDesignTests/cmake/<workstream>.cmake`:

```cmake
target_sources(OdbDesignTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/SomethingTests.cpp")
```

The hook at the end of `OdbDesignTests/CMakeLists.txt` includes every `cmake/*.cmake` file (a `CONFIGURE_DEPENDS` glob), so a new fragment is picked up on the next build with no other edit. `CMAKE_CURRENT_SOURCE_DIR` is still `OdbDesignTests/` inside a fragment (an `include()` does not change it). `set_source_files_properties(...)` for a fragment's files belongs in the same fragment. Since 2026-12-02 ([#662](https://github.com/nam20485/OdbDesign/pull/662)).

### Test Fixture Pattern

```cpp
class TestDataFixture : public testing::Test
{
public:
    TestDataFixture();
protected:
    virtual void SetUp() override;
    virtual void TearDown() override;
    static std::filesystem::path getTestDataDir();
};

TEST_F(TestDataFixture, TestDataDirDirectoryExists)
{
    EXPECT_TRUE(exists(getTestDataDir()));
}
```

### Test Naming

- Pattern: `<Feature>_<Scenario>_<ExpectedResult>`
- Example: `Test_DesignOdb_RigidFlexDesign_CanHasCorrectData`

### Assertions

- Use `ASSERT_*` for fatal assertions (stops test on failure)
- Use `EXPECT_*` for non-fatal assertions (continues test)

```cpp
ASSERT_TRUE(success);           // Fatal
EXPECT_EQ(actual, expected);    // Non-fatal
ASSERT_NE(findIt, map.end());   // Fatal - must find element
```

### Test Data

Test data is located via `ODB_TEST_DATA_DIR` environment variable.
Test designs are in `.tgz` format (ODB++ archives).

**MANDATORY: the shared test-data directory is read-only. Never hand `FileArchive` a path under `ODB_TEST_DATA_DIR`.** Parsing a design writes to disk: extraction unpacks the archive in place next to itself (`<dir>/<archive-stem>/`, overwrite-all — `Utils/ArchiveExtractor.cpp`), so a test that parses an archive straight out of the shared directory rewrites files that another test process may be reading at that moment, and the reader fails with `Parse error`. It only takes two processes loading the same design: `ctest -j`, the coverage lane (`scripts/coverage.sh` runs `-j "$(nproc)"`), or two sessions on one machine. Reproduced 2026-12-02: two such tests passed 6/6 serially and failed 4/12 as a pair; with a read-only copy of the data directory every unfixed test fails and every fixed one passes — that is the check to run when touching one. Every test that parses a real design uses an isolated copy:

- `TEST_F(FileArchiveLoadFixture, …)`: `getIsolatedDesignPath("design.tgz")`.
- anything else: `Fixtures/IsolatedDesignArchive.h` — `const auto pCopy = Odb::Test::Fixtures::IsolatedDesignArchive::TryCopy("design.tgz"); if (pCopy == nullptr) { GTEST_SKIP() << "design.tgz not available"; }` then `FileArchive archive(pCopy->path().string());`. The scratch directory goes away when `pCopy` leaves scope. The header includes nothing but standard headers, so `ParserOnlyHeaderTests.cpp` may use it too.

---

## External Rules & Instructions

### Cursor Rules

Removed 2026-11 (commit `7ba9cec`): `.cursor/rules/openmemory.mdc` and the root `openmemory.md` were deleted as unused AI tooling config; no Cursor rules remain in this repo (`.cursor/` only holds `plans/`).

### Copilot Instructions

See `.github/copilot-instructions.md` for:

- Remote instruction modules at `nam20485/agent-instructions`
- Tool and automation protocols
- Dynamic workflow orchestration
- URL translation for raw GitHub content

---

## Learned User Preferences

- Keep OdbDesign local test env vars in `~/.bashrc` (`ODB_TEST_DATA_DIR`, `ODB_TEST_ENVIRONMENT_VARIABLE`) for routine `ctest` runs on this machine.
- The vcpkg upgrade to baseline `4f6d4ae8` (`grpc 1.81.1`, `protobuf 6.33.4#2`) is the accepted target; revert future baseline bumps only if they break the gRPC/protobuf build.

## Learned Workspace Facts

- Release-only SIGABRT on `GET /filemodels/<design>/matrix/matrix` comes from dual static protobuf descriptor pools in `libOdbDesign.so` and `OdbDesignServer`; use `linux-dynamic-debug` / `linux-dynamic-release` presets (`VCPKG_TARGET_TRIPLET=x64-linux-dynamic`) for a single shared protobuf runtime.
- The CI vcpkg binary cache lives on GitHub Packages (NuGet feed, `nuget.pkg.github.com/nam20485`). Feed writes were silently broken for ~9 months and repaired in #618 (2026-11-08): v3 push URL, `GITHUB_TOKEN` auth, and a readwrite round-trip tripwire. `vcpkg-cache-warm.yml` keeps the cache warm and self-heals gaps.
- Target `grpc` in `vcpkg.json` must include feature `codegen` so fresh triplet installs export `gRPC::grpc++_reflection` (host-only codegen is insufficient).
- vcpkg baseline is `4f6d4ae8247b2dcae554555a135e52bb449dd524` (supersedes the old `d1ff36c` / `grpc 1.71.0#3` pin); it resolves to `protobuf 6.33.4#2`, `grpc 1.81.1`, `zlib 1.3.2#2`, `libarchive 3.8.7`, `crow 1.3.3` and compiles cleanly. The earlier `059d760` baseline's gRPC break (`glob.cc` `std::any_of`) does not recur here. `vcpkg.json` `overrides` pin these exact `version#port-version` strings.
- The `"version": "X.Y.Z#N"` form (port-version embedded in the version string) is valid in `overrides`; do not split it into separate `version` + `port-version` fields.
- Pin the exact `version#port-version` for every override that has a non-zero port-version (e.g. `zlib 1.3.2#2`, not `1.3.2`); a missing/wrong port-version resolves to a different build and forces vcpkg to rebuild the whole dependency chain from source.
- All native presets (`linux-*`, `x64-*`, `macos-*`) share one vcpkg installed tree at `out/vcpkg_installed` (`VCPKG_INSTALLED_DIR` in `CMakePresets.json`): dependencies rebuild only when `vcpkg.json`/baseline/triplet changes, and wiping a build dir never touches them. The MinGW presets keep per-build-dir trees (a cross-compiler under the `x64-linux` triplet name must not share with native builds). Explicit-path consumers (Dockerfile, the `cmake-multi-platform.yml` artifact step, `scripts/compress-artifacts.sh`, `scripts/compile-protobuf.ps1`) point at the shared dir.
- After a protobuf major bump (e.g. 29→33), stale generated `.pb.h`/`.pb.cc` from the old protoc fail with "Protobuf C++ gencode is built with an incompatible version" / missing `map_field_inl.h`; wipe the build dir and reconfigure so protoc regenerates them — don't try to compile stale gencode (dependencies are safe; they live in the shared `out/vcpkg_installed` tree outside the build dirs).
- Local test fixtures live in sibling repo `OdbDesignTestData`: set `ODB_TEST_DATA_DIR=/home/nam20485/src/github/nam20485/OdbDesignTestData/TEST_DATA`; design `.tgz` archives at `TEST_DATA/` root, small file-reader fixtures under `TEST_DATA/FILES/`.
- Also set `ODB_TEST_ENVIRONMENT_VARIABLE=ODB_TEST_ENVIRONMENT_VARIABLE_EXISTS` for CrossPlatform env tests; these vars are not baked into CMake presets.
- `OdbDesignServer` loads designs via `--designs-dir`, not `ODB_TEST_DATA_DIR`.
- `CommandLineArgs` treats tokens starting with `/` as flags, so absolute paths after `--designs-dir` parse as boolean `true`; use relative paths (e.g. from `/home/nam20485/src/github/nam20485`: `OdbDesignTestData/TEST_DATA`).

## Deployment Tooling (k3s cluster + Argo CD)

- OdbDesign services deploy to the single-node k3s cluster on `debian13vm` (Tailscale `100.118.225.119`, LAN `192.168.122.200`). Until the GitOps migration lands, `scripts/deploy.ps1` remains the manual mechanism; target state is Argo CD GitOps — see `docs/plan/argocd-gitops-handoff.md` (platform handoff) and `docs/plan/argocd-deployment-plan.md` (execution plan).
- `argocd` CLI (v3.5.2, `~/.local/bin/argocd`) is logged in on this machine (context `debian13vm.tail11ba79.ts.net/argocd`); it works only from tailnet devices. Re-auth with `argocd relogin`, or `argocd login debian13vm.tail11ba79.ts.net --username admin --grpc-web --grpc-web-root-path /argocd` (both flags required — Traefik rootpath).
- An Argo CD MCP server is configured in `.zcode/config.json` (stdio, `argocd-mcp@0.9.0`, `ARGOCD_BASE_URL` set; identical to the platform repo's config). Authentication is **environment inheritance, not config**: the server process picks up `ARGOCD_API_TOKEN` from the ZCode process environment (`~/.api-keys-export.sh`, platform `mcp` account). ZCode must be launched with the var exported and restarted to load the server.
- The `mcp` account is **read-only** (`role:readonly`): MCP mutations (`sync_application`, `create/update/delete_application`, `run_resource_action`) are denied by design. Token policy: 1-year expiry — rotate with `argocd account generate-token --account mcp --expires-in 8760h`, update `~/.api-keys-export.sh`, restart ZCode. Platform source of truth: `linux-system-agent` `.agents/rules/tools.md`.
- `.zcode/` is gitignored — keep MCP configs credential-free; never commit tokens.
- Agent rule: MCP is a read-only view; early sync-triggering via the CLI; manifest/Application changes go through git on the `nam20485` deploy branch. Never `kubectl apply` / `argocd app create` / `argocd app sync --local` against app-managed resources — Argo CD selfHeal reverts them.

### What deploys what (do not conflate these three paths)

- **Publishing to `nam20485` builds and publishes the server *image*** — that is how the running `OdbDesignServer` container gets new code. It does **not** apply any Kubernetes manifest.
- **`scripts/deploy.ps1` is for initial deployment creation and non-image manifest resources** (PV/PVC, Deployments, Services, IngressRoutes, the swagger ConfigMap). It is *not* the image-update path. It does `kubectl apply` + `rollout restart` for what it manages.
- **No CI applies manifests.** The only workflows touching `kubectl`/`deploy/kube` are `.github/workflows/disabled/deploy-{eks,local-k8s}.yml`, and `deploy/` contains no Argo CD `Application`. GitOps is planned (`docs/plan/argocd-deployment-plan.md`, #568) but **not executed** — so a merged manifest change reaches the cluster only when a human runs `deploy.ps1`.

## Sibling Repositories (one product, several repos)

The service is spread across sibling checkouts under `/home/nam20485/src/github/nam20485/`. Confirm before assuming a change is complete — several artifacts have copies in more than one repo.

| Repo | Role |
|---|---|
| `OdbDesign` (this) | C++ library, gRPC/REST server, tests, protos, kube manifests, `scripts/deploy.ps1` |
| `OdbDesignServer-SwaggerUI` | **The Swagger UI / ReDoc service image.** `Dockerfile` is `FROM swaggerapi/swagger-ui:v5.11.0`, `COPY spec/ /spec`, `ENV SWAGGER_JSON=/spec/odbdesign-server-0.9-swagger.yaml`, plus `redoc/` and an nginx `templates/default.conf.template`. Published by its own `.github/workflows/docker-publish.yml` to `ghcr.io/nam20485/odbdesignserver-swaggerui:nam20485-latest` |
| `odbdesign-3d-client-prototype` | C#/.NET 3D board client; consumes gRPC; renders from `Design.fileModel` |
| `Odbdesign-info-client-india79-b` | C#/.NET info client; REST-first (`src/OdbDesignInfoClient.Services/Api/`), planned move to gRPC |
| `OdbDesignTestData` | Test fixtures; `ODB_TEST_DATA_DIR` points into its `TEST_DATA/` |
| `OdbDesign-drc` | **Not a separate repo** — a registered git *worktree* of this one, on branch `nam/drc`. `git worktree list` shows it; the daemon shell guard blocks mutating git there. Its `docs/odb_spec_user.pdf` is the offline ODB++ spec copy |
| `ODB2kicad` | Separate project; its `samples/` are useful extra ODB++ corpora (including writer-generated designs that omit optional fields) |

Both C# clients **vendor their own copy of the protos** (`odbdesign-3d-client-prototype/src/OdbDesign3DClient.Core/Protos/`, `Odbdesign-info-client-india79-b/protoc/`) and both drift silently from `OdbDesignLib/protoc/` + `OdbDesignServer/protoc/grpc/`. Nothing checks them; verify a client's vendored `service.proto` before assuming it knows about a new RPC or request field.

### The swagger/OpenAPI spec has THREE copies — know which one is served

1. **`swagger/odbdesign-server-0.9-swagger.yaml`** — the authoritative, hand-annotated source. Edit here.
2. **`deploy/kube/OdbDesignServer-SwaggerUI/swagger-spec-configmap.yaml`** — a *deploy-time generated artifact*: `scripts/deploy.ps1:129-131` runs `kubectl create configmap odbdesign-server-swagger-spec --from-file=… --dry-run=client -o yaml > $configMapPath`, then applies it (`:136`) and `rollout restart`s `deployment/odbdesign-server-swaggerui-v1` (`:143-144`). Regenerate rather than hand-edit; it is byte-reproducible from the source. **This is what k3s serves** — `deployment.yaml:36-40` mounts it over the single file via `subPath`.
3. **`../OdbDesignServer-SwaggerUI/spec/odbdesign-server-0.9-swagger.yaml`** — `COPY`d into the image at `/spec`. Now only what a **bare `docker run`** of that image serves: `compose.yml` and `compose.local.yml` bind-mount #1 over it (see below). Separate repo, so it needs its own PR *and* an image rebuild/republish to change.

**Direction of truth is one-way: #1 → #2 and #1 → #3. Never edit #2 or #3 directly.** #3 is not an independent copy to be reconciled; it is a shipped artifact that lags until someone syncs it. Verified 2026-09-15: #3 is 3,310 lines and holds **no** paths that #1 lacks (#1 has `/designs/{name}/load` extra), and still carries the pre-annotation `description: Toeprint subnets only.` text — i.e. strictly behind, so overwriting it from #1 loses nothing. Re-verified 2026-11-08: #1 has grown to 3,780 lines; #3 is unchanged at 3,310; #2 is in sync with #1 (3,786 lines — the +6 are the ConfigMap wrapper).

**Why not just #1 everywhere?** Because neither runtime can read a file out of a git checkout — #2 and #3 are *projections* of #1 into a form each runtime can consume, and the invariant to hold is "#1 is the only file a human edits."

* **#2 is forced, and deliberately committed.** A pod volume must be backed by a ConfigMap/Secret/PVC, and under GitOps Argo CD applies manifests *from git* — hence `deploy.ps1:127-131` regenerates the committed file rather than piping `kubectl create` into `apply`. Its only defect was that nothing regenerated it when #1 changed (only a deploy run did), which is why it had drifted 1,063 lines. `.github/workflows/swagger-spec-configmap-sync.yml` re-runs the deploy.ps1 command on any push to `nam20485` touching `swagger/**`, validates the result, and **detects drift loudly** — but its Contents-API commit step cannot land on `nam20485`: the ruleset's required status checks reject the `GITHUB_TOKEN` push with HTTP 409, and a personal-account ruleset has no bypass-actor shape that covers the Actions token (Integration actors must be org/source-owned — the system `github-actions` app is rejected 422; RepositoryRole bypasses are accepted but do not match the Actions actor — both tested 2026-10-18). Until the repo moves to an org or a user-owned GitHub App is wired in, a drifted #2 is healed by a PR carrying the regenerated manifest (generated-artifact class → `gh pr merge --merge`, the documented docs-only route) or a local `deploy.ps1` run; the workflow serves as the tripwire. Size headroom: #1 is ~125 KB, #2 is ~140 KB, against etcd's ~1 MiB per-object limit.
* **#3 is a choice, and compose no longer depends on it.** Baking the spec made the image self-contained for a bare `docker run`, which is still true for that case. But `compose.yml` and `compose.local.yml` now bind-mount #1 over `/spec/odbdesign-server-0.9-swagger.yaml` on the `swagger-ui` service — the same single-file mount k3s uses — so compose always serves the canonical spec regardless of how old the image's baked copy is. #3 only matters for someone running the image with no mount.

Consequence for a spec change today: #1 is edited, #2 is kept current by CI, compose serves #1 directly — so the **only** stale surface left is a bare `docker run` of the image, until #3 is synced and the image republished (M0.6). Say which copies a spec change touched.

### ODB++ specification

Offline copy: `../OdbDesign-drc/docs/odb_spec_user.pdf`. Current published release is **8.1 Update 4 (August 2024)** — there is no public 8.2/8.3 (`odbplusplus.com/design` lists 8.1 U4 newest). Read it with `pdftotext -layout` then grep; anchors: p.30 Unique ID, p.148-154 components file (`CMP`/`PRP`/`TOP`/BOM grammar), p.153 `net_num`. Cite the spec for format guarantees (required vs optional) rather than inferring them from sample designs — a single design cannot establish optionality, and that mistake has already produced a wrong conclusion here.
