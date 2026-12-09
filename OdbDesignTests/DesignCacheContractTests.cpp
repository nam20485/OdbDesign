#include <gtest/gtest.h>

#include "Fixtures/FileArchiveLoadFixture.h"
#include "Fixtures/TestUtils.h"
#include <App/DesignCache.h>
#include <FileModel/Design/FileArchive.h>
#include <ProductModel/Design.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using namespace Odb::Lib::App;
using namespace Odb::Test::Fixtures;
using namespace Odb::Test::Utils;

using OdbFileArchive = Odb::Lib::FileModel::Design::FileArchive;
using OdbDesign = Odb::Lib::ProductModel::Design;

namespace Odb::Test
{
    namespace
    {
        // =========================================================================
        // DesignCache resilience contract tests (plan 5.5, work item U6 / M4).
        //
        // Coverage added here (not present in DesignCacheLoadTests /
        // DesignCacheSingleFlightTests / DesignCacheThreadSafetyTests /
        // ResponseCacheTests / RequestLoadDesignTests):
        //   - bulk load methods (loadDesigns/loadFileArchives/loadAll*) with
        //     mixed valid/missing/corrupt sets and stopOnError semantics
        //   - SaveFileArchive real save + re-parse round trip
        //   - throwing load observers (std and non-std exceptions) that must
        //     not break transitions or later observers
        //   - response-payload commit guards racing eviction/Clear, driven
        //     deterministically through a load-state observer interposed at
        //     the Loaded transition (a seam the cache documents: observers
        //     run with no cache locks held and may re-enter the cache)
        //   - lazy serialization: uncached-name no-op, monolithic serve
        //     budget skip/commit gates
        //   - response generation: starts at 0 for a fresh cache, bumped by
        //     Clear(), not by a plain reload (asserted inside the Clear
        //     commit-race test)
        //   - background lifecycle: second kick after completion, destructor
        //     draining of outstanding background workers
        //
        // Determinism note: every wait is a bounded poll on production state
        // (load state, cached-response presence, serialization counter) with
        // a deadline; no fixed sleeps gate any assertion. The commit-race
        // tests do NOT rely on winning a timing race: the eviction/Clear is
        // issued synchronously inside the Loaded-state observer, i.e. after
        // the pre-serialization worker was scheduled but before GetDesign
        // returns, so the stale worker can never have committed before the
        // invalidation under ANY thread schedule, and the guards under test
        // (design identity / generation / epoch) reject it whenever it runs.
        // =========================================================================

        constexpr auto kParseTimeout = std::chrono::minutes(5);

        // The destructor's drain waits for every outstanding background load,
        // and a load is outstanding until its pre-serialization has finished
        // too (parse and response build are both counted in the same
        // bookkeeping), so the drain can take parse + full response build.
        // On the coverage runner, parse + background pre-serialization of
        // sample_design takes 100-300 s, and sibling tests of that suite
        // measured 133-368 s (ResponseCacheTests.cpp); this bound is twice
        // the parse budget so that healthy-but-slow work is not failed.
        // This test itself took 197 s for designodb_rigidflex in the coverage
        // lane (run 47265031451).
        constexpr auto kDestructorTimeout = 2 * kParseTimeout;

        // Bounded poll for state that changes on background threads.
        bool waitForCondition(const std::function<bool()>& predicate, std::chrono::milliseconds timeout)
        {
            const auto deadline = std::chrono::steady_clock::now() + timeout;
            while (std::chrono::steady_clock::now() < deadline)
            {
                if (predicate())
                {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return predicate();
        }

        // Minimal per-test load-event counter (kept local to this file; the
        // SingleFlight suite has its own recorder with a different shape).
        class ContractLoadRecorder
        {
        public:
            DesignCache::LoadEventCallback callback()
            {
                return [this](const std::string& name, DesignCache::LoadState from, DesignCache::LoadState to)
                {
                    (void)from;
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (to == DesignCache::LoadState::Loading) m_loadStarts[name]++;
                    if (to == DesignCache::LoadState::Failed) m_loadFailures[name]++;
                    if (to == DesignCache::LoadState::Loaded) m_loadCompletions[name]++;
                };
            }

            int loadStarts(const std::string& name)
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                return value(m_loadStarts, name);
            }

            int loadFailures(const std::string& name)
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                return value(m_loadFailures, name);
            }

            int loadCompletions(const std::string& name)
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                return value(m_loadCompletions, name);
            }

        private:
            static int value(const std::map<std::string, int>& map, const std::string& name)
            {
                auto findIt = map.find(name);
                return findIt != map.end() ? findIt->second : 0;
            }

