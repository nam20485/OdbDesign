// StreamSpoolCacheTests.cpp
//
// Unit tests for OdbDesignServer/Services/StreamSpoolCache.{h,cpp} (work item
// U6 / milestone M4 of the test-coverage-and-evaluation-validation plan, 5.5).
//
// Covers, at the cache/Reader/Writer API level (the RPC-level spool behavior —
// warm serve, service-level corruption handling, cancellation, unusable spool
// dir degrade — is already exercised by DesignStreamTests.cpp and is NOT
// duplicated here):
//   - exact write/read-back of a known chunk sequence (independent oracle: the
//     chunks' field values and the raw varint framing bytes computed here)
//   - on-disk file bytes match the documented length-delimited varint format
//   - malformed varints (oversized >10-byte and truncated encodings)
//   - zero-length records, truncated payloads, invalid protobuf payloads
//   - Reader Failed()/Truncated() semantics (clean EOF short of the committed
//     record count vs. framing/parse failure vs. clean full read)
//   - Writer commit/double-commit/abort/double-abort/move semantics, and the
//     aborting destructor of an uncommitted writer
//   - flush failure surfaced through RLIMIT_FSIZE (Commit must fail, delete the
//     file, and publish nothing)
//   - stale-generation opens drop the stale entry and its file
//   - LRU eviction under a total-bytes budget (never the just-published entry)
//   - Drop / path-guarded DropStaleEntry
//   - destructor cleanup of a private spool directory and of an explicit
//     directory's published files
//
// Every test writes to its own RAII temp directory (unique per test instance)
// and cleans up on every path; nothing is left in /tmp or the repo.

#include <gtest/gtest.h>

#include "Fixtures/TestUtils.h"
#include "OdbDesignServer/Services/StreamSpoolCache.h"
#include <service.pb.h>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#if defined(__linux__)
#include <signal.h>
#include <sys/resource.h>
#endif

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

using OdbDesignServer::Services::StreamSpoolCache;
using Odb::Grpc::DesignChunk;
using Odb::Test::Utils::TestUtils;

namespace
{
	// ---- test-side varint/framing helpers (independent of the production
	// ---- encoder in StreamSpoolCache.cpp; they implement the documented
	// ---- spool file format directly) ----

	void appendVarint64(std::string& out, std::uint64_t value)
	{
		while (value >= 0x80)
		{
			out.push_back(static_cast<char>((value & 0x7f) | 0x80));
			value >>= 7;
		}
		out.push_back(static_cast<char>(value));
	}

	std::size_t varintSize(std::uint64_t value)
	{
		std::size_t size = 1;
		while (value >= 0x80)
		{
			++size;
			value >>= 7;
		}
		return size;
	}

	// The exact bytes the spool file must contain for `records`, per the
	// format contract: per record, varint(serialized length) + serialized
	// bytes, in emission order.
	std::string expectedSpoolBytes(const std::vector<DesignChunk>& records)
	{
		std::string expected;
		for (const auto& record : records)
		{
			const std::string payload = record.SerializeAsString();
			appendVarint64(expected, payload.size());
			expected.append(payload);
		}
		return expected;
	}

	// Expected total spool size for `records` (framing included).
	std::uint64_t expectedSpoolSize(const std::vector<DesignChunk>& records)
	{
		std::uint64_t total = 0;
		for (const auto& record : records)
		{
			total += static_cast<std::uint64_t>(record.SerializeAsString().size())
				+ static_cast<std::uint64_t>(varintSize(record.SerializeAsString().size()));
		}
		return total;
	}

	// Reads the whole file at `path` as bytes (binary round trip of what is
	// actually on disk).
	std::string readFileBytes(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}

	// All *.spool files in `dir`, sorted for stable comparisons.
	std::vector<std::filesystem::path> collectSpoolFiles(const std::filesystem::path& dir)
	{
		std::vector<std::filesystem::path> files;
		std::error_code ec;
		for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
		{
			if (entry.path().extension() == ".spool")
			{
				files.push_back(entry.path());
			}
		}
		std::sort(files.begin(), files.end());
		return files;
	}

	// Byte offset just past the FIRST length-delimited record in the spool
	// file at `path` (i.e. the record boundary after record 0). Returns 0 on
	// a malformed prefix.
	std::uintmax_t firstRecordEnd(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		std::uint64_t value = 0;
		int shift = 0;
		std::uintmax_t consumed = 0;
		for (int i = 0; i < 10; ++i)
		{
			const int byte = in.get();
			if (byte == std::char_traits<char>::eof())
			{
				return 0;
			}
			++consumed;
			value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
			if ((byte & 0x80) == 0)
			{
				return consumed + value;
			}
			shift += 7;
		}
		return 0;
	}

	// Deterministic chunks with known field values: `i` is baked into the
	// header name so a replayed sequence can be compared record-by-record
	// against what was appended.
	DesignChunk makeHeaderChunk(int i)
	{
		DesignChunk chunk;
		chunk.mutable_header()->set_name("spool-chunk-" + std::to_string(i));
		return chunk;
	}

