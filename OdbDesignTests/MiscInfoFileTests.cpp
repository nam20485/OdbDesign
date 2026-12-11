// Specification-driven tests for MiscInfoFile (misc/info).
//
// ODB++ spec 8.1 U4, "Product Model Entities / misc/info (Miscellaneous
// Information)", pp. 79-80: attribute=value lines carrying the product
// model name, job name, ODB version major/minor, ODB source, creation and
// save dates ("yyyymmdd.hhmmss"), save app/user, units and MAX_UID.
//
// Every test writes a synthetic misc/info file into its own temp
// directory, parses it through the real MiscInfoFile::Parse, and asserts
// independently computed values (timestamp expectations are derived via
// the standard library's mktime under a pinned UTC zone -- not by echoing
// the parser). Protobuf
// round-trips cover the message surface; per plan §5.8 the no-op Save
// contract of OTHER parsers is not invoked here, and MiscInfoFile's own
// Save is exercised once below specifically to pin that it does NOT
// round-trip (a documented defect).

#include "FileModel/Design/MiscInfoFile.h"
#include "FileModel/invalid_odb_error.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using Odb::Lib::FileModel::Design::MiscInfoFile;

namespace
{
	fs::path writeInfo(const std::string& contents, const std::string& tag)
	{
		auto dir = fs::temp_directory_path() / "odbdesign_miscinfo_tests" / tag;
		fs::create_directories(dir);
		std::ofstream out(dir / "info", std::ios::trunc);
		out << contents;
		return dir;
	}

	// Pins the process to a zone with no daylight saving for the lifetime
	// of the object.
	//
	// The timestamp expectations below compare against mktime over
	// local-time fields, which has exactly one well-defined answer only in
	// a zone without DST: inside a DST window the same wall time denotes
	// two different instants an hour apart, depending on how tm_isdst is
	// treated. Pinning UTC keeps this file's format-parsing assertions
	// true on any host (CI runners are UTC; developer machines often are
	// not) and independent of the DST policy of Utils::parse_timestamp --
	// that policy is TimestampTests' concern. ctest runs each test in its
	// own process, but the previous zone is restored anyway so a filtered
	// multi-test run in one process is unaffected.
	class ScopedUtcZone
	{
	public:
		ScopedUtcZone()
		{
			const char* previous = std::getenv("TZ");
			m_hadPrevious = previous != nullptr;
			m_previous = m_hadPrevious ? previous : "";
#if defined(_WIN32)
			_putenv_s("TZ", "UTC0");
			_tzset();
#else
			setenv("TZ", "UTC0", /*overwrite=*/1);
			tzset();
#endif
		}

		~ScopedUtcZone()
		{
#if defined(_WIN32)
			// an empty value removes the variable
			_putenv_s("TZ", m_hadPrevious ? m_previous.c_str() : "");
			_tzset();
#else
			if (m_hadPrevious)
			{
				setenv("TZ", m_previous.c_str(), /*overwrite=*/1);
			}
			else
			{
				unsetenv("TZ");
			}
			tzset();
#endif
		}

		ScopedUtcZone(const ScopedUtcZone&) = delete;
		ScopedUtcZone& operator=(const ScopedUtcZone&) = delete;

	private:
		bool m_hadPrevious = false;
		std::string m_previous;
	};

	// independent expectation for "yyyymmdd.hhmmss": the local-time fields
	// read straight off the file, converted by the standard library. Only
	// meaningful inside a ScopedUtcZone (see there): under UTC, mktime gives
	// the same result for tm_isdst 0 (what parse_timestamp sets today) and
	// -1 (let mktime infer DST), so this holds either way. tm_isdst 1 would
	// shift it by an hour.
	std::chrono::system_clock::time_point expectedTimestamp(int year, int month, int day,
		int hour, int minute, int second)
	{
		std::tm tm{};
		tm.tm_year = year - 1900;
		tm.tm_mon = month - 1;
		tm.tm_mday = day;
		tm.tm_hour = hour;
		tm.tm_min = minute;
		tm.tm_sec = second;
		tm.tm_isdst = 0;
		return std::chrono::system_clock::from_time_t(std::mktime(&tm));
	}
}

TEST(MiscInfoFileTests, Parse_AllScalarAttributes_Extracted)
{
	// attribute spellings follow the spec's misc/info example (p.79-80)
	const auto dir = writeInfo(
		"PRODUCT_MODEL_NAME=rigidflex_a\n"
		"JOB_NAME=JOB1234567\n"
		"ODB_VERSION_MAJOR=8\n"
		"ODB_VERSION_MINOR=1\n"
		"ODB_SOURCE=Mentor Boardstation database\n"
		"SAVE_APP=ODB++\n"
		"SAVE_USER=nmill\n"
		"UNITS=INCH\n"
		"MAX_UID=2470\n", "all_scalars");

	MiscInfoFile info;
	ASSERT_TRUE(info.Parse(dir));

	EXPECT_EQ(info.GetProductModelName(), "rigidflex_a");
	EXPECT_EQ(info.GetJobName(), "JOB1234567");
	EXPECT_EQ(info.GetOdbVersionMajor(), "8");
	EXPECT_EQ(info.GetOdbVersionMinor(), "1");
	EXPECT_EQ(info.GetOdbSource(), "Mentor Boardstation database");
	EXPECT_EQ(info.GetSaveApp(), "ODB++");
	EXPECT_EQ(info.GetSaveUser(), "nmill");
	EXPECT_EQ(info.GetUnits(), "INCH");
	EXPECT_EQ(info.GetMaxUniqueId(), 2470U);
}

