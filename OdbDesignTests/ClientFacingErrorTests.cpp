// ClientFacingErrorTests.cpp
//
// What a gRPC client is told when a design cannot be loaded. The status text
// is built by the service from the exception that escaped the loader
// (FormatExceptionForStatus, OdbDesignServer/Services/ExceptionStatus.h). The
// policy written there: the extracted-archive path is server layout and must
// not reach clients of a server that may run without authentication. These
// tests drive REAL designs through the production load path
// (DesignCache::FindArchivePath -> extraction -> the real parsers) and assert
// on the status an actual caller receives.
//
// The server's directory is known to the test (the fixture's scratch
// directory, which the cache extracts under), so "no server path" is an
// exact assertion and not a guess at what a path looks like.

#include <gtest/gtest.h>
#include <grpcpp/server_context.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <system_error>

#include "Fixtures/FileArchiveLoadFixture.h"
#include "Fixtures/TestUtils.h"
#include "OdbDesignServer/Services/OdbDesignServiceImpl.h"
#include "OdbDesignServer/Config/GrpcServiceConfig.h"
#include <ArchiveExtractor.h>
#include <design.pb.h>
#include <service.grpc.pb.h>

using namespace Odb::Lib::App;
using namespace Odb::Test::Fixtures;
using namespace Odb::Test::Utils;
using namespace OdbDesignServer::Services;
using namespace OdbDesignServer::Config;
using namespace Odb::Grpc;

namespace
{
	namespace fs = std::filesystem;

	// The text with every backslash turned into a slash. std::filesystem
	// writes the platform's own separator; an assertion is about every other
	// character.
	std::string withForwardSlashes(std::string text)
	{
		std::replace(text.begin(), text.end(), '\\', '/');
		return text;
	}
}

namespace Odb::Test
{
	class ClientFacingErrorTests : public FileArchiveLoadFixture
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