	DesignChunk makeFeaturesChunk(int i, int featureRecords)
	{
		DesignChunk chunk;
		auto* batch = chunk.mutable_features();
		batch->set_step_name("step");
		batch->set_layer_name("layer-" + std::to_string(i));
		for (int r = 0; r < featureRecords; ++r)
		{
			auto* record = batch->add_records();
			record->set_xs(1.0 + r);
			record->set_xe(2.0 + r);
		}
		return chunk;
	}

	// Asserts the reader replays exactly `expected` in order and finishes
	// clean (no failure, not short of the committed count). The ASSERTs below
	// end only this function: a fatal assertion returns from the function it
	// is written in. What ends the calling test is the
	// ASSERT_NO_FATAL_FAILURE every caller wraps the call in.
	void expectExactReplay(StreamSpoolCache& cache, const std::string& designName,
		std::uint64_t generation, const std::vector<DesignChunk>& expected)
	{
		StreamSpoolCache::Reader reader;
		ASSERT_TRUE(cache.TryOpenReader(designName, generation, reader));
		for (std::size_t i = 0; i < expected.size(); ++i)
		{
			DesignChunk chunk;
			ASSERT_TRUE(reader.Next(chunk)) << "record " << i << " failed to read/parse";
			EXPECT_EQ(chunk.header().name(), expected[i].header().name()) << "record " << i;
			EXPECT_EQ(chunk.SerializeAsString(), expected[i].SerializeAsString()) << "record " << i;
		}
		DesignChunk extra;
		EXPECT_FALSE(reader.Next(extra)) << "read past the last record";
		EXPECT_FALSE(reader.Failed()) << "a clean full read must not raise Failed()";
		EXPECT_FALSE(reader.Truncated())
			<< "a full read (" << reader.RecordsRead() << " of " << reader.ExpectedRecords()
			<< ") must not be reported truncated";
		EXPECT_EQ(reader.RecordsRead(), static_cast<std::uint64_t>(expected.size()));
		EXPECT_EQ(reader.ExpectedRecords(), static_cast<std::uint64_t>(expected.size()));
	}
}

namespace Odb::Test
{
	class StreamSpoolCacheTests : public ::testing::Test
	{
	protected:
		void SetUp() override
		{
			// RAII temp dir unique to this test instance (random suffix):
			// every cache in the test body is rooted here and nothing survives
			// the test on any path.
			m_scratchDir = TestUtils::createManagedTempDirectory("StreamSpoolCacheTests");
		}

		// A cache rooted at this test's private directory with a generous
		// budget (no eviction).
		StreamSpoolCache makeCache(std::uint64_t maxTotalBytes = 8ull * 1024ull * 1024ull * 1024ull)
		{
			return StreamSpoolCache(m_scratchDir->path(), maxTotalBytes);
		}

		std::unique_ptr<TestUtils::TempResource> m_scratchDir;
	};

	// ---- exact write / read-back ----

