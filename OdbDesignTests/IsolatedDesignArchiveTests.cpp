// Behaviour tests for the test harness itself: IsolatedDesignArchive
// (Fixtures/IsolatedDesignArchive.h), the isolated-copy helper that keeps
// real-design tests from writing into the shared ODB_TEST_DATA_DIR.
//
// The helper's contract, pinned here on real file-system behaviour:
//   - ODB_TEST_DATA_DIR unset       -> nullptr (the caller skips)
//   - archive not present           -> nullptr (the caller skips); nothing is
//                                      written into the data directory
//   - archive present               -> a byte-identical copy in a fresh
//                                      directory OUTSIDE the data directory,
//                                      removed with that directory when the
//                                      handle leaves scope; the original is
//                                      untouched
//   - archive cannot be inspected   -> std::runtime_error, never a skip
//
// Every test sets ODB_TEST_DATA_DIR itself through a scoped environment
// variable, so none of them needs the real test data to be present.

#include "Fixtures/IsolatedDesignArchive.h"
#include "Fixtures/TestUtils.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>

namespace
{
	// Sets ODB_TEST_DATA_DIR for the current process and restores it (set or
	// unset, as it was) when it leaves scope. Same shape as the UTC-zone guard
	// in MiscInfoFileTests.
	class ScopedTestDataDir
	{
	public:
		struct UnsetTag
		{
		};

		explicit ScopedTestDataDir(const std::string& value)
			: m_previous(), m_hadPrevious(previous(m_previous))
		{
			set(value);
		}

		explicit ScopedTestDataDir(UnsetTag)
			: m_previous(), m_hadPrevious(previous(m_previous))
		{
			remove();
		}

		~ScopedTestDataDir()
		{
			if (m_hadPrevious)
			{
				set(m_previous);
			}
			else
			{
				remove();
			}
		}

		ScopedTestDataDir(const ScopedTestDataDir&) = delete;
		ScopedTestDataDir& operator=(const ScopedTestDataDir&) = delete;

	private:
		static bool previous(std::string& out)
		{
			const char* value = std::getenv("ODB_TEST_DATA_DIR");
			if (value == nullptr)
			{
				return false;
			}
			out = value;
			return true;
		}

		static void set(const std::string& value)
		{
#if defined(_WIN32)
			_putenv_s("ODB_TEST_DATA_DIR", value.c_str());
#else
			setenv("ODB_TEST_DATA_DIR", value.c_str(), /*overwrite=*/1);
#endif
		}

		static void remove()
		{
#if defined(_WIN32)
			// an empty value removes the variable
			_putenv_s("ODB_TEST_DATA_DIR", "");
#else
			unsetenv("ODB_TEST_DATA_DIR");
#endif
		}

		// Declaration order matters: members are initialised in this order, and
		// the constructors initialise m_hadPrevious FROM m_previous.
		std::string m_previous;
		bool m_hadPrevious = false;
	};

	using Odb::Test::Fixtures::IsolatedDesignArchive;
	using Odb::Test::Utils::TestUtils;

	constexpr const char* kArchiveName = "design.tgz";

	// The helper never opens the archive, so any bytes will do; what matters is
	// that the copy is byte-identical to them.
	const std::string kArchiveBytes = "not a real archive - only these bytes matter\n";

	std::unique_ptr<TestUtils::TempResource> makeDataDir()
	{
		return TestUtils::createManagedTempDirectory("isolated_archive_tests");
	}

	void writeBytes(const std::filesystem::path& file, const std::string& bytes)
	{
		std::ofstream out(file, std::ios::binary | std::ios::trunc);
		ASSERT_TRUE(out.is_open()) << file;
		out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		out.flush();
		ASSERT_TRUE(out.good()) << "write failed for " << file;
	}

	std::string readBytes(const std::filesystem::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	}

	std::set<std::string> entryNames(const std::filesystem::path& dir)
	{
		std::set<std::string> names;
		for (const auto& entry : std::filesystem::directory_iterator(dir))
		{
			names.insert(entry.path().filename().string());
		}
		return names;
	}
}

TEST(IsolatedDesignArchiveTests, DataDirUnset_ReturnsNullptr)
{
	ScopedTestDataDir unset((ScopedTestDataDir::UnsetTag()));

	EXPECT_EQ(IsolatedDesignArchive::TryCopy(kArchiveName), nullptr);
}

