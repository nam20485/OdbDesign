// Specification-driven tests for NetlistFile (<step_name>/netlists/cadnet/netlist).
//
// ODB++ spec 8.1 Update 4, "Step Entities / <step_name>/netlists /
// cadnet/netlist (cadnet)", pp. 131-136:
//   - header line "H optimize <y|n> [staggered <y|n>]" (p.131; staggered
//     optional, p.132),
//   - UNITS directive required (p.131); global directive format is
//     "UNITS=<MM_or_INCH>" with no spaces (p.166),
//   - list of nets "$<serial_num> <net_name>", serials starting with 0,
//     names of printable ASCII excluding blank and ';' (p.132),
//   - list of net points "<net_num> <radius> <x> <y> <side> [<w> <h>]
//     <epoint> <exp> ..." with positional then keyword parameters
//     (pp.132-135); net_num of -1 denotes tooling holes (p.133);
//     the spec's worked examples (pp.133,136) supply the known vectors.
//
// Every test writes a synthetic netlist file into its own RAII-removed
// temp directory, parses it through the real NetlistFile::Parse, and
// asserts independently computed values (the spec's own example numbers,
// stdlib boundary constants, or hand-built protobuf messages).
//
// The parser reads only the first four positional point fields
// (NetlistFile.cpp:265 "TODO: parse the rest"), so side/epoint/exp are
// observed at their defaults and pinned as a documented limitation.
//
// Protobuf maps are only ever iterated, never find()/at()'d (issue #599).
// No timestamps are compared, so no UTC-zone pinning is required here.
//
// Defect pins (each test comment states the correct behaviour and the
// production location): the inverted epoint guard and decimal char
// encoding (NetlistFile.cpp:409,433-436), the same char encoding on
// exp/testExecutionSide (NetlistFile.cpp:411,420,438-441,450-453), the
// spec-legal net_num -1 rejection (NetlistFile.cpp:239-243 vs spec
// p.133), the nonconformant Save header (NetlistFile.cpp:358), the
// stubbed NetPointRecord::Save that drops every net point
// (NetlistFile.cpp:366-370,459-462), the never-populated
// netRecordsByName map (NetlistFile.cpp:229), and the exception SLICING
// in the std::exception catch-all ("throw e" erases out_of_range /
// invalid_argument / invalid_odb_error types and messages,
// NetlistFile.cpp:285-292).

#include "FileModel/Design/NetlistFile.h"
#include "FileModel/parse_error.h"
#include "FileModel/invalid_odb_error.h"

#include <gtest/gtest.h>

#include <atomic>
#include <climits>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <typeinfo>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using Odb::Lib::FileModel::Design::NetlistFile;
using Odb::Lib::FileModel::invalid_odb_error;
using Odb::Lib::FileModel::parse_error;
using ProtobufNetlistFile = Odb::Lib::Protobuf::NetlistFile;

namespace Odb::Test
{
    namespace
    {
        // RAII temp directory: created per test with a test-unique tag plus
        // pid/counter disambiguation, removed on every exit path (including
        // ASSERT_* failures, which return from the test function).
        class TempDir
        {
        public:
            explicit TempDir(const std::string& tag)
            {
                static std::atomic<unsigned long> s_counter{ 0 };
#if defined(_WIN32)
                const auto pid = static_cast<unsigned long>(::_getpid());
#else
                const auto pid = static_cast<unsigned long>(::getpid());
#endif
                const auto name = "odb_m3u5_netlist_" + tag + "_" +
                    std::to_string(pid) + "_" + std::to_string(s_counter.fetch_add(1));
                m_path = fs::temp_directory_path() / name;
                fs::create_directories(m_path);
            }

            ~TempDir()
            {
                std::error_code ec;
                fs::remove_all(m_path, ec);
            }

            TempDir(const TempDir&) = delete;
            TempDir& operator=(const TempDir&) = delete;

            const fs::path& path() const { return m_path; }

        private:
            fs::path m_path;
        };

        void writeFile(const fs::path& file, const std::string& contents)
        {
            std::ofstream out(file, std::ios::trunc | std::ios::binary);
            out << contents;
        }

        // Mirrors the real ODB++ layout <step>/netlists/cadnet/netlist so the
        // parse directory's filename is the literal "cadnet" (NetlistFile
        // defines its name as the parse directory's filename).
        fs::path writeCadnet(const TempDir& dir, const std::string& contents)
        {
            const auto cadnetDir = dir.path() / "cadnet";
            fs::create_directories(cadnetDir);
            writeFile(cadnetDir / "netlist", contents);
            return cadnetDir;
        }

        // Count entries of a protobuf map by iteration only (issue #599).
        template<typename MessageT>
        size_t mapSize(const MessageT& message)
        {
            size_t count = 0;
            for (const auto& kv : message)
            {
                (void)kv;
                ++count;
            }
            return count;
        }
    }

    // ---------- header line (spec p.131-132) ----------