	TEST_F(StreamSpoolCacheTests, WriterReader_RoundTripKnownChunks_ReplaysExactSequence)
	{
		auto cache = makeCache();

		std::vector<DesignChunk> records;
		records.push_back(makeHeaderChunk(0));
		records.push_back(makeFeaturesChunk(1, 3));
		records.push_back(makeHeaderChunk(2));
		records.push_back(makeFeaturesChunk(3, 1));
		records.push_back(makeHeaderChunk(4));

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 42, writer));
		for (const auto& record : records)
		{
			ASSERT_TRUE(writer.Append(record));
		}

		// Writer counters must match the framing math done here, not just
		// themselves.
		EXPECT_EQ(writer.RecordsWritten(), static_cast<std::uint64_t>(records.size()));
		EXPECT_EQ(writer.BytesWritten(), expectedSpoolSize(records));

		EXPECT_TRUE(writer.Commit());
		EXPECT_FALSE(writer.OpenForWrite());
		EXPECT_EQ(cache.EntryCount(), std::size_t(1));
		EXPECT_EQ(cache.WarmOpens(), 0ull) << "a cold fill must not count as a warm open";

		// The published file's raw bytes must match the format contract.
		const auto spoolFiles = collectSpoolFiles(m_scratchDir->path());
		ASSERT_EQ(spoolFiles.size(), std::size_t(1));
		EXPECT_EQ(readFileBytes(spoolFiles[0]), expectedSpoolBytes(records));
		EXPECT_EQ(static_cast<std::uint64_t>(std::filesystem::file_size(spoolFiles[0])),
			expectedSpoolSize(records));
		EXPECT_EQ(cache.TotalSpoolBytes(), expectedSpoolSize(records));

		ASSERT_NO_FATAL_FAILURE(expectExactReplay(cache, "design-a", 42, records));
		EXPECT_EQ(cache.WarmOpens(), 1ull);
	}

	// ---- Writer lifecycle ----

	TEST_F(StreamSpoolCacheTests, Writer_DoubleCommit_SecondCommitRefusedEntryIntact)
	{
		auto cache = makeCache();

		const auto records = { makeHeaderChunk(0), makeHeaderChunk(1), makeHeaderChunk(2) };

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		for (const auto& record : records)
		{
			ASSERT_TRUE(writer.Append(record));
		}
		EXPECT_TRUE(writer.Commit());

		// Double-commit must be refused, not re-publish or delete.
		EXPECT_FALSE(writer.Commit());
		EXPECT_FALSE(writer.OpenForWrite());
		EXPECT_EQ(cache.EntryCount(), std::size_t(1));

		// The entry published by the FIRST commit is still warm-servable with
		// its full committed record count.
		// The parentheses keep the comma inside the braces from splitting
		// the macro's arguments; every braced call below uses this form.
		ASSERT_NO_FATAL_FAILURE((expectExactReplay(cache, "design-a", 1, { records.begin(), records.end() })));

		// Appends after commit are refused.
		EXPECT_FALSE(writer.Append(makeHeaderChunk(3)));
	}

	TEST_F(StreamSpoolCacheTests, Writer_DefaultAndClosedWriterCalls_Refused)
	{
		auto cache = makeCache();

		// Default-constructed writer: nothing is open.
		StreamSpoolCache::Writer detached;
		EXPECT_FALSE(detached.Append(makeHeaderChunk(0)));
		EXPECT_FALSE(detached.Commit());
		EXPECT_EQ(detached.RecordsWritten(), 0ull);
		EXPECT_EQ(detached.BytesWritten(), 0ull);
		detached.Abort(); // must be a no-op
		EXPECT_EQ(cache.EntryCount(), std::size_t(0));

		// After Abort() the writer is closed: further appends refused.
		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
		writer.Abort();
		EXPECT_FALSE(writer.Append(makeHeaderChunk(1)));
		EXPECT_FALSE(writer.Commit()) << "commit after abort must be refused";
		EXPECT_EQ(cache.EntryCount(), std::size_t(0));
	}

	TEST_F(StreamSpoolCacheTests, Writer_Abort_DeletesFileAndPublishesNothing)
	{
		auto cache = makeCache();

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		ASSERT_TRUE(writer.Append(makeFeaturesChunk(0, 5)));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(1)));
		writer.Abort();

		EXPECT_FALSE(writer.OpenForWrite());
		EXPECT_EQ(cache.EntryCount(), std::size_t(0));
		EXPECT_EQ(cache.TotalSpoolBytes(), 0ull);

		StreamSpoolCache::Reader reader;
		EXPECT_FALSE(cache.TryOpenReader("design-a", 1, reader));
		EXPECT_TRUE(collectSpoolFiles(m_scratchDir->path()).empty())
			<< "an aborted spool file must be deleted from disk";
	}

	TEST_F(StreamSpoolCacheTests, Writer_AbortAfterCommit_LeavesPublishedEntryIntact)
	{
		auto cache = makeCache();

		const auto records = { makeHeaderChunk(0), makeHeaderChunk(1) };

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 7, writer));
		for (const auto& record : records)
		{
			ASSERT_TRUE(writer.Append(record));
		}
		ASSERT_TRUE(writer.Commit());

		// Abort on an already-committed writer is a no-op: the published file
		// must survive.
		writer.Abort();
		EXPECT_EQ(cache.EntryCount(), std::size_t(1));
		EXPECT_EQ(collectSpoolFiles(m_scratchDir->path()).size(), std::size_t(1));
		ASSERT_NO_FATAL_FAILURE((expectExactReplay(cache, "design-a", 7, { records.begin(), records.end() })));
	}

	TEST_F(StreamSpoolCacheTests, Writer_UncommittedDestructor_AbortsAndDeletesFile)
	{
		auto cache = makeCache();

		{
			StreamSpoolCache::Writer writer;
			ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
			ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
			ASSERT_TRUE(writer.Append(makeHeaderChunk(1)));
			// destroyed without Commit/Abort: the destructor must abort
		}

		EXPECT_EQ(cache.EntryCount(), std::size_t(0));
		StreamSpoolCache::Reader reader;
		EXPECT_FALSE(cache.TryOpenReader("design-a", 1, reader));
		EXPECT_TRUE(collectSpoolFiles(m_scratchDir->path()).empty())
			<< "the destructor of an uncommitted writer must delete its spool file";
	}

	TEST_F(StreamSpoolCacheTests, Writer_MoveConstructor_TransfersOwnershipFileSurvives)
	{
		auto cache = makeCache();

		const auto chunk0 = makeHeaderChunk(0);
		const auto chunk1 = makeFeaturesChunk(1, 2);

		StreamSpoolCache::Writer target;
		{
			StreamSpoolCache::Writer source;
			ASSERT_TRUE(cache.BeginWrite("design-a", 3, source));
			ASSERT_TRUE(source.Append(chunk0));

			target = StreamSpoolCache::Writer(std::move(source));
			EXPECT_FALSE(source.OpenForWrite())
				<< "the moved-from writer must be inert";
			// source destroyed here: inert, must NOT delete the file
		}

		// The spool file survived the moved-from writer's destruction: the
		// target can continue the same fill and commit it.
		EXPECT_TRUE(target.OpenForWrite());
		EXPECT_EQ(target.RecordsWritten(), 1ull);
		ASSERT_TRUE(target.Append(chunk1));
		EXPECT_EQ(target.RecordsWritten(), 2ull);
		EXPECT_TRUE(target.Commit());

		ASSERT_NO_FATAL_FAILURE((expectExactReplay(cache, "design-a", 3, { chunk0, chunk1 })));
	}

	TEST_F(StreamSpoolCacheTests, Writer_MoveAssignment_OverOpenWriter_AbortsReplacedFile)
	{
		auto cache = makeCache();

		const auto chunk0 = makeHeaderChunk(0);
		const auto chunk1 = makeHeaderChunk(1);

		StreamSpoolCache::Writer writerA;
		StreamSpoolCache::Writer writerB;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writerA));
		ASSERT_TRUE(writerA.Append(chunk0));
		ASSERT_TRUE(cache.BeginWrite("design-b", 1, writerB));
		ASSERT_TRUE(writerB.Append(makeHeaderChunk(9)));

		// Move-assigning A over the OPEN writer B must abort B's fill: B's
		// uncommitted file is deleted, B takes over A's state.
		writerB = std::move(writerA);
		EXPECT_TRUE(writerB.OpenForWrite());
		EXPECT_EQ(writerB.RecordsWritten(), 1ull);

		ASSERT_TRUE(writerB.Append(chunk1));
		EXPECT_TRUE(writerB.Commit());

		EXPECT_EQ(cache.EntryCount(), std::size_t(1)) << "design-b's aborted fill must not be published";
		StreamSpoolCache::Reader probe;
		EXPECT_FALSE(cache.TryOpenReader("design-b", 1, probe));

		// Exactly one spool file remains on disk: design-a's committed one.
		const auto spoolFiles = collectSpoolFiles(m_scratchDir->path());
		EXPECT_EQ(spoolFiles.size(), std::size_t(1));
		ASSERT_NO_FATAL_FAILURE((expectExactReplay(cache, "design-a", 1, { chunk0, chunk1 })));
	}

	// ---- Reader failure shapes ----

	// Corrupts the committed spool file of `designName` to the exact crafted
	// bytes and hands back the entry's record count from the commit.
	void overwriteCommittedSpool(const std::filesystem::path& dir, const std::string& bytes)
	{
		const auto spoolFiles = collectSpoolFiles(dir);
		ASSERT_EQ(spoolFiles.size(), std::size_t(1))
			<< "test setup requires exactly one committed spool file";
		std::ofstream out(spoolFiles[0], std::ios::binary | std::ios::trunc);
		ASSERT_TRUE(out.is_open());
		out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		ASSERT_TRUE(out.good());
	}

	TEST_F(StreamSpoolCacheTests, Reader_OversizedVarint_FailsAndStaysFailed)
	{
		auto cache = makeCache();

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
		ASSERT_TRUE(writer.Commit());

		// 11 continuation bytes: the varint never terminates within the
		// 10-byte cap, so the framing is malformed no matter what follows.
		std::string oversized(11, '\x81');
		oversized.append(makeHeaderChunk(0).SerializeAsString());
		ASSERT_NO_FATAL_FAILURE(overwriteCommittedSpool(m_scratchDir->path(), oversized));

		StreamSpoolCache::Reader reader;
		ASSERT_TRUE(cache.TryOpenReader("design-a", 1, reader));
		DesignChunk chunk;
		EXPECT_FALSE(reader.Next(chunk)) << "an oversized varint must fail the read";
		EXPECT_TRUE(reader.Failed());
		EXPECT_FALSE(reader.Truncated()) << "a framing failure is not a clean-EOF truncation";
		EXPECT_EQ(reader.RecordsRead(), 0ull);

		// The reader is poisoned: further Next calls fail without recovering.
		EXPECT_FALSE(reader.Next(chunk));
		EXPECT_TRUE(reader.Failed());
		EXPECT_EQ(reader.RecordsRead(), 0ull);
	}

	TEST_F(StreamSpoolCacheTests, Reader_TruncatedVarint_Fails)
	{
		auto cache = makeCache();

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
		ASSERT_TRUE(writer.Commit());

		// A single continuation byte then EOF: the varint is cut short.
		ASSERT_NO_FATAL_FAILURE(overwriteCommittedSpool(m_scratchDir->path(), std::string(1, '\x80')));

		StreamSpoolCache::Reader reader;
		ASSERT_TRUE(cache.TryOpenReader("design-a", 1, reader));
		DesignChunk chunk;
		EXPECT_FALSE(reader.Next(chunk));
		EXPECT_TRUE(reader.Failed());
		EXPECT_EQ(reader.RecordsRead(), 0ull);
	}

	TEST_F(StreamSpoolCacheTests, Reader_TruncatedPayload_FailsNotTruncated)
	{
		auto cache = makeCache();

		const auto record = makeFeaturesChunk(0, 20); // a few hundred payload bytes
		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		ASSERT_TRUE(writer.Append(record));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(1)));
		ASSERT_TRUE(writer.Commit());

		// Keep the full varint length prefix of record 0 but cut its payload
		// in half: the length promises bytes the file does not contain.
		const auto payload = record.SerializeAsString();
		std::string truncated;
		appendVarint64(truncated, payload.size());
		truncated.append(payload.substr(0, payload.size() / 2));
		ASSERT_NO_FATAL_FAILURE(overwriteCommittedSpool(m_scratchDir->path(), truncated));

		StreamSpoolCache::Reader reader;
		ASSERT_TRUE(cache.TryOpenReader("design-a", 1, reader));
		DesignChunk chunk;
		EXPECT_FALSE(reader.Next(chunk)) << "a short payload must fail the read";
		EXPECT_TRUE(reader.Failed());
		EXPECT_FALSE(reader.Truncated())
			<< "a mid-record truncation is a framing failure, not a clean record boundary";
		EXPECT_EQ(reader.RecordsRead(), 0ull);
	}

	TEST_F(StreamSpoolCacheTests, Reader_ZeroLengthRecord_Fails)
	{
		// A zero-length record is corrupt by the format's own definition: the
		// production walker never emits a payload-less chunk, and the reader
		// refuses length 0 instead of handing back an empty message.
		auto cache = makeCache();

		// The writer happily frames an empty message as a zero-length record.
		DesignChunk emptyChunk;
		ASSERT_TRUE(emptyChunk.SerializeAsString().empty());

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		ASSERT_TRUE(writer.Append(emptyChunk));
		ASSERT_TRUE(writer.Commit());

		StreamSpoolCache::Reader reader;
		ASSERT_TRUE(cache.TryOpenReader("design-a", 1, reader));
		DesignChunk chunk;
		EXPECT_FALSE(reader.Next(chunk)) << "a zero-length record must fail the read";
		EXPECT_TRUE(reader.Failed());
		EXPECT_EQ(reader.RecordsRead(), 0ull);
	}

	TEST_F(StreamSpoolCacheTests, Reader_InvalidProtobufPayload_Fails)
	{
		auto cache = makeCache();

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
		ASSERT_TRUE(writer.Commit());

		// Valid framing, unparseable payload: field 2, wire type 2 (LEN)
		// announcing 64 bytes that are not there — protobuf must reject it.
		const std::string invalidPayload = std::string("\x12\x40", 2);
		std::string crafted;
		appendVarint64(crafted, invalidPayload.size());
		crafted.append(invalidPayload);
		ASSERT_NO_FATAL_FAILURE(overwriteCommittedSpool(m_scratchDir->path(), crafted));

		StreamSpoolCache::Reader reader;
		ASSERT_TRUE(cache.TryOpenReader("design-a", 1, reader));
		DesignChunk chunk;
		EXPECT_FALSE(reader.Next(chunk)) << "an unparseable payload must fail the read";
		EXPECT_TRUE(reader.Failed());
		EXPECT_EQ(reader.RecordsRead(), 0ull);
	}

	TEST_F(StreamSpoolCacheTests, Reader_CleanEofShortOfCommittedCount_ReportsTruncated)
	{
		auto cache = makeCache();

		const auto records = { makeHeaderChunk(0), makeHeaderChunk(1), makeHeaderChunk(2) };
		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		for (const auto& record : records)
		{
			ASSERT_TRUE(writer.Append(record));
		}
		ASSERT_TRUE(writer.Commit());

		// Truncate the file at the exact boundary after record 0: framing is
		// intact, so the reader reads record 0 and then hits a clean EOF one
		// (or two) records short of the committed count of 3.
		const auto spoolFiles = collectSpoolFiles(m_scratchDir->path());
		ASSERT_EQ(spoolFiles.size(), std::size_t(1));
		const auto boundary = firstRecordEnd(spoolFiles[0]);
		ASSERT_GT(boundary, std::uintmax_t(0));
		std::error_code ec;
		const auto fullSize = std::filesystem::file_size(spoolFiles[0], ec);
		ASSERT_FALSE(ec);
		ASSERT_LT(boundary, fullSize) << "setup requires more than one record";

		std::filesystem::resize_file(spoolFiles[0], boundary, ec);
		ASSERT_FALSE(ec);

		StreamSpoolCache::Reader reader;
		ASSERT_TRUE(cache.TryOpenReader("design-a", 1, reader));
		DesignChunk chunk;
		ASSERT_TRUE(reader.Next(chunk));
		EXPECT_EQ(chunk.header().name(), "spool-chunk-0");

		EXPECT_FALSE(reader.Next(chunk)) << "clean EOF must end the replay";
		EXPECT_FALSE(reader.Failed()) << "a record-boundary EOF is not a framing failure";
		EXPECT_TRUE(reader.Truncated())
			<< "a clean EOF short of the committed record count must be reported truncated";
		EXPECT_EQ(reader.RecordsRead(), 1ull);
		EXPECT_EQ(reader.ExpectedRecords(), 3ull);
	}

	// ---- identity / invalidation ----

	TEST_F(StreamSpoolCacheTests, StaleGeneration_WrongGenerationOpen_DropsEntryAndFile)
	{
		auto cache = makeCache();

		const auto records = { makeHeaderChunk(0), makeHeaderChunk(1) };
		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		for (const auto& record : records)
		{
			ASSERT_TRUE(writer.Append(record));
		}
		ASSERT_TRUE(writer.Commit());
		EXPECT_EQ(cache.EntryCount(), std::size_t(1));

		// Opening with a bumped generation is a stale hit: the entry (and its
		// file) must be dropped so no later request can warm-serve it.
		StreamSpoolCache::Reader reader;
		EXPECT_FALSE(cache.TryOpenReader("design-a", 2, reader));
		EXPECT_EQ(cache.EntryCount(), std::size_t(0));
		EXPECT_EQ(cache.WarmOpens(), 0ull) << "a stale open must not count as a warm open";
		EXPECT_TRUE(collectSpoolFiles(m_scratchDir->path()).empty())
			<< "the stale spool file must be deleted from disk";

		// Even the ORIGINAL generation no longer warm-serves: the stale open
		// consumed the entry.
		EXPECT_FALSE(cache.TryOpenReader("design-a", 1, reader));
	}

	// ---- LRU eviction ----

	TEST_F(StreamSpoolCacheTests, LruEviction_OverBudget_EvictsLeastRecentlyUsedNotJustPublished)
	{
		// 40 chunks with 100-char names => ~4.4 KB per design spool; a 10 KB
		// budget holds exactly two.
		auto makeRecords = [](const std::string& prefix)
		{
			std::vector<DesignChunk> records;
			for (int i = 0; i < 40; ++i)
			{
				DesignChunk chunk;
				chunk.mutable_header()->set_name(prefix + std::string(100, 'x'));
				records.push_back(chunk);
			}
			return records;
		};
		const auto recordsA = makeRecords("a-");
		const auto recordsC = makeRecords("c-");
		const auto recordsD = makeRecords("d-");

		auto cache = makeCache(10000);

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		for (const auto& record : recordsA) ASSERT_TRUE(writer.Append(record));
		ASSERT_TRUE(writer.Commit());

		ASSERT_TRUE(cache.BeginWrite("design-b", 1, writer));
		for (const auto& record : recordsA) ASSERT_TRUE(writer.Append(record));
		ASSERT_TRUE(writer.Commit());
		EXPECT_EQ(cache.TotalSpoolBytes(), 2ull * expectedSpoolSize(recordsA));

		// Touch design-a: its lastUse becomes newer than design-b's.
		{
			StreamSpoolCache::Reader reader;
			ASSERT_TRUE(cache.TryOpenReader("design-a", 1, reader));
		}

		// Publishing C overflows the budget: LRU (design-b) is evicted, the
		// just-published design-c is protected.
		ASSERT_TRUE(cache.BeginWrite("design-c", 1, writer));
		for (const auto& record : recordsC) ASSERT_TRUE(writer.Append(record));
		ASSERT_TRUE(writer.Commit());

		EXPECT_EQ(cache.EntryCount(), std::size_t(2));
		StreamSpoolCache::Reader probe;
		EXPECT_FALSE(cache.TryOpenReader("design-b", 1, probe))
			<< "the least-recently-used entry must be evicted";
		ASSERT_NO_FATAL_FAILURE(expectExactReplay(cache, "design-a", 1, recordsA));
		ASSERT_NO_FATAL_FAILURE(expectExactReplay(cache, "design-c", 1, recordsC));
		EXPECT_EQ(cache.TotalSpoolBytes(), expectedSpoolSize(recordsA) + expectedSpoolSize(recordsC));
		EXPECT_EQ(collectSpoolFiles(m_scratchDir->path()).size(), std::size_t(2))
			<< "eviction must delete the victim's file";

		// Publishing D overflows again: design-a is now the LRU victim (it was
		// touched before design-c was published).
		ASSERT_TRUE(cache.BeginWrite("design-d", 1, writer));
		for (const auto& record : recordsD) ASSERT_TRUE(writer.Append(record));
		ASSERT_TRUE(writer.Commit());

		EXPECT_EQ(cache.EntryCount(), std::size_t(2));
		EXPECT_FALSE(cache.TryOpenReader("design-a", 1, probe))
			<< "the touch order must decide the second victim";
		EXPECT_FALSE(cache.TryOpenReader("design-b", 1, probe));
		ASSERT_NO_FATAL_FAILURE(expectExactReplay(cache, "design-c", 1, recordsC));
		ASSERT_NO_FATAL_FAILURE(expectExactReplay(cache, "design-d", 1, recordsD));
		EXPECT_EQ(cache.TotalSpoolBytes(), expectedSpoolSize(recordsC) + expectedSpoolSize(recordsD));
		EXPECT_EQ(collectSpoolFiles(m_scratchDir->path()).size(), std::size_t(2));
	}

	// ---- Drop / DropStaleEntry ----

	TEST_F(StreamSpoolCacheTests, Drop_RemovesEntryAndFile_UnknownNameNoOp)
	{
		auto cache = makeCache();

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
		ASSERT_TRUE(writer.Commit());
		ASSERT_TRUE(cache.BeginWrite("design-b", 1, writer));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
		ASSERT_TRUE(writer.Commit());
		ASSERT_EQ(cache.EntryCount(), std::size_t(2));

		cache.Drop("design-a");
		EXPECT_EQ(cache.EntryCount(), std::size_t(1));
		StreamSpoolCache::Reader reader;
		EXPECT_FALSE(cache.TryOpenReader("design-a", 1, reader));
		EXPECT_EQ(collectSpoolFiles(m_scratchDir->path()).size(), std::size_t(1))
			<< "Drop must delete the dropped design's spool file";

		// Dropping an unknown name is a no-op.
		cache.Drop("no-such-design");
		EXPECT_EQ(cache.EntryCount(), std::size_t(1));
		ASSERT_NO_FATAL_FAILURE((expectExactReplay(cache, "design-b", 1, { makeHeaderChunk(0) })));
	}

	TEST_F(StreamSpoolCacheTests, DropStaleEntry_MatchingPathDrops_MismatchedPathKeepsEntry)
	{
		auto cache = makeCache();

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
		ASSERT_TRUE(writer.Commit());

		// Matching path: the entry is dropped together with its file.
		const auto spoolFiles = collectSpoolFiles(m_scratchDir->path());
		ASSERT_EQ(spoolFiles.size(), std::size_t(1));
		cache.DropStaleEntry("design-a", spoolFiles[0]);
		EXPECT_EQ(cache.EntryCount(), std::size_t(0));
		StreamSpoolCache::Reader reader;
		EXPECT_FALSE(cache.TryOpenReader("design-a", 1, reader));
		EXPECT_TRUE(collectSpoolFiles(m_scratchDir->path()).empty());

		// Mismatched path: the (new) entry must survive untouched.
		ASSERT_TRUE(cache.BeginWrite("design-a", 2, writer));
		ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
		ASSERT_TRUE(writer.Commit());
		ASSERT_EQ(cache.EntryCount(), std::size_t(1));
		const auto bogus = m_scratchDir->path() / "not-the-spool-file.spool";
		cache.DropStaleEntry("design-a", bogus);
		EXPECT_EQ(cache.EntryCount(), std::size_t(1))
			<< "a path that does not match the observed spool file must not drop the entry";
		ASSERT_NO_FATAL_FAILURE((expectExactReplay(cache, "design-a", 2, { makeHeaderChunk(0) })));
		EXPECT_EQ(collectSpoolFiles(m_scratchDir->path()).size(), std::size_t(1));
	}

	// ---- directory lifecycle ----

	TEST_F(StreamSpoolCacheTests, CacheDestructor_ExplicitDirectory_RemovesPublishedFiles)
	{
		{
			auto cache = makeCache();
			StreamSpoolCache::Writer writer;
			ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
			ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
			ASSERT_TRUE(writer.Commit());
			ASSERT_EQ(collectSpoolFiles(m_scratchDir->path()).size(), std::size_t(1));
			// cache destroyed here: the documented contract for an explicit
			// directory is that files THIS instance published are removed.
		}

		EXPECT_TRUE(collectSpoolFiles(m_scratchDir->path()).empty())
			<< "destroying an explicit-directory cache must remove its published spool files";
	}

	TEST_F(StreamSpoolCacheTests, DefaultConstructor_PrivateSpoolDir_RemovedOnDestruction)
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		const auto tempBase = fs::temp_directory_path(ec);
		ASSERT_FALSE(ec);

		// Private directories are named odbdesign-spool-<pid>-<ticks>. The pid
		// component scopes the glob to THIS test process: other processes
		// (e.g. the REST acceptance suite's server) may hold their own private
		// spool directories under the same temp base while this test runs, and
		// they are not this test's to observe or clean up.
		const std::string pidPrefix = "odbdesign-spool-" +