			m_sharedDesignCache = std::shared_ptr<DesignCache>(m_pDesignCache.release());
			m_config = GrpcServiceConfig::CreateDefault();
			m_service = std::make_unique<OdbDesignServiceImpl>(m_sharedDesignCache, m_config);
		}

		void TearDown() override
		{
			m_service.reset();
			m_config.reset();
			m_sharedDesignCache.reset();
			FileArchiveLoadFixture::TearDown();
		}

		// A real ODB++ design archive named <name>.tgz in `directory` (the
		// cache's directory unless given): the sample design with the relative
		// file `removed` deleted.
		void writeDesignWithout(const std::string& name, const fs::path& removed, const fs::path& directory = {})
		{
			::Utils::ArchiveExtractor extractor(getIsolatedDesignPath("sample_design.tgz").string());
			ASSERT_TRUE(extractor.Extract());
			const fs::path root = fs::path(extractor.GetExtractionDirectory()) / "sample_design";
			ASSERT_TRUE(fs::is_directory(root)) << root;
			ASSERT_TRUE(fs::remove(root / removed)) << "fixture file not found: " << (root / removed);

			std::string archiveOut;
			ASSERT_TRUE(::Utils::ArchiveExtractor::CompressDir(root.string(),
				(directory.empty() ? m_scratchDir : directory).string(), name, archiveOut));
			ASSERT_FALSE(archiveOut.empty());
			ASSERT_TRUE(fs::is_regular_file(fs::path(archiveOut))) << archiveOut;
		}

		grpc::Status callGetDesign(const std::string& designName,
			Odb::Lib::Protobuf::ProductModel::Design* response)
		{
			grpc::ServerContext ctx;
			GetDesignRequest req;
			req.set_design_name(designName);
			return m_service->GetDesign(&ctx, &req, response);
		}

		grpc::Status callGetLayerSymbols(const std::string& designName, GetLayerSymbolsResponse* response)
		{
			grpc::ServerContext ctx;
			GetLayerSymbolsRequest req;
			req.set_design_name(designName);
			req.set_step_name("step");
			req.set_layer_name("layer-1");
			return m_service->GetLayerSymbols(&ctx, &req, response);
		}

		// The policy, in its two halves: the diagnosis (identified by
		// `requiredText`) reaches the client, the server's directory tree does
		// not.
		void expectStatusNamesTheFileWithoutItsServerPath(const grpc::Status& status,
			const std::string& requiredText)
		{
			ASSERT_EQ(status.error_code(), grpc::StatusCode::INTERNAL)
				<< "status: " << status.error_message();
			EXPECT_NE(status.error_message().find(requiredText), std::string::npos)
				<< "status: " << status.error_message();
			EXPECT_EQ(status.error_message().find(m_scratchDir.string()), std::string::npos)
				<< "the status carries the server's cache directory: " << status.error_message();
			// Its own name alone counts as well: that is what is left of it
			// when a design's name cuts a bracketed path short.
			EXPECT_EQ(status.error_message().find(m_scratchDir.filename().string()), std::string::npos)
				<< "the status carries the cache directory's name: " << status.error_message();
		}

		std::shared_ptr<DesignCache> m_sharedDesignCache;
		std::shared_ptr<GrpcServiceConfig> m_config;
		std::unique_ptr<OdbDesignServiceImpl> m_service;
	};

	// misc/info absent: MiscInfoFile throws invalid_odb_error("misc/info file
	// does not exist: [<extracted archive>/misc/info]").
	TEST_F(ClientFacingErrorTests, GetDesign_DesignMissingMiscInfo_StatusNamesTheFileWithoutItsServerPath)
	{
		ASSERT_NO_FATAL_FAILURE(writeDesignWithout("zzt_no_misc_info", "misc/info"));

		Odb::Lib::Protobuf::ProductModel::Design response;
		const auto status = callGetDesign("zzt_no_misc_info", &response);

		constexpr auto kExpected = "Internal server error: misc/info file does not exist: [info]";
		ASSERT_NO_FATAL_FAILURE(expectStatusNamesTheFileWithoutItsServerPath(status, kExpected));
		EXPECT_EQ(status.error_message(), kExpected);
	}

	// A design's name is chosen by whoever uploaded it (uploads accept '[' and
	// ']'), and the name is a directory of its extracted path. A ']' in the
	// name would end the bracketed path early for the redaction alone, which
	// leaves the cache directory's own name in the status and the rest of the
	// path as free text. The service cuts its directory out of the text first,
	// by knowing it. What is left of the path is the client's own: the name
	// and the archive's contents.
	TEST_F(ClientFacingErrorTests, GetDesign_DesignNameContainsABracket_StatusCarriesNoServerDirectory)
	{
		for (const auto* const name : {"]x", "a]b", "]b[c"})
		{
			SCOPED_TRACE("design name: \"" + std::string(name) + "\"");
			ASSERT_NO_FATAL_FAILURE(writeDesignWithout(name, "misc/info"));

			Odb::Lib::Protobuf::ProductModel::Design response;
			const auto status = callGetDesign(name, &response);

			// After the designs directory is cut out, the bracket rule still
			// reads what is left of the path. It ends a token at the ']' of the
			// name, so the name's second half and the archive's contents
			// follow outside it — the client's own text, every character.
			std::string remainder;
			if (std::string(name) == "]x")
			{
				remainder = "[/]x/sample_design/misc/info]";
			}
			else if (std::string(name) == "a]b")
			{
				remainder = "[a]b/sample_design/misc/info]";
			}
			else
			{
				ASSERT_EQ(std::string(name), "]b[c") << "no expectation written for this name";
				remainder = "[/]b[info]";
			}
			ASSERT_NO_FATAL_FAILURE(expectStatusNamesTheFileWithoutItsServerPath(status,
				"misc/info file does not exist: ["));
			// exactly this text and nothing else
			EXPECT_EQ(withForwardSlashes(status.error_message()),
				"Internal server error: misc/info file does not exist: " + remainder);
		}
	}

	// The default designs directory is a relative one-word directory
	// ("designs"), and a design is named in a status verbatim. Cutting that
	// one word out of the text wherever it stands would report a design whose
	// name ends in it with the end missing.
	TEST_F(ClientFacingErrorTests, GetDesign_RelativeDesignsDirectory_DesignNameEndingInItsNameIsNamedInFull)
	{
		// one word, relative to the test's working directory, and unique: the
		// default "designs" itself may already exist there
		const auto directoryName = "zzt_" + m_scratchDir.filename().string();
		const auto designName = "x" + directoryName;
		const fs::path designsDir = directoryName;
		ASSERT_TRUE(fs::create_directory(designsDir)) << designsDir << " already exists in " << fs::current_path();
		struct RemoveOnExit
		{
			fs::path path;
			~RemoveOnExit() { std::error_code ec; fs::remove_all(path, ec); }
		} cleanup{designsDir};

		// a .tgz by name only: extraction fails in the real loader
		const auto writeCorruptArchive = [&designsDir](const std::string& name)
		{
			std::ofstream out(designsDir / (name + ".tgz"), std::ios::binary | std::ios::trunc);
			out << "this is not a gzip archive, just text";
		};
		writeCorruptArchive(designName);
		// and one whose name is the directory's own
		const auto designNamedAsTheDirectory = directoryName;
		writeCorruptArchive(designNamedAsTheDirectory);

		// this test's own cache and service, on the relative directory
		auto cache = std::make_shared<DesignCache>(designsDir.string());
		auto service = std::make_unique<OdbDesignServiceImpl>(cache, GrpcServiceConfig::CreateDefault());

		// the loader's own wording, with each design named in full
		for (const auto& name : {designName, designNamedAsTheDirectory})
		{
			SCOPED_TRACE("design name: \"" + name + "\"");
			grpc::ServerContext ctx;
			GetDesignRequest req;
			req.set_design_name(name);
			Odb::Lib::Protobuf::ProductModel::Design response;
			const auto status = service->GetDesign(&ctx, &req, &response);
			EXPECT_EQ(status.error_message(),
				"Internal server error: Failed to load design \"" + name + "\": could not extract or parse archive");
		}

		service.reset();
		cache.reset();
	}

	// The cache's directory can be changed while the service lives
	// (DesignCache::setDirectory). The cut must follow the directory in use
	// when the status is built, not one remembered from an earlier failure.
	TEST_F(ClientFacingErrorTests, GetDesign_DesignsDirectoryChangedAtRuntime_StatusCutsTheCurrentOne)
	{
		// one failure on the fixture's directory first
		ASSERT_NO_FATAL_FAILURE(writeDesignWithout("zzt_first", "misc/info"));
		Odb::Lib::Protobuf::ProductModel::Design response;
		ASSERT_EQ(callGetDesign("zzt_first", &response).error_code(), grpc::StatusCode::INTERNAL);

		// a directory that does not lie under the first one. Both compared
		// with their links resolved: the fixture's directory is written that
		// way, a managed temporary one is not (macOS: /var and /private/var)
		const auto firstDirectory = fs::weakly_canonical(m_scratchDir);
		auto moved = TestUtils::createManagedTempDirectory("odbtest_moved");
		ASSERT_NE(moved, nullptr);
		const auto movedDirectory = fs::weakly_canonical(moved->path());
		// the way from the first directory to the new one starts with ".."
		ASSERT_EQ(movedDirectory.lexically_relative(firstDirectory).string().rfind("..", 0), 0)
			<< movedDirectory << " lies under " << firstDirectory;
		ASSERT_NO_FATAL_FAILURE(writeDesignWithout("]x", "misc/info", moved->path()));
		m_sharedDesignCache->setDirectory(moved->path().string());

		const auto status = callGetDesign("]x", &response);

		EXPECT_EQ(withForwardSlashes(status.error_message()),
			"Internal server error: misc/info file does not exist: [/]x/sample_design/misc/info]");
		EXPECT_EQ(status.error_message().find(moved->path().filename().string()), std::string::npos)
			<< "the status carries the current directory's name: " << status.error_message();
	}

	// The same design through the handler that used to forward e.what()
	// verbatim instead of going through the formatter.
	TEST_F(ClientFacingErrorTests, GetLayerSymbols_DesignMissingMiscInfo_StatusNamesTheFileWithoutItsServerPath)
	{
		ASSERT_NO_FATAL_FAILURE(writeDesignWithout("zzt_no_misc_info", "misc/info"));

		GetLayerSymbolsResponse response;
		const auto status = callGetLayerSymbols("zzt_no_misc_info", &response);

		constexpr auto kExpected = "Internal server error: misc/info file does not exist: [info]";
		ASSERT_NO_FATAL_FAILURE(expectStatusNamesTheFileWithoutItsServerPath(status, kExpected));
		EXPECT_EQ(status.error_message(), kExpected);
	}

	// A layer's features file absent. FeaturesFile has no invalid_odb_error
	// handler of its own, so the exception leaves through its std::exception
	// handler — which used to rethrow a copy sliced to a bare std::exception,
	// and the client was told nothing but "std::exception".
	TEST_F(ClientFacingErrorTests, GetDesign_DesignMissingFeaturesFile_StatusNamesTheFileWithoutItsServerPath)
	{
		ASSERT_NO_FATAL_FAILURE(writeDesignWithout("zzt_no_features", "steps/step/layers/layer-1/features"));

		Odb::Lib::Protobuf::ProductModel::Design response;
		const auto status = callGetDesign("zzt_no_features", &response);

		// The parser's message does not say which layer (it prints the empty
		// result of the file lookup), so only the diagnosis is asserted here.
		ASSERT_NO_FATAL_FAILURE(expectStatusNamesTheFileWithoutItsServerPath(status,
			"Internal server error: features file does not exist"));
	}
}
