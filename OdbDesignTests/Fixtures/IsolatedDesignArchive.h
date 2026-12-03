#pragma once

// Declaration-only, and it must stay that way: this header includes nothing but
// standard headers, because ParserOnlyHeaderTests.cpp includes it from a
// translation unit whose whole point is to include nothing but the parser's
// public headers. Never add a project include here.

#include <filesystem>
#include <memory>
#include <string>

namespace Odb::Test::Fixtures
{
	// RAII copy of ONE design archive from ODB_TEST_DATA_DIR, in a fresh scratch
	// directory that is removed on destruction (extracted tree included).
	//
	// FileArchive extraction writes next to the archive (<archive dir>/<stem>/) and
	// overwrites in place, so a test that parses an archive straight out of the
	// shared test-data directory re-extracts files that another test process may be
	// reading at that moment (ctest -j, or any concurrent session sharing
	// ODB_TEST_DATA_DIR), and the reader fails with "Parse error". Fixtures get this
	// isolation from FileArchiveLoadFixture::getIsolatedDesignPath(); a plain TEST()
	// that parses a real design uses this class: parse the copy, never the original.
	class IsolatedDesignArchive
	{
	public:
		// Copies ODB_TEST_DATA_DIR/filename into a new scratch directory. Returns
		// nullptr when ODB_TEST_DATA_DIR is unset or holds no such file, so the
		// caller can GTEST_SKIP(). Throws std::runtime_error when the file cannot be
		// inspected (any stat error other than "no such file") or copied: a broken
		// environment must be loud, not a silent skip.
		static std::unique_ptr<IsolatedDesignArchive> TryCopy(const std::string& filename);

		IsolatedDesignArchive(const IsolatedDesignArchive&) = delete;
		IsolatedDesignArchive& operator=(const IsolatedDesignArchive&) = delete;

		~IsolatedDesignArchive();

		// Path of the copy: what FileArchive should be given.
		const std::filesystem::path& path() const;

	private:
		IsolatedDesignArchive(std::filesystem::path scratchDir, std::filesystem::path archivePath);

		std::filesystem::path m_scratchDir;
		std::filesystem::path m_archivePath;
	};
}
