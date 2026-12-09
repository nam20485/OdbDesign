// ExceptionPropagationTests.cpp
//
// What a caller of the library sees when loading fails. Six file-model
// parsers (AttrListFile, ComponentsFile, EdaDataFile, FeaturesFile,
// MiscInfoFile, NetlistFile) and two places in DesignCache used to rethrow a
// COPY of the object they had caught (`throw e;` after
// `catch (std::exception& e)`). The copy is sliced to a bare std::exception
// whose what() is "std::exception": the type is lost, and so is every
// diagnostic the thrower wrote. They now rethrow the original (`throw;`).
//
// Every case drives a REAL design (the sample design with one file removed,
// packed as an archive) or the real cache, and asserts both the
// exception's type and the diagnostic in its message.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <string>
#include <system_error>
#include <typeinfo>

#include "Fixtures/FileArchiveLoadFixture.h"
#include "Fixtures/TestUtils.h"
#include <App/DesignCache.h>
#include <FileModel/Design/FileArchive.h>
#include <FileModel/invalid_odb_error.h>
#include <ArchiveExtractor.h>

using namespace Odb::Lib::App;
using namespace Odb::Lib::FileModel;
using namespace Odb::Lib::FileModel::Design;
using namespace Odb::Test::Fixtures;

namespace
{
	namespace fs = std::filesystem;

	// The path, relative to the design root, of one file each parser
	// requires. Taken from the sample design's layout.
	constexpr auto kLayerFeatures = "steps/step/layers/layer-1/features";
	constexpr auto kEdaData = "steps/step/eda/data";
	constexpr auto kNetlist = "steps/step/netlists/cadnet/netlist";

	// Is `p` `dir` itself or something below it? Compared one path component
	// at a time, so "a/b" is not below "a/bb" (a string prefix test would say
	// it is).
	bool isAtOrBelow(const fs::path& p, const fs::path& dir)
	{
		auto pIt = p.begin();
		const auto pEnd = p.end();
		for (auto dirIt = dir.begin(); dirIt != dir.end(); ++dirIt, ++pIt)
		{
			if (pIt == pEnd || *pIt != *dirIt)
			{
				return false;
			}
		}
		return true;
	}

	bool isBelow(const fs::path& p, const fs::path& dir)
	{
		return p != dir && isAtOrBelow(p, dir);
	}

	// Puts the process back into its working directory, whatever leaves the
	// scope
	struct RestoreCurrentPath
	{
		fs::path saved = fs::current_path();

		~RestoreCurrentPath()
		{
			std::error_code ec;
			fs::current_path(saved, ec);
		}
	};
}

namespace Odb::Test
{
	class ExceptionPropagationTests : public FileArchiveLoadFixture
	{
	protected:
		void SetUp() override
		{
			if (getTestDataDir().empty())
			{
				GTEST_SKIP() << "Test data directory not available (ODB_TEST_DATA_DIR not set)";
				return;
			}
			FileArchiveLoadFixture::SetUp();
		}

		// A real ODB++ design archive <name>.tgz in the fixture's scratch
		// directory: the sample design with `mutate` applied to its extracted
		// root. The archive path is returned through `archive` (void, because
		// a fatal assertion may only be used in a void function).
		void writeDesign(const std::string& name, const std::function<void(const fs::path& root)>& mutate,
			fs::path& archive)
		{
			::Utils::ArchiveExtractor extractor(getIsolatedDesignPath("sample_design.tgz").string());
			ASSERT_TRUE(extractor.Extract());
			const fs::path root = fs::path(extractor.GetExtractionDirectory()) / "sample_design";
			ASSERT_TRUE(fs::is_directory(root)) << root;

			mutate(root);

			std::string archiveOut;
			ASSERT_TRUE(::Utils::ArchiveExtractor::CompressDir(root.string(), m_scratchDir.string(), name, archiveOut));
			ASSERT_FALSE(archiveOut.empty());
			archive = fs::path(archiveOut);
			ASSERT_TRUE(fs::is_regular_file(archive)) << archive;
		}

