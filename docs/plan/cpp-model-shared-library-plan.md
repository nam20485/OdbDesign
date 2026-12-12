# C++ protobuf-model shared library — implementation plan

**Status:** proposed 2026-12-08, awaiting feedback. Nothing has been moved, built or changed;
this document is the only artifact.

**Scope:** the C++ half of [`odbdesign-model-lib`][sdk-repo], which is Phase 3 of the
[client-unification plan][cu-phase3] (amendments in [PR #673][pr-673], open).

**Basis:** every fact in §2 and in the tables was read from `nam20485` at `85e82180`
(2026-12-07) on 2026-12-08. Anything labelled *proposed* is a proposal, not a finding.

---

## 1. Summary

Build one shared library — working name `odbdesign_model` — that owns the generated code for
the 26 message protos and the C++ classes that wrap them. It takes the server's CMake + vcpkg
build setup, and the server consumes the result back as a vcpkg port. Its interface is the
existing `IProtoBuffable` domain objects, plus one explicit way to build an object from JSON or
a standard stream and write one back.

Three parts of the request are larger than they look. Each is a decision in §13:

1. **The domain objects bring the file model with them.** `Design` embeds the file archive in
   the wire format, so the 10,536 lines of file-model classes move along with the 1,859 lines
   of product-model classes (§4, D0).
2. **The parsers depend on `Utils`.** 32 of its 46 files are reachable from the code that
   moves, and the server uses most of those too, so one repo has to own them (§5, D2).
3. **A shared library forces a shared protobuf runtime on every consumer.** The server's macOS
   preset is static today and has to change in the same step (§9, D6).

---

## 2. Verified current state

| # | Fact | Where |
|---|---|---|
| F1 | 26 message protos in `OdbDesignLib/protoc/`, one `service.proto` in `OdbDesignServer/protoc/grpc/`. All are `proto3`. | [design.proto][design-proto-fm] |
| F2 | 45 classes implement `IProtoBuffable<T>`: 37 in the file model (17 headers), 8 in the product model. | [Design.h:23][design-h-class], [FileArchive.h:22][filearchive-class] |
| F3 | `IProtoBuffable<T>` already converts to and from protobuf messages, protobuf binary strings, standard streams and JSON. | [IProtoBuffable.h:19–32][ipb-surface] |
| F4 | The stream and string methods have no caller anywhere in the repository. | text search for `to_stream(`, `from_stream(`, `to_pbstring(`, `from_pbstring(` |
| F5 | JSON errors are discarded: `to_json` returns an empty string and `from_json` returns leaving the object unchanged. | [IProtoBuffable.h:85][ipb-json-clear], [:94][ipb-json-silent] |
| F6 | `Design` is the only product-model class that uses the file model. | [Design.h:15–18][design-h-fm], [Design.cpp:11–12][design-cpp-fm-include] |
| F7 | The wire format embeds the file archive in `Design`. | [design.proto:44][design-proto-fm] |
| F8 | `Design::to_protobuf` serializes the archive; `from_protobuf` rebuilds it. | [Design.cpp:176][design-cpp-fm-copy], [:405–411][design-cpp-frompb] |
| F9 | `Design` also holds the builder that derives the product model from a parsed archive, and a wire-size estimate that walks the archive. | [Design.cpp:614–901][design-cpp-builders], [:470–612][design-cpp-estimate] |
| F10 | Five of the eight product-model classes have no default constructor (`Package`, `Net`, `Part`, `Pin`, `PinConnection`). `Design::from_protobuf` gets around that with placeholder arguments. | [Design.cpp:413–467][design-cpp-frompb] |
| F11 | The server touches the model in few files. In `OdbDesignServer`, 6 of 24 files name `ProductModel::`, 4 name `FileModel::` and 4 name `Protobuf::`; in `OdbDesignLib/App`, 2 of 16. | text search |
| F12 | `OdbDesignServerLib` is a static library and generates its gRPC stubs in the server, importing the message protos from `OdbDesignLib/protoc`. | [OdbDesignServer/CMakeLists.txt:9][server-cmake-static], [:53][server-cmake-protodir] |
| F13 | There is no CMake package today. The install rules copy the library and its headers; nothing exports targets. | [OdbDesignLib/CMakeLists.txt:86–102][lib-cmake-install] |
| F14 | 61 test `.cpp` files, 828 `TEST(` macros. | text search |
| F15 | vcpkg's default triplets link libraries statically on Linux and macOS and dynamically on Windows. The server's presets select a dynamic triplet only in `linux-dynamic-debug` and `linux-dynamic-release`. | [x64-linux.cmake][trip-x64-linux], [arm64-osx.cmake][trip-arm64-osx], [x64-windows.cmake][trip-x64-windows], [CMakePresets.json:144][presets-triplet], [:164][presets-triplet2] |
| F16 | The code that would move includes 11 `Utils` headers directly and makes 100 logging calls. | §5 |
| F17 | The repository is AGPL-3.0 with a separate commercial license. | [LICENSE][license], [COMMERCIAL-LICENSE.md][commercial-license] |

---

## 3. Goals and non-goals

**Goals**

1. One shared library owning the gencode and the domain objects, built with the server's
   CMake + vcpkg setup on the three CI platforms (Windows x64-release, Ubuntu
   linux-dynamic-release, macOS).
2. The interface is the existing `IProtoBuffable` domain objects with their signatures
   unchanged, plus a way to deserialize from JSON and from standard streams that reports
   failure.
3. The server consumes the library from the SDK repo's vcpkg registry and deletes its own
   copies of what moved.
4. No change for clients: REST and gRPC responses are equivalent before and after.

**Not in the first cut**

- Hiding protobuf types from the interface. The client-unification plan keeps the generated
  types public at first and replaces them slice by slice later
  ([§4 Phase 4][cu-phase4], [§9 decision 6][cu-decision6]).
- Renaming any namespace or class. The server keeps compiling against the same names.
- A C ABI, or an ABI that survives a compiler change.
- A transport: no gRPC service implementation, no HTTP, no cache (decision D3 covers stubs).
- Changes to the wire format or to the parsers.
- The MinGW presets.

---

## 4. The library: what moves

Proposed layout in the SDK repo, whose only commit so far (`51d5a9f`) holds .NET workspace
files:

```text
odbdesign-model-lib/
├── protoc/                 # 26 message protos, shared with the .NET half (D1)
├── cpp/
│   ├── CMakeLists.txt  CMakePresets.json  vcpkg.json  vcpkg-configuration.json
│   ├── utils/              # the half of Utils that moves (D2)
│   ├── model/              # IProtoBuffable.h, FileModel/, ProductModel/, Text/, enums.h, …
│   └── tests/
├── dotnet/                 # the .NET half (Phase 1)
├── registry/               # vcpkg registry: ports/odbdesign-model
└── .github/workflows/      # at the repo root; filtered on cpp/** and registry/**
```

| Path in the server repo | Size | Disposition |
|---|---|---|
| `OdbDesignLib/protoc/*.proto` (26 files) | 1,159 lines | Move. The library's input. |
| Generated `*.pb.cc` / `*.pb.h` | generated | Produced inside the library. Never committed. |
| `OdbDesignLib/FileModel/` | 10,536 lines, 50 files | Move. Required by `Design` (F7, F8). |
| `OdbDesignLib/ProductModel/` | 1,859 lines, 17 files | Move. This is the interface. |
| `OdbDesignLib/Text/` (`Utf8Sanitizer`) | 519 lines, 2 files | Move. `to_protobuf` and the parsers call it. |
| `IProtoBuffable.h`, `enums.h`, `Constants.h`, `OdbDesignParser.h`, `odbdesign_export.h` | 176 lines | Move. The export header gets a new macro name. Nothing under `App/`, `OdbDesignServer/`, `OdbDesignApp/`, `Utils/` or `Text/` includes `enums.h` or `Constants.h`. |
| `Utils/` | 46 files, 3,893 lines | 32 files move with the parsers; 13 stay (§5, D2). |
| `OdbDesignLib/App/` (design cache, route controllers, app base, authentication) | 2,869 lines, 16 files | Stays. |
| `OdbDesignLib/OdbDesign.h` | 12 lines | Stays. `OdbDesignParser.h` is already the server-free umbrella header. |
| `OdbDesignServer/protoc/grpc/service.proto` and its gencode | | D3. |

**Why the file model cannot stay behind.** `design.proto` carries
`optional FileArchive fileModel = 3` ([design.proto:44][design-proto-fm]); `Design::to_protobuf`
copies the archive into it ([Design.cpp:176][design-cpp-fm-copy]) and `from_protobuf` rebuilds
the archive ([Design.cpp:410–411][design-cpp-frompb]). Any consumer that deserializes a
`Design` therefore needs `FileArchive::from_protobuf`. The file-model classes mix parsing and
(de)serialization in the same class, so the two halves cannot be separated without a rewrite.

**Alternative considered and rejected:** keep the file model in the server and let the
library's `Design` leave `fileModel` empty. That breaks deserialization for every consumer and
changes the wire content of what the server serves.

---

## 5. The `Utils` seam (decision D2)

**Measured at `85e82180`:**

- The moving code includes 11 `Utils` headers directly: `ArchiveExtractor.h`,
  `CrossPlatform.h`, `EnumMap.h`, `IJsonable.h`, `Logger.h`, `StopWatch.h`,
  `equals_within.h`, `fastmove.h`, `macros.h`, `str_utils.h`, `timestamp.h`.
- Following includes transitively, 32 of the 46 files are reachable: 2,988 of 3,893 lines.
  None of the 32 refers to Crow.
- The other 13 are server-only: `CommandLineArgs`, `CrowReturnable.h`, `ETag.h`, `ExitCode.h`,
  `HttpTraceMiddleware.h`, `JsonCrowReturnable.h`, `StringVector.h`, `UrlEncoding`,
  `bin2ascii.h`, `crow_win.h`, `win.h`.
- Archive extraction depends on path safety and process spawning
  ([ArchiveExtractor.cpp:6–7][archive-utils-inc]).
- `IProtoBuffable` derives from `Utils::IJsonable` ([IJsonable.h:8][ijsonable-class]), and the
  server's REST adapter requires that base ([JsonCrowReturnable.h:23][jsoncrow-assert]).

**The constraint.** A class needs one implementation in a process. If both repositories built
`Utils::Logger`, the server process would load two separately compiled copies, each with its own
state. Which copy the parsers' log calls bind to would then depend on the platform's linker, and
that is not something to build on. So one repository has to own each of these files and the
other has to consume it.

| Option | What it means | Cost |
|---|---|---|
| U1 — move the whole `Utils` target | 46 files move unedited. The SDK repo also owns the 13 server-only files and inherits the Crow link that `Utils` carries for `crow_win.h` ([Utils/CMakeLists.txt:23–25][utils-cmake-crow]). | Lowest. Nothing is edited. |
| **U2 — split along the measured seam** *(recommended)* | The SDK repo's `Utils` is the 32-file half, with no Crow dependency. The server keeps the 13 as a small target that depends on it. `IJsonable` goes with the model, so `JsonCrowReturnable` needs no edit. | The split has to be finished by symbol; include reachability is a first cut. |
| U3 — no `Utils` dependency at all | Replace the 100 logging calls with an injectable handler and copy the small helpers under a private namespace. The library would depend on protobuf and libarchive only. | About 100 call sites and about 40 includes to touch, and a change in how parser logs reach the server's sinks. |

Under U1 and U2 the `Utils::` namespace and the server's source code are unchanged.

---

## 6. Public interface

### 6.1 Kept as is

All 45 classes keep their names, namespaces, constructors, getters and their
`to_protobuf` / `from_protobuf`, `to_json` / `from_json`, `to_stream` / `from_stream` and
`to_pbstring` / `from_pbstring` methods.

One name changes inside the headers: the export macro `ODBDESIGN_EXPORT`
([odbdesign_export.h][export-h]) becomes `ODBDESIGN_MODEL_EXPORT`, because the server keeps
its own macro for the classes that stay in `App/`. Consumers do not write the macro
themselves, so the rename is not visible to them.

### 6.2 Added — proposed (decision D4)

```cpp
namespace Odb::Lib::ProductModel
{
    class ODBDESIGN_MODEL_EXPORT Design : public IProtoBuffable<Protobuf::ProductModel::Design>
    {
    public:
        // Everything that exists today, unchanged.

        // Builds a Design from a serialized form.
        // Returns nullptr on malformed input; *error receives the reason.
        static std::unique_ptr<Design> FromJson(std::string_view json, std::string* error = nullptr);
        static std::unique_ptr<Design> FromBinary(std::istream& stream, std::string* error = nullptr);
    };

    // Standard stream operators: binary protobuf, one message per stream.
    // operator>> sets failbit when the stream does not hold a valid message.
    ODBDESIGN_MODEL_EXPORT std::ostream& operator<<(std::ostream& out, const Design& design);
    ODBDESIGN_MODEL_EXPORT std::istream& operator>>(std::istream& in, Design& design);
}
```

The same pair of factories and operators is added to the other seven product-model classes
and to `FileArchive`.

| Shape | What it costs |
|---|---|
| A — deserializing constructors | A constructor cannot return an error, so it has to throw on malformed input. Five classes would carry a second constructor next to their required-argument one (F10). |
| **B — static factories and stream operators** *(recommended)* | Returns `nullptr` and a message, which is the convention for parsing methods in [AGENTS.md:239][agents-naming]. Works for classes without a default constructor, the same way `Design::from_protobuf` already does it. No new exception type crosses the library boundary. |
| C — both | Factories as the primary form; throwing constructors as convenience on top. More surface to test and to keep stable. |

### 6.3 Formats and limits

| Form | Format | Limits |
|---|---|---|
| JSON | Protobuf's JSON mapping with default print options, as `to_json` and `from_json` use today ([IProtoBuffable.h:78–96][ipb-json]). | The whole document is a `std::string` in memory in both directions. Field-name casing and which defaults are printed are pinned by golden tests in M2, not asserted here. |
| Binary stream | Protobuf binary, exactly one message per stream, with no length prefix ([IProtoBuffable.h:60–75][ipb-stream]). | The whole stream is parsed as one message. A stream cannot carry a sequence of messages in this cut (D9). |

---

## 7. Build system lifted from the server

| Lifted from | What it does in the server | In the SDK repo |
|---|---|---|
| Root [`CMakeLists.txt`][root-cmake-head] | CMake ≥ 3.21, C++17, `CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS`, a compilation database, ccache for local builds only, googletest 1.17.0 by `FetchContent`, CTest. Warnings: `/W4 /wd4251 /wd4100` on MSVC and `-Wall -Wextra -Wpedantic -Wno-unused-parameter` elsewhere ([lines 94–110][root-cmake-warn]). | Copied. The subdirectories become `utils`, `model` and `tests`. |
| [`OdbDesignLib/CMakeLists.txt`][lib-cmake-gen] | A shared target. `find_package(Protobuf CONFIG)`, then `protobuf_generate(TARGET … IMPORT_DIRS … EXPORT_MACRO …)` over `protoc/*.proto`, linked `PUBLIC protobuf::libprotobuf`. | Copied with the new macro name. **Added:** `install(EXPORT)`, a `*Config.cmake` and a version file, and installing the `.proto` files. |
| [`Utils/CMakeLists.txt`][utils-cmake-add] | A shared target with an interface include directory, linked to libarchive. | Copied for the half that moves. |
| [`vcpkg.json`][vcpkg-json] | Dependencies and version overrides: libarchive 3.8.7, zlib 1.3.2#2, crow 1.3.3, protobuf 6.33.4#2, grpc 1.81.1. | Copied without crow and grpc, unless D3 says otherwise. |
| [`vcpkg-configuration.json`][vcpkg-config] | The vcpkg baseline `4f6d4ae8…`. | Copied as is, so both repositories resolve the same protobuf. |
| [`CMakePresets.json`][presets-triplet] | Hidden base presets per OS, one shared `out/vcpkg_installed`, a dynamic triplet for the `linux-dynamic-*` presets. | A reduced set: `x64-debug`, `x64-release`, `linux-dynamic-debug`, `linux-dynamic-release`, `macos-debug`, `macos-release`, with macOS pinned to `arm64-osx-dynamic` (§9). |
| [`cmake-multi-platform.yml`][ci-matrix] | The three-leg matrix, a pinned vcpkg commit, the vcpkg binary cache on GitHub Packages, the test-data checkout, ctest with JUnit output. | Copied. Action pins are taken from the server's file, never written from memory. |
| `code-coverage.yml`, `dependency-review.yml`, `sbom-generate-submit.yml`, `scorecard.yml`, `vcpkg-cache-warm.yml` | Coverage, dependency review, SBOM, Scorecard, cache warming. | Copied and adapted. |
| [`nuget.config`][nuget-config] | The GitHub Packages feed that backs the vcpkg binary cache. | Copied; the feed is per owner. |
| `scripts/generate-third-party-notices.sh`, `THIRD_PARTY_NOTICES.txt` | Third-party notices. | Copied and regenerated. |
| [`AGENTS.md`][agents-maps] | Branch flow, merge-only rule, the protobuf Map rule, the test rules. | Carried. The repository-specific parts are rewritten. |

Gencode stays generated at build time, by the `protoc` that comes from the same vcpkg install
as the runtime. The server learned this after its last protobuf major version bump
([AGENTS.md:447][agents-gencode]).

Not lifted: the Docker, deployment, website, release and swagger workflows.

---

## 8. Packaging

**Proposed:**

- **CMake package.** `find_package(odbdesign_model CONFIG)` provides
  `odbdesign_model::odbdesign_model` and `odbdesign_model::utils`. The package file calls
  `find_dependency(Protobuf)`. Headers install under `include/OdbDesign` and `include/Utils`,
  as they do today, because they include each other by relative path.
- **Protos are installed too** (`share/odbdesign_model/protoc/`), so that a consumer can run
  `protoc` on `service.proto` against them.
- **vcpkg port.** The SDK repo hosts a registry with one port, `odbdesign-model`, built from
  release tags with `vcpkg_from_github`, `vcpkg_cmake_configure`, `vcpkg_cmake_install` and
  `vcpkg_cmake_config_fixup`. This is decision 7 of the client-unification plan
  ([§9 decision 7][cu-decision7]): the port rides the existing vcpkg binary cache and builds
  inside the server's triplet.
- **The port refuses a static-protobuf triplet** at configure time with a plain error, because
  the library is shared (§9).
- **The server consumes it** by adding the registry to its `vcpkg-configuration.json`, calling
  `find_package`, and deleting the sources that moved.

---

## 9. Runtime rules the library has to hold

1. **One protobuf runtime per process.** The library is a shared library, so every consumer
   has to link protobuf as a shared library too: `x64-windows`, `x64-linux-dynamic`,
   `arm64-osx-dynamic`. The server has already met the failure this avoids: two static protobuf
   copies in one process caused a release-only crash
   ([AGENTS.md:440][agents-sigabrt]). Two consequences for the server (D6):
   - The macOS presets set no triplet ([CMakePresets.json:190][presets-macos]) and so get the
     static `arm64-osx` default (F15). They must move to `arm64-osx-dynamic` in the same change
     that links the library. Whether every server dependency builds on that triplet has not
     been tested.
   - `linux-debug`, `linux-release` and `linux-asan` are static as well. They switch to a
     dynamic triplet or they stop linking the library.
2. **No committed gencode.** It is generated at build time by the matching `protoc` (§7).
3. **The export macro is a compile definition, not an include order.** protoc's
   `dllexport_decl` names a macro that the generated headers use and never define. The server
   already publishes it as a `PUBLIC` define off Windows
   ([OdbDesignLib/CMakeLists.txt:69–72][lib-cmake-nonwin]); on Windows it comes from the export
   header, which the generated headers do not include. The library publishes it on every
   platform. Checked in a throwaway build on 2026-12-08: a consumer compiled without the define
   fails; with it, it compiles.
4. **Protobuf Maps are read by iteration only.** The rule in [AGENTS.md:284][agents-maps] is
   carried into the SDK repo word for word, and [issue #599][issue-599] is still open. The move
   changes which shared object hosts the gencode and the `to_protobuf` builders, so no hashed
   lookup may be added across the library boundary. One existing site is on record:
   [`ProtobufMapHelpers.h:23`][map-helpers-find] calls `find()` on a map that the same function
   fills. It is unchanged by this plan and is listed so the rule's wording can be settled with
   it in view.
5. **C++ ABI.** Consumers and library are built by the same compiler family and standard
   library. `std::shared_ptr`, `std::string`, the containers and the parsers' exception types
   cross the boundary. There is no C ABI in this cut.
6. **Logging.** Under U1 or U2 the parsers keep writing through `Utils::Logger`, so their log
   lines reach the server's sinks exactly as today.

---

## 10. Milestones

Order: M0 → M1 → M3 → M2 → M4. The server migration (M3) runs before the new interface (M2)
so that it is a pure move that can be audited on its own. M2 can be developed on a branch in
parallel once M1 has landed.

| ID | Content | Done when |
|---|---|---|
| **M0 — Bootstrap** | Create `cpp/` with the lifted build files, empty `utils` and `odbdesign_model` targets, presets, CI, `AGENTS.md`, both license files. | All three CI legs configure, build and run one real test. An out-of-tree project does `find_package(odbdesign_model CONFIG REQUIRED)` against a staged install and links. The vcpkg restore log is kept as an artifact. |
| **M1 — Move, change nothing** | Move the protos, `FileModel`, `ProductModel`, `Text`, the root headers, the `Utils` half (D2) and the tests whose subject is model code. Add the package files. | A script compares every moved file with the server's copy and finds differences only in the export macro and in include paths. The moved test files pass, with the same per-file test counts as before. On all three legs, an out-of-tree consumer parses `sample_design`, serializes it to a stream and reads it back as an equivalent message, and links a virtual call on each of the eight product-model classes. The server is untouched and green. |
| **M3 — Server switches over** | Registry port in the SDK repo. The server adds the registry, calls `find_package`, deletes what moved, moves its presets to dynamic triplets (D6), and re-homes the tests that stayed. | Captured REST and gRPC responses for the CI corpus are equivalent before and after. The server binary's dependency closure holds exactly one protobuf runtime file on each platform. The full server suite passes on all three legs, macOS included. The image is published, rolled out and probed live, as for any server change. |
| **M2 — Interface** | Factories and stream operators on the eight product-model classes and `FileArchive` (D4); decide what happens to the silent `from_json` (D5). | For each class: JSON → object → JSON, and stream → object → stream, round trips hold. Truncated binary, invalid JSON, JSON with an unknown field and an empty stream each return `nullptr` with a message and set `failbit`, and removing any one of those error paths fails its test. The tests link the shared library; nothing of it is compiled into the test binary. |
| **M4 — Close out** | The server stops generating message gencode. `service.proto` is handled per D3. The clients' proto-sync tripwire is pointed at the SDK repo. Notices and API docs are regenerated. | None of the moved paths exist in the server tree. The tripwire reports in sync against the SDK repo. |

The clients' tripwire is Phase 0 of the client-unification plan: it compares their vendored
protos with the **server** repository today, so it has to follow the protos to their new home
([info client PR #31][pr-info-31], [3D client PR #69][pr-3d-69]).

---

## 11. Tests

- **Moved tests keep their content.** They move only because their subject did. Which files
  move is decided one by one in M1. By file name, roughly 390 of the 828 tests, in 24 files, exercise
  parser or model code; that is a first cut, not the partition.
- **The fixtures move with them or are duplicated.** `TestDataFixture` and
  `FileArchiveLoadFixture` serve both sides. CI in the SDK repo checks out
  `OdbDesignTestData` the same way the server's does ([cmake-multi-platform.yml:149][ci-testdata]).
- **New tests assert real outcomes only**, as [AGENTS.md:294][agents-fake] requires: a round
  trip, an exit code, a linked binary, an exported symbol.
- **Every new error path gets a mutation check.** A test that has never seen its error path
  removed has not shown that it can fail.
- **Tests are written for three platforms and verified locally on one.** POSIX-only code goes
  behind the platform guards the repository already uses, and the macOS and Windows legs of CI
  are the evidence.
- **Parity in M3 is measured, not assumed.** Whether `to_json` output is byte-stable from one
  run to the next is not known. The first step captures the responses twice from the unchanged
  server; if the two captures differ, the comparison uses `MessageDifferencer` instead of bytes.

---

## 12. Risk register

| Risk | Mitigation |
|---|---|
| Two compiled copies of a `Utils` class in one process | D2 settles one owner before any code moves. |
| A move accidentally changes behavior | M1 allows differences only in the export macro and include paths, and a script checks it. |
| Server responses change when the library arrives | M3 compares captured responses. |
| The macOS leg breaks on `arm64-osx-dynamic` | Test the server's full dependency set on that triplet at the start of M3. |
| The protos drift between the two repositories while both hold a copy | Run the Phase 0 tripwire design between the SDK repo and the server from M1 until M4 deletes the server's copy. |
| CI for a private repository is billed | The server repository is public, where standard runners are free. The SDK repository is private, so its runs draw on the plan's monthly compute: Linux $0.006, Windows $0.010 and macOS $0.062 per minute, against $12 a month on Free and $18 on Pro ([GitHub billing][gh-billing]). Measure one matrix run in M0 and choose which events trigger all three legs. |
| Authentication to a private registry in CI | D8. |
| JSON of a large design does not fit in memory | Measure in M2 (§14). Binary streams are the path for large designs. |
| `from_json` keeps failing silently | D5. |
| The commercial overlay builds against the server's targets | The overlay is the reason `OdbDesignServerLib` is a static library ([OdbDesignServer/CMakeLists.txt:3–7][server-cmake-static]). Target names and types are kept, or the overlay is updated in the same change (D7). |
| A protobuf Map lookup across the library boundary | Rule 4 in §9. No hashed lookup is added. |
| The API docs lose the classes that moved | M4 regenerates them from the SDK repo. |
| A Map lookup rule that the code cannot obey | Rule 4 in §9 names the existing site, so the wording can be settled. |

---

## 13. Decisions needed

| ID | Question | Recommendation |
|---|---|---|
| **D0** | **Confirm the wider scope.** The client-unification plan's Phase 3 moves the protos and the gencode ([§4 Phase 3][cu-phase3]). This plan also moves the file model, the product model, `Text` and most of `Utils`, because that is what the requested interface needs. | Confirm. |
| D1 | Where do the protos live in the SDK repo: one directory shared by the C++ and .NET halves, or a copy each? | One directory at the repository root, used by both. Phase 1 has not started, so whichever half lands first sets it. |
| D2 | `Utils`: U1 move everything, U2 split, U3 no dependency (§5). | U2. |
| D3 | gRPC stubs: (a) the server keeps generating them from `service.proto`, reading the protos that the package installs; or (b) a second library in the SDK repo exports them. | (a). It keeps gRPC out of the model library's dependencies. `service.proto` moves to the SDK repo either way. |
| D4 | Interface shape: A constructors, B factories and stream operators, C both (§6.2). | B. |
| D5 | The silent `from_json` (F5): keep it and document it, or change `Utils::IJsonable` so that it reports failure? | Keep it in this cut and mark it as replaced by `FromJson` in the docs. Changing the base interface touches the server's adapters and is a separate change. |
| D6 | Server presets that use a static triplet (§9): switch them to a dynamic triplet or retire them? | Switch `macos-*` and the Linux debug presets. Retire nothing until the triplet has been proven. |
| D7 | License of the SDK repo, and what the commercial overlay links. | Carry both license files, AGPL-3.0 and the commercial terms, as the moved code carries them today. Keep the server's target names. |
| D8 | How CI authenticates to a private vcpkg registry. | To be designed with the registry in M3; it is not known here which of vcpkg's registry kinds suits a private repository. |
| D9 | Do streams carry one message, or a delimited sequence? | One message per stream in this cut, which is the existing behavior. A sequence needs a framing decision and is a later addition. |

---

## 14. Open measurements

- Peak memory and output size of `to_json` on the largest design in the CI corpus (M2).
- Whether `to_json` and gRPC responses are byte-stable from run to run (start of M3).
- The exact `Utils` split by symbol (M1).
- The exact test partition (M1).
- Cost of one CI matrix run in the private repository (M0).
- Whether every server dependency builds on `arm64-osx-dynamic` (start of M3).

---

## 15. Relation to the client-unification plan

| Plan phase | State | Relation |
|---|---|---|
| Phase 0 — proto-sync tripwire | In review ([PR #673][pr-673], [info client PR #31][pr-info-31], [3D client PR #69][pr-3d-69]) | Its check reads the server's protos and has to follow them (M4). |
| Phase 1 — .NET client SDK, protos move | Not started | Shares D1 with this plan. |
| Phase 2 — cross-probing | Not started | None. |
| [Phase 3 — C++ shared library][cu-phase3] | Not started | **This plan.** It widens the scope as described in D0. |
| [Phase 4 — proto-type retirement][cu-phase4] | Not started | This plan keeps the generated types public, which is what Phase 4 expects to find. |

---

[cu-phase3]: https://github.com/nam20485/OdbDesign/blob/abe0d1008f9d98b651aaf8f8c0f3c8470fb81511/docs/plan/client-unification-analysis.md#L139
[cu-phase4]: https://github.com/nam20485/OdbDesign/blob/abe0d1008f9d98b651aaf8f8c0f3c8470fb81511/docs/plan/client-unification-analysis.md#L140
[cu-decision6]: https://github.com/nam20485/OdbDesign/blob/abe0d1008f9d98b651aaf8f8c0f3c8470fb81511/docs/plan/client-unification-analysis.md#L219
[cu-decision7]: https://github.com/nam20485/OdbDesign/blob/abe0d1008f9d98b651aaf8f8c0f3c8470fb81511/docs/plan/client-unification-analysis.md#L220
[pr-673]: https://github.com/nam20485/OdbDesign/pull/673
[pr-info-31]: https://github.com/nam20485/Odbdesign-info-client-india79-b/pull/31
[pr-3d-69]: https://github.com/intel-agency/odbdesign-3d-client-prototype/pull/69
[issue-599]: https://github.com/nam20485/OdbDesign/issues/599
[sdk-repo]: https://github.com/nam20485/odbdesign-model-lib
[gh-billing]: https://docs.github.com/en/billing/managing-billing-for-your-products/managing-billing-for-github-actions/about-billing-for-github-actions

[design-proto-fm]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/protoc/design.proto#L44
[design-h-class]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/ProductModel/Design.h#L23
[filearchive-class]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/FileModel/Design/FileArchive.h#L22
[ipb-surface]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/IProtoBuffable.h#L19-L32
[ipb-json-clear]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/IProtoBuffable.h#L85
[ipb-json-silent]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/IProtoBuffable.h#L94
[ipb-json]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/IProtoBuffable.h#L78-L96
[ipb-stream]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/IProtoBuffable.h#L60-L75
[design-h-fm]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/ProductModel/Design.h#L15-L18
[design-cpp-fm-include]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/ProductModel/Design.cpp#L11-L12
[design-cpp-fm-copy]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/ProductModel/Design.cpp#L176
[design-cpp-frompb]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/ProductModel/Design.cpp#L405-L468
[design-cpp-builders]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/ProductModel/Design.cpp#L614-L901
[design-cpp-estimate]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/ProductModel/Design.cpp#L470-L612
[server-cmake-static]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignServer/CMakeLists.txt#L3-L9
[server-cmake-protodir]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignServer/CMakeLists.txt#L53
[lib-cmake-install]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/CMakeLists.txt#L86-L102
[lib-cmake-gen]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/CMakeLists.txt#L53-L75
[lib-cmake-nonwin]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/CMakeLists.txt#L69-L72
[archive-utils-inc]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/Utils/ArchiveExtractor.cpp#L6-L7
[ijsonable-class]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/Utils/IJsonable.h#L8
[jsoncrow-assert]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/Utils/JsonCrowReturnable.h#L23
[utils-cmake-crow]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/Utils/CMakeLists.txt#L23-L25
[utils-cmake-add]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/Utils/CMakeLists.txt#L4
[export-h]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/odbdesign_export.h
[root-cmake-head]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/CMakeLists.txt#L4-L16
[root-cmake-warn]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/CMakeLists.txt#L94-L110
[vcpkg-json]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/vcpkg.json
[vcpkg-config]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/vcpkg-configuration.json#L5
[presets-triplet]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/CMakePresets.json#L144
[presets-triplet2]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/CMakePresets.json#L164
[presets-macos]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/CMakePresets.json#L190
[ci-matrix]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/.github/workflows/cmake-multi-platform.yml#L116-L128
[ci-testdata]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/.github/workflows/cmake-multi-platform.yml#L149-L150
[nuget-config]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/nuget.config
[agents-naming]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/AGENTS.md#L239
[agents-maps]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/AGENTS.md#L284
[agents-fake]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/AGENTS.md#L294
[agents-sigabrt]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/AGENTS.md#L440
[agents-gencode]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/AGENTS.md#L447
[license]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/LICENSE
[commercial-license]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/COMMERCIAL-LICENSE.md
[map-helpers-find]: https://github.com/nam20485/OdbDesign/blob/85e82180de8643816d837376c06141f6d6fa6929/OdbDesignLib/ProductModel/ProtobufMapHelpers.h#L23
[trip-x64-linux]: https://github.com/microsoft/vcpkg/blob/4f6d4ae8247b2dcae554555a135e52bb449dd524/triplets/x64-linux.cmake
[trip-arm64-osx]: https://github.com/microsoft/vcpkg/blob/4f6d4ae8247b2dcae554555a135e52bb449dd524/triplets/arm64-osx.cmake
[trip-x64-windows]: https://github.com/microsoft/vcpkg/blob/4f6d4ae8247b2dcae554555a135e52bb449dd524/triplets/x64-windows.cmake