#if defined(_WIN32)
			std::to_string(static_cast<unsigned long>(_getpid())) + "-";
#else
			std::to_string(static_cast<unsigned long>(::getpid())) + "-";
#endif
		auto privateDirs = [&]()
		{
			std::vector<fs::path> dirs;
			for (const auto& entry : fs::directory_iterator(tempBase, ec))
			{
				const auto name = entry.path().filename().string();
				if (name.rfind(pidPrefix, 0) == 0 && entry.is_directory(ec))
				{
					dirs.push_back(entry.path());
				}
			}
			return dirs;
		};

		const auto before = privateDirs();

		{
			StreamSpoolCache cache; // private directory under the system temp dir
			StreamSpoolCache::Writer writer;
			ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer))
				<< "the private-directory constructor must produce a usable cache";
			ASSERT_TRUE(writer.Append(makeHeaderChunk(0)));
			ASSERT_TRUE(writer.Commit());

			const auto during = privateDirs();
			ASSERT_GT(during.size(), before.size())
				<< "the private spool directory must exist while the cache is alive";
			EXPECT_EQ(cache.EntryCount(), std::size_t(1));
			// cache destroyed here: owned directory removed wholesale
		}

		const auto after = privateDirs();
		EXPECT_EQ(after.size(), before.size())
			<< "destroying a private-directory cache must remove its directory";
	}

	TEST_F(StreamSpoolCacheTests, BeginWrite_UnusableDirectory_FailsCleanly)
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		// A REGULAR FILE where the spool directory should be created: the
		// cache must report unusable rather than throw.
		const auto blocker = m_scratchDir->path() / "blocker";
		{
			std::ofstream ofs(blocker);
			ofs << "x";
		}
		ASSERT_TRUE(fs::is_regular_file(blocker));

		StreamSpoolCache cache(blocker / "spool", 1ull << 20);
		StreamSpoolCache::Writer writer;
		EXPECT_FALSE(cache.BeginWrite("design-a", 1, writer));
		StreamSpoolCache::Reader reader;
		EXPECT_FALSE(cache.TryOpenReader("design-a", 1, reader));
		EXPECT_EQ(cache.EntryCount(), std::size_t(0));
		EXPECT_EQ(cache.WarmOpens(), 0ull);
	}

	// ---- flush failure (ENOSPC-class, forced via RLIMIT_FSIZE) ----