		// Parses the archive through the library's own entry point and
		// asserts that it throws invalid_odb_error carrying `expectedText`.
		void expectInvalidOdbErrorNaming(const fs::path& archive, const std::string& expectedText)
		{
			try
			{
				FileArchive fileArchive(archive.string());
				fileArchive.ParseFileModel();
				FAIL() << "the damaged design parsed successfully";
			}
			catch (const invalid_odb_error& e)
			{
				EXPECT_NE(std::string(e.what()).find(expectedText), std::string::npos)
					<< "what(): " << e.what();
			}
			catch (const std::exception& e)
			{
				FAIL() << "expected invalid_odb_error, got " << typeid(e).name()
					<< " with what(): \"" << e.what() << "\"";
			}
		}
	};

	// ---- file-model parsers ------------------------------------------------

	TEST_F(ExceptionPropagationTests, ParseFileModel_LayerFeaturesFileMissing_ThrowsInvalidOdbErrorNamingTheFile)
	{
		fs::path archive;
		bool removed = false;
		ASSERT_NO_FATAL_FAILURE(writeDesign("zzt_no_features", [&removed](const fs::path& root)
		{
			removed = fs::remove(root / kLayerFeatures);
		}, archive));
		ASSERT_TRUE(removed) << "the features file was not there to remove: " << kLayerFeatures;
		ASSERT_NO_FATAL_FAILURE(expectInvalidOdbErrorNaming(archive, "features file does not exist"));
	}

	TEST_F(ExceptionPropagationTests, ParseFileModel_EdaDataFileMissing_ThrowsInvalidOdbErrorNamingTheFile)
	{
		fs::path archive;
		bool removed = false;
		ASSERT_NO_FATAL_FAILURE(writeDesign("zzt_no_edadata", [&removed](const fs::path& root)
		{
			removed = fs::remove(root / kEdaData);
		}, archive));
		ASSERT_TRUE(removed) << "eda/data was not there to remove: " << kEdaData;
		ASSERT_NO_FATAL_FAILURE(expectInvalidOdbErrorNaming(archive, "eda/data file does not exist"));
	}

	TEST_F(ExceptionPropagationTests, ParseFileModel_NetlistFileMissing_ThrowsInvalidOdbErrorNamingTheFile)
	{
		fs::path archive;
		bool removed = false;
		ASSERT_NO_FATAL_FAILURE(writeDesign("zzt_no_netlist", [&removed](const fs::path& root)
		{
			removed = fs::remove(root / kNetlist);
		}, archive));
		ASSERT_TRUE(removed) << "the netlist file was not there to remove: " << kNetlist;
		ASSERT_NO_FATAL_FAILURE(expectInvalidOdbErrorNaming(archive, "netlist file does not exist"));
	}

	// ---- DesignCache -------------------------------------------------------

	TEST_F(ExceptionPropagationTests, DesignCache_UncraftableDirectory_ThrowsFilesystemErrorNamingIt)
	{
		// a FILE where the cache directory's parent would have to be
		const auto blocker = m_scratchDir / "zzt_blocker";
		{
			std::ofstream out(blocker, std::ios::trunc);
			out << "x";
		}
		const auto impossible = blocker / "sub" / "dir";

		try
		{
			DesignCache cache(impossible.string());
			FAIL() << "constructing a cache on an uncreatable directory succeeded";
		}
		catch (const std::filesystem::filesystem_error& e)
		{
			// The standard library's own error, carried to the caller intact.
			// Its path is the directory asked for (libstdc++, MSVC) or the
			// first component of it that could not be created (libc++: here
			// <blocker>/sub): either way part of the directory asked for,
			// below the blocking file. Its message carries that path.
			const auto named = e.path1();
			EXPECT_TRUE(isBelow(named, blocker)) << "path1(): " << named;
			EXPECT_TRUE(isAtOrBelow(impossible, named)) << "path1(): " << named;
			EXPECT_NE(std::string(e.what()).find(named.string()), std::string::npos)
				<< "what(): " << e.what();
		}
		catch (const std::exception& e)
		{
			FAIL() << "expected std::filesystem::filesystem_error, got " << typeid(e).name()
				<< " with what(): \"" << e.what() << "\"";
		}
	}

