// ExceptionStatusTests.cpp
//
// What a gRPC handler may rely on while it turns a caught exception into an
// error status (OdbDesignServer/Services/ExceptionStatus.h). The formatting
// runs inside the handler's catch block, and gRPC's synchronous server
// terminates the process on an exception that leaves a handler: the status
// text must be produced in every case, also when preparing it fails. The
// status says less than the exception (the server's directory is cut out of
// it), so the exception is logged where the status is built: the tests at the
// end read the server log for it.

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
			// What earlier tests queued while the logger's loop was stopped
			// is still waiting to be written, and a session that starts the
			// loop writes it into its own file: starting the loop empties
			// nothing. Under ctest each test has a process of its own; in a
			// debugger or with a filter they share one. The queue is emptied
			// first, with nothing attached to write to (a stop flushes what
			// was queued before it).
			logger->outputTypes(0);
			logger->start();
			logger->stop();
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

	// How often `part` occurs in `text`
	std::size_t occurrences(const std::string& text, const std::string& part)
	{
		std::size_t count = 0;
		for (auto at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size()))
		{
			++count;
		}
		return count;
	}

	// The logger's file sink, in a directory of the test's own. What the code
	// under test logs is read back with readLog() when the test asks for it:
	// logging is the behavior under test in these, and the file is what the
	// server's operator reads. The directory is removed after the process
	// stands in its former working directory again (members are destroyed in
	// reverse order).
	class ExceptionStatusLogFixture : public testing::Test
	{
	protected:
		void SetUp() override
		{
			m_temp = Odb::Test::Utils::TestUtils::createManagedTempDirectory("odbtest_status_log");
			ASSERT_NE(m_temp, nullptr);
			m_restore = std::make_unique<RestoreCurrentPath>();
			std::error_code ec;
			fs::current_path(m_temp->path(), ec);
			ASSERT_FALSE(ec) << ec.message();
			m_session = std::make_unique<LoggerSession>();
		}

		// Ends the session, which returns once everything queued has reached
		// the file, and returns what was logged in it.
		const std::string& readLog()
		{
			if (m_session)
			{
				m_session.reset();
				m_log = readTextFile("log.txt");
			}
			return m_log;
		}

		std::unique_ptr<Odb::Test::Utils::TestUtils::TempResource> m_temp;
		std::unique_ptr<RestoreCurrentPath> m_restore;
		std::unique_ptr<LoggerSession> m_session;
		std::string m_log;
	};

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

// What an earlier test queued while the logger's loop was stopped must not
// be written into a later test's log. ctest gives each test a process of its
// own; a filter or a debugger does not, and the log tests below share one
// then. Without the queue being emptied first, this fails in that shape.
TEST(ExceptionStatusTests, LoggerSession_RecordsQueuedEarlier_DoNotReachTheSessionsLog)
{
	logerror("queued before the session");
	auto temp = Odb::Test::Utils::TestUtils::createManagedTempDirectory("odbtest_status_log");
	ASSERT_NE(temp, nullptr);
	RestoreCurrentPath restore;
	std::error_code ec;
	fs::current_path(temp->path(), ec);
	ASSERT_FALSE(ec) << ec.message();
	{
		LoggerSession session;
		logerror("written in the session");
	}

	const auto log = readTextFile("log.txt");

	EXPECT_NE(log.find("written in the session"), std::string::npos) << log;
	EXPECT_EQ(log.find("queued before the session"), std::string::npos) << log;
}

// The status carries the text with the server's directory cut out of it. The
// exception as it was thrown is for the server log, and is written there
// where the status is built — by whoever throws it or not: FileArchive's
// check of a design's misc directory throws with the path and logs nothing.
// The cache is a real one on the test's directory, as in the status tests.
TEST_F(ExceptionStatusLogFixture, NotAParseError_TheLogHoldsTheMessageWithTheServersPath_TheStatusDoesNot)
{
	auto cache = std::make_shared<Odb::Lib::App::DesignCache>(m_temp->path().string());
	const std::runtime_error error("misc directory does not exist: ["
		+ (m_temp->path() / "]x" / "sample_design" / "misc").string() + "]");

	std::string status;
	ASSERT_NO_THROW(status = FormatExceptionForStatus(error, cache));

	// the status: the directory's last name, and the client's own text
	EXPECT_EQ(withForwardSlashes(status), "misc directory does not exist: [/]x/sample_design/misc]");
	// the log: the message as thrown, once, among the session's records
	const auto& log = readLog();
	EXPECT_NE(log.find(error.what()), std::string::npos) << log;
	EXPECT_EQ(occurrences(log, "EXCEPTION: "), 1) << log;
}