#if defined(__linux__)
	TEST_F(StreamSpoolCacheTests, FlushFailure_UnderFileSizeLimit_CommitFailsFileDeleted)
	{
		// RAII restore of the SIGXFSZ disposition and RLIMIT_FSIZE soft limit;
		// runs on every path through the test body, ASSERT failures included.
		struct LimitGuard
		{
			struct rlimit previous{};
			struct sigaction previousAction{};
			bool armed = false;

			LimitGuard()
			{
				struct sigaction ignore{};
				ignore.sa_handler = SIG_IGN;
				// SIGXFSZ's default action terminates the process; it fires
				// when a write would push a file past RLIMIT_FSIZE. The spool
				// writer must see the I/O error instead.
				if (sigaction(SIGXFSZ, &ignore, &previousAction) != 0)
				{
					return;
				}
				if (getrlimit(RLIMIT_FSIZE, &previous) != 0)
				{
					sigaction(SIGXFSZ, &previousAction, nullptr);
					return;
				}
				struct rlimit limited = previous;
				limited.rlim_cur = 4096;
				if (setrlimit(RLIMIT_FSIZE, &limited) != 0)
				{
					sigaction(SIGXFSZ, &previousAction, nullptr);
					return;
				}
				armed = true;
			}

			~LimitGuard()
			{
				if (armed)
				{
					setrlimit(RLIMIT_FSIZE, &previous);
					sigaction(SIGXFSZ, &previousAction, nullptr);
				}
			}
		} guard;
		ASSERT_TRUE(guard.armed) << "could not install the file-size limit";

		// Scope of the limit: RLIMIT_FSIZE is per process, so for as long as
		// the guard lives every regular-file write is capped at 4096 bytes,
		// not only the spool's. The logger's file sink can therefore lose
		// lines silently in that window. Pipes are not subject to the limit,
		// so what the test prints still reaches ctest. Only diagnostics are
		// at risk: the assertions below compare return values and on-disk
		// state.

		auto cache = makeCache();

		// ~50 KB of framed records against a 4 KB file-size limit: the
		// buffered writes must hit the limit mid-fill.
		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite("design-a", 1, writer));
		unsigned appendsSucceeded = 0;
		bool sawFailure = false;
		for (int i = 0; i < 50; ++i)
		{
			const bool ok = writer.Append(makeFeaturesChunk(i, 60));
			if (ok)
			{
				++appendsSucceeded;
				EXPECT_FALSE(sawFailure) << "appends must keep failing after the first I/O error";
			}
			else
			{
				sawFailure = true;
			}
		}
		EXPECT_LT(appendsSucceeded, 50u)
			<< "the file-size limit must surface as an append failure before the fill completes";

		// Commit must refuse to publish a spool whose final bytes never
		// reached the disk, and the incomplete file must be deleted.
		EXPECT_FALSE(writer.Commit());
		EXPECT_EQ(cache.EntryCount(), std::size_t(0));
		EXPECT_EQ(cache.TotalSpoolBytes(), 0ull);
		EXPECT_TRUE(collectSpoolFiles(m_scratchDir->path()).empty())
			<< "the failed-commit spool file must be deleted, not published";
		StreamSpoolCache::Reader reader;
		EXPECT_FALSE(cache.TryOpenReader("design-a", 1, reader));
	}
