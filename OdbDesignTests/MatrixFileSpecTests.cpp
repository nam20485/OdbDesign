// Specification-driven tests for MatrixFile (matrix/matrix).
//
// ODB++ spec 8.1 Update 4, "Product Model Entities / matrix/matrix
// (Matrix)", pp. 62-67: the file is a sequence of STEP and LAYER array
// records, each opened with "REC {" (brace on the same line) and closed
// with "}" (see the spec's example file, pp. 62-63; the parser also
// accepts a bare "{" line after the record header). STEP fields are COL,
// ID, NAME (p.64); LAYER fields are ROW, CONTEXT, TYPE, ID, NAME,
// OLD_NAME, POLARITY, DIELECTRIC_TYPE, DIELECTRIC_NAME, FORM, CU_TOP,
// CU_BOTTOM, REF, START_NAME, END_NAME, ADD_TYPE and COLOR (pp.64-67).
// COLOR is "RRGGBB" with each component 00-99 percent, default "0" =
// no preference (p.67). COLUMN/ROW numbers "must be unique positive
// numbers (1 and above)" (p.64).
//
// Unlike most parsers in this tree, MatrixFile::Save(std::ostream&) is a
// real writer, so genuine Save/Parse round trips are exercised below
// (per the work charter: no no-op writer is used as a coverage shortcut).
//
// Every test writes a synthetic matrix file into its own RAII-removed
// temp directory and asserts independently computed values (spec example
// values, stdlib boundary constants, or hand-built protobuf messages).
//
// Why a new file instead of extending MatrixFileTests.cpp: the existing
// suite is fixture-based (design cache over sample designs) while these
// tests are synthetic-file based with no fixture; a separate suite also
// leaves the four pre-existing tests untouched and keeps the per-workstream
// fragment self-contained.
//
// Protobuf maps are only ever iterated, never find()/at()'d (issue #599).
// No timestamps are compared, so no UTC-zone pinning is required here.
//
// Defect pins (each test comment states the correct behaviour and the
// production location): proto DielectricType/Form enum misalignment
// (MatrixFile.cpp:481,483,507,509 vs OdbDesignLib/protoc/matrixfile.proto),
// silently dropped unclosed records (no EOF finalization,
// MatrixFile.cpp:67-341), and unvalidated negative COL/ROW (p.64 requires
// positive; MatrixFile.cpp:196,215).

#include "FileModel/Design/MatrixFile.h"
#include "FileModel/parse_error.h"
#include "FileModel/invalid_odb_error.h"

#include <gtest/gtest.h>