TEST(MiscInfoFileTests, Parse_LowercaseVariants_ParsedSameAsUppercase)
{
	const auto dir = writeInfo(
		"product_model_name=pm\n"
		"job_name=job\n"
		"odb_version_major=7\n"
		"odb_version_minor=0\n"
		"odb_source=X\n"
		"save_app=Y\n"
		"save_user=Z\n"
		"units=MM\n"
		"max_uid=9\n", "lowercase");

	MiscInfoFile info;
	ASSERT_TRUE(info.Parse(dir));

	EXPECT_EQ(info.GetProductModelName(), "pm");
	EXPECT_EQ(info.GetJobName(), "job");
	EXPECT_EQ(info.GetOdbVersionMajor(), "7");
	EXPECT_EQ(info.GetOdbVersionMinor(), "0");
	EXPECT_EQ(info.GetOdbSource(), "X");
	EXPECT_EQ(info.GetSaveApp(), "Y");
	EXPECT_EQ(info.GetSaveUser(), "Z");
	EXPECT_EQ(info.GetUnits(), "MM");
	EXPECT_EQ(info.GetMaxUniqueId(), 9U);
}

TEST(MiscInfoFileTests, Parse_Timestamps_MatchIndependentMktimeExpectation)
{
	// Both dates below fall inside a DST window in northern-hemisphere
	// zones, so the expectation is only well-defined under a pinned zone.
	const ScopedUtcZone utcZone;

	// spec p.80: dates are "yyyymmdd.hhmmss"
	const auto dir = writeInfo(
		"CREATION_DATE=20161024.101454\n"
		"SAVE_DATE=20170810.132829\n", "timestamps");

	MiscInfoFile info;
	ASSERT_TRUE(info.Parse(dir));

	const auto expectedCreation = expectedTimestamp(2016, 10, 24, 10, 14, 54);
	const auto expectedSave = expectedTimestamp(2017, 8, 10, 13, 28, 29);

	EXPECT_EQ(info.GetCreationDate(), expectedCreation);
	EXPECT_EQ(info.GetSaveDate(), expectedSave);

	// protobuf exposes the same instants as google.protobuf.Timestamp
	auto message = info.to_protobuf();
	EXPECT_EQ(message->creationdatedate().seconds(),
		std::chrono::duration_cast<std::chrono::seconds>(expectedCreation.time_since_epoch()).count());
	EXPECT_EQ(message->savedate().seconds(),
		std::chrono::duration_cast<std::chrono::seconds>(expectedSave.time_since_epoch()).count());
}

TEST(MiscInfoFileTests, Parse_UnknownAttribute_SkippedWithoutFailing)
{
	// unknown keys are tolerated, not fatal (parser comment: "DO NOT fail
	// parsing on unknown attributes"). (The parser also logs them; the log
	// line is not asserted here, so the name does not claim it.)
	const auto dir = writeInfo(
		"MYSTERY_FIELD=42\n"
		"JOB_NAME=still-parses\n", "unknown_attr");

	MiscInfoFile info;
	ASSERT_TRUE(info.Parse(dir));
	EXPECT_EQ(info.GetJobName(), "still-parses");
}

TEST(MiscInfoFileTests, Parse_MaxUidAbsent_DefaultSentinel)
{
	// MAX_UID is the optional attribute (see OPTIONAL_ATTRIBUTES); absent
	// leaves the constructor sentinel (unsigned)-1
	const auto dir = writeInfo("JOB_NAME=j\n", "no_max_uid");

	MiscInfoFile info;
	ASSERT_TRUE(info.Parse(dir));
	EXPECT_EQ(info.GetMaxUniqueId(), ~0U);
}

TEST(MiscInfoFileTests, Parse_CommentsAndBlankLines_Skipped)
{
	const auto dir = writeInfo(
		"# a comment\n"
		"\n"
		"JOB_NAME=after-comment\n"
		"# another with = signs\n"
		"\n", "comments");

	MiscInfoFile info;
	ASSERT_TRUE(info.Parse(dir));
	EXPECT_EQ(info.GetJobName(), "after-comment");
}