// A parse error's what() is the bare "Parse error": the record names the data
// file, the line and the token, and where it was thrown.
TEST_F(ExceptionStatusLogFixture, ParseError_TheLogNamesTheFileTheLineTheTokenAndTheThrowSite)
{
	const Odb::Lib::FileModel::parse_error error(
		fs::path("/srv/designs") / "]x" / "sample_design" / "steps" / "step" / "layers" / "layer-1" / "features",
		"S 0 0 0", "$0", 7, 4242, "/home/build/OdbDesignLib/FileModel/Design/FeaturesFile.cpp");

	std::string status;
	ASSERT_NO_THROW(status = FormatExceptionForStatus(error, nullptr));
	EXPECT_EQ(status, "Parse error: features:7 record [S 0 0 0] token [$0] (thrown at FeaturesFile.cpp:4242)");

	const auto& log = readLog();
	// the path with all its directories, which the server log is for
	// (parse_info writes the path from its first name, without the root)
	EXPECT_NE(log.find("current file:  [" + (fs::path("/srv/designs") / "]x" / "sample_design" / "steps" / "step" / "layers" / "layer-1" / "features").relative_path().string() + ":7]"), std::string::npos) << log;
	EXPECT_NE(log.find("current line:  [S 0 0 0]"), std::string::npos) << log;
	EXPECT_NE(log.find("current token: [$0]"), std::string::npos) << log;
	EXPECT_NE(log.find("location: FeaturesFile.cpp:4242"), std::string::npos) << log;
}

// The fallback text sends the reader to the server log, so the failure that
// stopped the detail has to be found there, and as what it is. The path is
// taken for real on Windows only (the test at the end of this file); the
// detail is replaced here by one that fails in the same two ways. Logging is
// the behavior under test.
TEST_F(ExceptionStatusLogFixture, DetailThatThrows_TheFailureReachesTheServerLog)
{
	std::string text;
	ASSERT_NO_THROW(text = DetailOrFallback(DetailThatThrowsAStdException, "fallback"));
	ASSERT_NO_THROW(text = DetailOrFallback(DetailThatThrowsSomethingElse, "fallback"));

	const auto& log = readLog();
	// the exception, with the message it carries
	EXPECT_NE(log.find("\"the text could not be prepared\""), std::string::npos) << log;
	// what is no std::exception is said to be none, once
	const std::string notAStdException = "an exception that is not a std::exception escaped the formatting of an error status";
	EXPECT_EQ(occurrences(log, notAStdException), 1) << log;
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
	{
		LoggerSession session;
		ASSERT_NO_THROW(detail = FormatExceptionForStatus(
			std::runtime_error("cannot open [designs/x/misc/info]"), cache));
	}
	EXPECT_EQ(detail, "details could not be prepared; see the server log");

	// The status says nothing of the exception: the server log holds it, next
	// to the failure that stopped its text.
	std::string log = readTextFile("log.txt");
	EXPECT_NE(log.find("\"cannot open [designs/x/misc/info]\""), std::string::npos) << log;
	// ... and the failure that stopped its text: std::filesystem's system_error
	EXPECT_NE(log.find("system_error"), std::string::npos) << log;

	// A parse error's record writes its data file as text, which fails for
	// this working directory: the record is not written, the log says so,
	// and nothing is thrown.
	const Odb::Lib::FileModel::parse_error parseFailure(fs::current_path() / "x" / "features",
		"S 0 0 0", "$0", 7, 4242, "FeaturesFile.cpp");
	{
		LoggerSession session;
		ASSERT_NO_THROW(LogRequestFailure(parseFailure));
	}
	log = readTextFile("log.txt");
	EXPECT_NE(log.find("what the request failed with could not be written to the server log"), std::string::npos) << log;
}
#endif