#include <atomic>
#include <climits>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using Odb::Lib::FileModel::Design::MatrixFile;
using Odb::Lib::FileModel::invalid_odb_error;
using Odb::Lib::FileModel::parse_error;
using ProtobufMatrixFile = Odb::Lib::Protobuf::MatrixFile;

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
                const auto name = "odb_m3u5_matrix_" + tag + "_" +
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

        // Writes dir/matrix (the file the parser expects inside its directory).
        fs::path writeMatrix(const TempDir& dir, const std::string& contents)
        {
            std::ofstream out(dir.path() / "matrix", std::ios::trunc | std::ios::binary);
            out << contents;
            return dir.path();
        }

        const MatrixFile::StepRecord& step(const MatrixFile& matrix, size_t index)
        {
            return *matrix.GetStepRecords().at(index);
        }

        const MatrixFile::LayerRecord& layer(const MatrixFile& matrix, size_t index)
        {
            return *matrix.GetLayerRecords().at(index);
        }
    }

    // ---------- STEP records (spec p.64) ----------

    TEST(MatrixFileSpecTests, Parse_StepRecord_ExtractsColumnIdAndName)
    {
        // Values are the spec's own example step (p.62): COL=1, ID=67890,
        // NAME=PCB. Record opened "STEP {" and closed "}" per the example.
        TempDir tempDir("StepRecord_Extracts");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=1\n"
            "ID=67890\n"
            "NAME=PCB\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetStepRecords().size());
        EXPECT_EQ(1U, step(matrix, 0).column);
        EXPECT_EQ(67890U, step(matrix, 0).id);
        EXPECT_EQ("PCB", step(matrix, 0).name);
        EXPECT_EQ(0U, matrix.GetLayerRecords().size());
        // inherited from OdbFile::Parse
        EXPECT_EQ(dir, matrix.GetDirectory());
    }

    TEST(MatrixFileSpecTests, Parse_StepRecord_LowercaseKeys_ParsedSameAsUppercase)
    {
        // The parser accepts lowercase spellings of every key
        // (MatrixFile.cpp:194-205); the spec (p.64) shows upper-case.
        TempDir tempDir("StepLowercaseKeys");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "col=2\n"
            "id=7\n"
            "name=panel\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetStepRecords().size());
        EXPECT_EQ(2U, step(matrix, 0).column);
        EXPECT_EQ(7U, step(matrix, 0).id);
        EXPECT_EQ("panel", step(matrix, 0).name);
    }

    TEST(MatrixFileSpecTests, Parse_StepRecord_IdAtUnsignedIntMax_Accepted)
    {
        // ID is a unique unsigned ID (spec p.64, "Unique ID" p.30); the
        // parser reads it with std::stoul into an unsigned int, so UINT_MAX
        // itself is the numeric ceiling.
        TempDir tempDir("StepIdAtMax");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=1\n"
            "ID=4294967295\n"
            "NAME=big_id\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetStepRecords().size());
        EXPECT_EQ(UINT_MAX, step(matrix, 0).id);
    }

    TEST(MatrixFileSpecTests, Parse_StepRecord_ColumnNegative_SilentlyWrapsToMaxUint)
    {
        // DOCUMENTED DEFECT: spec p.64 -- "Column numbers must be unique
        // positive numbers (1 and above)". MatrixFile.cpp:196 reads COL with
        // std::stoi and assigns to an unsigned int with no sign check, so
        // COL=-1 parses successfully and wraps to 4294967295. Correct
        // behaviour: reject the non-positive column with a parse error.
        TempDir tempDir("StepColumnNegative");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=-1\n"
            "NAME=negative\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetStepRecords().size());
        EXPECT_EQ(4294967295U, step(matrix, 0).column);
    }

    TEST(MatrixFileSpecTests, Parse_LayerRecord_RowNegative_SilentlyAccepted)
    {
        // DOCUMENTED DEFECT: spec p.64 -- "Rows must be unique positive
        // numbers (1 and above)". MatrixFile.cpp:215 reads ROW with std::stoi
        // and never validates the sign, so ROW=-1 is accepted verbatim.
        // Correct behaviour: reject the non-positive row with a parse error.
        TempDir tempDir("LayerRowNegative");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\n"
            "ROW=-1\n"
            "NAME=negative\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetLayerRecords().size());
        EXPECT_EQ(-1, layer(matrix, 0).row);
    }

    TEST(MatrixFileSpecTests, Parse_StepRecord_ColumnOverflow_ThrowsOutOfRange)
    {
        // std::stoi raises std::out_of_range beyond int range and the parser
        // lets it propagate raw (documented contract, MatrixFile.cpp:196).
        TempDir tempDir("StepColumnOverflow");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=99999999999999\n"
            "NAME=overflow\n"
            "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), std::out_of_range);
    }

    TEST(MatrixFileSpecTests, Parse_StepRecord_ColumnNonNumeric_ThrowsInvalidArgument)
    {
        TempDir tempDir("StepColumnNonNumeric");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=abc\n"
            "NAME=letters\n"
            "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), std::invalid_argument);
    }

    // ---------- LAYER records (spec pp.64-67) ----------

    TEST(MatrixFileSpecTests, Parse_LayerRecord_AllFields_Extracted)
    {
        // One record exercising every LAYER field from the spec tables
        // (pp.64-67); CU_TOP/CU_BOTTOM/REF values are the UID-style numbers
        // used by the spec's own dielectric example (p.63).
        TempDir tempDir("LayerAllFields");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\n"
            "ROW=11\n"
            "CONTEXT=MISC\n"
            "TYPE=DOCUMENT\n"
            "ID=123457\n"
            "NAME=BOARD-OUTLINE.DOC\n"
            "POLARITY=NEGATIVE\n"
            "DIELECTRIC_TYPE=CORE\n"
            "DIELECTRIC_NAME=FR4 CORE Material\n"
            "FORM=FLEX\n"
            "CU_TOP=123458\n"
            "CU_BOTTOM=123460\n"
            "REF=123458\n"
            "START_NAME=LAYER-1\n"
            "END_NAME=LAYER-8\n"
            "OLD_NAME=old_layer\n"
            "ADD_TYPE=DRILL_BLIND\n"
            "COLOR=304050\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetLayerRecords().size());

        const auto& record = layer(matrix, 0);
        EXPECT_EQ(11, record.row);
        EXPECT_EQ(MatrixFile::LayerRecord::Context::Misc, record.context);
        EXPECT_EQ(MatrixFile::LayerRecord::Type::Document, record.type);
        EXPECT_EQ(123457U, record.id);
        EXPECT_EQ("BOARD-OUTLINE.DOC", record.name);
        EXPECT_EQ(Odb::Lib::Polarity::Negative, record.polarity);
        EXPECT_EQ(MatrixFile::LayerRecord::DielectricType::Core, record.dielectricType);
        EXPECT_EQ("FR4 CORE Material", record.dielectricName);
        EXPECT_EQ(MatrixFile::LayerRecord::Form::Flex, record.form);
        EXPECT_EQ(123458U, record.cuTop);
        EXPECT_EQ(123460U, record.cuBottom);
        EXPECT_EQ(123458U, record.ref);
        EXPECT_EQ("LAYER-1", record.startName);
        EXPECT_EQ("LAYER-8", record.endName);
        EXPECT_EQ("old_layer", record.oldName);
        EXPECT_EQ("DRILL_BLIND", record.addType);
        EXPECT_FALSE(record.color.noPreference);
        EXPECT_EQ(30, record.color.red);
        EXPECT_EQ(40, record.color.green);
        EXPECT_EQ(50, record.color.blue);
    }

    TEST(MatrixFileSpecTests, Parse_LayerRecord_LowercaseKeys_ParsedSameAsUppercase)
    {
        // Lowercase key spellings are accepted for every LAYER field
        // (MatrixFile.cpp:213-316); enum VALUES stay case-sensitive (see
        // Parse_LayerRecord_LowercaseEnumValues_ThrowsParseError).
        TempDir tempDir("LayerLowercaseKeys");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\n"
            "row=3\n"
            "name=paste\n"
            "old_name=_before\n"
            "dielectric_name=fr4\n"
            "start_name=a\n"
            "end_name=b\n"
            "add_type=x\n"
            "cu_top=5\n"
            "cu_bottom=6\n"
            "ref=7\n"
            "id=8\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetLayerRecords().size());
        const auto& record = layer(matrix, 0);
        EXPECT_EQ(3, record.row);
        EXPECT_EQ("paste", record.name);
        EXPECT_EQ("_before", record.oldName);
        EXPECT_EQ("fr4", record.dielectricName);
        EXPECT_EQ("a", record.startName);
        EXPECT_EQ("b", record.endName);
        EXPECT_EQ("x", record.addType);
        EXPECT_EQ(5U, record.cuTop);
        EXPECT_EQ(6U, record.cuBottom);
        EXPECT_EQ(7U, record.ref);
        EXPECT_EQ(8U, record.id);
    }

    TEST(MatrixFileSpecTests, Parse_LayerRecord_LowercaseEnumValues_ThrowsParseError)
    {
        // Enum values are matched exactly against the spec's upper-case
        // spellings (typeMap/contextMap/polarityMap/formMap/dielectricTypeMap
        // contains() checks, MatrixFile.cpp:227-287); lower-case values are
        // rejected. spec pp.64-66 define the value vocabularies.
        for (const auto* attributeLine : {
                 "TYPE=signal\n",
                 "CONTEXT=board\n",
                 "POLARITY=positive\n",
                 "FORM=flex\n",
                 "DIELECTRIC_TYPE=core\n" })
        {
            TempDir tempDir("LayerLowercaseEnum");
        const auto dir = writeMatrix(tempDir,
                std::string("LAYER {\nROW=1\nNAME=x\n") + attributeLine + "}\n");
            MatrixFile matrix;
            EXPECT_THROW(matrix.Parse(dir), parse_error)
                << "lower-case enum value was accepted: " << attributeLine;
        }
    }

    TEST(MatrixFileSpecTests, Parse_LayerRecord_UnknownEnumValues_ThrowParseError)
    {
        // Values outside the spec vocabularies (pp.64-66) are rejected.
        for (const auto* attributeLine : {
                 "TYPE=BANANA\n",
                 "CONTEXT=BOARD2\n",
                 "POLARITY=MAYBE\n",
                 "FORM=ROUND\n",
                 "DIELECTRIC_TYPE=RUBBER\n" })
        {
            TempDir tempDir("LayerUnknownEnum");
        const auto dir = writeMatrix(tempDir,
                std::string("LAYER {\nROW=1\nNAME=x\n") + attributeLine + "}\n");
            MatrixFile matrix;
            EXPECT_THROW(matrix.Parse(dir), parse_error)
                << "unknown enum value was accepted: " << attributeLine;
        }
    }

    TEST(MatrixFileSpecTests, Parse_LayerRecord_AllTypeValues_Accepted)
    {
        // The 13 TYPE values of spec p.64-65, in order, map onto the 13
        // LayerRecord::Type enumerators.
        const std::vector<std::string> typeNames{
            "SIGNAL", "POWER_GROUND", "DIELECTRIC", "MIXED", "SOLDER_MASK",
            "SOLDER_PASTE", "SILK_SCREEN", "DRILL", "ROUT", "DOCUMENT",
            "COMPONENT", "MASK", "CONDUCTIVE_PASTE" };

        const MatrixFile::LayerRecord::Type expectedTypes[]{
            MatrixFile::LayerRecord::Type::Signal,
            MatrixFile::LayerRecord::Type::PowerGround,
            MatrixFile::LayerRecord::Type::Dielectric,
            MatrixFile::LayerRecord::Type::Mixed,
            MatrixFile::LayerRecord::Type::SolderMask,
            MatrixFile::LayerRecord::Type::SolderPaste,
            MatrixFile::LayerRecord::Type::SilkScreen,
            MatrixFile::LayerRecord::Type::Drill,
            MatrixFile::LayerRecord::Type::Rout,
            MatrixFile::LayerRecord::Type::Document,
            MatrixFile::LayerRecord::Type::Component,
            MatrixFile::LayerRecord::Type::Mask,
            MatrixFile::LayerRecord::Type::ConductivePaste,
        };

        for (size_t i = 0; i < typeNames.size(); ++i)
        {
            TempDir tempDir("LayerAllTypes");
        const auto dir = writeMatrix(tempDir,
                "LAYER {\nROW=" + std::to_string(i + 1) +
                "\nNAME=t\nTYPE=" + typeNames[i] + "\n}\n");
            MatrixFile matrix;
            ASSERT_TRUE(matrix.Parse(dir)) << typeNames[i];
            ASSERT_EQ(1U, matrix.GetLayerRecords().size()) << typeNames[i];
            EXPECT_EQ(expectedTypes[i], layer(matrix, 0).type) << typeNames[i];
        }
    }

    // ---------- COLOR (spec p.67: RRGGBB, 00-99 each; "0" = no preference) ----------

    TEST(MatrixFileSpecTests, Parse_LayerRecord_ColorPercent_ComponentsDecoded)
    {
        // spec p.67 example: "COLOR=304050" -- 30% red, 40% green, 50% blue.
        // The parser stores percent components in RgbColor (0-100).
        TempDir tempDir("ColorPercent");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\nROW=1\nNAME=c\nCOLOR=304050\n}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetLayerRecords().size());
        EXPECT_FALSE(layer(matrix, 0).color.noPreference);
        EXPECT_EQ(30, layer(matrix, 0).color.red);
        EXPECT_EQ(40, layer(matrix, 0).color.green);
        EXPECT_EQ(50, layer(matrix, 0).color.blue);

        // boundary within the 00-99 per-component domain: the sample_design
        // matrix file's dielectric color 999955
        TempDir boundaryTempDir("ColorPercent_Boundary");
        const auto boundaryDir = writeMatrix(boundaryTempDir,
            "LAYER {\nROW=1\nNAME=c\nCOLOR=999955\n}\n");
        MatrixFile boundary;
        ASSERT_TRUE(boundary.Parse(boundaryDir));
        EXPECT_EQ(99, layer(boundary, 0).color.red);
        EXPECT_EQ(99, layer(boundary, 0).color.green);
        EXPECT_EQ(55, layer(boundary, 0).color.blue);
    }

    TEST(MatrixFileSpecTests, Parse_LayerRecord_ColorZero_NoPreference)
    {
        // spec p.67: "Default=0, indicating no preference".
        TempDir tempDir("ColorZero");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\nROW=1\nNAME=c\nCOLOR=0\n}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetLayerRecords().size());
        EXPECT_TRUE(layer(matrix, 0).color.noPreference);
    }

    TEST(MatrixFileSpecTests, Parse_LayerRecord_ColorAbsent_NoPreferenceDefault)
    {
        // A record without COLOR keeps the RgbColor{"0"} default
        // (MatrixFile.h:104): no preference.
        TempDir tempDir("ColorAbsent");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\nROW=1\nNAME=c\n}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetLayerRecords().size());
        EXPECT_TRUE(layer(matrix, 0).color.noPreference);
    }

    TEST(MatrixFileSpecTests, Parse_LayerRecord_InvalidColor_ThrowsParseError)
    {
        // from_string accepts only the 6-char RRGGBB form (00-99 per pair) or
        // the single character "0" (p.67); anything else fails and the parser
        // throws (MatrixFile.cpp:316-322).
        for (const auto* color : { "123", "GGHHHH", "3040500", "9A4050", "0606" })
        {
            TempDir tempDir("ColorInvalid");
        const auto dir = writeMatrix(tempDir,
                std::string("LAYER {\nROW=1\nNAME=c\nCOLOR=") + color + "\n}\n");
            MatrixFile matrix;
            EXPECT_THROW(matrix.Parse(dir), parse_error)
                << "invalid color was accepted: " << color;
        }
    }

    // ---------- whole-file structure (spec pp.62-63) ----------

    TEST(MatrixFileSpecTests, Parse_StepAndLayerRecords_CollectedInOrder)
    {
        // The spec's example matrix (p.62) lists steps first, then layers;
        // records must arrive in file order within each family.
        TempDir tempDir("RecordsInOrder");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=1\n"
            "ID=67890\n"
            "NAME=PCB\n"
            "}\n"
            "STEP {\n"
            "COL=2\n"
            "NAME=PANEL\n"
            "}\n"
            "LAYER {\n"
            "ROW=1\n"
            "CONTEXT=BOARD\n"
            "TYPE=COMPONENT\n"
            "NAME=COMP_+_TOP\n"
            "POLARITY=POSITIVE\n"
            "COLOR=606090\n"
            "}\n"
            "LAYER {\n"
            "ROW=10\n"
            "TYPE=SIGNAL\n"
            "NAME=top\n"
            "FORM=RIGID\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(2U, matrix.GetStepRecords().size());
        ASSERT_EQ(2U, matrix.GetLayerRecords().size());

        EXPECT_EQ("PCB", step(matrix, 0).name);
        EXPECT_EQ(1U, step(matrix, 0).column);
        EXPECT_EQ("PANEL", step(matrix, 1).name);
        EXPECT_EQ(2U, step(matrix, 1).column);

        EXPECT_EQ("COMP_+_TOP", layer(matrix, 0).name);
        EXPECT_EQ(MatrixFile::LayerRecord::Type::Component, layer(matrix, 0).type);
        EXPECT_EQ(MatrixFile::LayerRecord::Context::Board, layer(matrix, 0).context);
        EXPECT_EQ(60, layer(matrix, 0).color.red);
        EXPECT_EQ(90, layer(matrix, 0).color.blue);
        EXPECT_EQ("top", layer(matrix, 1).name);
        EXPECT_EQ(MatrixFile::LayerRecord::Form::Rigid, layer(matrix, 1).form);
    }

    TEST(MatrixFileSpecTests, Parse_EmptyFile_NoRecords)
    {
        TempDir tempDir("EmptyFile");
        const auto dir = writeMatrix(tempDir, "");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        EXPECT_EQ(0U, matrix.GetStepRecords().size());
        EXPECT_EQ(0U, matrix.GetLayerRecords().size());
    }

    TEST(MatrixFileSpecTests, Parse_CommentsAndBlankLines_Skipped)
    {
        TempDir tempDir("Comments");
        const auto dir = writeMatrix(tempDir,
            "# a leading comment\n"
            "\n"
            "STEP {\n"
            "# comment inside a record\n"
            "COL=1\n"
            "NAME=a\n"
            "}\n"
            "\n"
            "LAYER {\n"
            "ROW=2\n"
            "NAME=b\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetStepRecords().size());
        ASSERT_EQ(1U, matrix.GetLayerRecords().size());
        EXPECT_EQ(1U, step(matrix, 0).column);
        EXPECT_EQ(2, layer(matrix, 0).row);
    }

    TEST(MatrixFileSpecTests, Parse_BraceOnNextLine_Accepted)
    {
        // The spec example (p.62) opens records with "STEP {"; the parser
        // also accepts the open brace alone on the following line via the
        // generic array-open branch (MatrixFile.cpp:131-155).
        TempDir tempDir("BraceNextLine");
        const auto dir = writeMatrix(tempDir,
            "STEP\n"
            "{\n"
            "COL=3\n"
            "NAME=next_line\n"
            "}\n"
            "LAYER\n"
            "{\n"
            "ROW=4\n"
            "NAME=next_line_layer\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetStepRecords().size());
        ASSERT_EQ(1U, matrix.GetLayerRecords().size());
        EXPECT_EQ(3U, step(matrix, 0).column);
        EXPECT_EQ(4, layer(matrix, 0).row);
    }

    TEST(MatrixFileSpecTests, Parse_AttributeSpacesAroundEquals_TrimmedAndPreserved)
    {
        // The spec's own example shows a spaced form ("OLD_NAME =", p.63);
        // attribute and value are trimmed, and values keep interior blanks.
        TempDir tempDir("SpacesAroundEquals");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL = 3\n"
            "NAME = spaced name\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetStepRecords().size());
        EXPECT_EQ(3U, step(matrix, 0).column);
        EXPECT_EQ("spaced name", step(matrix, 0).name);
    }

    TEST(MatrixFileSpecTests, Parse_ValuelessOptionalAttribute_SilentlyIgnored)
    {
        // "KEY=" with an empty value is skipped without error when the key is
        // in the parser's optional list (MatrixFile.cpp:335-338,
        // MatrixFile.h:209-226): COLOR and DIELECTRIC_TYPE keep their
        // defaults. Real matrices use exactly this form (see the
        // sample_design matrix file).
        TempDir tempDir("ValuelessOptional");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\n"
            "ROW=9\n"
            "NAME=opt\n"
            "COLOR=\n"
            "DIELECTRIC_TYPE=\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetLayerRecords().size());
        EXPECT_EQ(9, layer(matrix, 0).row);
        EXPECT_TRUE(layer(matrix, 0).color.noPreference);
        EXPECT_EQ(MatrixFile::LayerRecord::DielectricType::NotSet, layer(matrix, 0).dielectricType);
    }

    TEST(MatrixFileSpecTests, Parse_ValuelessNonOptionalAttribute_LineIgnored)
    {
        // A valueless non-optional attribute only produces a log warning and
        // is skipped (MatrixFile.cpp:335-338): the field keeps its default and
        // Parse still succeeds. Pinned as the current lenient contract.
        TempDir tempDir("ValuelessNonOptional");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=\n"
            "NAME=kept\n"
            "}\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        ASSERT_EQ(1U, matrix.GetStepRecords().size());
        EXPECT_EQ(0U, step(matrix, 0).column); // assignment never happened
        EXPECT_EQ("kept", step(matrix, 0).name);
    }

    // ---------- malformed structure ----------

    TEST(MatrixFileSpecTests, Parse_UnclosedRecordAtEof_RecordSilentlyDropped)
    {
        // DOCUMENTED DEFECT: the parser has no EOF finalization -- a record
        // whose '}' never arrives is discarded silently and Parse still
        // returns true (MatrixFile.cpp:67-341). spec pp.62-63 close every
        // record with '}'; correct behaviour is a parse error (or finalizing
        // the record) at EOF. StepHdrFileTests pins the same contract for
        // STEP-REPEAT records.
        TempDir tempDir("UnclosedAtEof");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=1\n"
            "NAME=never_closed\n");

        MatrixFile matrix;
        ASSERT_TRUE(matrix.Parse(dir));
        EXPECT_EQ(0U, matrix.GetStepRecords().size());
    }

    TEST(MatrixFileSpecTests, Parse_DuplicateUnclosedStepHeaders_ThrowsParseError)
    {
        TempDir tempDir("DuplicateStepHeaders");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=1\n"
            "NAME=a\n"
            "STEP {\n"
            "COL=2\n"
            "NAME=b\n"
            "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_DuplicateUnclosedLayerHeaders_ThrowsParseError)
    {
        TempDir tempDir("DuplicateLayerHeaders");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\n"
            "ROW=1\n"
            "NAME=a\n"
            "LAYER {\n"
            "ROW=2\n"
            "NAME=b\n"
            "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_CloseBraceWithoutOpenRecord_ThrowsParseError)
    {
        TempDir tempDir("OrphanClose");
        const auto dir = writeMatrix(tempDir, "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_OpenBraceWithoutRecordHeader_ThrowsParseError)
    {
        // A bare '{' with no STEP/LAYER header before it (MatrixFile.cpp:137-140).
        TempDir tempDir("OrphanOpen");
        const auto dir = writeMatrix(tempDir,
            "{\n"
            "COL=1\n"
            "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_DoubleOpenBrace_ThrowsParseError)
    {
        // A second '{' while a record is already open (MatrixFile.cpp:143-146).
        TempDir tempDir("DoubleOpen");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "{\n"
            "COL=1\n"
            "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_LayerNestedInsideOpenStep_ThrowsParseError)
    {
        // DOCUMENTED DEFECT: opening a LAYER record while a STEP record is
        // still open is not rejected (the LAYER branch, MatrixFile.cpp:105-130,
        // never checks openBraceFound), so both records are "open" and every
        // following attribute line is routed to the STEP record by the
        // pCurrentStepRecord-first check (MatrixFile.cpp:192). ROW is not a
        // legal STEP attribute, so the misrouted line throws. Correct
        // behaviour: reject the nested record header itself.
        TempDir tempDir("NestedLayerInStep");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=1\n"
            "LAYER {\n"
            "ROW=1\n"
            "}\n"
            "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_AttributeOutsideAnyRecord_ThrowsParseError)
    {
        // COL is only legal inside a STEP array (p.64); at file scope no
        // record is open (MatrixFile.cpp:328-333).
        TempDir tempDir("AttributeOutside");
        const auto dir = writeMatrix(tempDir, "COL=1\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_UnknownStepAttribute_ThrowsParseError)
    {
        // spec p.64: a STEP record has exactly COL, ID, NAME.
        TempDir tempDir("UnknownStepAttribute");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=1\n"
            "WEIGHT=3\n"
            "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_UnknownLayerAttribute_ThrowsParseError)
    {
        // spec pp.64-67: the LAYER field list is closed; unknown keys throw.
        TempDir tempDir("UnknownLayerAttribute");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\n"
            "ROW=1\n"
            "WEIGHT=3\n"
            "}\n");

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_StepAttributeInLayerRecord_ThrowsParseError)
    {
        // COL belongs to STEP records only and ROW to LAYER records only
        // (spec p.64); each family rejects the other's attributes.
        TempDir colTempDir("LayerWithCol");
        const auto layerWithCol = writeMatrix(colTempDir,
            "LAYER {\n"
            "ROW=1\n"
            "COL=1\n"
            "}\n");
        MatrixFile m1;
        EXPECT_THROW(m1.Parse(layerWithCol), parse_error);

        TempDir rowTempDir("StepWithRow");
        const auto stepWithRow = writeMatrix(rowTempDir,
            "STEP {\n"
            "COL=1\n"
            "ROW=1\n"
            "}\n");
        MatrixFile m2;
        EXPECT_THROW(m2.Parse(stepWithRow), parse_error);
    }

    TEST(MatrixFileSpecTests, Parse_LayerRecord_NonNumericCuTopAndId_ThrowInvalidArgument)
    {
        // std::stoul raises std::invalid_argument for hostile payloads and
        // MatrixFile re-throws it raw (documented contract).
        for (const auto* attributeLine : { "CU_TOP=abc\n", "ID=zzz\n" })
        {
            TempDir tempDir("LayerBadNumber");
        const auto dir = writeMatrix(tempDir,
                std::string("LAYER {\nROW=1\nNAME=x\n") + attributeLine + "}\n");
            MatrixFile matrix;
            EXPECT_THROW(matrix.Parse(dir), std::invalid_argument)
                << "bad number was accepted: " << attributeLine;
        }
    }

    // ---------- missing inputs ----------

    TEST(MatrixFileSpecTests, Parse_MissingMatrixFile_ThrowsInvalidOdbError)
    {
        TempDir dir("MissingMatrixFile"); // directory exists, matrix does not

        MatrixFile matrix;
        EXPECT_THROW(matrix.Parse(dir.path()), invalid_odb_error);
    }

    TEST(MatrixFileSpecTests, Parse_MissingDirectory_ReturnsFalse)
    {
        TempDir dir("MissingDirectory");
        const fs::path ghost = dir.path() / "never_created";

        MatrixFile matrix;
        // OdbFile::Parse checks the directory and returns false; no exception.
        EXPECT_FALSE(matrix.Parse(ghost));
    }

    // ---------- protobuf round trip ----------

    TEST(MatrixFileSpecTests, ProtobufRoundTrip_StepAndLayerScalars_AllPreserved)
    {
        // All scalar fields survive to_protobuf/from_protobuf. FORM and
        // DIELECTRIC_TYPE survive numerically only because both directions
        // cast the raw integer (see the alignment defect pins below).
        TempDir tempDir("ProtoScalars");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=1\n"
            "ID=67890\n"
            "NAME=PCB\n"
            "}\n"
            "LAYER {\n"
            "ROW=11\n"
            "CONTEXT=BOARD\n"
            "TYPE=DIELECTRIC\n"
            "ID=123459\n"
            "NAME=DIELECTRIC_4\n"
            "POLARITY=POSITIVE\n"
            "DIELECTRIC_TYPE=CORE\n"
            "DIELECTRIC_NAME=FR4 CORE Material\n"
            "FORM=RIGID\n"
            "CU_TOP=123458\n"
            "CU_BOTTOM=123460\n"
            "REF=123458\n"
            "START_NAME=LAYER-1\n"
            "END_NAME=LAYER-8\n"
            "OLD_NAME=old\n"
            "ADD_TYPE=SUB\n"
            "COLOR=304050\n"
            "}\n");

        MatrixFile original;
        ASSERT_TRUE(original.Parse(dir));
        auto message = original.to_protobuf();
        ASSERT_NE(message, nullptr);

        MatrixFile roundTripped;
        roundTripped.from_protobuf(*message);

        ASSERT_EQ(1U, roundTripped.GetStepRecords().size());
        EXPECT_EQ(1U, step(roundTripped, 0).column);
        EXPECT_EQ(67890U, step(roundTripped, 0).id);
        EXPECT_EQ("PCB", step(roundTripped, 0).name);

        ASSERT_EQ(1U, roundTripped.GetLayerRecords().size());
        const auto& record = layer(roundTripped, 0);
        EXPECT_EQ(11, record.row);
        EXPECT_EQ(MatrixFile::LayerRecord::Context::Board, record.context);
        EXPECT_EQ(MatrixFile::LayerRecord::Type::Dielectric, record.type);
        EXPECT_EQ(123459U, record.id);
        EXPECT_EQ("DIELECTRIC_4", record.name);
        EXPECT_EQ(Odb::Lib::Polarity::Positive, record.polarity);
        EXPECT_EQ(MatrixFile::LayerRecord::DielectricType::Core, record.dielectricType);
        EXPECT_EQ("FR4 CORE Material", record.dielectricName);
        EXPECT_EQ(MatrixFile::LayerRecord::Form::Rigid, record.form);
        EXPECT_EQ(123458U, record.cuTop);
        EXPECT_EQ(123460U, record.cuBottom);
        EXPECT_EQ(123458U, record.ref);
        EXPECT_EQ("LAYER-1", record.startName);
        EXPECT_EQ("LAYER-8", record.endName);
        EXPECT_EQ("old", record.oldName);
        EXPECT_EQ("SUB", record.addType);
        EXPECT_FALSE(record.color.noPreference);
        EXPECT_EQ(30, record.color.red);
        EXPECT_EQ(40, record.color.green);
        EXPECT_EQ(50, record.color.blue);
    }

    TEST(MatrixFileSpecTests, ProtobufDecode_FormEnum_MeaningShiftsByOne)
    {
        // DOCUMENTED DEFECT: the C++ Form enum carries a leading NotSet --
        // NotSet=0, Rigid=1, Flex=2 (MatrixFile.h:80-85) -- while the proto
        // enum starts at its first real value -- Rigid=0, Flex=1
        // (OdbDesignLib/protoc/matrixfile.proto). from_protobuf blindly casts
        // the number (MatrixFile.cpp:509), so a spec-correct producer's
        // Flex (1) decodes as Rigid, and proto Rigid (0) decodes as NotSet.
        // Correct behaviour: map by enumerator name, not by number.
        ProtobufMatrixFile::LayerRecord message;
        message.set_form(ProtobufMatrixFile::LayerRecord::Flex);

        MatrixFile::LayerRecord record;
        record.from_protobuf(message);
        EXPECT_EQ(MatrixFile::LayerRecord::Form::Rigid, record.form); // should be Flex

        ProtobufMatrixFile::LayerRecord rigidMessage;
        rigidMessage.set_form(ProtobufMatrixFile::LayerRecord::Rigid);

        MatrixFile::LayerRecord rigidRecord;
        rigidRecord.from_protobuf(rigidMessage);
        EXPECT_EQ(MatrixFile::LayerRecord::Form::NotSet, rigidRecord.form); // should be Rigid
    }

    TEST(MatrixFileSpecTests, ProtobufEncode_FormEnum_EncodesShiftedValues)
    {
        // Same misalignment on the encode side (MatrixFile.cpp:483): C++ Rigid
        // (1) is emitted as the proto Flex enumerator value, C++ Flex (2) as
        // the value 2 which is OUTSIDE the proto enum {Rigid=0, Flex=1} --
        // a spec-correct consumer would read it as invalid.
        MatrixFile::LayerRecord rigid;
        rigid.form = MatrixFile::LayerRecord::Form::Rigid;
        auto rigidMessage = rigid.to_protobuf();
        ASSERT_NE(rigidMessage, nullptr);
        EXPECT_EQ(static_cast<int>(ProtobufMatrixFile::LayerRecord::Flex),
            static_cast<int>(rigidMessage->form())); // 1: wrong enumerator

        MatrixFile::LayerRecord flex;
        flex.form = MatrixFile::LayerRecord::Form::Flex;
        auto flexMessage = flex.to_protobuf();
        ASSERT_NE(flexMessage, nullptr);
        EXPECT_EQ(2, static_cast<int>(flexMessage->form())); // out of proto range
    }

    TEST(MatrixFileSpecTests, ProtobufDecode_DielectricTypeEnum_MeaningShiftsByOne)
    {
        // DOCUMENTED DEFECT: C++ DielectricType is NotSet=0, None=1, Prepreg=2,
        // Core=3 (MatrixFile.h:72-78) while the proto enum is None=0, Prepreg=1,
        // Core=2 (protoc/matrixfile.proto). from_protobuf casts the raw number
        // (MatrixFile.cpp:507): proto Core (2) decodes as Prepreg, proto None
        // (0) decodes as NotSet. Correct behaviour: map by enumerator name.
        ProtobufMatrixFile::LayerRecord coreMessage;
        coreMessage.set_dielectrictype(ProtobufMatrixFile::LayerRecord::Core);

        MatrixFile::LayerRecord coreRecord;
        coreRecord.from_protobuf(coreMessage);
        EXPECT_EQ(MatrixFile::LayerRecord::DielectricType::Prepreg, coreRecord.dielectricType); // should be Core

        ProtobufMatrixFile::LayerRecord noneMessage;
        noneMessage.set_dielectrictype(ProtobufMatrixFile::LayerRecord::None);

        MatrixFile::LayerRecord noneRecord;
        noneRecord.from_protobuf(noneMessage);
        EXPECT_EQ(MatrixFile::LayerRecord::DielectricType::NotSet, noneRecord.dielectricType); // should be None
    }

    TEST(MatrixFileSpecTests, ProtobufEncode_DielectricTypeEnum_EncodesShiftedValues)
    {
        // Encode side (MatrixFile.cpp:481): C++ None (1) is emitted as the
        // proto Prepreg enumerator value, C++ Prepreg (2) as the proto Core
        // enumerator value, and C++ Core (3) as the value 3 which is OUTSIDE
        // the proto enum {None=0, Prepreg=1, Core=2}.
        MatrixFile::LayerRecord none;
        none.dielectricType = MatrixFile::LayerRecord::DielectricType::None;
        auto noneMessage = none.to_protobuf();
        ASSERT_NE(noneMessage, nullptr);
        EXPECT_EQ(static_cast<int>(ProtobufMatrixFile::LayerRecord::Prepreg),
            static_cast<int>(noneMessage->dielectrictype())); // 1: wrong enumerator

        MatrixFile::LayerRecord prepreg;
        prepreg.dielectricType = MatrixFile::LayerRecord::DielectricType::Prepreg;
        auto prepregMessage = prepreg.to_protobuf();
        ASSERT_NE(prepregMessage, nullptr);
        EXPECT_EQ(static_cast<int>(ProtobufMatrixFile::LayerRecord::Core),
            static_cast<int>(prepregMessage->dielectrictype())); // 2: wrong enumerator

        MatrixFile::LayerRecord core;
        core.dielectricType = MatrixFile::LayerRecord::DielectricType::Core;
        auto coreMessage = core.to_protobuf();
        ASSERT_NE(coreMessage, nullptr);
        EXPECT_EQ(3, static_cast<int>(coreMessage->dielectrictype())); // out of proto range
    }

    TEST(MatrixFileSpecTests, ProtobufRoundTrip_AlignedEnums_Preserved)
    {
        // Positive control: LayerRecord::Type (13 values), Context (2) and the
        // shared Polarity enum are numerically aligned between C++ and proto,
        // so every value round trips with its meaning intact. If a proto
        // regeneration renumbers these, this test catches it.
        for (int typeValue = 0; typeValue <= 12; ++typeValue)
        {
            MatrixFile::LayerRecord record;
            record.type = static_cast<MatrixFile::LayerRecord::Type>(typeValue);
            auto message = record.to_protobuf();
            ASSERT_NE(message, nullptr);
            EXPECT_EQ(typeValue, static_cast<int>(message->type()));

            MatrixFile::LayerRecord restored;
            restored.from_protobuf(*message);
            EXPECT_EQ(typeValue, static_cast<int>(restored.type));
        }

        for (int contextValue = 0; contextValue <= 1; ++contextValue)
        {
            MatrixFile::LayerRecord record;
            record.context = static_cast<MatrixFile::LayerRecord::Context>(contextValue);
            auto message = record.to_protobuf();
            ASSERT_NE(message, nullptr);

            MatrixFile::LayerRecord restored;
            restored.from_protobuf(*message);
            EXPECT_EQ(contextValue, static_cast<int>(restored.context));
        }

        for (int polarityValue = 0; polarityValue <= 1; ++polarityValue)
        {
            MatrixFile::LayerRecord record;
            record.polarity = static_cast<Odb::Lib::Polarity>(polarityValue);
            auto message = record.to_protobuf();
            ASSERT_NE(message, nullptr);
            EXPECT_EQ(polarityValue, static_cast<int>(message->polarity()));

            MatrixFile::LayerRecord restored;
            restored.from_protobuf(*message);
            EXPECT_EQ(polarityValue, static_cast<int>(restored.polarity));
        }
    }

    // ---------- Save / reparse (the writer is real) ----------

    TEST(MatrixFileSpecTests, Save_Reparse_StepRecords_RoundTrip)
    {
        // Save(std::ostream&) writes "STEP { ... }" blocks with COL/NAME/ID;
        // a genuine write-then-parse round trip must restore every field.
        // The second step has no ID line in the source, so it carries the
        // (unsigned)-1 sentinel -- which is written as 4294967295 and must
        // come back as the same value.
        TempDir tempDir("SaveSteps_Source");
        const auto dir = writeMatrix(tempDir,
            "STEP {\n"
            "COL=1\n"
            "ID=67890\n"
            "NAME=PCB\n"
            "}\n"
            "STEP {\n"
            "COL=2\n"
            "NAME=PANEL\n"
            "}\n");

        MatrixFile original;
        ASSERT_TRUE(original.Parse(dir));
        ASSERT_EQ(2U, original.GetStepRecords().size());

        TempDir outDir("SaveSteps_Out");
        {
            std::ofstream out(outDir.path() / "matrix", std::ios::trunc | std::ios::binary);
            ASSERT_TRUE(original.Save(out));
        }

        MatrixFile reparsed;
        ASSERT_TRUE(reparsed.Parse(outDir.path()));
        ASSERT_EQ(2U, reparsed.GetStepRecords().size());

        EXPECT_EQ(1U, step(reparsed, 0).column);
        EXPECT_EQ(67890U, step(reparsed, 0).id);
        EXPECT_EQ("PCB", step(reparsed, 0).name);
        EXPECT_EQ(2U, step(reparsed, 1).column);
        EXPECT_EQ(UINT_MAX, step(reparsed, 1).id);
        EXPECT_EQ("PANEL", step(reparsed, 1).name);
        EXPECT_EQ(0U, reparsed.GetLayerRecords().size());
    }

    TEST(MatrixFileSpecTests, Save_Reparse_LayerRecords_RoundTrip)
    {
        // A full dielectric record (spec example values, p.63) plus a bare
        // record keeping its unset optionals: every field must survive the
        // Save/Parse round trip. Note what the saved bytes contain: Save writes
        // "CU_TOP=", "CU_BOTTOM=" and "REF=" with NO value while the member holds
        // the (unsigned int)-1 sentinel (MatrixFile.cpp:425-442) and writes ID
        // unconditionally (MatrixFile.cpp:448), so only the id appears in the
        // file as 4294967295; cuTop/cuBottom/ref survive because the valueless
        // attributes are skipped on re-parse and the struct defaults stand.
        // The no-preference color is written as "0" (p.67).
        TempDir tempDir("SaveLayers_Source");
        const auto dir = writeMatrix(tempDir,
            "LAYER {\n"
            "ROW=11\n"
            "CONTEXT=BOARD\n"
            "TYPE=DIELECTRIC\n"
            "ID=123459\n"
            "NAME=DIELECTRIC_4\n"
            "POLARITY=POSITIVE\n"
            "DIELECTRIC_TYPE=CORE\n"
            "DIELECTRIC_NAME=FR4 CORE Material\n"
            "FORM=RIGID\n"
            "CU_TOP=123458\n"
            "CU_BOTTOM=123460\n"
            "REF=123458\n"
            "START_NAME=LAYER-1\n"
            "END_NAME=LAYER-8\n"
            "OLD_NAME=old\n"
            "ADD_TYPE=SUB\n"
            "COLOR=304050\n"
            "}\n"
            "LAYER {\n"
            "ROW=12\n"
            "CONTEXT=MISC\n"
            "TYPE=DOCUMENT\n"
            "NAME=BOARD-OUTLINE.DOC\n"
            "POLARITY=NEGATIVE\n"
            "}\n");

        MatrixFile original;
        ASSERT_TRUE(original.Parse(dir));
        ASSERT_EQ(2U, original.GetLayerRecords().size());

        TempDir outDir("SaveLayers_Out");
        {
            std::ofstream out(outDir.path() / "matrix", std::ios::trunc | std::ios::binary);
            ASSERT_TRUE(original.Save(out));
        }

        MatrixFile reparsed;
        ASSERT_TRUE(reparsed.Parse(outDir.path()));
        ASSERT_EQ(2U, reparsed.GetLayerRecords().size());

        const auto& dielectric = layer(reparsed, 0);
        EXPECT_EQ(11, dielectric.row);
        EXPECT_EQ(MatrixFile::LayerRecord::Context::Board, dielectric.context);
        EXPECT_EQ(MatrixFile::LayerRecord::Type::Dielectric, dielectric.type);
        EXPECT_EQ(123459U, dielectric.id);
        EXPECT_EQ("DIELECTRIC_4", dielectric.name);
        EXPECT_EQ(Odb::Lib::Polarity::Positive, dielectric.polarity);
        EXPECT_EQ(MatrixFile::LayerRecord::DielectricType::Core, dielectric.dielectricType);
        EXPECT_EQ("FR4 CORE Material", dielectric.dielectricName);
        EXPECT_EQ(MatrixFile::LayerRecord::Form::Rigid, dielectric.form);
        EXPECT_EQ(123458U, dielectric.cuTop);
        EXPECT_EQ(123460U, dielectric.cuBottom);
        EXPECT_EQ(123458U, dielectric.ref);
        EXPECT_EQ("LAYER-1", dielectric.startName);
        EXPECT_EQ("LAYER-8", dielectric.endName);
        EXPECT_EQ("old", dielectric.oldName);
        EXPECT_EQ("SUB", dielectric.addType);
        EXPECT_FALSE(dielectric.color.noPreference);
        EXPECT_EQ(30, dielectric.color.red);
        EXPECT_EQ(40, dielectric.color.green);
        EXPECT_EQ(50, dielectric.color.blue);

        // the bare record: unset optionals stay unset after the round trip
        const auto& bare = layer(reparsed, 1);
        EXPECT_EQ(12, bare.row);
        EXPECT_EQ(MatrixFile::LayerRecord::Context::Misc, bare.context);
        EXPECT_EQ(MatrixFile::LayerRecord::Type::Document, bare.type);
        EXPECT_EQ("BOARD-OUTLINE.DOC", bare.name);
        EXPECT_EQ(Odb::Lib::Polarity::Negative, bare.polarity);
        EXPECT_EQ(MatrixFile::LayerRecord::DielectricType::NotSet, bare.dielectricType);
        EXPECT_EQ(MatrixFile::LayerRecord::Form::NotSet, bare.form);
        EXPECT_EQ(UINT_MAX, bare.cuTop);
        EXPECT_EQ(UINT_MAX, bare.cuBottom);
        EXPECT_EQ(UINT_MAX, bare.ref);
        EXPECT_EQ(UINT_MAX, bare.id);
        EXPECT_EQ("", bare.dielectricName);
        EXPECT_EQ("", bare.startName);
        EXPECT_EQ("", bare.endName);
        EXPECT_EQ("", bare.oldName);
        EXPECT_EQ("", bare.addType);
        EXPECT_TRUE(bare.color.noPreference);
    }
}