#endif

	// ---- filesystem-hostile design names ----

	TEST_F(StreamSpoolCacheTests, HostileDesignName_RoundTripsThroughPrivateDirectory)
	{
		auto cache = makeCache();

		// The entry key is the RAW name; only the spool FILE name is
		// sanitized, so a design name with path/separator/glob characters must
		// round trip through the same raw key.
		const std::string hostileName = "we ird/na:me*?.tgz";
		const auto records = { makeHeaderChunk(0), makeFeaturesChunk(1, 1) };

		StreamSpoolCache::Writer writer;
		ASSERT_TRUE(cache.BeginWrite(hostileName, 5, writer));
		for (const auto& record : records)
		{
			ASSERT_TRUE(writer.Append(record));
		}
		ASSERT_TRUE(writer.Commit());

		// The spool file landed INSIDE the spool dir (sanitized to a flat name).
		const auto spoolFiles = collectSpoolFiles(m_scratchDir->path());
		ASSERT_EQ(spoolFiles.size(), std::size_t(1));
		EXPECT_EQ(spoolFiles[0].parent_path(), m_scratchDir->path());

		ASSERT_NO_FATAL_FAILURE((expectExactReplay(cache, hostileName, 5, { records.begin(), records.end() })));

		cache.Drop(hostileName);
		EXPECT_EQ(cache.EntryCount(), std::size_t(0));
		EXPECT_TRUE(collectSpoolFiles(m_scratchDir->path()).empty());
	}
}