            std::mutex m_mutex;
            std::map<std::string, int> m_loadStarts;
            std::map<std::string, int> m_loadFailures;
            std::map<std::string, int> m_loadCompletions;
        };

        // Regular files directly inside a directory (extraction creates only
        // directories next to the archive, so this is a stable inventory).
        std::set<std::string> regularFileNames(const std::filesystem::path& dir)
        {
            std::set<std::string> names;
            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
            {
                if (entry.is_regular_file())
                {
                    names.insert(entry.path().filename().string());
                }
            }
            return names;
        }

        std::vector<std::string> matrixStepNames(const OdbFileArchive& archive)
        {
            std::vector<std::string> names;
            for (const auto& pStep : archive.GetMatrixFile().GetStepRecords())
            {
                names.push_back(pStep->name);
            }
            return names;
        }
    }

    // =========================================================================
    // Fixture: isolated scratch dir + cache, guarded on test-data presence
    // (same posture as the other DesignCache suites).
    // =========================================================================
    class DesignCacheContractTests : public FileArchiveLoadFixture
    {
    protected:
        void SetUp() override
        {
            if (getTestDataDir().empty())
            {
                GTEST_SKIP() << "Test data directory not available (ODB_TEST_DATA_DIR not set)";
                return;
            }
            bool hasDesigns = false;
            if (std::filesystem::exists(getTestDataDir()))
            {
                for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(getTestDataDir()))
                {
                    hasDesigns = true;
                    break;
                }
            }
            if (!hasDesigns)
            {
                GTEST_SKIP() << "Test data directory is empty — no design archives available";
                return;
            }
            FileArchiveLoadFixture::SetUp();
            m_defaultMaxBytes = m_pDesignCache->getCacheMaxBytes();
        }

        // Builds a private cache over a managed temp dir containing exactly:
        //   <name>.tgz copies of the sample design, one garbage .tgz, one
        //   .txt file (unsupported extension). Returns the cache; the temp
        //   dir is cleaned up by the returned TempResource going out of scope.
        struct BulkDir
        {
            std::unique_ptr<DesignCache> cache;
            std::unique_ptr<TestUtils::TempResource> tempDir;
        };

        BulkDir makeBulkDir(const std::vector<std::string>& validNames)
        {
            BulkDir bulk;
            bulk.tempDir = TestUtils::createManagedTempDirectory("contract_bulk");
            const auto dir = bulk.tempDir->path();

            for (const auto& name : validNames)
            {
                std::error_code ec;
                std::filesystem::copy_file(getIsolatedDesignPath("sample_design.tgz"), dir / (name + ".tgz"),
                    std::filesystem::copy_options::overwrite_existing, ec);
                EXPECT_FALSE(ec) << ec.message();
            }
            {
                std::ofstream out(dir / "garbage.tgz", std::ios::binary);
                out << "this is not a valid archive";
            }
            {
                std::ofstream out(dir / "notes.txt", std::ios::binary);
                out << "unsupported extension, must be skipped by loadAll*";
            }

            bulk.cache = std::unique_ptr<DesignCache>(new DesignCache(dir.string()));
            return bulk;
        }

        std::uint64_t m_defaultMaxBytes = 0;
    };

    // ---- bulk load methods: mixed valid/missing/corrupt sets ----

    TEST_F(DesignCacheContractTests, BulkLoadDesigns_MixedValidMissingCorrupt_LoadsOnlyValidSet)
    {
        auto bulk = makeBulkDir({ "ok_one", "ok_two" });
        ContractLoadRecorder recorder;
        bulk.cache->AddLoadObserver(recorder.callback());

        const int loaded = bulk.cache->loadDesigns(
            { "ok_one", "missing_one", "garbage", "ok_two", "missing_two" });

        // Exactly the two valid designs loaded; the corrupt one threw and was
        // swallowed, the missing two were misses.
        EXPECT_EQ(loaded, 2);

        const auto loadedNames = bulk.cache->getLoadedDesignNames();
        EXPECT_EQ(loadedNames.size(), 2u);
        EXPECT_NE(std::find(loadedNames.begin(), loadedNames.end(), "ok_one"), loadedNames.end());
        EXPECT_NE(std::find(loadedNames.begin(), loadedNames.end(), "ok_two"), loadedNames.end());

        EXPECT_EQ(bulk.cache->GetLoadState("ok_one"), DesignCache::LoadState::Loaded);
        EXPECT_EQ(bulk.cache->GetLoadState("ok_two"), DesignCache::LoadState::Loaded);
        EXPECT_EQ(bulk.cache->GetLoadState("garbage"), DesignCache::LoadState::Failed);
        EXPECT_EQ(bulk.cache->GetLoadState("missing_one"), DesignCache::LoadState::Unloaded);
        EXPECT_EQ(bulk.cache->GetLoadState("missing_two"), DesignCache::LoadState::Unloaded);

        // The loaded designs are real, usable parses.
        auto pDesign = bulk.cache->GetDesign("ok_one");
        ASSERT_NE(pDesign, nullptr);
        EXPECT_EQ(pDesign.get(), bulk.cache->GetDesign("ok_one").get()) << "bulk-loaded design must be cached";

        // Observer oracle: two parse runs, one parse failure, and the missing
        // names were attempted but never recorded as failures.
        EXPECT_EQ(recorder.loadCompletions("ok_one"), 1);
        EXPECT_EQ(recorder.loadCompletions("ok_two"), 1);
        EXPECT_EQ(recorder.loadFailures("garbage"), 1);
        EXPECT_EQ(recorder.loadFailures("missing_one"), 0);
        EXPECT_EQ(recorder.loadFailures("missing_two"), 0);
    }

    TEST_F(DesignCacheContractTests, BulkLoadDesigns_AllMissing_ReturnsZeroWithoutStateEntries)
    {
        auto bulk = makeBulkDir({ "ok_one" });
        ContractLoadRecorder recorder;
        bulk.cache->AddLoadObserver(recorder.callback());

        EXPECT_EQ(bulk.cache->loadDesigns({ "ghost_a", "ghost_b" }), 0);
        EXPECT_TRUE(bulk.cache->getLoadedDesignNames().empty());
        EXPECT_EQ(bulk.cache->GetLoadState("ghost_a"), DesignCache::LoadState::Unloaded);
        EXPECT_EQ(bulk.cache->GetLoadState("ghost_b"), DesignCache::LoadState::Unloaded);

        // Each miss ran a (failed-to-find) single-flight load but none of
        // them recorded a failure state: missing is a miss, not an error.
        EXPECT_EQ(recorder.loadStarts("ghost_a"), 1);
        EXPECT_EQ(recorder.loadStarts("ghost_b"), 1);
        EXPECT_EQ(recorder.loadFailures("ghost_a"), 0);
        EXPECT_EQ(recorder.loadFailures("ghost_b"), 0);
    }

    TEST_F(DesignCacheContractTests, BulkLoadFileArchives_MixedValidMissingCorrupt_LoadsOnlyValidSet)
    {
        auto bulk = makeBulkDir({ "ok_one" });
        ContractLoadRecorder recorder;
        bulk.cache->AddLoadObserver(recorder.callback());

        EXPECT_EQ(bulk.cache->loadFileArchives({ "ok_one", "ghost", "garbage" }), 1);

        const auto archiveNames = bulk.cache->getLoadedFileArchiveNames();
        ASSERT_EQ(archiveNames.size(), 1u);
        EXPECT_EQ(archiveNames[0], "ok_one");

        EXPECT_EQ(bulk.cache->GetLoadState("garbage"), DesignCache::LoadState::Failed);
        EXPECT_EQ(bulk.cache->GetLoadState("ghost"), DesignCache::LoadState::Unloaded);
        EXPECT_EQ(recorder.loadFailures("garbage"), 1);
        EXPECT_EQ(recorder.loadFailures("ghost"), 0);
    }

    TEST_F(DesignCacheContractTests, LoadAllDesigns_StopOnErrorFalse_ContinuesPastCorruptAndSkipsUnsupported)
    {
        auto bulk = makeBulkDir({ "ok_one" });
        ContractLoadRecorder recorder;
        bulk.cache->AddLoadObserver(recorder.callback());

        // notes.txt is not an archive type: loadAllDesigns must never attempt
        // it (the observer never sees any transition for that name), while
        // garbage.tgz fails and the loop continues to the valid design.
        EXPECT_EQ(bulk.cache->loadAllDesigns(/*stopOnError=*/false), 1);

        EXPECT_EQ(bulk.cache->GetLoadState("ok_one"), DesignCache::LoadState::Loaded);
        EXPECT_EQ(bulk.cache->GetLoadState("garbage"), DesignCache::LoadState::Failed);
        EXPECT_EQ(bulk.cache->GetLoadState("notes"), DesignCache::LoadState::Unloaded);
        EXPECT_EQ(recorder.loadStarts("notes"), 0) << "unsupported extension must not be attempted";
        EXPECT_EQ(recorder.loadFailures("garbage"), 1);
        EXPECT_EQ(recorder.loadCompletions("ok_one"), 1);
    }

    TEST_F(DesignCacheContractTests, LoadAllDesigns_StopOnErrorTrue_ThrowsAndCacheStaysUsable)
    {
        auto bulk = makeBulkDir({ "ok_one" });
        ContractLoadRecorder recorder;
        bulk.cache->AddLoadObserver(recorder.callback());

        EXPECT_THROW(bulk.cache->loadAllDesigns(/*stopOnError=*/true), std::exception);
        EXPECT_GE(recorder.loadFailures("garbage"), 1)
            << "the throw must come from the corrupt archive's failed load";

        // After the abort the cache must still be fully usable: the valid
        // design loads, caches and serves warm hits.
        auto pDesign = bulk.cache->GetDesign("ok_one");
        ASSERT_NE(pDesign, nullptr);
        EXPECT_EQ(bulk.cache->GetLoadState("ok_one"), DesignCache::LoadState::Loaded);
        EXPECT_EQ(pDesign.get(), bulk.cache->GetDesign("ok_one").get());
    }

    TEST_F(DesignCacheContractTests, LoadAllFileArchives_StopOnErrorFalse_CountsOnlySupportedValid)
    {
        auto bulk = makeBulkDir({ "ok_one" });
        ContractLoadRecorder recorder;
        bulk.cache->AddLoadObserver(recorder.callback());

        EXPECT_EQ(bulk.cache->loadAllFileArchives(/*stopOnError=*/false), 1);

        const auto archiveNames = bulk.cache->getLoadedFileArchiveNames();
        ASSERT_EQ(archiveNames.size(), 1u);
        EXPECT_EQ(archiveNames[0], "ok_one");
        EXPECT_EQ(recorder.loadStarts("notes"), 0) << "unsupported extension must not be attempted";
        EXPECT_EQ(recorder.loadFailures("garbage"), 1);
    }

    // ---- SaveFileArchive: real save + re-parse round trip ----

    TEST_F(DesignCacheContractTests, SaveFileArchive_LoadedDesign_WritesRealArchive_ReparsesWithSameSteps)
    {
        auto saveDir = TestUtils::createManagedTempDirectory("contract_save");
        const auto dir = saveDir->path();
        {
            std::error_code ec;
            std::filesystem::copy_file(getIsolatedDesignPath("sample_design.tgz"), dir / "mystuff.tgz",
                std::filesystem::copy_options::overwrite_existing, ec);
            ASSERT_FALSE(ec) << ec.message();
        }
        DesignCache cache(dir.string());

        auto pArchive = cache.GetFileArchive("mystuff");
        ASSERT_NE(pArchive, nullptr);

        const auto originalSteps = matrixStepNames(*pArchive);
        ASSERT_FALSE(originalSteps.empty()) << "sample_design must have matrix steps for the field oracle";
        const auto productName = pArchive->GetProductName();
        ASSERT_FALSE(productName.empty());

        // Save happens BEFORE any extraction-dependent listing: extraction
        // creates only directories, so the regular-file inventory isolates
        // the archive the save writes.
        const auto filesBefore = regularFileNames(dir);
        EXPECT_TRUE(filesBefore.count("mystuff.tgz") == 1);

        EXPECT_TRUE(cache.SaveFileArchive("mystuff")) << "SaveFileArchive must report success for a loaded design";

        const auto filesAfter = regularFileNames(dir);
        EXPECT_GE(filesAfter.size(), filesBefore.size() + 1) << "the save must write a new archive file";

        // Locate the archive the save produced (the one that was not there
        // before) and re-parse it from scratch.
        std::filesystem::path savedPath;
        for (const auto& name : filesAfter)
        {
            if (filesBefore.count(name) == 0)
            {
                savedPath = dir / name;
                break;
            }
        }
        ASSERT_FALSE(savedPath.empty()) << "no new archive file appeared in the cache directory after the save";
        EXPECT_GT(std::filesystem::file_size(savedPath), 0ull);

        OdbFileArchive reparsed(savedPath.string());
        bool reparsedOk = false;
        EXPECT_NO_THROW(reparsedOk = reparsed.ParseFileModel());
        EXPECT_TRUE(reparsedOk) << "the archive produced by SaveFileArchive must parse back";

        // Field-level round trip: same product name, same matrix steps.
        EXPECT_EQ(reparsed.GetProductName(), productName);
        EXPECT_EQ(matrixStepNames(reparsed), originalSteps) << "saved matrix steps must match the original design";
    }

    TEST_F(DesignCacheContractTests, SaveFileArchive_MissingDesign_ReturnsFalse)
    {
        auto saveDir = TestUtils::createManagedTempDirectory("contract_save_missing");
        const auto dir = saveDir->path();
        {
            std::error_code ec;
            std::filesystem::copy_file(getIsolatedDesignPath("sample_design.tgz"), dir / "mystuff.tgz",
                std::filesystem::copy_options::overwrite_existing, ec);
            ASSERT_FALSE(ec) << ec.message();
        }
        DesignCache cache(dir.string());

        const auto filesBefore = regularFileNames(dir);
        EXPECT_FALSE(cache.SaveFileArchive("ghost_design")) << "saving an unknown design must fail";

        const auto filesAfter = regularFileNames(dir);
        EXPECT_EQ(filesAfter, filesBefore) << "a failed save must not add any file";
    }

    // ---- throwing load observers must not break transitions ----

    TEST_F(DesignCacheContractTests, ThrowingStdObserver_LoadStillCompletes_LaterObserversStillNotified)
    {
        const std::string designName = "sample_design";

        // Observer A throws on every transition; observer B is registered
        // after it and counts what it still receives. If the cache let an
        // observer exception escape or skipped the rest of the list, B would
        // never observe the transitions and the load would fail.
        auto pObserverThrows = []([[maybe_unused]] const std::string& name,
            [[maybe_unused]] DesignCache::LoadState from,
            [[maybe_unused]] DesignCache::LoadState to)
        {
            throw std::runtime_error("observer A always throws");
        };

        ContractLoadRecorder recorder;
        m_pDesignCache->AddLoadObserver(pObserverThrows);
        m_pDesignCache->AddLoadObserver(recorder.callback());

        auto pDesign = m_pDesignCache->GetDesign(designName);
        ASSERT_NE(pDesign, nullptr) << "a throwing observer must not fail the load";
        EXPECT_EQ(m_pDesignCache->GetLoadState(designName), DesignCache::LoadState::Loaded);
        EXPECT_EQ(pDesign.get(), m_pDesignCache->GetDesign(designName).get()) << "design must still be cached";

        EXPECT_GE(recorder.loadStarts(designName), 1) << "later observers must still see Loading";
        EXPECT_EQ(recorder.loadCompletions(designName), 1) << "later observers must still see Loaded";
    }

    TEST_F(DesignCacheContractTests, ThrowingNonStdObserver_FailedLoadStillRecordsFailed_RetrySucceeds)
    {
        // A throw of a type NOT derived from std::exception exercises the
        // catch(...) branch of the observer notification loop. It must be
        // swallowed: the transitions still complete, the failed parse still
        // records Failed (observable state), and the exception the caller
        // sees is the parse error — never the observer's non-std throw.
        struct NonStdThrow
        {
        };

        auto tempDir = TestUtils::createManagedTempDirectory("contract_observer_broken");
        const auto brokenPath = tempDir->path() / "broken.tgz";
        {
            std::ofstream out(brokenPath, std::ios::binary);
            out << "this is not a valid archive";
        }

        DesignCache cache(tempDir->path().string());
        ContractLoadRecorder recorder;
        cache.AddLoadObserver([&recorder](const std::string& name, DesignCache::LoadState from, DesignCache::LoadState to)
        {
            (void)name;
            (void)from;
            (void)to;
            throw NonStdThrow{};
        });
        cache.AddLoadObserver(recorder.callback());

        // The observer's non-std exception must not surface here; the parse
        // failure (a std::exception) must. If the catch(...) branch of the
        // notification loop regressed, the NonStdThrow would propagate out of
        // GetFileArchive instead and would not be caught as std::exception.
        bool threwStd = false;
        try
        {
            (void)cache.GetFileArchive("broken");
        }
        catch (const std::exception&)
        {
            threwStd = true;
        }
        EXPECT_TRUE(threwStd) << "expected the parse failure, got no std::exception (observer leak?)";

        EXPECT_EQ(cache.GetLoadState("broken"), DesignCache::LoadState::Failed)
            << "the Failed transition must be recorded despite the throwing observer";
        EXPECT_EQ(recorder.loadFailures("broken"), 1)
            << "the observer registered after the throwing one must still have been invoked";

        // Repair the archive: the retry must load, cache, and report Loaded.
        std::error_code ec;
        std::filesystem::copy_file(getIsolatedDesignPath("sample_design.tgz"), brokenPath,
            std::filesystem::copy_options::overwrite_existing, ec);
        ASSERT_FALSE(ec) << ec.message();

        auto pArchive = cache.GetFileArchive("broken");
        ASSERT_NE(pArchive, nullptr);
        EXPECT_EQ(cache.GetLoadState("broken"), DesignCache::LoadState::Loaded);
        EXPECT_EQ(pArchive.get(), cache.GetFileArchive("broken").get());
        EXPECT_EQ(recorder.loadCompletions("broken"), 1);
    }

    // ---- response-payload commit guards racing eviction / Clear ----
    //
    // The eviction/Clear is issued inside the Loaded-state observer, which
    // the cache invokes synchronously on the loader thread after the
    // pre-serialization worker was scheduled but before GetDesign returns.
    // This orders "worker scheduled" strictly BEFORE "invalidation applied"
    // with no timing dependency: the stale worker therefore always commits
    // (or aborts) AFTER the invalidation, and the guards under test must
    // discard it. If they regressed, the stale commit would publish and the
    // serialization count below would come out wrong.

    TEST_F(DesignCacheContractTests, CommitRace_EvictionDuringLoadedObserver_StaleWorkerNeverRepublishes)
    {
        const std::string designName = "sample_design";

        std::atomic<bool> evictArmed(true);
        m_pDesignCache->AddLoadObserver([&](const std::string& name, DesignCache::LoadState from, DesignCache::LoadState to)
        {
            (void)from;
            if (name != designName || to != DesignCache::LoadState::Loaded)
            {
                return;
            }
            bool expected = true;
            if (!evictArmed.compare_exchange_strong(expected, false))
            {
                return;  // re-entrant or unrelated Loaded event: do nothing
            }
            // Runs on the loader thread with no cache locks held; shrinking
            // the budget evicts the design that just finished loading.
            m_pDesignCache->setCacheMaxBytes(1024);
        });

        auto pDesign = m_pDesignCache->GetDesign(designName);
        ASSERT_NE(pDesign, nullptr) << "the parse itself must succeed and be delivered to the caller";

        // The eviction is already applied by the time GetDesign returns.
        EXPECT_EQ(m_pDesignCache->GetLoadState(designName), DesignCache::LoadState::Unloaded);
        EXPECT_TRUE(m_pDesignCache->getLoadedDesignNames().empty());
        EXPECT_FALSE(m_pDesignCache->HasCachedResponse(designName));
        EXPECT_EQ(m_pDesignCache->cachedResponseBytes(), 0ull);
        EXPECT_TRUE(m_pDesignCache->ContainsDesign(designName))
            << "eviction is memory-only; the on-disk archive must be untouched";

        // The stale worker (scheduled before the eviction, committing after
        // it) must not publish, and the lazy path must not resurrect anything
        // for an evicted design.
        const auto countBaseline = m_pDesignCache->designSerializationCount();
        m_pDesignCache->SerializeResponsePayloads(designName);
        EXPECT_EQ(m_pDesignCache->designSerializationCount(), countBaseline)
            << "lazy serialization of an evicted design must be a no-op";
        EXPECT_FALSE(m_pDesignCache->HasCachedResponse(designName));

        // Reload: a fresh parse (not the stale instance), committed exactly
        // once more than the baseline — proving the stale worker never
        // published and the fresh worker did.
        m_pDesignCache->setCacheMaxBytes(m_defaultMaxBytes);
        auto pReloaded = m_pDesignCache->GetDesign(designName);
        ASSERT_NE(pReloaded, nullptr);
        EXPECT_NE(pReloaded.get(), pDesign.get())
            << "after eviction the next request must be a fresh parse, not a stale instance";
        ASSERT_TRUE(waitForCondition([&]()
        {
            return m_pDesignCache->HasCachedResponse(designName);
        }, kParseTimeout)) << "the fresh load's pre-serialization did not commit";

        EXPECT_EQ(m_pDesignCache->designSerializationCount(), countBaseline + 1)
            << "exactly one commit (the fresh worker) may land after the eviction; "
               "a stale worker publishing past the eviction breaks this count";
        EXPECT_EQ(m_pDesignCache->GetLoadState(designName), DesignCache::LoadState::Loaded);
    }

    TEST_F(DesignCacheContractTests, CommitRace_ClearDuringLoadedObserver_StaleWorkerNeverRepublishes)
    {
        const std::string designName = "sample_design";

        std::atomic<bool> clearArmed(true);
        const std::uint64_t generationBefore = m_pDesignCache->GetResponseGeneration(designName);
        EXPECT_EQ(generationBefore, 0ull) << "a fresh cache starts the design at generation 0";

        m_pDesignCache->AddLoadObserver([&](const std::string& name, DesignCache::LoadState from, DesignCache::LoadState to)
        {
            (void)from;
            if (name != designName || to != DesignCache::LoadState::Loaded)
            {
                return;
            }
            bool expected = true;
            if (!clearArmed.compare_exchange_strong(expected, false))
            {
                return;
            }
            // Runs on the loader thread with no cache locks held; Clear()
            // wipes everything and bumps the cache epoch, so the scheduled
            // pre-serialization worker commits strictly after the wipe.
            m_pDesignCache->Clear();
        });

        auto pDesign = m_pDesignCache->GetDesign(designName);
        ASSERT_NE(pDesign, nullptr) << "the parse itself must succeed and be delivered to the caller";

        // Clear() is already applied by the time GetDesign returns.
        EXPECT_EQ(m_pDesignCache->GetLoadState(designName), DesignCache::LoadState::Unloaded);
        EXPECT_TRUE(m_pDesignCache->getLoadedDesignNames().empty());
        EXPECT_FALSE(m_pDesignCache->HasCachedResponse(designName));
        EXPECT_EQ(m_pDesignCache->cachedResponseBytes(), 0ull);
        EXPECT_GT(m_pDesignCache->GetResponseGeneration(designName), generationBefore)
            << "Clear() must bump the design's invalidation generation";
        const auto generationAfterClear = m_pDesignCache->GetResponseGeneration(designName);

        // The stale worker (scheduled before Clear) must not publish; the
        // lazy path must not repopulate for an uncached design.
        const auto countBaseline = m_pDesignCache->designSerializationCount();
        m_pDesignCache->SerializeResponsePayloads(designName);
        EXPECT_EQ(m_pDesignCache->designSerializationCount(), countBaseline)
            << "lazy serialization of an uncached design must be a no-op";
        EXPECT_FALSE(m_pDesignCache->HasCachedResponse(designName));

        // Reload: fresh parse, exactly one fresh commit past the baseline.
        auto pReloaded = m_pDesignCache->GetDesign(designName);
        ASSERT_NE(pReloaded, nullptr);
        EXPECT_NE(pReloaded.get(), pDesign.get())
            << "after Clear() the next request must be a fresh parse, not a stale instance";
        ASSERT_TRUE(waitForCondition([&]()
        {
            return m_pDesignCache->HasCachedResponse(designName);
        }, kParseTimeout)) << "the fresh load's pre-serialization did not commit";

        EXPECT_EQ(m_pDesignCache->designSerializationCount(), countBaseline + 1)
            << "exactly one commit (the fresh worker) may land after Clear(); "
               "a stale worker publishing past the epoch bump breaks this count";

        // The fresh commit must not have bumped the generation (only
        // invalidations do) — it landed on the post-Clear generation, so no
        // spurious invalidation happened between the fence and the commit.
        EXPECT_EQ(m_pDesignCache->GetResponseGeneration(designName), generationAfterClear)
            << "a plain reload + commit must not bump the invalidation generation";
    }

    // ---- lazy serialization: monolithic serve budget ----

    TEST_F(DesignCacheContractTests, LazySerialize_MonolithicBudgetBelowEstimate_SkipsThenCommitsWhenRaised)
    {
        const std::string designName = "sample_design";

        // Measure the real wire-size estimate, then Clear() so the following
        // load runs against a chosen budget. The stale worker from the first
        // load (scheduled before Clear) aborts on its epoch/identity checks,
        // so it cannot pollute the serialization counter afterwards.
        auto pFirst = m_pDesignCache->GetDesign(designName);
        ASSERT_NE(pFirst, nullptr);
        const auto estimate = pFirst->EstimateWireSizeBytes(/*includeNormalizedLists=*/false);
        ASSERT_GT(estimate, 0ull) << "sample_design must have a positive wire-size estimate";

        m_pDesignCache->Clear();
        const auto countBaseline = m_pDesignCache->designSerializationCount();

        // Reload with the budget just below the estimate: neither the
        // background pre-serializer nor the lazy path may publish (both are
        // gated on the estimate at build time).
        m_pDesignCache->setMonolithicWireBudget(estimate - 1);
        ASSERT_NE(m_pDesignCache->GetDesign(designName), nullptr);
        m_pDesignCache->SerializeResponsePayloads(designName);

        EXPECT_EQ(m_pDesignCache->designSerializationCount(), countBaseline)
            << "an over-budget design must not be serialized (background or lazy)";
        EXPECT_FALSE(m_pDesignCache->HasCachedResponse(designName));
        EXPECT_EQ(m_pDesignCache->cachedResponseBytes(), 0ull);
        EXPECT_EQ(m_pDesignCache->getMonolithicWireBudget(), estimate - 1);

        // Disabling the budget (0 = disabled) lets the lazy path build and
        // commit exactly once for the still-cached design.
        m_pDesignCache->setMonolithicWireBudget(0);
        m_pDesignCache->SerializeResponsePayloads(designName);

        ASSERT_TRUE(waitForCondition([&]()
        {
            return m_pDesignCache->HasCachedResponse(designName);
        }, kParseTimeout)) << "lazy serialization with the budget disabled must commit";
        EXPECT_EQ(m_pDesignCache->designSerializationCount(), countBaseline + 1)
            << "exactly one lazy commit may land for this generation";

        std::string bytes;
        ASSERT_TRUE(m_pDesignCache->TryGetDesignBytes(designName, bytes));
        EXPECT_FALSE(bytes.empty());
        EXPECT_EQ(m_pDesignCache->cachedResponseBytes(), bytes.size())
            << "the only payload bytes are the design bytes (JSON payloads are deferred)";
    }

    // ---- background-load lifecycle ----

    TEST_F(DesignCacheContractTests, LoadDesignAsync_AfterCompletion_SecondKickAccepted)
    {
        const std::string designName = "sample_design";

        EXPECT_TRUE(m_pDesignCache->LoadDesignAsync(designName));
        ASSERT_TRUE(waitForCondition([&]()
        {
            return m_pDesignCache->GetLoadState(designName) == DesignCache::LoadState::Loaded;
        }, kParseTimeout));

        // The completed load must have cleaned up its pending-load marker:
        // a new kick is accepted (not told "already loading" forever). The
        // marker is erased a few instructions after the Loaded transition the
        // wait above observed (logging + slot release in the background
        // thread's tail), so a kick landing in that trailing window is
        // correctly told "already loading". Retry the kick until it is
        // accepted — same idiom and rationale as
        // RequestLoadDesignTests.LoadDesignAsync_FailedParse_FailedStateIsRetryable.
        // A marker that is NEVER cleaned up (defect) makes this bounded wait
        // fail, so the contract stays pinned.
        ASSERT_TRUE(waitForCondition([&]()
        {
            return m_pDesignCache->LoadDesignAsync(designName);
        }, kParseTimeout))
            << "a kick after a completed load must be accepted once the pending marker is cleaned up";
        EXPECT_EQ(m_pDesignCache->GetLoadState(designName), DesignCache::LoadState::Loaded);

        // Nothing further is asserted about the kicked re-load: it is a cache
        // hit that makes no state transition, so no observable can wait on its
        // completion. (A wait on the load state here would return at once and
        // could not fail.) The fixture's teardown then destroys the cache with
        // that kick possibly still outstanding, which the destructor's drain
        // contract covers; that contract is pinned by the drain test below.
    }

    TEST_F(DesignCacheContractTests, DestructorDuringBackgroundLoad_DrainsAllWorkers_ReturnsBounded)
    {
        auto drainDir = TestUtils::createManagedTempDirectory("contract_drain");
        {
            std::error_code ec;
            std::filesystem::copy_file(getIsolatedDesignPath("designodb_rigidflex.tgz"),
                drainDir->path() / "designodb_rigidflex.tgz",
                std::filesystem::copy_options::overwrite_existing, ec);
            ASSERT_FALSE(ec) << ec.message();
        }

        // Destroy the cache while a background parse (and its pre-serialization
        // worker) is outstanding. ~DesignCache must block until every
        // outstanding background thread has released its bookkeeping and
        // return — a hang or a crash here means the detached threads outlive
        // the members they touch.
        bool destructorReturned = false;
        {
            std::unique_ptr<DesignCache> cache(new DesignCache(drainDir->path().string()));
            EXPECT_TRUE(cache->LoadDesignAsync("designodb_rigidflex"));

            auto drainFuture = std::async(std::launch::async, [&cache]()
            {
                cache.reset();  // ~DesignCache drains m_outstandingBackgroundLoads
            });
            if (drainFuture.wait_for(kDestructorTimeout) == std::future_status::ready)
            {
                destructorReturned = true;
            }
            else
            {
                ADD_FAILURE() << "~DesignCache did not return within "
                              << std::chrono::duration_cast<std::chrono::seconds>(kDestructorTimeout).count()
                              << "s: outstanding background work took longer than the bound (slow, or hung)";
                // Keep waiting instead of terminating: the cache is being
                // destroyed on the other thread, so this thread must not touch
                // it or leave the scope. Terminating would kill every remaining
                // test when the binary is run directly. Nothing else bounds
                // this wait: no per-test timeout is configured for the gtest
                // entries, so a real hang ends only when the test process is
                // killed from outside (under CI, with the job's time limit).
                drainFuture.wait();
            }
        }
        EXPECT_TRUE(destructorReturned);

        // The destructor must not have consumed or removed the caller's files.
        EXPECT_TRUE(std::filesystem::exists(drainDir->path() / "designodb_rigidflex.tgz"));
    }
}