TEST(IsolatedDesignArchiveTests, ArchiveAbsent_ReturnsNullptr_AndLeavesTheDataDirectoryUntouched)
{
	auto dataDir = makeDataDir();
	ScopedTestDataDir scoped(dataDir->path().string());

	EXPECT_EQ(IsolatedDesignArchive::TryCopy(kArchiveName), nullptr);
	EXPECT_TRUE(std::filesystem::is_empty(dataDir->path()))
		<< "nothing may be written into the data directory";
}

TEST(IsolatedDesignArchiveTests, ArchivePresent_CopiesBytesOutsideDataDir_AndCleansUpOnDestruction)
{
	auto dataDir = makeDataDir();
	const auto source = dataDir->path() / kArchiveName;
	writeBytes(source, kArchiveBytes);
	ScopedTestDataDir scoped(dataDir->path().string());

	std::filesystem::path copyPath;
	std::filesystem::path scratchDir;
	{
		auto pCopy = IsolatedDesignArchive::TryCopy(kArchiveName);
		ASSERT_NE(pCopy, nullptr);

		copyPath = pCopy->path();
		scratchDir = copyPath.parent_path();

		EXPECT_EQ(copyPath.filename(), kArchiveName);
		ASSERT_TRUE(std::filesystem::is_regular_file(copyPath));

		// Isolation: the copy lives in a directory of its own, OUTSIDE the data
		// directory tree. A scratch directory nested inside the data directory
		// would put extraction (7z -aoa, next to the copy) right back into the
		// shared directory, so "not the data directory itself" is not enough.
		ASSERT_TRUE(std::filesystem::exists(scratchDir));
		std::error_code relativeEc;
		const auto relative = std::filesystem::relative(scratchDir, dataDir->path(), relativeEc);
		if (!relativeEc)
		{
			// Outside the tree means the path from the data directory to the
			// scratch directory starts with "..". (An error means there is no
			// common root at all, e.g. another drive on Windows: outside too.)
			EXPECT_TRUE(relative.string().rfind("..", 0) == 0)
				<< "scratch directory is inside the data directory: " << scratchDir;
		}
		EXPECT_EQ(entryNames(dataDir->path()), (std::set<std::string>{ kArchiveName }))
			<< "the data directory must still hold exactly the archive";
		EXPECT_TRUE(TestUtils::areFilesEqual(copyPath, source))
			<< "the copy must be byte-identical to the archive";
	}

	// The handle's destructor removes the scratch directory with the copy in it.
	EXPECT_FALSE(std::filesystem::exists(scratchDir)) << "scratch directory survived the handle";
	EXPECT_EQ(readBytes(source), kArchiveBytes) << "the original must be untouched";
}

TEST(IsolatedDesignArchiveTests, TwoCopiesOfTheSameArchive_NeverShareAScratchDirectory)
{
	auto dataDir = makeDataDir();
	writeBytes(dataDir->path() / kArchiveName, kArchiveBytes);
	ScopedTestDataDir scoped(dataDir->path().string());

	// Two tests holding the same archive at once must not write into one
	// directory: one shared directory is exactly the race the helper fixes.
	auto pFirst = IsolatedDesignArchive::TryCopy(kArchiveName);
	auto pSecond = IsolatedDesignArchive::TryCopy(kArchiveName);
	ASSERT_NE(pFirst, nullptr);
	ASSERT_NE(pSecond, nullptr);

	EXPECT_NE(pFirst->path().parent_path(), pSecond->path().parent_path());
	EXPECT_EQ(readBytes(pSecond->path()), kArchiveBytes);
	EXPECT_EQ(entryNames(dataDir->path()), (std::set<std::string>{ kArchiveName }))
		<< "the data directory must still hold exactly the archive";
}

#if !defined(_WIN32)
// POSIX only: on Windows a path through a regular file is reported as
// "no such file or directory", i.e. as an absent archive, which is the skip
// branch. On POSIX it is ENOTDIR, neither unset nor absent.
TEST(IsolatedDesignArchiveTests, ArchiveCannotBeInspected_ThrowsInsteadOfSkipping)
{
	auto dir = makeDataDir();
	const auto notADirectory = dir->path() / "not_a_directory";
	writeBytes(notADirectory, "x");
	ScopedTestDataDir scoped(notADirectory.string());

	// A broken environment must be loud: a stat failure is not "archive absent".
	EXPECT_THROW(IsolatedDesignArchive::TryCopy(kArchiveName), std::runtime_error);
}
#endif