TEST(MiscInfoFileTests, ProtobufRoundTrip_PreservesAllFields)
{
	const auto dir = writeInfo(
		"PRODUCT_MODEL_NAME=pm_rt\n"
		"JOB_NAME=job_rt\n"
		"ODB_VERSION_MAJOR=8\n"
		"ODB_VERSION_MINOR=1\n"
		"ODB_SOURCE=src\n"
		"CREATION_DATE=20161024.101454\n"
		"SAVE_DATE=20170810.132829\n"
		"SAVE_APP=app\n"
		"SAVE_USER=user\n"
		"UNITS=MM\n"
		"MAX_UID=4321\n", "protobuf_roundtrip");

	MiscInfoFile original;
	ASSERT_TRUE(original.Parse(dir));
	auto message = original.to_protobuf();
	ASSERT_NE(message, nullptr);

	MiscInfoFile roundTripped;
	roundTripped.from_protobuf(*message);

	EXPECT_EQ(roundTripped.GetProductModelName(), "pm_rt");
	EXPECT_EQ(roundTripped.GetJobName(), "job_rt");
	EXPECT_EQ(roundTripped.GetOdbVersionMajor(), "8");
	EXPECT_EQ(roundTripped.GetOdbVersionMinor(), "1");
	EXPECT_EQ(roundTripped.GetOdbSource(), "src");
	EXPECT_EQ(roundTripped.GetCreationDate(), original.GetCreationDate());
	EXPECT_EQ(roundTripped.GetSaveDate(), original.GetSaveDate());
	EXPECT_EQ(roundTripped.GetSaveApp(), "app");
	EXPECT_EQ(roundTripped.GetSaveUser(), "user");
	EXPECT_EQ(roundTripped.GetUnits(), "MM");
	EXPECT_EQ(roundTripped.GetMaxUniqueId(), 4321U);

	// serializing both sides yields identical protobuf content
	auto roundTrippedMessage = roundTripped.to_protobuf();
	EXPECT_EQ(message->SerializeAsString(), roundTrippedMessage->SerializeAsString());
}

TEST(MiscInfoFileTests, SaveThenReParse_DefaultMaxUidSentinel_MakesFileUnparseable)
{
	// DOCUMENTED DEFECT: Save writes "MAX_UID=<value>" verbatim; a parsed
	// file without MAX_UID leaves the (unsigned)-1 sentinel, so the saved
	// line is "MAX_UID=4294967295", which Parse reads with std::stoi --
	// an int -- and throws std::out_of_range, which the generic handler
	// rethrows as the original exception. Save output must be re-readable
	// by Parse.
	MiscInfoFile original; // never parsed: MAX_UID sentinel in effect
	std::ostringstream saved;
	ASSERT_TRUE(original.Save(saved));

	const auto dir2 = fs::temp_directory_path() / "odbdesign_miscinfo_tests" / "save_sentinel_out";
	fs::create_directories(dir2);
	{
		std::ofstream out(dir2 / "info", std::ios::trunc);
		out << saved.str();
	}

	MiscInfoFile reparsed;
	EXPECT_THROW(reparsed.Parse(dir2), std::out_of_range);
}

TEST(MiscInfoFileTests, SaveThenReParse_TimestampsDoNotRoundTrip)
{
	// DOCUMENTED DEFECT: Save emits make_timestamp ("%D %T" + millis,
	// e.g. "10/24/16 10:14:54.000") while Parse expects "%Y%m%d.%H%MSS";
	// the written file is NOT re-parseable by the same class. The re-parse
	// silently falls back to a garbage time instead of failing. (MAX_UID
	// is pinned here so the stoi overflow in the sentinel test does not
	// mask the timestamp behavior.) Pinned so a Save-format fix flips
	// this deliberately.
	const auto dir = writeInfo(
		"JOB_NAME=rt\n"
		"MAX_UID=4321\n"
		"CREATION_DATE=20161024.101454\n", "save_reparse");

	MiscInfoFile original;
	ASSERT_TRUE(original.Parse(dir));

	std::ostringstream saved;
	ASSERT_TRUE(original.Save(saved));

	const auto dir2 = fs::temp_directory_path() / "odbdesign_miscinfo_tests" / "save_reparse_out";
	fs::create_directories(dir2);
	{
		std::ofstream out(dir2 / "info", std::ios::trunc);
		out << saved.str();
	}

	MiscInfoFile reparsed;
	ASSERT_TRUE(reparsed.Parse(dir2));
	EXPECT_EQ(reparsed.GetJobName(), "rt");
	// the timestamp did NOT survive the writer/reader pair
	EXPECT_NE(reparsed.GetCreationDate(), original.GetCreationDate());
}

TEST(MiscInfoFileTests, Parse_MissingInfoFile_ThrowsInvalidOdbError)
{
	const auto dir = fs::temp_directory_path() / "odbdesign_miscinfo_tests" / "empty_dir";
	fs::create_directories(dir);

	// MiscInfoFile re-throws the concrete invalid_odb_error: its catch clause
	// for that type passes it on, and so does the generic clause that
	// FeaturesFile/EdaDataFile rely on for it
	MiscInfoFile info;
	EXPECT_THROW(info.Parse(dir), Odb::Lib::FileModel::invalid_odb_error);
}
