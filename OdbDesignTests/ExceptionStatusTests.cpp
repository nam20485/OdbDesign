// ExceptionStatusTests.cpp
//
// What a gRPC handler may rely on while it turns a caught exception into an
// error status (OdbDesignServer/Services/ExceptionStatus.h). The formatting
// runs inside the handler's catch block, and gRPC's synchronous server
// terminates the process on an exception that leaves a handler: the status
// text must be produced in every case, also when preparing it fails.

#include <gtest/gtest.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>

#include "Fixtures/TestUtils.h"
#include "Logger.h"
#include "OdbDesignServer/Services/ExceptionStatus.h"
#include <App/DesignCache.h>
#include <FileModel/parse_error.h>
#include <str_utils.h>

using namespace OdbDesignServer::Services;

namespace
{
	namespace fs = std::filesystem;

	// std::filesystem writes the platform's own separator; an assertion is
	// about every other character.
	std::string withForwardSlashes(std::string text)
	{
		std::replace(text.begin(), text.end(), '\\', '/');
		return text;
	}

	// Puts the process back into its working directory, whatever leaves the
	// scope
	struct RestoreCurrentPath
	{
		std::filesystem::path saved = std::filesystem::current_path();

		~RestoreCurrentPath()
		{
			std::error_code ec;
			std::filesystem::current_path(saved, ec);
		}
	};

	// The logger's file sink writes to a relative name, so a test that reads
	// the log stands in a directory of its own. The logger is a singleton;
	// what is changed here is put back.
	struct LoggerSession
	{
		LoggerSession()
			: logger(Utils::Logger::instance())
			, outputTypes(logger->outputTypes())
		{
			logger->outputTypes(Utils::Logger::OutputTypes::File);
			logger->start();
		}

		~LoggerSession()
		{
			// returns once everything queued before has reached the file
			logger->stop();
			logger->outputTypes(outputTypes);
		}

		Utils::Logger* logger;
		int outputTypes;
	};

	std::string readTextFile(const fs::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
	}

	// Details that fail while they are prepared. The failure they stand for
	// is produced on Windows only, by the test at the end of this file:
	// std::filesystem writes a path as text in the system's code page and
	// fails on a character it has no mapping for there; Linux and macOS
	// convert. So it is raised here where the formatter meets it: in the
	// detail it asked for.
	std::string DetailThatThrowsAStdException()
	{
		throw std::runtime_error("the text could not be prepared");
	}

	std::string DetailThatThrowsSomethingElse()
	{
		throw 1;
	}
}

TEST(ExceptionStatusTests, DetailOrFallback_DetailAnswers_ReturnsItsText)
{
	EXPECT_EQ(DetailOrFallback([] { return std::string("the detail"); }, "fallback"), "the detail");
}

TEST(ExceptionStatusTests, DetailOrFallback_DetailThrowsAStdException_ReturnsTheFallback)
{
	std::string text;
	ASSERT_NO_THROW(text = DetailOrFallback(DetailThatThrowsAStdException, "fallback"));
	EXPECT_EQ(text, "fallback");
}

TEST(ExceptionStatusTests, DetailOrFallback_DetailThrowsSomethingElse_ReturnsTheFallback)
{
	std::string text;
	ASSERT_NO_THROW(text = DetailOrFallback(DetailThatThrowsSomethingElse, "fallback"));
	EXPECT_EQ(text, "fallback");
}

// The fallback sends the reader to the server log, so the failure has to be
// found there, and as what it is: logging is the behavior under test here.
TEST(ExceptionStatusTests, DetailOrFallback_ADetailThatThrows_TheFailureReachesTheServerLog)
{
	auto temp = Odb::Test::Utils::TestUtils::createManagedTempDirectory("odbtest_status_log");
	ASSERT_NE(temp, nullptr);
	RestoreCurrentPath restore;
	std::error_code ec;
	fs::current_path(temp->path(), ec);
	ASSERT_FALSE(ec) << ec.message();
	{
		LoggerSession session;
		ASSERT_NO_THROW(DetailOrFallback(DetailThatThrowsAStdException, "fallback"));
		ASSERT_NO_THROW(DetailOrFallback(DetailThatThrowsSomethingElse, "fallback"));
	}

	const auto log = readTextFile("log.txt");

	// the exception, with the message it carries
	EXPECT_NE(log.find("\"the text could not be prepared\""), std::string::npos) << log;
	// what is no std::exception is said to be none, once
	const std::string notAStdException = "an exception that is not a std::exception escaped the formatting of an error status";
	const auto said = log.find(notAStdException);
	ASSERT_NE(said, std::string::npos) << log;
	EXPECT_EQ(log.find(notAStdException, said + 1), std::string::npos) << log;
}