    TEST(NetlistFileTests, Parse_HeaderLine_ExtractsOptimizeStaggeredUnitsAndName)
    {
        TempDir dir("Parse_HeaderLine");
        const auto cadnetDir = writeCadnet(dir,
            "H optimize y staggered n\n"
            "UNITS=INCH\n"
            "$0 $NONE$\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());

        // spec p.131: "optimize y -- Netlist was optimized for bare board
        // testing"; parser stores the flag verbatim.
        EXPECT_TRUE(netlist.GetOptimized());
        // spec p.132: "staggered n -- Netlist points have not been staggered".
        EXPECT_EQ(NetlistFile::Staggered::No, netlist.GetStaggered());
        // spec p.166: "UNITS=<MM_or_INCH>"; the value after '=' is stored.
        EXPECT_EQ("INCH", netlist.GetUnits());
        // The parse directory's filename is the file model's name.
        EXPECT_EQ("cadnet", netlist.GetName());
        EXPECT_EQ(cadnetDir, netlist.GetPath());
    }

    TEST(NetlistFileTests, Parse_HeaderOptimizeVariants_UpperAndLowerAccepted)
    {
        // spec p.131 syntax uses lower-case <y|n>; the parser (NetlistFile.cpp:156-167)
        // also accepts the upper-case spellings.
        TempDir dir("HeaderOptimizeVariants");

        const auto yesDir = writeCadnet(dir, "H optimize Y\n");
        NetlistFile optimized(yesDir);
        ASSERT_TRUE(optimized.Parse());
        EXPECT_TRUE(optimized.GetOptimized());

        const auto noDir = writeCadnet(dir, "H optimize n\n");
        NetlistFile notOptimized(noDir);
        ASSERT_TRUE(notOptimized.Parse());
        EXPECT_FALSE(notOptimized.GetOptimized());
    }

    TEST(NetlistFileTests, Parse_HeaderStaggeredAbsent_ReportsUnknown)
    {
        // spec p.132: "staggered (optional)". With the key absent the parser
        // reports its Staggered::Unknown state (NetlistFile.cpp:191-194).
        TempDir dir("HeaderStaggeredAbsent");
        const auto cadnetDir = writeCadnet(dir, "H optimize y\nUNITS=MM\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());
        EXPECT_EQ(NetlistFile::Staggered::Unknown, netlist.GetStaggered());
        EXPECT_TRUE(netlist.GetOptimized());
        EXPECT_EQ("MM", netlist.GetUnits());
    }

    TEST(NetlistFileTests, Parse_HeaderStaggeredVariants_YesAndNoParsed)
    {
        TempDir dir("HeaderStaggeredVariants");

        const auto yesDir = writeCadnet(dir, "H optimize n staggered Y\n");
        NetlistFile staggered(yesDir);
        ASSERT_TRUE(staggered.Parse());
        EXPECT_EQ(NetlistFile::Staggered::Yes, staggered.GetStaggered());

        const auto noDir = writeCadnet(dir, "H optimize n staggered n\n");
        NetlistFile notStaggered(noDir);
        ASSERT_TRUE(notStaggered.Parse());
        EXPECT_EQ(NetlistFile::Staggered::No, notStaggered.GetStaggered());
    }

    TEST(NetlistFileTests, Parse_NoHeaderLine_SilentlyToleratedWithDefaults)
    {
        // The spec (p.131) makes the header line the file's first line, but
        // the parser does not enforce its presence: a file of only nets and
        // points parses with the constructor defaults. Pinned as a documented
        // lenient-parsing contract.
        TempDir dir("NoHeaderLine");
        const auto cadnetDir = writeCadnet(dir, "$1 SOLO\n1 0 1 2\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());
        EXPECT_FALSE(netlist.GetOptimized());
        EXPECT_EQ(NetlistFile::Staggered::Unknown, netlist.GetStaggered());
        EXPECT_EQ("", netlist.GetUnits());
        ASSERT_EQ(1U, netlist.GetNetRecords().size());
        ASSERT_EQ(1U, netlist.GetNetPointRecords().size());
    }

    // ---------- UNITS directive (spec p.131 table, format p.166) ----------

    TEST(NetlistFileTests, Parse_UnitsDirective_StoresValueAfterEquals)
    {
        // spec p.166: the directive line is exactly "UNITS=<MM_or_INCH>".
        TempDir dir("UnitsDirective");

        const auto mmDir = writeCadnet(dir, "UNITS=MM\n");
        NetlistFile mm(mmDir);
        ASSERT_TRUE(mm.Parse());
        EXPECT_EQ("MM", mm.GetUnits());

        const auto inchDir = writeCadnet(dir, "UNITS=INCH\n");
        NetlistFile inch(inchDir);
        ASSERT_TRUE(inch.Parse());
        EXPECT_EQ("INCH", inch.GetUnits());
    }

    TEST(NetlistFileTests, Parse_UnitsSpacedAroundEquals_KeepsRawRemainderWithSpace)
    {
        // DOCUMENTED DIVERGENCE (quirk, out-of-grammar input): the spec format
        // (p.166) has no spaces around '=', yet "UNITS = INCH" is tolerated and
        // the units are stored as the raw remainder after the first '=' --
        // including the leading blank (NetlistFile.cpp:121-134 uses
        // getline(stream, token, '=') with no trim). Pinned so a trim fix is a
        // deliberate change, not an accident.
        TempDir dir("UnitsSpaced");
        const auto cadnetDir = writeCadnet(dir, "UNITS = INCH\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());
        EXPECT_EQ(" INCH", netlist.GetUnits());
    }

    // ---------- list of nets (spec p.132) ----------

    TEST(NetlistFileTests, Parse_NetRecords_ExtractSerialNumberAndName)
    {
        // spec p.132: "$<serial_num> <net_name>"; names may contain any
        // printable ASCII except blank and ';' -- the backslash in these
        // names comes straight from the sample_design cadnet file.
        TempDir dir("NetRecords");
        const auto cadnetDir = writeCadnet(dir,
            "$0 $NONE$\n"
            "$1 POWER\\FETDRAIN\n"
            "$2 P24V\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());

        const auto& nets = netlist.GetNetRecords();
        ASSERT_EQ(3U, nets.size());
        ASSERT_NE(nets[0], nullptr);
        EXPECT_EQ(0U, nets[0]->serialNumber);
        EXPECT_EQ("$NONE$", nets[0]->netName);
        ASSERT_NE(nets[1], nullptr);
        EXPECT_EQ(1U, nets[1]->serialNumber);
        EXPECT_EQ("POWER\\FETDRAIN", nets[1]->netName);
        ASSERT_NE(nets[2], nullptr);
        EXPECT_EQ(2U, nets[2]->serialNumber);
        EXPECT_EQ("P24V", nets[2]->netName);
    }

    TEST(NetlistFileTests, Parse_NetRecordsByName_RemainsEmptyAfterParse)
    {
        // DOCUMENTED LIMITATION: Parse never populates the by-name index --
        // the insertion is commented out at NetlistFile.cpp:229 -- so both the
        // C++ map and the protobuf netRecordsByName map stay empty even for a
        // file with many nets. Flip point: if the index is ever populated,
        // this test must be updated to assert its real contents.
        TempDir dir("NetRecordsByNameEmpty");
        const auto cadnetDir = writeCadnet(dir, "$0 $NONE$\n$1 VCC\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());
        ASSERT_FALSE(netlist.GetNetRecords().empty());
        EXPECT_TRUE(netlist.GetNetRecordsByName().empty());

        auto message = netlist.to_protobuf();
        ASSERT_NE(message, nullptr);
        EXPECT_EQ(0U, mapSize(message->netrecordsbyname()));
    }

    // ---------- list of net points (spec pp.132-135) ----------

    TEST(NetlistFileTests, Parse_NetPoint_ExtractsFirstFourPositionalFields)
    {
        // Known vectors are the spec's own example records (p.136):
        //   "1 0.002 -0.7997255 8.2666645 D e e staggered 0 0 0 v"
        //   "2 0.005 -1.021825 8.2235189 T e c staggered 0 0 0 v"
        // The first four positional fields are net_num, radius, x, y
        // (p.132 syntax line); everything after y is trailing payload the
        // parser may safely ignore.
        TempDir dir("NetPoint_Positional");
        const auto cadnetDir = writeCadnet(dir,
            "$1 A\n$2 B\n"
            "1 0.002 -0.7997255 8.2666645 D e e staggered 0 0 0 v\n"
            "2 0.005 -1.021825 8.2235189 T e c staggered 0 0 0 v\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());

        const auto& points = netlist.GetNetPointRecords();
        ASSERT_EQ(2U, points.size());
        ASSERT_NE(points[0], nullptr);
        EXPECT_EQ(1U, points[0]->netNumber);
        EXPECT_DOUBLE_EQ(0.002, points[0]->radius);
        EXPECT_DOUBLE_EQ(-0.7997255, points[0]->x);
        EXPECT_DOUBLE_EQ(8.2666645, points[0]->y);
        ASSERT_NE(points[1], nullptr);
        EXPECT_EQ(2U, points[1]->netNumber);
        EXPECT_DOUBLE_EQ(0.005, points[1]->radius);
        EXPECT_DOUBLE_EQ(-1.021825, points[1]->x);
        EXPECT_DOUBLE_EQ(8.2235189, points[1]->y);
    }

    TEST(NetlistFileTests, Parse_NetPoint_TrailingSpecFieldsNotParsed)
    {
        // DOCUMENTED LIMITATION: only net_num/radius/x/y are read; the side
        // letter and the epoint/exp characters from the spec syntax (p.132-134)
        // keep their defaults because the remainder of the record is an
        // explicit TODO (NetlistFile.cpp:265). Pinned so implementing the TODO
        // flips this test into updating the expectations.
        TempDir dir("NetPoint_TrailingFields");
        const auto cadnetDir = writeCadnet(dir,
            "$1 A\n"
            "1 0.012 -0.9619881 8.300222 B e c staggered 0 0 0 v\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());

        const auto& points = netlist.GetNetPointRecords();
        ASSERT_EQ(1U, points.size());
        // spec p.133: "B" -- accessible from TOP and BOTTOM; the parser maps
        // neither this record's T/D/B/I nor epoint/exp.
        EXPECT_EQ(NetlistFile::NetPointRecord::Top, points[0]->side);
        EXPECT_EQ('\0', points[0]->epoint);
        EXPECT_EQ('\0', points[0]->exp);
    }

    TEST(NetlistFileTests, Parse_MultipleNetPoints_CollectedInFileOrder)
    {
        // The three spec example points (p.133) must arrive in file order.
        TempDir dir("NetPoint_Order");
        const auto cadnetDir = writeCadnet(dir,
            "$0 MYNET\n"
            "0 0.002 4.96 -2.64 T e e staggered 0 0 0\n"
            "0 0.002 4.94 -2.4775 T e e staggered 0 0 0\n"
            "0 0.002 4.945 -2.575 B e e staggered 0 0 0\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());

        const auto& points = netlist.GetNetPointRecords();
        ASSERT_EQ(3U, points.size());
        EXPECT_DOUBLE_EQ(4.96, points[0]->x);
        EXPECT_DOUBLE_EQ(-2.64, points[0]->y);
        EXPECT_DOUBLE_EQ(4.94, points[1]->x);
        EXPECT_DOUBLE_EQ(-2.4775, points[1]->y);
        EXPECT_DOUBLE_EQ(4.945, points[2]->x);
        EXPECT_DOUBLE_EQ(-2.575, points[2]->y);
        EXPECT_EQ(0U, points[2]->netNumber);
    }

    TEST(NetlistFileTests, Parse_CommentsAndBlankLines_Skipped)
    {
        // Real cadnet files interleave '#' comments (see the spec example,
        // p.136) and blank lines with records.
        TempDir dir("Comments");
        const auto cadnetDir = writeCadnet(dir,
            "#Netlist points\n"
            "\n"
            "$1 A\n"
            "# a comment containing $ and = signs\n"
            "\n"
            "1 0 1 2\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());
        ASSERT_EQ(1U, netlist.GetNetRecords().size());
        EXPECT_EQ("A", netlist.GetNetRecords()[0]->netName);
        ASSERT_EQ(1U, netlist.GetNetPointRecords().size());
        EXPECT_DOUBLE_EQ(1.0, netlist.GetNetPointRecords()[0]->x);
        EXPECT_DOUBLE_EQ(2.0, netlist.GetNetPointRecords()[0]->y);
    }

    TEST(NetlistFileTests, Parse_EmptyFile_ParsesWithDefaults)
    {
        TempDir dir("EmptyFile");
        const auto cadnetDir = writeCadnet(dir, "");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());
        EXPECT_EQ("", netlist.GetUnits());
        EXPECT_FALSE(netlist.GetOptimized());
        EXPECT_EQ(NetlistFile::Staggered::Unknown, netlist.GetStaggered());
        EXPECT_TRUE(netlist.GetNetRecords().empty());
        EXPECT_TRUE(netlist.GetNetPointRecords().empty());
    }

    // ---------- integer boundaries (spec places no upper bound on
    // serial_num, p.132; net_num -1 is legal, p.133) ----------

    TEST(NetlistFileTests, Parse_SerialNumber_AtUnsignedIntMax_Accepted)
    {
        // The parser's guard is "serial > UINT_MAX" (NetlistFile.cpp:210), so
        // 4294967295 itself is the largest accepted serial.
        TempDir dir("Serial_AtMax");
        const auto cadnetDir = writeCadnet(dir, "$4294967295 TOPSERIAL\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());
        ASSERT_EQ(1U, netlist.GetNetRecords().size());
        EXPECT_EQ(UINT_MAX, netlist.GetNetRecords()[0]->serialNumber);
    }

    TEST(NetlistFileTests, Parse_SerialNumber_AboveUnsignedIntMax_ThrowsParseError)
    {
        // Regression guard for a platform dependence fixed with std::stoull: with
        // std::stoul (unsigned long is 32 bits wide on Windows) this value raised a
        // sliced std::exception there instead of a parse_error.
        TempDir dir("Serial_AboveMax");
        const auto cadnetDir = writeCadnet(dir, "$4294967296 TOOBIG\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    TEST(NetlistFileTests, Parse_SerialNumber_BeyondUint64_ThrowsSlicedStdException)
    {
        // DOCUMENTED DEFECT: std::stoull raises std::out_of_range for values
        // beyond unsigned long long, but NetlistFile's catch-all handler rethrows
        // via "throw e" with e declared as std::exception& (NetlistFile.cpp:
        // 285-292), so the exception is SLICED: it surfaces to callers as a
        // plain std::exception: the type is erased, and with libstdc++ so is
        // the message (MSVC keeps what()). Correct
        // behaviour: "throw;" preserving std::out_of_range. Pinned with a
        // typeid check so the fix flips this test.
        TempDir dir("Serial_OutOfRange");
        const auto cadnetDir = writeCadnet(dir, "$99999999999999999999 HUGE\n");

        NetlistFile netlist(cadnetDir);
        try
        {
            netlist.Parse();
            FAIL() << "expected an exception for the huge serial number";
        }
        catch (const std::exception& e)
        {
            EXPECT_EQ(typeid(e), typeid(std::exception))
                << "exception type preserved: " << typeid(e).name();
        }
    }

    TEST(NetlistFileTests, Parse_SerialNumber_Negative_ThrowsParseError)
    {
        // spec p.132: serial_num starts with 0 (non-negative). std::stoull wraps
        // "-1" to ULLONG_MAX, which the > UINT_MAX guard rejects -- on every
        // platform, since the conversion no longer depends on the width of
        // unsigned long. With std::stoul, Windows (32-bit unsigned long) wrapped
        // "-1" to UINT_MAX and ACCEPTED it as a serial number: regression guard.
        TempDir dir("Serial_Negative");
        const auto cadnetDir = writeCadnet(dir, "$-1 NEGATIVE\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    TEST(NetlistFileTests, Parse_NetNumber_NegativeOneToolingHole_Rejected)
    {
        // DOCUMENTED DEFECT: spec p.133 -- "A net index value of -1 can be
        // used to represent tooling holes". NetlistFile.cpp:239-243 parses
        // net_num with std::stoull (so "-1" wraps to ULLONG_MAX) and then
        // rejects everything >= UINT_MAX with a parse_error, so every
        // spec-legal tooling-hole point makes Parse fail. Correct behaviour:
        // accept -1 and store it as the 32-bit equivalent, UINT_MAX.
        TempDir dir("NetNum_ToolingHole");
        const auto cadnetDir = writeCadnet(dir,
            "$0 A\n"
            "-1 0.01 1.0 2.0 T e e\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    TEST(NetlistFileTests, Parse_NetNumber_BelowUnsignedIntMax_Accepted)
    {
        // The net_num guard is ">=" (NetlistFile.cpp:240), so the largest
        // accepted point net number is UINT_MAX - 1 -- one below the serial
        // boundary. Asymmetry pinned deliberately.
        TempDir dir("NetNum_BelowMax");
        const auto cadnetDir = writeCadnet(dir,
            "$4294967294 BIG\n"
            "4294967294 0 0 0\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());
        ASSERT_EQ(1U, netlist.GetNetPointRecords().size());
        EXPECT_EQ(4294967294U, netlist.GetNetPointRecords()[0]->netNumber);
    }

    TEST(NetlistFileTests, Parse_NetNumber_AtUnsignedIntMax_ThrowsParseError)
    {
        TempDir dir("NetNum_AtMax");
        const auto cadnetDir = writeCadnet(dir,
            "$4294967295 BIG\n"
            "4294967295 0 0 0\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    // ---------- malformed files ----------

    TEST(NetlistFileTests, Parse_MalformedHeader_WrongKeyword_ThrowsParseError)
    {
        // spec p.131: the header is "H optimize <y|n> [staggered <y|n>]";
        // any second token other than "optimize" is rejected.
        TempDir dir("BadHeaderKeyword");
        const auto cadnetDir = writeCadnet(dir, "H opt Y\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    TEST(NetlistFileTests, Parse_MalformedHeader_MissingOptimizeFlag_ThrowsParseError)
    {
        TempDir dir("BadHeaderMissingFlag");
        const auto cadnetDir = writeCadnet(dir, "H optimize\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    TEST(NetlistFileTests, Parse_MalformedHeader_InvalidOptimizeValue_ThrowsParseError)
    {
        // spec p.131: optimize takes y or n only.
        TempDir dir("BadHeaderOptimizeValue");
        const auto cadnetDir = writeCadnet(dir, "H optimize q\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    TEST(NetlistFileTests, Parse_MalformedHeader_InvalidStaggeredValue_ThrowsParseError)
    {
        // spec p.132: staggered takes y or n only.
        TempDir dir("BadHeaderStaggeredValue");
        const auto cadnetDir = writeCadnet(dir, "H optimize y staggered q\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    TEST(NetlistFileTests, Parse_MalformedHeader_StaggeredKeyWithoutValue_ThrowsParseError)
    {
        TempDir dir("BadHeaderStaggeredNoValue");
        const auto cadnetDir = writeCadnet(dir, "H optimize y staggered\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    TEST(NetlistFileTests, Parse_NetRecord_MissingName_ThrowsParseError)
    {
        // spec p.132 grammar: "$<serial_num> <net_name>" -- the name is not
        // optional.
        TempDir dir("NetRecordMissingName");
        const auto cadnetDir = writeCadnet(dir, "$1\n");

        NetlistFile netlist(cadnetDir);
        EXPECT_THROW(netlist.Parse(), parse_error);
    }

    TEST(NetlistFileTests, Parse_NetPoint_MissingCoordinates_ThrowsParseError)
    {
        // spec p.132: x and y are mandatory positional fields.
        for (const auto* contents : { "1 0.002\n", "1 0.002 1.0\n" })
        {
            TempDir dir("NetPointMissingFields");
            const auto cadnetDir = writeCadnet(dir, contents);
            NetlistFile netlist(cadnetDir);
            EXPECT_THROW(netlist.Parse(), parse_error)
                << "short point line was accepted: " << contents;
        }
    }

    TEST(NetlistFileTests, Parse_NetPoint_NonNumericNetNumber_ThrowsSlicedStdException)
    {
        // DOCUMENTED DEFECT: std::stoull raises std::invalid_argument for
        // non-numeric payloads, but the catch-all handler rethrows via
        // "throw e" with e declared as std::exception& (NetlistFile.cpp:
        // 285-292), slicing it to a plain std::exception. Correct behaviour:
        // "throw;" preserving std::invalid_argument. A hostile value must
        // never parse successfully -- it does not, but its type is erased.
        TempDir dir("NetPointBadNumber");
        const auto cadnetDir = writeCadnet(dir, "abc 0.002 1 2\n");

        NetlistFile netlist(cadnetDir);
        try
        {
            netlist.Parse();
            FAIL() << "expected an exception for the non-numeric net number";
        }
        catch (const std::exception& e)
        {
            EXPECT_EQ(typeid(e), typeid(std::exception))
                << "exception type preserved: " << typeid(e).name();
        }
    }

    TEST(NetlistFileTests, Parse_GarbageLine_ThrowsSlicedStdException)
    {
        // Any line that is not comment/UNITS/H/$ falls into the net-point
        // branch and fails on the non-numeric net number -- sliced to plain
        // std::exception by the same rethrow defect (NetlistFile.cpp:285-292).
        TempDir dir("GarbageLine");
        const auto cadnetDir = writeCadnet(dir, "hello world\n");

        NetlistFile netlist(cadnetDir);
        try
        {
            netlist.Parse();
            FAIL() << "expected an exception for the garbage line";
        }
        catch (const std::exception& e)
        {
            EXPECT_EQ(typeid(e), typeid(std::exception))
                << "exception type preserved: " << typeid(e).name();
        }
    }

    // ---------- missing inputs ----------

    TEST(NetlistFileTests, Parse_MissingNetlistFile_ThrowsSlicedStdException)
    {
        // DOCUMENTED DEFECT: Parse throws invalid_odb_error when the netlist
        // file is absent (NetlistFile.cpp:91-95), but that exception is then
        // caught by the std::exception handler and rethrown SLICED
        // (NetlistFile.cpp:285-292): callers observe a plain std::exception
        // (with libstdc++ what() becomes "std::exception"; MSVC keeps the
        // original text). Correct
        // behaviour: "throw;" preserving invalid_odb_error.
        TempDir dir("MissingNetlistFile"); // directory exists, file does not

        NetlistFile netlist(dir.path());
        try
        {
            netlist.Parse();
            FAIL() << "expected an exception for the missing netlist file";
        }
        catch (const std::exception& e)
        {
            EXPECT_EQ(typeid(e), typeid(std::exception))
                << "exception type preserved: " << typeid(e).name();
        }
    }

    TEST(NetlistFileTests, Parse_MissingDirectory_ThrowsSlicedStdException)
    {
        // Same slicing as the missing-file case (NetlistFile.cpp:285-292 vs
        // the invalid_odb_error at NetlistFile.cpp:91-95).
        TempDir dir("MissingDirectory");
        const fs::path ghost = dir.path() / "never_created";

        NetlistFile netlist(ghost);
        try
        {
            netlist.Parse();
            FAIL() << "expected an exception for the missing directory";
        }
        catch (const std::exception& e)
        {
            EXPECT_EQ(typeid(e), typeid(std::exception))
                << "exception type preserved: " << typeid(e).name();
        }
    }

    // ---------- protobuf round trip (production serialization path) ----------

    TEST(NetlistFileTests, ProtobufRoundTrip_PreservesHeaderNetsAndPoints)
    {
        TempDir dir("ProtoRoundTrip");
        const auto cadnetDir = writeCadnet(dir,
            "H optimize y staggered n\n"
            "UNITS=MM\n"
            "$0 $NONE$\n"
            "$1 VCC\n"
            "1 0.002 -0.7997255 8.2666645 D e e staggered 0 0 0 v\n"
            "1 0.005 -1.021825 8.2235189 T e c staggered 0 0 0 v\n");

        NetlistFile original(cadnetDir);
        ASSERT_TRUE(original.Parse());
        auto message = original.to_protobuf();
        ASSERT_NE(message, nullptr);

        // NetlistFile has no default constructor; a throwaway path is
        // immediately overwritten by from_protobuf (message.path()).
        NetlistFile roundTripped(dir.path());
        roundTripped.from_protobuf(*message);

        EXPECT_TRUE(roundTripped.GetOptimized());
        EXPECT_EQ(NetlistFile::Staggered::No, roundTripped.GetStaggered());
        EXPECT_EQ("MM", roundTripped.GetUnits());
        EXPECT_EQ(cadnetDir, roundTripped.GetPath());
        EXPECT_EQ("cadnet", roundTripped.GetName());

        const auto& nets = roundTripped.GetNetRecords();
        ASSERT_EQ(2U, nets.size());
        EXPECT_EQ(0U, nets[0]->serialNumber);
        EXPECT_EQ("$NONE$", nets[0]->netName);
        EXPECT_EQ(1U, nets[1]->serialNumber);
        EXPECT_EQ("VCC", nets[1]->netName);

        const auto& points = roundTripped.GetNetPointRecords();
        ASSERT_EQ(2U, points.size());
        EXPECT_EQ(1U, points[0]->netNumber);
        EXPECT_DOUBLE_EQ(0.002, points[0]->radius);
        EXPECT_DOUBLE_EQ(-0.7997255, points[0]->x);
        EXPECT_DOUBLE_EQ(8.2666645, points[0]->y);
        EXPECT_EQ(1U, points[1]->netNumber);
        EXPECT_DOUBLE_EQ(0.005, points[1]->radius);
        EXPECT_DOUBLE_EQ(-1.021825, points[1]->x);
        EXPECT_DOUBLE_EQ(8.2235189, points[1]->y);

        // The by-name map is empty on both sides (see
        // Parse_NetRecordsByName_RemainsEmptyAfterParse); counted by
        // iteration only (issue #599).
        EXPECT_EQ(0U, mapSize(message->netrecordsbyname()));
    }

    TEST(NetlistFileTests, ProtobufEncode_PointRecord_NumericSurfacePreserved)
    {
        // Every double/bool/enum field of NetPointRecord must reach the
        // message. epoint/exp/testExecutionSide are string fields and have
        // dedicated defect pins below.
        NetlistFile::NetPointRecord point;
        point.netNumber = 7;
        point.radius = 0.012;
        point.x = -0.5;
        point.y = 8.25;
        point.side = NetlistFile::NetPointRecord::Both;
        point.width = 0.042;
        point.height = 0.017;
        point.commentPoint = true;
        point.staggeredX = 1.5;
        point.staggeredY = 2.5;
        point.staggeredRadius = 0.01325;
        point.viaPoint = 1.0;
        point.fiducialPoint = 2.0;
        point.testPoint = 3.0;

        auto message = point.to_protobuf();
        ASSERT_NE(message, nullptr);
        EXPECT_EQ(7U, message->netnumber());
        EXPECT_DOUBLE_EQ(0.012, message->radius());
        EXPECT_DOUBLE_EQ(-0.5, message->x());
        EXPECT_DOUBLE_EQ(8.25, message->y());
        EXPECT_EQ(ProtobufNetlistFile::NetPointRecord::Both, message->side());
        EXPECT_DOUBLE_EQ(0.042, message->width());
        EXPECT_DOUBLE_EQ(0.017, message->height());
        EXPECT_TRUE(message->commentpoint());
        EXPECT_DOUBLE_EQ(1.5, message->staggeredx());
        EXPECT_DOUBLE_EQ(2.5, message->staggeredy());
        EXPECT_DOUBLE_EQ(0.01325, message->staggeredradius());
        EXPECT_DOUBLE_EQ(1.0, message->viapoint());
        EXPECT_DOUBLE_EQ(2.0, message->fiducialpoint());
        EXPECT_DOUBLE_EQ(3.0, message->testpoint());
    }

    TEST(NetlistFileTests, ProtobufRoundTrip_AccessSide_AllValuesPreserved)
    {
        // spec p.133: side T/D/B/I == Top/Down/Both/Inner. The C++ and proto
        // AccessSide enumerators are numerically aligned (both start at
        // Top = 0), so every value survives the round trip.
        const std::vector<NetlistFile::NetPointRecord::AccessSide> sides{
            NetlistFile::NetPointRecord::Top,
            NetlistFile::NetPointRecord::Down,
            NetlistFile::NetPointRecord::Both,
            NetlistFile::NetPointRecord::Inner,
        };

        for (const auto side : sides)
        {
            NetlistFile::NetPointRecord point;
            point.side = side;
            auto message = point.to_protobuf();
            ASSERT_NE(message, nullptr);

            NetlistFile::NetPointRecord restored;
            restored.from_protobuf(*message);
            EXPECT_EQ(side, restored.side) << "side value lost: " << side;
        }
    }

    // ---------- protobuf char-field defects (epoint / exp / testExecutionSide) ----------

    TEST(NetlistFileTests, ProtobufRoundTrip_Epoint_InvertedGuardLosesValue)
    {
        // DOCUMENTED DEFECT (NetlistFile.cpp:433-436, with the encoding at
        // :409): to_protobuf stores the char via std::to_string(epoint), so
        // 'A' becomes the DECIMAL string "65" instead of the character; and
        // from_protobuf's guard "if (message.epoint().empty())" is inverted --
        // it restores exactly when the field is EMPTY and skips when it holds
        // data. Net effect: epoint never survives a round trip. spec p.134:
        // epoint is 'e' or 'm'. Correct behaviour: serialize as a one-character
        // string and restore it when the field is non-empty, giving 'A'.
        NetlistFile::NetPointRecord point;
        point.epoint = 'A';

        auto message = point.to_protobuf();
        ASSERT_NE(message, nullptr);
        EXPECT_EQ("65", message->epoint()); // decimal encoding, not "A"

        NetlistFile::NetPointRecord restored;
        restored.from_protobuf(*message);
        EXPECT_EQ('\0', restored.epoint); // value silently lost
    }

    TEST(NetlistFileTests, ProtobufDecode_EmptyEpoint_InvertedGuardBranchIsBenign)
    {
        // DOCUMENTED DEFECT (NetlistFile.cpp:433-436), other branch: with the
        // epoint field unset the inverted guard takes its true-branch and
        // indexes the empty string. std::basic_string::operator[](size()) is
        // defined (C++11 and later) to return a null character, so this stays
        // benign today and the field keeps its default -- pinned so that any
        // guard rewrite (or a move to a container without that guarantee)
        // must consciously update this expectation.
        ProtobufNetlistFile::NetPointRecord message;
        message.set_netnumber(3);

        NetlistFile::NetPointRecord restored;
        restored.from_protobuf(message);
        EXPECT_EQ(3U, restored.netNumber);
        EXPECT_EQ('\0', restored.epoint);
    }

    TEST(NetlistFileTests, ProtobufRoundTrip_Exp_RestoredAsFirstDigitGarbage)
    {
        // DOCUMENTED DEFECT (NetlistFile.cpp:411,438-441): exp is encoded with
        // std::to_string, so spec value 'e' (p.134: solder-mask exposed)
        // becomes "101"; the from_protobuf guard here has the CORRECT polarity
        // and takes [0] of the decimal string -- restoring the digit '1'.
        // Correct behaviour: encode 'e' as the string "e" and restore 'e'.
        NetlistFile::NetPointRecord point;
        point.exp = 'e';

        auto message = point.to_protobuf();
        ASSERT_NE(message, nullptr);
        EXPECT_EQ("101", message->exp());

        NetlistFile::NetPointRecord restored;
        restored.from_protobuf(*message);
        EXPECT_EQ('1', restored.exp); // first decimal digit, not 'e'
    }

    TEST(NetlistFileTests, ProtobufRoundTrip_TestExecutionSide_RestoredAsFirstDigitGarbage)
    {
        // Same defect class as exp (NetlistFile.cpp:420,450-453):
        // testExecutionSide 'T' becomes "84" and comes back as '8'.
        NetlistFile::NetPointRecord point;
        point.testExecutionSide = 'T';

        auto message = point.to_protobuf();
        ASSERT_NE(message, nullptr);
        EXPECT_EQ("84", message->testexecutionside());

        NetlistFile::NetPointRecord restored;
        restored.from_protobuf(*message);
        EXPECT_EQ('8', restored.testExecutionSide);
    }

    // ---------- Save (partial writer; see defect pins) ----------

    TEST(NetlistFileTests, Save_Reparse_PreservesHeaderAndNetRecords_LosesUnits)
    {
        // The directory-level Save writes a real, reparseable file for the
        // header and the net records -- but its units line uses "UNITS = INCH"
        // (NetlistFile.cpp:359) which is outside the spec format
        // "UNITS=<MM_or_INCH>" (p.166), and the parser then stores the raw
        // remainder " INCH" (NetlistFile.cpp:121-134). DOCUMENTED DEFECT:
        // a Save/Parse round trip must restore units byte-identically.
        TempDir inDir("Save_Reparse_In");
        TempDir outDir("Save_Reparse_Out");
        const auto cadnetDir = writeCadnet(inDir,
            "H optimize y staggered n\n"
            "UNITS=INCH\n"
            "$0 $NONE$\n"
            "$1 VCC\n"
            "$2 GND\n");

        NetlistFile original(cadnetDir);
        ASSERT_TRUE(original.Parse());
        ASSERT_TRUE(original.Save(outDir.path()));

        NetlistFile reparsed(outDir.path() / "cadnet");
        ASSERT_TRUE(reparsed.Parse());

        EXPECT_TRUE(reparsed.GetOptimized());
        EXPECT_EQ(NetlistFile::Staggered::No, reparsed.GetStaggered());

        const auto& nets = reparsed.GetNetRecords();
        ASSERT_EQ(3U, nets.size());
        EXPECT_EQ(0U, nets[0]->serialNumber);
        EXPECT_EQ("$NONE$", nets[0]->netName);
        EXPECT_EQ(1U, nets[1]->serialNumber);
        EXPECT_EQ("VCC", nets[1]->netName);
        EXPECT_EQ(2U, nets[2]->serialNumber);
        EXPECT_EQ("GND", nets[2]->netName);

        // the defect: units gain a leading space across the round trip
        EXPECT_EQ(" INCH", reparsed.GetUnits());
    }

    TEST(NetlistFileTests, Save_NetPoints_DroppedByStubWriter)
    {
        // DOCUMENTED DEFECT: NetPointRecord::Save is a stub that writes
        // nothing and returns false (NetlistFile.cpp:459-462), and
        // NetlistFile::Save(std::ostream) ignores that result
        // (NetlistFile.cpp:366-370) -- a saved netlist loses EVERY net point
        // while reporting success. Correct behaviour: write each point per
        // the spec point syntax (p.132) and restore it on reparse.
        TempDir inDir("Save_Points_In");
        TempDir outDir("Save_Points_Out");
        const auto cadnetDir = writeCadnet(inDir,
            "H optimize n\n"
            "$1 A\n"
            "1 0.002 1.5 2.5\n"
            "1 0.005 3.5 4.5\n");

        NetlistFile original(cadnetDir);
        ASSERT_TRUE(original.Parse());
        ASSERT_EQ(2U, original.GetNetPointRecords().size());

        ASSERT_TRUE(original.Save(outDir.path()));

        NetlistFile reparsed(outDir.path() / "cadnet");
        ASSERT_TRUE(reparsed.Parse());
        // the defect: the two points are gone; the net record survived
        EXPECT_EQ(0U, reparsed.GetNetPointRecords().size());
        ASSERT_EQ(1U, reparsed.GetNetRecords().size());
        EXPECT_EQ("A", reparsed.GetNetRecords()[0]->netName);
    }

    TEST(NetlistFileTests, Save_HeaderLine_MissingSpaceBeforeStaggeredKey)
    {
        // DOCUMENTED DEFECT (NetlistFile.cpp:358): the written header runs the
        // optimize flag into the staggered key -- "H optimize Ystaggered Y" --
        // while the spec header syntax (p.131) is
        // "H optimize <y|n> [staggered <y|n>]". It only re-parses by accident
        // (the flag is read as a single char). This asserts the writer's own
        // output bytes, so the pin flips the moment the space is added.
        TempDir inDir("Save_Header_In");
        TempDir outDir("Save_Header_Out");
        const auto cadnetDir = writeCadnet(inDir, "H optimize y staggered y\n");

        NetlistFile original(cadnetDir);
        ASSERT_TRUE(original.Parse());
        ASSERT_TRUE(original.Save(outDir.path()));

        std::ifstream saved(outDir.path() / "cadnet" / "netlist");
        ASSERT_TRUE(saved.is_open());
        std::string firstLine;
        ASSERT_TRUE(std::getline(saved, firstLine).good());
        EXPECT_EQ("H optimize Ystaggered Y", firstLine);
    }

    TEST(NetlistFileTests, Save_StaggeredUnknown_EncodedAsNo)
    {
        // DOCUMENTED LIMITATION: Staggered::Unknown (the parser's state for an
        // absent optional key, spec p.132) is not representable in the written
        // header -- Save encodes it as 'n' (NetlistFile.cpp:358), so the
        // Unknown state degrades to No across a Save/Parse round trip.
        TempDir inDir("Save_Unknown_In");
        TempDir outDir("Save_Unknown_Out");
        const auto cadnetDir = writeCadnet(inDir, "H optimize n\n");

        NetlistFile original(cadnetDir);
        ASSERT_TRUE(original.Parse());
        ASSERT_EQ(NetlistFile::Staggered::Unknown, original.GetStaggered());

        ASSERT_TRUE(original.Save(outDir.path()));

        NetlistFile reparsed(outDir.path() / "cadnet");
        ASSERT_TRUE(reparsed.Parse());
        EXPECT_EQ(NetlistFile::Staggered::No, reparsed.GetStaggered());
    }

    TEST(NetlistFileTests, Save_SecondSaveToSameDirectory_ReturnsFalse)
    {
        // Save delegates to create_directory, which fails when the target
        // already exists (NetlistFile.cpp:377-378). Pinned as the current
        // contract: saving twice to the same output directory reports failure
        // rather than overwriting.
        TempDir inDir("Save_Twice_In");
        TempDir outDir("Save_Twice_Out");
        const auto cadnetDir = writeCadnet(inDir, "H optimize n\n$1 A\n");

        NetlistFile netlist(cadnetDir);
        ASSERT_TRUE(netlist.Parse());
        EXPECT_TRUE(netlist.Save(outDir.path()));
        EXPECT_FALSE(netlist.Save(outDir.path()));
    }
}