	TEST_F(ExceptionPropagationTests, DesignCache_LoadAllFileArchivesStopOnError_CorruptArchive_ThrowsRuntimeErrorNamingTheDesign)
	{
		// A directory of its own. The cache walks a directory in the order the
		// file system lists it, which nothing specifies, and stops at the
		// FIRST archive that fails. The fixture's scratch directory holds
		// every test archive, damaged ones included.
		const auto designsDir = m_scratchDir / "zzt_designs";
		ASSERT_TRUE(fs::create_directory(designsDir)) << designsDir;

		// a .tgz by name only: extraction fails in the real loader
		const auto corrupt = designsDir / "zzt_corrupt.tgz";
		{
			std::ofstream out(corrupt, std::ios::binary | std::ios::trunc);
			out << "this is not a gzip archive, just text";
		}
		// what the assertions below rest on: nothing else is in there
		ASSERT_EQ(std::distance(fs::directory_iterator(designsDir), fs::directory_iterator{}), 1);

		DesignCache cache(designsDir.string());
		try
		{
			cache.loadAllFileArchives(/*stopOnError=*/true);
			FAIL() << "loading every file archive succeeded with a corrupt archive present";
		}
		catch (const std::runtime_error& e)
		{
			const std::string what(e.what());
			EXPECT_NE(what.find("zzt_corrupt"), std::string::npos) << "what(): " << what;
			EXPECT_NE(what.find("could not extract or parse archive"), std::string::npos) << "what(): " << what;
		}
		catch (const std::exception& e)
		{
			FAIL() << "expected std::runtime_error, got " << typeid(e).name()
				<< " with what(): \"" << e.what() << "\"";
		}
	}

	// A compressed member of a design that 7z refuses. The message a caller
	// receives names the failure. The working directory used to be in it too
	// ("cwd: [<path>]") and reached clients through error statuses, as the
	// directory's name; it is in the server log now.
	TEST_F(ExceptionPropagationTests, ArchiveExtractor_7zRefusesACompressedMember_MessageNamesNoDirectory)
	{
		auto temp = ::Odb::Test::Utils::TestUtils::createManagedTempDirectory("odbtest_7z_cwd");
		ASSERT_NE(temp, nullptr);
		RestoreCurrentPath restore;
		std::error_code ec;
		fs::current_path(temp->path(), ec);
		ASSERT_FALSE(ec) << ec.message();

		// the extension is what hands the member to 7z; the content is no
		// compressed file
		const auto member = temp->path() / "features.Z";
		{
			std::ofstream out(member, std::ios::binary | std::ios::trunc);
			out << "this is not a compressed file, just text";
		}

		bool refused = false;
		std::string what;
		try
		{
			::Utils::ArchiveExtractor extractor(member.string());
			extractor.Extract();
		}
		catch (const std::exception& e)
		{
			refused = true;
			what = e.what();
		}
		ASSERT_TRUE(refused) << "7z accepted a file that is no archive";
		// 7z ran and refused the file. Without the tool this test would hold
		// for the other message, and say nothing about this one.
		if (what.find("failed to start 7z process") != std::string::npos)
		{
			GTEST_SKIP() << "7z is not installed";
		}
		EXPECT_NE(what.find("7z command failed (exit code = "), std::string::npos) << what;
		// neither the path nor the name of the directory the process stands in
		EXPECT_EQ(what.find("cwd"), std::string::npos) << what;
		EXPECT_EQ(what.find(temp->path().filename().string()), std::string::npos) << what;
	}
}