// Not a parse error: the text is the thrower's, with the server's directory
// cut out and the rest reduced by the bracket rule. The cache is a real one
// on a real directory.
TEST(ExceptionStatusTests, FormatExceptionForStatus_NotAParseError_PathUnderTheDesignsDirectory_IsCutBackToTheDesignsOwn)
{
	auto temp = Odb::Test::Utils::TestUtils::createManagedTempDirectory("odbtest_status");
	ASSERT_NE(temp, nullptr);
	auto cache = std::make_shared<Odb::Lib::App::DesignCache>(temp->path().string());

	// a design named "]x": its ']' would end the bracketed path early
	const std::runtime_error error("misc/info file does not exist: ["
		+ (temp->path() / "]x" / "sample_design" / "misc" / "info").string() + "]");

	std::string detail;
	ASSERT_NO_THROW(detail = FormatExceptionForStatus(error, cache));

	// the design's own name and the archive's contents, nothing of the server's
	EXPECT_EQ(withForwardSlashes(detail), "misc/info file does not exist: [/]x/sample_design/misc/info]");
	EXPECT_EQ(detail.find(temp->path().filename().string()), std::string::npos) << detail;
}

// Without a cache no directory is known; the text is still produced.
TEST(ExceptionStatusTests, FormatExceptionForStatus_NotAParseError_NoCache_ProducesText)
{
	const std::runtime_error error("cannot open [designs/x/misc/info]");
	std::string detail;
	ASSERT_NO_THROW(detail = FormatExceptionForStatus(error, nullptr));
	EXPECT_EQ(detail, "cannot open [info]");
}

// A parse error: the data file by its base name, the record and the token,
// and the throw site by its file's name — never a path.
TEST(ExceptionStatusTests, FormatExceptionForStatus_ParseError_NamesTheDataFileAndTheThrowSiteByTheirBaseNames)
{
	const Odb::Lib::FileModel::parse_error error(
		fs::path("/srv/designs") / "]x" / "sample_design" / "steps" / "step" / "layers" / "layer-1" / "features",
		"S 0 0 0", "$0", 7, 4242, "/home/build/OdbDesignLib/FileModel/Design/FeaturesFile.cpp");

	std::string detail;
	ASSERT_NO_THROW(detail = FormatExceptionForStatus(error, nullptr));

	EXPECT_EQ(detail, "Parse error: features:7 record [S 0 0 0] token [$0] (thrown at FeaturesFile.cpp:4242)");
	// the directories in front of both files are not in the text
	for (const auto* const serverPart : { "/srv", "designs", "]x", "sample_design", "/home", "OdbDesignLib" })
	{
		EXPECT_EQ(detail.find(serverPart), std::string::npos) << serverPart << " in: " << detail;
	}
}

#if defined(_WIN32)
// Windows only: std::filesystem writes a path as text in the system's code
// page and fails on a character it has no mapping for. The directory is
// relative here, as it is for a server started with a relative one, so it is
// the working directory that carries the character. The cache is built on
// the directory all the same; preparing the status is where the failure
// comes, and the status is produced regardless.
TEST(ExceptionStatusTests, FormatExceptionForStatus_DirectoryNotWritableAsText_AnswersWithFixedDetail)
{
	auto temp = Odb::Test::Utils::TestUtils::createManagedTempDirectory("odbtest_status");
	ASSERT_NE(temp, nullptr);
	// a character that the code pages of Western Windows systems do not map
	// (U+4E2D)
	const auto odd = temp->path() / fs::path(L"odd\u4E2Dname");
	std::error_code ec;
	fs::create_directory(odd, ec);
	ASSERT_FALSE(ec) << ec.message();
	RestoreCurrentPath restore;
	fs::current_path(odd, ec);
	ASSERT_FALSE(ec) << ec.message();

	// The failure cannot be produced on every Windows system: with the UTF-8
	// code page every character maps
	bool notWritable = false;
	try
	{
		Utils::path_root_spellings("designs");
	}
	catch (const std::exception&)
	{
		notWritable = true;
	}
	if (!notWritable)
	{
		GTEST_SKIP() << "the working directory is written as text on this system";
	}

	std::shared_ptr<Odb::Lib::App::DesignCache> cache;
	ASSERT_NO_THROW(cache = std::make_shared<Odb::Lib::App::DesignCache>("designs"));

	std::string detail;
	ASSERT_NO_THROW(detail = FormatExceptionForStatus(
		std::runtime_error("cannot open [designs/x/misc/info]"), cache));
	EXPECT_EQ(detail, "details could not be prepared; see the server log");
}
#endif
