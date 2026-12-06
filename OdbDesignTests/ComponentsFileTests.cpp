// Specification-driven tests for <layer_name>/components (ComponentsFile).
//
// ODB++ spec 8.1 U4, "Layer Entities / <layer_name>/components
// (Components)", pp. 149-154: component layers are uniquely named
// comp_+_top / comp_+_bot (p.149); the file holds the UNITS directive
// ("The UNITS directive is required.", p.149), the @/& component attribute
// lookup tables (p.151, "must be placed before the first CMP record"),
// CMP component records (p.152: CMP <pkg_ref> <x> <y> <rot> <mirror>
// <comp_name> <part_name>[;<attributes>[;ID=<id>]], mirror "N for not
// mirrored, M for mirrored"), PRP component property records (p.153:
// PRP <name> '<value>' n1 n2 ...), TOP component toeprint records
// (p.153: TOP <pin_index> <x> <y> <rot> <mirror> <net_num> <subnet_num>
// <toeprint_name>) and the BOM DATA description records CPN, PKG, IPN,
// DSC, VPL_VND, VPL_MPN, VND and MPN (pp.153-154; an MPN line carries
// "<qualify status> <chosen status> <mpn>", e.g. "MPN 0 Y 4N35S").
// "Unique ID" (p.30) defines the ;ID=<id> record trailer. LNFILE, QLF,
// CHS and PRIORITY appear in the alternate-parts example (p.154).
//
// Every test writes a synthetic components file into its own RAII temp
// directory (Odb::Test::Utils::TestUtils::createManagedTempDirectory;
// removed recursively on every exit path -- nothing is left under /tmp),
// parses it through the real ComponentsFile::Parse, and asserts values
// computed independently from the spec grammar or the standard library.
// Per plan section 5.8 the Save() implementation is a no-op stub and is
// deliberately NOT exercised. Protobuf maps are only ever iterated, never
// find()/at()'d (issue #599).
//
// Known crash classes NOT exercised (reported to the maintainer, same
// policy as the EdaDataFile suite's orphan-SNT note):
//   - a PRP line with no active CMP record dereferences the null
//     current-component pointer (ComponentsFile.cpp:564)
//   - a TOP line with no active CMP record dereferences the same null
//     pointer (ComponentsFile.cpp:614)
//   - a CMP line whose numeric fields stop early (e.g. "CMP 0 1.0")
//     leaves the mirror char uninitialized before it is read
//     (ComponentsFile.cpp:467-469) -- undefined behavior.
//
// DOCUMENTED DEFECTS pinned below (each asserts the CURRENT behaviour,
// starts its comment with DOCUMENTED DEFECT, and flips when fixed):
//   D1  CPN value discarded; every BOM record is registered under the
//       empty cpn key, so multiple BOM sections overwrite each other
//       (ComponentsFile.cpp:616-633 never reads the customer part number).
//   D2  PKG BOM line has no parser branch at all; pkg stays empty
//       (no "PKG" branch in ComponentsFile::Parse).
//   D3  MPN line stores only the first token (the qualify status "0")
//       as mpn; the actual manufacturer part number is the third token
//       per spec p.154 (ComponentsFile.cpp:750).
//   D4  DSC value is truncated at the first space; the spec example
//       (p.150) shows descriptions containing spaces, e.g.
//       "DSC 16-ETSSOP FAN1654" (ComponentsFile.cpp:671-677).
//   D5  Bare VPL_VND / VPL_MPN lines throw parse_error, yet the spec's
//       own example file (p.150) contains bare "VPL_VND" and "VPL_MPN"
//       lines (ComponentsFile.cpp:693, 712).

#include "FileModel/Design/ComponentsFile.h"
#include "FileModel/Design/ComponentHeightTracer.h"
#include "FileModel/Design/FileArchive.h"
#include "FileModel/parse_error.h"
#include "FileModel/invalid_odb_error.h"
#include "Fixtures/IsolatedDesignArchive.h"
#include "Fixtures/TestUtils.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <typeinfo>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace Odb::Test
{
	using Odb::Lib::BoardSide;
	using Odb::Lib::FileModel::Design::ComponentHeightTracer;
	using Odb::Lib::FileModel::Design::ComponentsFile;
	using Odb::Lib::FileModel::Design::FileArchive;
	using ProtobufComponentsFile = Odb::Lib::Protobuf::ComponentsFile;

	namespace
	{
		// RAII layer directory: <tmp>/<randomized prefix>/comp_+_top (or
		// comp_+_bot), removed recursively on every exit path. The random
		// suffix from createManagedTempDirectory keeps concurrent test
		// processes from ever colliding on a path.
		class ComponentsLayerDir
		{
		public:
			explicit ComponentsLayerDir(const std::string& tag,
				const std::string& layerName = ComponentsFile::TOP_COMPONENTS_LAYER_NAME)
				: m_pRoot(Utils::TestUtils::createManagedTempDirectory("componentsfile_" + tag))
				, m_layerName(layerName)
			{
				std::filesystem::create_directories(layerDir());
			}

			std::filesystem::path layerDir() const
			{
				return m_pRoot->path() / m_layerName;
			}

			void writeFile(const std::string& contents, const std::string& filename = "components")
			{
				std::ofstream out(layerDir() / filename, std::ios::trunc);
				out << contents;
			}

			ComponentsLayerDir(const ComponentsLayerDir&) = delete;
			ComponentsLayerDir& operator=(const ComponentsLayerDir&) = delete;

		private:
			std::unique_ptr<Utils::TestUtils::TempResource> m_pRoot;
			std::string m_layerName;
		};

		// Snapshot a component's attribute lookup table (a std::map, so plain
		// copies are fine; the protobuf map sibling is iterated only).
		std::map<std::string, std::string> snapshotLookupTable(const ComponentsFile::ComponentRecord& component)
		{
			std::map<std::string, std::string> table;
			for (const auto& kv : component.GetAttributeLookupTable())
			{
				table[kv.first] = kv.second;
			}
			return table;
		}

		// Snapshot the file-level @/& tables by copying the vectors.
		void expectVectorsEqual(const std::vector<std::string>& actual,
			const std::vector<std::string>& expected)
		{
			ASSERT_EQ(actual.size(), expected.size());
			for (std::size_t i = 0; i < expected.size(); ++i)
			{
				EXPECT_EQ(actual.at(i), expected.at(i)) << "index " << i;
			}
		}
	}

	// ------------------------------------------------------------------
	// File-level directives (UNITS / ID / @ / &): spec pp.149-151
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, Parse_FileLevelDirectives_ExtractsUnitsIdAttributeTables)
	{
		// Values straight from the spec's example file (pp.149-150).
		ComponentsLayerDir dir("file_level");
		dir.writeFile(
			"UNITS=INCH\n"
			"ID=48\n"
			"#\n"
			"#Component attribute names\n"
			"#\n"
			"@0 .comp_height\n"
			"@1 .comp_mount_type\n"
			"@2 .comp_type2\n"
			"#\n"
			"#Component attribute text strings\n"
			"#\n"
			"&0 chip\n"
			"&1 ga\n"
			"&2 smt-misc\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		EXPECT_EQ(components.GetUnits(), "INCH");

		auto message = components.to_protobuf();
		ASSERT_NE(message, nullptr);
		EXPECT_EQ(message->id(), 48U);
		EXPECT_EQ(message->units(), "INCH");

		expectVectorsEqual(components.GetAttributeNames(),
			{ ".comp_height", ".comp_mount_type", ".comp_type2" });
		expectVectorsEqual(components.GetAttributeTextValues(),
			{ "chip", "ga", "smt-misc" });
	}

	TEST(ComponentsFileTests, Parse_UnrecognizedRecords_SilentlyIgnored)
	{
		// The alternate-parts example (spec p.154) carries LNFILE, QLF, CHS
		// and PRIORITY records inside the components-file grammar family;
		// the parser has no branch for them (and none for a lowercase
		// "cmp" prefix match), so such lines are silently skipped --
		// contrast StepHdrFile, which throws on unknown keys.
		ComponentsLayerDir dir("unrecognized_lines");
		dir.writeFile(
			"LNFILE 51 name_of_bom_file.txt\n"
			"QLF 0\n"
			"CHS 1\n"
			"PRIORITY 1\n"
			"cmp 0 1.0 2.0 0.0 n lc pb\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		EXPECT_TRUE(components.GetComponentRecords().empty());
		EXPECT_TRUE(components.GetAttributeNames().empty());
		EXPECT_TRUE(components.GetAttributeTextValues().empty());
		EXPECT_TRUE(components.GetBomDescriptionRecordsByCpn().empty());
	}

	TEST(ComponentsFileTests, Parse_UnitsDirectiveAbsent_ToleratedWithEmptyUnits)
	{
		// spec p.149: "The UNITS directive is required." The parser does not
		// enforce it; a file without UNITS parses with empty units. Pinned
		// as the observed tolerance so an enforcement change is deliberate.
		ComponentsLayerDir dir("units_absent");
		dir.writeFile("CMP 0 0 0 0 N A P\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));
		EXPECT_EQ(components.GetUnits(), "");
	}

	TEST(ComponentsFileTests, Parse_IdDirectiveAbsent_FileIdIsSentinel)
	{
		// ComponentsFile() initializes m_id to (unsigned int)-1; with no ID
		// line the sentinel reaches the wire unchanged.
		ComponentsLayerDir dir("id_absent");
		dir.writeFile("UNITS=MM\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));
		EXPECT_EQ(components.to_protobuf()->id(),
			std::numeric_limits<std::uint32_t>::max());
	}

	TEST(ComponentsFileTests, Parse_IdDirectiveBoundaryValues_Accepted)
	{
		ComponentsLayerDir dirZero("id_zero");
		dirZero.writeFile("ID=0\n");

		ComponentsFile componentsZero;
		ASSERT_TRUE(componentsZero.Parse(dirZero.layerDir()));
		EXPECT_EQ(componentsZero.to_protobuf()->id(), 0U);

		ComponentsLayerDir dirMax("id_uint32_max");
		dirMax.writeFile("ID=4294967295\n");

		ComponentsFile componentsMax;
		ASSERT_TRUE(componentsMax.Parse(dirMax.layerDir()));
		EXPECT_EQ(componentsMax.to_protobuf()->id(),
			std::numeric_limits<std::uint32_t>::max());
	}

	TEST(ComponentsFileTests, Parse_MalformedIdDirective_NonNumeric_ThrowsSlicedStdException)
	{
		// std::stoul throws std::invalid_argument for "abc"; the generic
		// catch clause rethrows with `throw e` (ComponentsFile.cpp:786-793),
		// slicing the concrete type to std::exception. Pinned on the dynamic
		// type, so it flips when the concrete exception gets through unsliced.
		ComponentsLayerDir dir("id_bad_alpha");
		dir.writeFile("ID=abc\n");

		ComponentsFile components;
		try
		{
			components.Parse(dir.layerDir());
			FAIL() << "Parse was expected to throw";
		}
		catch (const std::invalid_argument&)
		{
			FAIL() << "invalid_argument reached the caller unsliced: update this pin";
		}
		catch (const std::exception& e)
		{
			EXPECT_EQ(typeid(e), typeid(std::exception));
		}
	}

	TEST(ComponentsFileTests, Parse_MalformedIdDirective_OutOfRange_ThrowsSlicedStdException)
	{
		// std::stoul throws std::out_of_range beyond unsigned long range;
		// sliced to std::exception by the generic catch clause. Pinned on the
		// dynamic type, as above.
		ComponentsLayerDir dir("id_overflow");
		dir.writeFile("ID=99999999999999999999\n");

		ComponentsFile components;
		try
		{
			components.Parse(dir.layerDir());
			FAIL() << "Parse was expected to throw";
		}
		catch (const std::out_of_range&)
		{
			FAIL() << "out_of_range reached the caller unsliced: update this pin";
		}
		catch (const std::exception& e)
		{
			EXPECT_EQ(typeid(e), typeid(std::exception));
		}
	}

	TEST(ComponentsFileTests, Parse_MalformedUnitsDirective_ThrowsParseError)
	{
		// "UNITS" without "=<value>" fails the second getline on '='.
		ComponentsLayerDir dir("units_alone");
		dir.writeFile("UNITS\n");

		ComponentsFile components;
		EXPECT_THROW(components.Parse(dir.layerDir()),
			Odb::Lib::FileModel::parse_error);
	}

	TEST(ComponentsFileTests, Parse_MalformedAttributeNameDirective_ThrowsParseError)
	{
		// "@0" with no attribute name fails the second getline on ' '
		// (spec p.151: "@ <index> <attribute name>").
		ComponentsLayerDir dir("attr_name_alone");
		dir.writeFile("@0\n");

		ComponentsFile components;
		EXPECT_THROW(components.Parse(dir.layerDir()),
			Odb::Lib::FileModel::parse_error);
	}

	TEST(ComponentsFileTests, Parse_MalformedAttributeTextDirective_ThrowsParseError)
	{
		// "&1" with no text string fails the second getline on ' '
		// (spec p.151: "& <index> <text string>").
		ComponentsLayerDir dir("attr_text_alone");
		dir.writeFile("&1\n");

		ComponentsFile components;
		EXPECT_THROW(components.Parse(dir.layerDir()),
			Odb::Lib::FileModel::parse_error);
	}

	TEST(ComponentsFileTests, Parse_CommentsAndBlankLines_Skipped)
	{
		// The spec example file (p.149-150) interleaves "#" comment lines
		// (some naming record tokens inside the comment text) and blanks.
		ComponentsLayerDir dir("comments");
		dir.writeFile(
			"# comment mentioning CMP PRP TOP CPN tokens\n"
			"\n"
			"UNITS=MM\n"
			"# another with = signs and @ & markers\n"
			"\n"
			"CMP 0 0 0 0 N C P\n"
			"\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));
		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		EXPECT_EQ(components.GetComponentRecords().at(0)->compName, "C");
	}

	// ------------------------------------------------------------------
	// Layer directory handling: spec p.149
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, Parse_TopComponentsLayer_SideIsTop)
	{
		// spec p.149: component layers are uniquely named comp_+_top and
		// comp_+_bot, one per board side.
		ComponentsLayerDir dir("top_side", ComponentsFile::TOP_COMPONENTS_LAYER_NAME);
		dir.writeFile("UNITS=INCH\nCMP 0 0 0 0 N C P\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));
		EXPECT_EQ(components.GetSide(), BoardSide::Top);
		EXPECT_EQ(components.to_protobuf()->side(),
			Odb::Lib::Protobuf::BoardSide::Top);
	}

	TEST(ComponentsFileTests, Parse_BottomComponentsLayer_SideIsBottom)
	{
		ComponentsLayerDir dir("bottom_side", ComponentsFile::BOTTOM_COMPONENTS_LAYER_NAME);
		dir.writeFile("UNITS=INCH\nCMP 0 0 0 0 N C P\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));
		EXPECT_EQ(components.GetSide(), BoardSide::Bottom);
		EXPECT_EQ(components.to_protobuf()->side(),
			Odb::Lib::Protobuf::BoardSide::Bottom);
	}

	TEST(ComponentsFileTests, Parse_NonComponentsLayerDirectory_SucceedsWithEmptyState)
	{
		// spec p.149: only comp_+_top / comp_+_bot are component layers.
		// A layer directory with any other name is not a components layer:
		// Parse returns true immediately with untouched state -- even with
		// a stray "components" file sitting in the directory.
		ComponentsLayerDir dir("other_layer", "soldermask");
		dir.writeFile("UNITS=INCH\nCMP 0 0 0 0 N C P\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		EXPECT_EQ(components.GetSide(), BoardSide::BsNone);
		EXPECT_EQ(components.GetLayerName(), "soldermask");
		EXPECT_EQ(components.GetUnits(), "");
		EXPECT_TRUE(components.GetComponentRecords().empty());
		EXPECT_TRUE(components.GetAttributeNames().empty());
		EXPECT_TRUE(components.GetAttributeTextValues().empty());
		EXPECT_TRUE(components.GetBomDescriptionRecordsByCpn().empty());
	}

	TEST(ComponentsFileTests, Parse_AlternateComponentsFilenames_Parsed)
	{
		// The parser accepts components / components2 / components3
		// (COMPONENTS_FILENAMES). Real corpora ship components2 alongside
		// components; each alternate must be found when it is the only one.
		ComponentsLayerDir dirAlt2("alt_components2");
		dirAlt2.writeFile("UNITS=MM\nCMP 1 0 0 0 N FROM2 P2\n", "components2");

		ComponentsFile components2;
		ASSERT_TRUE(components2.Parse(dirAlt2.layerDir()));
		ASSERT_EQ(components2.GetComponentRecords().size(), 1U);
		EXPECT_EQ(components2.GetComponentRecords().at(0)->compName, "FROM2");

		ComponentsLayerDir dirAlt3("alt_components3");
		dirAlt3.writeFile("UNITS=MM\nCMP 2 0 0 0 N FROM3 P3\n", "components3");

		ComponentsFile components3;
		ASSERT_TRUE(components3.Parse(dirAlt3.layerDir()));
		ASSERT_EQ(components3.GetComponentRecords().size(), 1U);
		EXPECT_EQ(components3.GetComponentRecords().at(0)->compName, "FROM3");
	}

	TEST(ComponentsFileTests, Parse_CanonicalFilenamePreferred_OverAlternates)
	{
		// When "components" exists it wins over "components2" (the search
		// order of COMPONENTS_FILENAMES), so only its records appear --
		// never a merge of both files.
		ComponentsLayerDir dir("canonical_preferred");
		dir.writeFile("UNITS=MM\nCMP 0 0 0 0 N CANON P\n");
		dir.writeFile("UNITS=MM\nCMP 1 0 0 0 N ALT2 P\n", "components2");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));
		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		EXPECT_EQ(components.GetComponentRecords().at(0)->compName, "CANON");
	}

	TEST(ComponentsFileTests, Parse_MissingComponentsFile_ThrowsSlicedStdException)
	{
		// An existing comp_+_top directory without a components file throws
		// invalid_odb_error ("components file does not exist"); the generic
		// catch clause rethrows with `throw e` (ComponentsFile.cpp:786-793),
		// slicing it to std::exception. Pinned on the dynamic type, so it
		// flips when the concrete exception gets through unsliced.
		ComponentsLayerDir dir("missing_file");
		ComponentsFile components;
		try
		{
			components.Parse(dir.layerDir());
			FAIL() << "Parse was expected to throw";
		}
		catch (const Odb::Lib::FileModel::invalid_odb_error&)
		{
			FAIL() << "invalid_odb_error reached the caller unsliced: update this pin";
		}
		catch (const std::exception& e)
		{
			EXPECT_EQ(typeid(e), typeid(std::exception));
		}
	}

	TEST(ComponentsFileTests, Parse_Getters_ReportDirectoryPathAndLayerName)
	{
		ComponentsLayerDir dir("getters");
		dir.writeFile("UNITS=MM\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		EXPECT_EQ(components.GetDirectory(), dir.layerDir());
		EXPECT_EQ(components.GetPath(), dir.layerDir() / "components");
		EXPECT_EQ(components.GetLayerName(), ComponentsFile::TOP_COMPONENTS_LAYER_NAME);
	}

	// ------------------------------------------------------------------
	// CMP component records: spec pp.151-152
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, Parse_ComponentRecord_ExtractsSpecExampleFields)
	{
		// Grammar (spec p.152): CMP <pkg_ref> <x> <y> <rot> <mirror>
		// <comp_name> <part_name>[;<attributes>[;ID=<id>]]. Values modeled
		// on the corpus line
		// "CMP 48 1.6755908 0.9277626 90.0 N R56 1000-0243 ;0=0.010236,1=1,2=9,3=0;ID=3896".
		// Attribute assignments are "a comma separated list" (p.152);
		// ID=<id> "assigns a unique identifier to the component" (p.152,
		// p.30). rot is "in degrees, clockwise" (p.152).
		ComponentsLayerDir dir("cmp_example");
		dir.writeFile(
			"UNITS=INCH\n"
			"CMP 48 1.6755908 0.9277626 90.0 N R56 1000-0243 ;0=0.010236,1=1,2=9,3=0;ID=3896\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& records = components.GetComponentRecords();
		ASSERT_EQ(records.size(), 1U);
		const auto& component = *records.at(0);

		EXPECT_EQ(component.pkgRef, 48U);
		EXPECT_DOUBLE_EQ(component.locationX, 1.6755908);
		EXPECT_DOUBLE_EQ(component.locationY, 0.9277626);
		EXPECT_DOUBLE_EQ(component.rotation, 90.0);
		EXPECT_FALSE(component.mirror);
		EXPECT_EQ(component.compName, "R56");
		EXPECT_EQ(component.partName, "1000-0243");
		EXPECT_EQ(component.index, 0U);

		ASSERT_TRUE(component.id.has_value());
		EXPECT_EQ(*component.id, 3896U);

		const auto table = snapshotLookupTable(component);
		ASSERT_EQ(table.size(), 4U);
		EXPECT_EQ(table.at("0"), "0.010236");
		EXPECT_EQ(table.at("1"), "1");
		EXPECT_EQ(table.at("2"), "9");
		EXPECT_EQ(table.at("3"), "0");
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_AttributeAssignments_StoredAsIndexKeys)
	{
		// The spec's worked example (pp.151-152):
		//   "CMP 0 1.55 8.9 270.0 N J10 2300046 ;0,2=0,3=1"
		// with @0 .no_pop / @2 .desc1 / @3 .comp_mount_type and
		// &0 "Internally created connector":
		//   "0"   BOOLEAN -> .no_pop = TRUE
		//   "2=0" TEXT    -> .desc1 = text string index 0
		//   "3=1" OPTION  -> .comp_mount_type = SMT
		// The parser stores the raw index -> value mapping without joining
		// the @/& tables -- that joining is the consumer's job. The lookup
		// API therefore exposes exactly these keys and values.
		ComponentsLayerDir dir("cmp_spec_attrs");
		dir.writeFile(
			"UNITS=INCH\n"
			"CMP 0 1.55 8.9 270.0 N J10 2300046 ;0,2=0,3=1\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		const auto table = snapshotLookupTable(*components.GetComponentRecords().at(0));
		ASSERT_EQ(table.size(), 3U);
		EXPECT_EQ(table.at("0"), "");   // BOOLEAN assignment: set, empty value
		EXPECT_EQ(table.at("2"), "0");  // TEXT: text-string index
		EXPECT_EQ(table.at("3"), "1");  // OPTION: option index

		EXPECT_DOUBLE_EQ(components.GetComponentRecords().at(0)->locationX, 1.55);
		EXPECT_DOUBLE_EQ(components.GetComponentRecords().at(0)->locationY, 8.9);
		EXPECT_DOUBLE_EQ(components.GetComponentRecords().at(0)->rotation, 270.0);
		EXPECT_EQ(components.GetComponentRecords().at(0)->compName, "J10");
		EXPECT_EQ(components.GetComponentRecords().at(0)->partName, "2300046");
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_MirrorFlag_StrictUppercaseM)
	{
		// spec p.152: mirror is "N for not mirrored, M for mirrored". The
		// CMP branch accepts ONLY the uppercase 'M' (mirror == 'M',
		// ComponentsFile.cpp:469) -- note the TOP branch additionally
		// tolerates lowercase 'm'; the asymmetry is pinned in both suites.
		ComponentsLayerDir dir("cmp_mirror");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C_not_mirrored P\n"
			"CMP 1 0 0 0 M C_mirrored P\n"
			"CMP 2 0 0 0 m C_lowercase_m P\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetComponentRecords().size(), 3U);
		EXPECT_FALSE(components.GetComponentRecords().at(0)->mirror);
		EXPECT_TRUE(components.GetComponentRecords().at(1)->mirror);
		// 'm' is any non-'M' character for CMP: not mirrored (strict)
		EXPECT_FALSE(components.GetComponentRecords().at(2)->mirror);
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_NoTrailer_IdUnsetAndTableEmpty)
	{
		// ";<attributes>[;ID=<id>]" is optional (p.152 grammar); a CMP with
		// no trailer must parse and leave both id and the table empty.
		ComponentsLayerDir dir("cmp_no_trailer");
		dir.writeFile("UNITS=MM\nCMP 2 1.0 2.0 0.0 N R1 P1\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		const auto& component = *components.GetComponentRecords().at(0);
		EXPECT_FALSE(component.id.has_value());
		EXPECT_TRUE(component.GetAttributeLookupTable().empty());
		EXPECT_EQ(component.pkgRef, 2U);
		EXPECT_EQ(component.compName, "R1");
		EXPECT_EQ(component.partName, "P1");
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_ZeroId_PresencePreserved)
	{
		// Boundary: ";;ID=0" is a real, present id (proto3 optional must
		// keep has_id() true -- "absent stays absent, 0 is a value").
		// The two-semicolon form is required: with a single ';' the uid is
		// misrouted (see the single-semicolon defect pin below).
		ComponentsLayerDir dir("cmp_id_zero");
		dir.writeFile("UNITS=MM\nCMP 0 0 0 0 N C P ;;ID=0\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		ASSERT_TRUE(components.GetComponentRecords().at(0)->id.has_value());
		EXPECT_EQ(*components.GetComponentRecords().at(0)->id, 0U);

		auto message = components.to_protobuf();
		ASSERT_EQ(message->componentrecords_size(), 1);
		EXPECT_TRUE(message->componentrecords(0).has_id());
		EXPECT_EQ(message->componentrecords(0).id(), 0U);
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_DoubleSemicolonTrailer_IdExtracted)
	{
		// ";;ID=<uid>" (empty attributes section + id section) is the
		// common real-world spelling; the uid must land in the typed id,
		// never in the attribute map (AttributeLookupTable.cpp decision D3).
		ComponentsLayerDir dir("cmp_double_semicolon");
		dir.writeFile("UNITS=MM\nCMP 5 0 0 0 N C P ;;ID=1030\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		const auto& component = *components.GetComponentRecords().at(0);
		ASSERT_TRUE(component.id.has_value());
		EXPECT_EQ(*component.id, 1030U);
		EXPECT_TRUE(component.GetAttributeLookupTable().empty());
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_InvalidIdValues_IdStaysUnset)
	{
		// The id value is parsed with std::from_chars (strict): partial
		// values ("5abc"), negative values ("-5") and out-of-range values
		// all leave the id unset instead of failing the record parse
		// (AttributeLookupTable.cpp:70-85 comment).
		ComponentsLayerDir dir("cmp_bad_ids");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C_partial P ;;ID=5abc\n"
			"CMP 1 0 0 0 N C_negative P ;;ID=-5\n"
			"CMP 2 0 0 0 N C_overflow P ;;ID=99999999999999\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& records = components.GetComponentRecords();
		ASSERT_EQ(records.size(), 3U);
		EXPECT_FALSE(records.at(0)->id.has_value());
		EXPECT_FALSE(records.at(1)->id.has_value());
		EXPECT_FALSE(records.at(2)->id.has_value());
		EXPECT_TRUE(records.at(0)->GetAttributeLookupTable().empty());
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_SingleSemicolonIdTrailer_LandsAsFakeIdAttribute)
	{
		// DOCUMENTED DEFECT: the CMP grammar (spec p.152) is
		// "<part_name>[;<attributes>[;ID=<id>]]", so a component with no
		// attributes and only a uid still needs the two-semicolon form
		// (";;ID=<id>"). The one-semicolon spelling ";ID=<id>" shifts every
		// section one left inside ParseAttributeLookupTable (everything
		// before the first ';' is skipped): "ID=<uid>" is parsed as the
		// ATTRIBUTES section, so the uid lands in the lookup table as a
		// fake "ID" attribute and the typed id stays unset. Same shared
		// misroute pinned for NET/PKG records in the EdaDataFile suite;
		// the real corpora all use the ";;ID=" form, which is correct.
		ComponentsLayerDir dir("cmp_single_semicolon_id");
		dir.writeFile("UNITS=MM\nCMP 0 0 0 0 N C P ;ID=1030\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		const auto& component = *components.GetComponentRecords().at(0);
		EXPECT_FALSE(component.id.has_value()); // defect: uid never reaches the typed field

		const auto table = snapshotLookupTable(component);
		ASSERT_EQ(table.size(), 1U);
		EXPECT_EQ(table.at("ID"), "1030"); // defect: uid posing as an attribute
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_EmptyIdValue_ThrowsParseError)
	{
		// "ID=" with an empty value fails the value getline in the third
		// section and fails the whole record parse (AttributeLookupTable
		// treats it like any malformed name=value pair).
		ComponentsLayerDir dir("cmp_empty_id");
		dir.writeFile("UNITS=MM\nCMP 0 0 0 0 N C P ;;ID=\n");

		ComponentsFile components;
		EXPECT_THROW(components.Parse(dir.layerDir()),
			Odb::Lib::FileModel::parse_error);
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_NonIdThirdSection_KeptAsAttribute)
	{
		// An out-of-spec third section whose name is not "ID" is kept as an
		// attribute rather than silently dropped (AttributeLookupTable.cpp
		// else-branch). ";0=1;9=2": attrs {"0":"1"}, third section {"9":"2"}.
		ComponentsLayerDir dir("cmp_third_section");
		dir.writeFile("UNITS=MM\nCMP 0 0 0 0 N C P ;0=1;9=2\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		const auto table = snapshotLookupTable(*components.GetComponentRecords().at(0));
		ASSERT_EQ(table.size(), 2U);
		EXPECT_EQ(table.at("0"), "1");
		EXPECT_EQ(table.at("9"), "2");
	}

	TEST(ComponentsFileTests, Parse_ComponentRecord_TrailerWithoutSemicolon_Ignored)
	{
		// A trailing token without any ';' carries no attribute sections:
		// the "content before the first semicolon" is skipped by design and
		// the parse succeeds with an empty table and no id.
		ComponentsLayerDir dir("cmp_trailer_no_semicolon");
		dir.writeFile("UNITS=MM\nCMP 7 1 2 0 N A B garbage\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		const auto& component = *components.GetComponentRecords().at(0);
		EXPECT_FALSE(component.id.has_value());
		EXPECT_TRUE(component.GetAttributeLookupTable().empty());
		EXPECT_EQ(component.pkgRef, 7U);
	}

	TEST(ComponentsFileTests, Parse_ComponentRecords_IndicesSequentialAndEofFinalized)
	{
		// Every CMP opens a new record and closes the previous one (spec
		// p.152: each CMP line is followed by its PRP/TOP children); the
		// last record is finalized at end of file (ComponentsFile.cpp:769-775).
		// Indices are assigned from m_componentRecords.size() at creation.
		ComponentsLayerDir dir("cmp_indices");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C1 P1\n"
			"CMP 0 0 0 0 N C2 P2\n"
			"CMP 0 0 0 0 N C3 P3\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& records = components.GetComponentRecords();
		ASSERT_EQ(records.size(), 3U);
		EXPECT_EQ(records.at(0)->index, 0U);
		EXPECT_EQ(records.at(1)->index, 1U);
		EXPECT_EQ(records.at(2)->index, 2U);
		EXPECT_EQ(records.at(0)->compName, "C1");
		EXPECT_EQ(records.at(2)->compName, "C3"); // EOF finalization kept the last record
	}

	// ------------------------------------------------------------------
	// TOP toeprint records: spec p.153
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, Parse_ToeprintRecord_ExtractsSpecExampleFields)
	{
		// Grammar (spec p.153): TOP <pin_index> <x> <y> <rot> <mirror>
		// <net_num> <subnet_num> <toeprint_name>. pin_index "starts with the
		// numerical value of 0" and "should not be mistaken for the pin
		// name"; net_num "corresponds to the sequence of the NET records in
		// the eda/data file" (first NET is net_num 0); subnet_num is the
		// SNT number in the referenced net. Line from the spec example
		// (p.150): "TOP 3 6.568 5.1528 0.0 N 2 779 4".
		ComponentsLayerDir dir("top_example");
		dir.writeFile(
			"UNITS=INCH\n"
			"CMP 0 1.55 8.9 270.0 N J10 2300046\n"
			"TOP 3 6.568 5.1528 0.0 N 2 779 4\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		const auto& toeprints = components.GetComponentRecords().at(0)->m_toeprintRecords;
		ASSERT_EQ(toeprints.size(), 1U);

		const auto& toeprint = *toeprints.at(0);
		EXPECT_EQ(toeprint.pinNumber, 3U);
		EXPECT_DOUBLE_EQ(toeprint.locationX, 6.568);
		EXPECT_DOUBLE_EQ(toeprint.locationY, 5.1528);
		EXPECT_DOUBLE_EQ(toeprint.rotation, 0.0);
		EXPECT_FALSE(toeprint.mirror);
		EXPECT_EQ(toeprint.netNumber, 2U);
		EXPECT_EQ(toeprint.subnetNumber, 779U);
		EXPECT_EQ(toeprint.name, "4");
	}

	TEST(ComponentsFileTests, Parse_ToeprintRecord_LowercaseMirror_Tolerated)
	{
		// The TOP branch accepts 'M' or 'm' (ComponentsFile.cpp:584) --
		// wider than the spec's "N/M" (p.153) and wider than the CMP
		// branch's strict 'M'. Pinned so the asymmetry is deliberate.
		ComponentsLayerDir dir("top_mirror");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C P\n"
			"TOP 0 0 0 0 M 1 1 upper\n"
			"TOP 1 0 0 0 m 1 1 lower\n"
			"TOP 2 0 0 0 N 1 1 plain\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& toeprints = components.GetComponentRecords().at(0)->m_toeprintRecords;
		ASSERT_EQ(toeprints.size(), 3U);
		EXPECT_TRUE(toeprints.at(0)->mirror);
		EXPECT_TRUE(toeprints.at(1)->mirror);
		EXPECT_FALSE(toeprints.at(2)->mirror);
	}

	TEST(ComponentsFileTests, Parse_ToeprintRecord_NegativeNetAndSubnet_AllowedAsUnsignedWrap)
	{
		// net_num -1 / subnet_num -1 (unconnected pins in real corpora) are
		// read into unsigned members: "-1" wraps to the unsigned max
		// (well-defined num_get behaviour), which the parser detects
		// explicitly and allows (ComponentsFile.cpp:587-610,
		// m_allowToepintNetNumbersOfNegative1 = true). net_num 0 is the
		// first NET boundary (spec p.153).
		ComponentsLayerDir dir("top_negative_nums");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C P\n"
			"TOP 0 1.0 2.0 0.0 N -1 -1 unconnected\n"
			"TOP 1 1.0 2.0 0.0 N 0 0 first_net\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& toeprints = components.GetComponentRecords().at(0)->m_toeprintRecords;
		ASSERT_EQ(toeprints.size(), 2U);
		EXPECT_EQ(toeprints.at(0)->netNumber, std::numeric_limits<unsigned int>::max());
		EXPECT_EQ(toeprints.at(0)->subnetNumber, std::numeric_limits<unsigned int>::max());
		EXPECT_EQ(toeprints.at(1)->netNumber, 0U);
		EXPECT_EQ(toeprints.at(1)->subnetNumber, 0U);
	}

	TEST(ComponentsFileTests, Parse_ToeprintRecord_MissingName_Tolerated)
	{
		// <toeprint_name> has no explicit validity check: a TOP line ending
		// after subnet_num parses with an empty name (documented tolerance;
		// a failed extraction clears the string).
		ComponentsLayerDir dir("top_no_name");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C P\n"
			"TOP 0 1.0 2.0 0.0 N 1 1\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& toeprints = components.GetComponentRecords().at(0)->m_toeprintRecords;
		ASSERT_EQ(toeprints.size(), 1U);
		EXPECT_EQ(toeprints.at(0)->name, "");
	}

	TEST(ComponentsFileTests, Parse_ToeprintRecords_CollectedInOrderUnderComponent)
	{
		// spec p.152: each CMP line is followed by 0 or more TOP records;
		// they must stay in file order on that component.
		ComponentsLayerDir dir("top_order");
		dir.writeFile(
			"UNITS=INCH\n"
			"CMP 48 1.6755908 0.9277626 90.0 N R56 1000-0243\n"
			"TOP 1 1.6755908 0.9173295 90.0 N 20 44 2\n"
			"TOP 0 1.6755908 0.9381957 90.0 N 190 4 1\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& toeprints = components.GetComponentRecords().at(0)->m_toeprintRecords;
		ASSERT_EQ(toeprints.size(), 2U);
		EXPECT_EQ(toeprints.at(0)->pinNumber, 1U);
		EXPECT_EQ(toeprints.at(0)->netNumber, 20U);
		EXPECT_EQ(toeprints.at(0)->subnetNumber, 44U);
		EXPECT_EQ(toeprints.at(0)->name, "2");
		EXPECT_EQ(toeprints.at(1)->pinNumber, 0U);
		EXPECT_EQ(toeprints.at(1)->netNumber, 190U);
		EXPECT_EQ(toeprints.at(1)->subnetNumber, 4U);
	}

	// ------------------------------------------------------------------
	// PRP property records: spec p.153
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, Parse_PropertyRecord_QuotedValueAndFloats)
	{
		// spec p.153: "PRP <name> '<value>' n1 n2 ..." -- a name, a quoted
		// string value and "0 or more floating numbers".
		ComponentsLayerDir dir("prp_floats");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C P\n"
			"PRP TOLER '5%' 1.5 2.25\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& properties = components.GetComponentRecords().at(0)->m_propertyRecords;
		ASSERT_EQ(properties.size(), 1U);
		EXPECT_EQ(properties.at(0)->name, "TOLER");
		EXPECT_EQ(properties.at(0)->value, "5%");
		ASSERT_EQ(properties.at(0)->floatValues.size(), 2U);
		EXPECT_DOUBLE_EQ(properties.at(0)->floatValues.at(0), 1.5);
		EXPECT_DOUBLE_EQ(properties.at(0)->floatValues.at(1), 2.25);
	}

	TEST(ComponentsFileTests, Parse_PropertyRecord_EmptyQuotedValue_IsEmpty)
	{
		ComponentsLayerDir dir("prp_empty_value");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C P\n"
			"PRP DRILL_ORIGIN ''\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& properties = components.GetComponentRecords().at(0)->m_propertyRecords;
		ASSERT_EQ(properties.size(), 1U);
		EXPECT_EQ(properties.at(0)->name, "DRILL_ORIGIN");
		EXPECT_EQ(properties.at(0)->value, "");
		EXPECT_TRUE(properties.at(0)->floatValues.empty());
	}

	TEST(ComponentsFileTests, Parse_PropertyRecord_UnquotedValue_LandsInValue)
	{
		// A value without quotes is accepted as-is (no quote stripping).
		ComponentsLayerDir dir("prp_unquoted");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C P\n"
			"PRP FIXED 6.3\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& properties = components.GetComponentRecords().at(0)->m_propertyRecords;
		ASSERT_EQ(properties.size(), 1U);
		EXPECT_EQ(properties.at(0)->name, "FIXED");
		EXPECT_EQ(properties.at(0)->value, "6.3");
		EXPECT_TRUE(properties.at(0)->floatValues.empty());
	}

	TEST(ComponentsFileTests, Parse_PropertyRecord_MultiWordQuotedValue_TruncatedAtFirstWord)
	{
		// DOCUMENTED TOLERANCE (same parser family behaviour as the
		// EdaDataFile PRP notes): whitespace inside a quoted value splits
		// into stream tokens, so "'RES R;3K3'" keeps only "RES" and the
		// rest of the words are dropped (they are not numbers, so they
		// yield no floatValues either). Pinned so a value-reassembly fix
		// flips this deliberately.
		ComponentsLayerDir dir("prp_multiword");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C P\n"
			"PRP PART_LABEL 'RES R;3K3'\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& properties = components.GetComponentRecords().at(0)->m_propertyRecords;
		ASSERT_EQ(properties.size(), 1U);
		EXPECT_EQ(properties.at(0)->value, "RES");
		EXPECT_TRUE(properties.at(0)->floatValues.empty());
	}

	TEST(ComponentsFileTests, Parse_PropertyRecord_QuoteSeparatedFromValue_ReassemblesFirstWord)
	{
		// The parser explicitly handles the opening quote arriving as its
		// own token ("PRP NAME ' spaced'"): it eats the bare "'" and then
		// strips the trailing quote from the next token.
		ComponentsLayerDir dir("prp_leading_quote");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C P\n"
			"PRP NOTE ' spaced'\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& properties = components.GetComponentRecords().at(0)->m_propertyRecords;
		ASSERT_EQ(properties.size(), 1U);
		EXPECT_EQ(properties.at(0)->value, "spaced");
	}

	TEST(ComponentsFileTests, Parse_PropertyRecord_MissingName_ThrowsParseError)
	{
		// "PRP" alone: the property name extraction fails (spec p.153
		// requires <name>).
		ComponentsLayerDir dir("prp_no_name");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N C P\n"
			"PRP\n");

		ComponentsFile components;
		EXPECT_THROW(components.Parse(dir.layerDir()),
			Odb::Lib::FileModel::parse_error);
	}

	TEST(ComponentsFileTests, Parse_PropertyRecords_AttachToOwningComponent)
	{
		// spec p.152: PRP records belong to the CMP line they follow (even
		// when interleaved with that CMP's TOP records); the next CMP
		// starts a fresh child list. ComponentsFile itself has no top-level
		// property list -- every PRP must land on a component.
		ComponentsLayerDir dir("prp_attachment");
		dir.writeFile(
			"UNITS=MM\n"
			"CMP 0 0 0 0 N A PA\n"
			"PRP FIRST '1'\n"
			"TOP 0 0 0 0 N 1 1 p0\n"
			"PRP AFTER_TOP '2'\n"
			"CMP 1 0 0 0 N B PB\n"
			"PRP SECOND '3'\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& records = components.GetComponentRecords();
		ASSERT_EQ(records.size(), 2U);

		const auto& firstProperties = records.at(0)->m_propertyRecords;
		ASSERT_EQ(firstProperties.size(), 2U);
		EXPECT_EQ(firstProperties.at(0)->name, "FIRST");
		EXPECT_EQ(firstProperties.at(1)->name, "AFTER_TOP");

		const auto& secondProperties = records.at(1)->m_propertyRecords;
		ASSERT_EQ(secondProperties.size(), 1U);
		EXPECT_EQ(secondProperties.at(0)->name, "SECOND");
	}

	// ------------------------------------------------------------------
	// BOM description records: spec pp.153-154
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, Parse_BomSection_VendorAndManufacturerFieldsExtracted)
	{
		// Fields per spec p.154: CPN customer part number, PKG package
		// name, IPN internal part number, DSC descriptions, VPL_VND /
		// VPL_MPN external vendor part library entries, VND manufacturer,
		// MPN manufacturer part number. Values modeled on the corpus
		// section for CPN 1000-0243. The record is registered under its
		// cpn key (currently the empty string -- see the D1 defect pins).
		ComponentsLayerDir dir("bom_full_section");
		dir.writeFile(
			"UNITS=MM\n"
			"CPN 1000-0243\n"
			"PKG K0201_HD\n"
			"IPN 1019473\n"
			"DSC cap\n"
			"VPL_VND MURATA\n"
			"VPL_MPN LQP03TN2N5B02\n"
			"VND MURATA\n"
			"MPN 0 Y LQP03TN2N5B02\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& bomByCpn = components.GetBomDescriptionRecordsByCpn();
		ASSERT_EQ(bomByCpn.size(), 1U);

		const auto& bom = *bomByCpn.at("");
		// DOCUMENTED DEFECT (D1): spec p.154 defines CPN as the customer
		// part number and the line is "CPN 1000-0243", but the CPN branch
		// (ComponentsFile.cpp:616-633) never reads the value: cpn is "".
		EXPECT_EQ(bom.cpn, "");
		// DOCUMENTED DEFECT (D2): spec p.154 defines PKG as the package
		// name; no parser branch exists for the "PKG" line, so pkg is "".
		EXPECT_EQ(bom.pkg, "");
		EXPECT_EQ(bom.ipn, "1019473");
		ASSERT_EQ(bom.descriptions.size(), 1U);
		EXPECT_EQ(bom.descriptions.at(0), "cap");
		EXPECT_EQ(bom.vpl_vnd, "MURATA");
		EXPECT_EQ(bom.vpl_mpn, "LQP03TN2N5B02");
		EXPECT_EQ(bom.vnd, "MURATA");
		// DOCUMENTED DEFECT (D3): spec p.154 defines the MPN line as
		// "<qualify status> <chosen status> <mpn>" (e.g. "MPN 0 Y 4N35S");
		// the parser stores only the first token, so mpn holds the qualify
		// status "0" instead of "LQP03TN2N5B02" (ComponentsFile.cpp:750).
		EXPECT_EQ(bom.mpn, "0");
	}

	TEST(ComponentsFileTests, Parse_BomCpnValue_DiscardedRecordKeyedEmptyString)
	{
		// DOCUMENTED DEFECT (D1, focused): "CPN <customer part number>"
		// (spec p.154 example p.150 "CPN M62X971EL7") -- the value is
		// discarded, so the record's cpn field and its map key are both "".
		// The keyed lookup API cannot ever return a record by part number.
		ComponentsLayerDir dir("bom_cpn_discarded");
		dir.writeFile("UNITS=MM\nCPN M62X971EL7\nIPN internal\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& bomByCpn = components.GetBomDescriptionRecordsByCpn();
		ASSERT_EQ(bomByCpn.size(), 1U);
		EXPECT_EQ(bomByCpn.count("M62X971EL7"), 0U); // std::map count is fine
		const auto& bom = *bomByCpn.at("");
		EXPECT_EQ(bom.cpn, "");
		EXPECT_EQ(bom.ipn, "internal");
	}

	TEST(ComponentsFileTests, Parse_BomMultipleSections_OverwriteAtEmptyCpnKey)
	{
		// DOCUMENTED DEFECT (D1, data loss): two BOM sections are both
		// registered under the same empty cpn key, so the second overwrites
		// the first and the map keeps only ONE record. Spec p.154 expects
		// one section per (alternate part of a) CPN -- the corpus has
		// hundreds. The first section's data is silently lost.
		ComponentsLayerDir dir("bom_overwrite");
		dir.writeFile(
			"UNITS=MM\n"
			"CPN FIRST-CODE\n"
			"IPN first-internal\n"
			"CPN SECOND-CODE\n"
			"IPN second-internal\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& bomByCpn = components.GetBomDescriptionRecordsByCpn();
		ASSERT_EQ(bomByCpn.size(), 1U); // both sections collapsed into one entry
		EXPECT_EQ(bomByCpn.count("FIRST-CODE"), 0U);
		EXPECT_EQ(bomByCpn.count("SECOND-CODE"), 0U);
		EXPECT_EQ(bomByCpn.at("")->ipn, "second-internal"); // only the last survives
	}

	TEST(ComponentsFileTests, Parse_BomPkgLine_SilentlyIgnored)
	{
		// DOCUMENTED DEFECT (D2, focused): "PKG <package name>" (spec
		// p.154) matches no parser branch, so the line is skipped like an
		// unknown record and pkg stays empty -- the package name from the
		// BOM section is lost, while the parse still succeeds.
		ComponentsLayerDir dir("bom_pkg_ignored");
		dir.writeFile("UNITS=MM\nCPN c\nPKG K0201_HD\nIPN i\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& bomByCpn = components.GetBomDescriptionRecordsByCpn();
		ASSERT_EQ(bomByCpn.size(), 1U);
		EXPECT_EQ(bomByCpn.at("")->pkg, "");
	}

	TEST(ComponentsFileTests, Parse_BomMpnLine_StoresQualifyTokenNotPartNumber)
	{
		// DOCUMENTED DEFECT (D3, focused): spec p.154, "MPN 0 Y 4N35S for a
		// CPN component whose qualification is unknown (0), that is the
		// chosen component (1), with a manufacturer part number of 4N35S".
		// The parser reads one token, so mpn == "0" -- the qualify status
		// -- and the actual part number is dropped.
		ComponentsLayerDir dir("bom_mpn_qualify");
		dir.writeFile("UNITS=MM\nCPN c\nMPN 0 Y 4N35S\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetBomDescriptionRecordsByCpn().size(), 1U);
		EXPECT_EQ(components.GetBomDescriptionRecordsByCpn().at("")->mpn, "0");
	}

	TEST(ComponentsFileTests, Parse_BomDscLine_TruncatedAtFirstSpace)
	{
		// DOCUMENTED DEFECT (D4, focused): the spec example file (p.150)
		// carries "DSC 16-ETSSOP FAN1654" and "DSC B3258 22UF 6.3V" --
		// descriptions containing spaces. The parser reads a single token,
		// so the description is truncated at the first space and the
		// remaining words are dropped.
		ComponentsLayerDir dir("bom_dsc_truncated");
		dir.writeFile("UNITS=MM\nCPN c\nDSC 16-ETSSOP FAN1654\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& descriptions = components.GetBomDescriptionRecordsByCpn().at("")->descriptions;
		ASSERT_EQ(descriptions.size(), 1U);
		EXPECT_EQ(descriptions.at(0), "16-ETSSOP");
		EXPECT_EQ(descriptions.at(0).find("FAN1654"), std::string::npos);
	}

	TEST(ComponentsFileTests, Parse_BomMultipleDscLines_CollectedAsList)
	{
		// spec p.154: DSC -- "Unlimited number of descriptions"; each DSC
		// line appends one entry.
		ComponentsLayerDir dir("bom_dsc_list");
		dir.writeFile(
			"UNITS=MM\n"
			"CPN c\n"
			"DSC first\n"
			"DSC second\n"
			"DSC third\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& descriptions = components.GetBomDescriptionRecordsByCpn().at("")->descriptions;
		ASSERT_EQ(descriptions.size(), 3U);
		EXPECT_EQ(descriptions.at(0), "first");
		EXPECT_EQ(descriptions.at(1), "second");
		EXPECT_EQ(descriptions.at(2), "third");
	}

	TEST(ComponentsFileTests, Parse_BomBareIpn_ToleratedEmpty)
	{
		// The spec example file (p.150) contains bare "IPN" lines (no
		// value); the IPN branch treats a failed read as allowed
		// (ComponentsFile.cpp:649-653), so ipn stays empty and the parse
		// succeeds.
		ComponentsLayerDir dir("bom_bare_ipn");
		dir.writeFile("UNITS=MM\nCPN c\nIPN\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		ASSERT_EQ(components.GetBomDescriptionRecordsByCpn().size(), 1U);
		EXPECT_EQ(components.GetBomDescriptionRecordsByCpn().at("")->ipn, "");
	}

	TEST(ComponentsFileTests, Parse_BomBareVendorLines_ThrowsParseError)
	{
		// DOCUMENTED DEFECT (D5): the spec example file (p.150) contains
		// BARE "VPL_VND" and "VPL_MPN" lines (no value) for CPN
		// IZZ5FH7FX7 -- but those branches throw on a missing value
		// (ComponentsFile.cpp:693, 712), so the spec's own example file
		// fails to parse. Pinned; flips when empty values are tolerated.
		ComponentsLayerDir dirVplVnd("bom_bare_vpl_vnd");
		dirVplVnd.writeFile("UNITS=MM\nCPN c\nVPL_VND\n");

		ComponentsFile componentsVplVnd;
		EXPECT_THROW(componentsVplVnd.Parse(dirVplVnd.layerDir()),
			Odb::Lib::FileModel::parse_error);

		ComponentsLayerDir dirVplMpn("bom_bare_vpl_mpn");
		dirVplMpn.writeFile("UNITS=MM\nCPN c\nVPL_MPN\n");

		ComponentsFile componentsVplMpn;
		EXPECT_THROW(componentsVplMpn.Parse(dirVplMpn.layerDir()),
			Odb::Lib::FileModel::parse_error);
	}

	TEST(ComponentsFileTests, Parse_BomChildrenWithoutActiveCpn_ThrowParseError)
	{
		// IPN/DSC/VPL_VND/VPL_MPN/VND/MPN are BOM-section children (spec
		// p.154); without an active CPN record the parser rejects each of
		// them (ComponentsFile.cpp null-checks on pCurrentBomDescriptionRecord).
		// (PRP/TOP children of CMP have NO such check -- that null
		// dereference is a crash class documented in the file header and
		// deliberately not exercised.)
		const std::vector<std::pair<std::string, std::string>> orphans = {
			{ "ipn", "IPN some-value\n" },
			{ "dsc", "DSC some-value\n" },
			{ "vpl_vnd", "VPL_VND SOMEVND\n" },
			{ "vpl_mpn", "VPL_MPN SOMEMPN\n" },
			{ "vnd", "VND SOMEVND\n" },
			{ "mpn", "MPN 0 Y SOMEMPN\n" },
		};

		int caseIndex = 0;
		for (const auto& [tag, line] : orphans)
		{
			ComponentsLayerDir dir("bom_orphan_" + std::to_string(caseIndex++));
			dir.writeFile("UNITS=MM\n" + line);

			ComponentsFile components;
			EXPECT_THROW(components.Parse(dir.layerDir()),
				Odb::Lib::FileModel::parse_error)
				<< "case " << tag << " was not rejected";
		}
	}

	TEST(ComponentsFileTests, Parse_BomSection_FinalizedAtEof)
	{
		// A BOM section open at end of file is registered without a
		// trailing CMP/CPN line (ComponentsFile.cpp:762-767).
		ComponentsLayerDir dir("bom_eof_finalize");
		dir.writeFile("UNITS=MM\nCPN last-section\nIPN eof-internal\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& bomByCpn = components.GetBomDescriptionRecordsByCpn();
		ASSERT_EQ(bomByCpn.size(), 1U);
		EXPECT_EQ(bomByCpn.at("")->ipn, "eof-internal");
	}

	TEST(ComponentsFileTests, Parse_ComponentBomComponent_TransitionsFinalizeBoth)
	{
		// Transitions per ComponentsFile.cpp: a CPN section does NOT close
		// the open CMP record; the next CMP closes the open BOM record and
		// the open CMP record; EOF closes both leftovers. This mirrors the
		// corpus layout "CMP ... TOPs ... PRPs ... BOM section ... CMP ...".
		ComponentsLayerDir dir("transitions");
		dir.writeFile(
			"UNITS=INCH\n"
			"CMP 0 1.0 1.0 0.0 N U1 PART_A ;;ID=100\n"
			"TOP 0 1.0 2.0 0.0 N 5 6 pin_a\n"
			"CPN 1000-0243\n"
			"IPN INTERNAL-9\n"
			"CMP 1 2.0 2.0 0.0 N U2 PART_B\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& records = components.GetComponentRecords();
		ASSERT_EQ(records.size(), 2U);
		EXPECT_EQ(records.at(0)->compName, "U1");
		EXPECT_EQ(records.at(1)->compName, "U2");
		EXPECT_EQ(records.at(0)->index, 0U);
		EXPECT_EQ(records.at(1)->index, 1U);

		ASSERT_EQ(records.at(0)->m_toeprintRecords.size(), 1U);
		EXPECT_EQ(records.at(0)->m_toeprintRecords.at(0)->name, "pin_a");
		ASSERT_TRUE(records.at(0)->id.has_value());
		EXPECT_EQ(*records.at(0)->id, 100U);
		EXPECT_FALSE(records.at(1)->id.has_value());

		const auto& bomByCpn = components.GetBomDescriptionRecordsByCpn();
		ASSERT_EQ(bomByCpn.size(), 1U);
		EXPECT_EQ(bomByCpn.at("")->ipn, "INTERNAL-9");
	}

	// ------------------------------------------------------------------
	// .comp_height end to end
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, Parse_CompHeightAttribute_EndToEndLookup)
	{
		// .comp_height is the system attribute carrying component height
		// (spec p.207 lists system attributes for Entity = Comp.; the
		// corpus convention puts it at index 0). End to end: the @0 name,
		// the CMP assignment ";0=<height>" and the lookup-table read the
		// consumers (ComponentHeightTracer.logParseResult checks
		// attributeNames[0] == ".comp_height" and key "0") rely on. The
		// height string is independently interpreted with std::strtod.
		ComponentsLayerDir dir("comp_height");
		dir.writeFile(
			"UNITS=INCH\n"
			"@0 .comp_height\n"
			"@1 .comp_mount_type\n"
			"CMP 48 1.6755908 0.9277626 90.0 N R56 1000-0243 ;0=0.010236,1=1;ID=3896\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dir.layerDir()));

		const auto& attributeNames = components.GetAttributeNames();
		ASSERT_EQ(attributeNames.size(), 2U);
		EXPECT_EQ(attributeNames.at(0), ".comp_height"); // tracer contract: index 0

		ASSERT_EQ(components.GetComponentRecords().size(), 1U);
		const auto& component = *components.GetComponentRecords().at(0);
		const auto table = snapshotLookupTable(component);
		ASSERT_EQ(table.count("0"), 1U); // tracer contract: key "0" exists
		EXPECT_EQ(table.at("0"), "0.010236");

		// independent interpretation of the height string (stdlib oracle)
		EXPECT_DOUBLE_EQ(std::strtod(table.at("0").c_str(), nullptr), 0.010236);
		EXPECT_EQ(table.at("1"), "1"); // .comp_mount_type = SMT (spec p.152)

		ASSERT_TRUE(component.id.has_value());
		EXPECT_EQ(*component.id, 3896U);
	}

	// ------------------------------------------------------------------
	// Protobuf round trips (known vectors from the corpus/spec examples)
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, ProtobufRoundTrip_FullFile_PreservesDeepEquality)
	{
		ComponentsLayerDir dir("protobuf_roundtrip");
		dir.writeFile(
			"UNITS=INCH\n"
			"ID=48\n"
			"#\n"
			"@0 .comp_height\n"
			"@1 .comp_mount_type\n"
			"#\n"
			"&0 chip\n"
			"&1 ga\n"
			"#\n"
			"CMP 48 1.6755908 0.9277626 90.0 N R56 1000-0243 ;0=0.010236,1=1;ID=3896\n"
			"PRP PART_NO '1000-0243'\n"
			"PRP TOLER '5%' 1.5 2.25\n"
			"TOP 1 1.6755908 0.9173295 90.0 N 20 44 2\n"
			"TOP 0 1.6755908 0.9381957 90.0 M -1 4 1\n"
			"CMP 3 5.017 1.791 180.0 M C400 ??? ;3=1\n"
			"CPN 1000-0243\n"
			"PKG K0201_HD\n"
			"IPN 1019473\n"
			"DSC cap\n"
			"VPL_VND MURATA\n"
			"VPL_MPN LQP03TN2N5B02\n"
			"VND MURATA\n"
			"MPN 0 Y LQP03TN2N5B02\n");

		ComponentsFile original;
		ASSERT_TRUE(original.Parse(dir.layerDir()));
		auto originalMessage = original.to_protobuf();
		ASSERT_NE(originalMessage, nullptr);

		ComponentsFile roundTripped;
		roundTripped.from_protobuf(*originalMessage);
		auto roundTrippedMessage = roundTripped.to_protobuf();
		ASSERT_NE(roundTrippedMessage, nullptr);

		// NOTE: SerializeAsString equality is deliberately NOT used here.
		// Protobuf map serialization order is not deterministic across
		// independently built messages (observed: the attribute lookup
		// table entries of component 0 serialized in different relative
		// orders), so byte equality is not a valid oracle once any
		// message contains a map. Every field is instead compared against
		// independently known literals, plus the full C++ object below.
		EXPECT_EQ(roundTrippedMessage->units(), originalMessage->units());
		EXPECT_EQ(roundTrippedMessage->id(), originalMessage->id());
		EXPECT_EQ(roundTrippedMessage->side(), originalMessage->side());
		EXPECT_EQ(roundTrippedMessage->layername(), originalMessage->layername());
		EXPECT_EQ(roundTrippedMessage->directory(), originalMessage->directory());
		EXPECT_EQ(roundTrippedMessage->path(), originalMessage->path());
		ASSERT_EQ(roundTrippedMessage->attributenames_size(),
			originalMessage->attributenames_size());
		ASSERT_EQ(roundTrippedMessage->attributetextvalues_size(),
			originalMessage->attributetextvalues_size());

		EXPECT_EQ(roundTrippedMessage->units(), "INCH");
		EXPECT_EQ(roundTrippedMessage->id(), 48U);
		EXPECT_EQ(roundTrippedMessage->side(), Odb::Lib::Protobuf::BoardSide::Top);
		EXPECT_EQ(roundTrippedMessage->layername(), ComponentsFile::TOP_COMPONENTS_LAYER_NAME);
		EXPECT_EQ(roundTrippedMessage->directory(), dir.layerDir().string());
		EXPECT_EQ(roundTrippedMessage->path(), (dir.layerDir() / "components").string());

		ASSERT_EQ(roundTrippedMessage->attributenames_size(), 2);
		EXPECT_EQ(roundTrippedMessage->attributenames(0), ".comp_height");
		EXPECT_EQ(roundTrippedMessage->attributenames(1), ".comp_mount_type");
		ASSERT_EQ(roundTrippedMessage->attributetextvalues_size(), 2);
		EXPECT_EQ(roundTrippedMessage->attributetextvalues(1), "ga");

		ASSERT_EQ(roundTrippedMessage->componentrecords_size(), 2);

		const auto& component0 = roundTrippedMessage->componentrecords(0);
		EXPECT_EQ(component0.pkgref(), 48U);
		EXPECT_DOUBLE_EQ(component0.locationx(), 1.6755908);
		EXPECT_DOUBLE_EQ(component0.locationy(), 0.9277626);
		EXPECT_DOUBLE_EQ(component0.rotation(), 90.0);
		EXPECT_FALSE(component0.mirror());
		EXPECT_EQ(component0.compname(), "R56");
		EXPECT_EQ(component0.partname(), "1000-0243");
		EXPECT_EQ(component0.index(), 0U);
		EXPECT_TRUE(component0.has_id());
		EXPECT_EQ(component0.id(), 3896U);
		ASSERT_EQ(component0.propertyrecords_size(), 2);
		EXPECT_EQ(component0.propertyrecords(0).name(), "PART_NO");
		EXPECT_EQ(component0.propertyrecords(0).value(), "1000-0243");
		EXPECT_EQ(component0.propertyrecords(1).name(), "TOLER");
		EXPECT_EQ(component0.propertyrecords(1).value(), "5%");
		ASSERT_EQ(component0.propertyrecords(1).floatvalues_size(), 2);
		EXPECT_DOUBLE_EQ(component0.propertyrecords(1).floatvalues(1), 2.25);
		ASSERT_EQ(component0.toeprintrecords_size(), 2);
		EXPECT_EQ(component0.toeprintrecords(0).pinnumber(), 1U);
		EXPECT_EQ(component0.toeprintrecords(0).netnumber(), 20U);
		EXPECT_EQ(component0.toeprintrecords(0).subnetnumber(), 44U);
		EXPECT_EQ(component0.toeprintrecords(0).name(), "2");
		EXPECT_TRUE(component0.toeprintrecords(1).mirror());
		EXPECT_EQ(component0.toeprintrecords(1).netnumber(),
			std::numeric_limits<std::uint32_t>::max()); // -1 wrapped, preserved on the wire

		// attribute lookup table (protobuf map: iterate only, issue #599)
		std::map<std::string, std::string> table0;
		for (const auto& kv : component0.attributelookuptable())
		{
			table0[kv.first] = kv.second;
		}
		ASSERT_EQ(table0.size(), 2U);
		EXPECT_EQ(table0.at("0"), "0.010236");
		EXPECT_EQ(table0.at("1"), "1");

		const auto& component1 = roundTrippedMessage->componentrecords(1);
		EXPECT_EQ(component1.compname(), "C400");
		EXPECT_EQ(component1.partname(), "???");
		EXPECT_TRUE(component1.mirror());
		EXPECT_DOUBLE_EQ(component1.rotation(), 180.0);
		EXPECT_FALSE(component1.has_id()); // no ID= section: absent stays absent
		ASSERT_EQ(component1.toeprintrecords_size(), 0);
		std::map<std::string, std::string> table1;
		for (const auto& kv : component1.attributelookuptable())
		{
			table1[kv.first] = kv.second;
		}
		ASSERT_EQ(table1.size(), 1U);
		EXPECT_EQ(table1.at("3"), "1");

		// BOM map (protobuf map: iterate only)
		ASSERT_EQ(roundTrippedMessage->bomdescriptionrecordsbycpn_size(), 1);
		for (const auto& kv : roundTrippedMessage->bomdescriptionrecordsbycpn())
		{
			EXPECT_EQ(kv.first, ""); // DOCUMENTED DEFECT D1: keyed by empty cpn
			EXPECT_EQ(kv.second.ipn(), "1019473");
			EXPECT_EQ(kv.second.cpn(), "");     // D1
			EXPECT_EQ(kv.second.pkg(), "");     // D2
			EXPECT_EQ(kv.second.descriptions_size(), 1);
			EXPECT_EQ(kv.second.descriptions(0), "cap");
			EXPECT_EQ(kv.second.vpl_vnd(), "MURATA");
			EXPECT_EQ(kv.second.vpl_mpn(), "LQP03TN2N5B02");
			EXPECT_EQ(kv.second.vnd(), "MURATA");
			EXPECT_EQ(kv.second.mpn(), "0");    // D3
		}

		// C++ object equivalence beyond the protobuf spot checks
		ASSERT_EQ(roundTripped.GetComponentRecords().size(), 2U);
		const auto& rt0 = *roundTripped.GetComponentRecords().at(0);
		ASSERT_EQ(rt0.m_propertyRecords.size(), 2U);
		ASSERT_EQ(rt0.m_propertyRecords.at(1)->floatValues.size(), 2U);
		EXPECT_DOUBLE_EQ(rt0.m_propertyRecords.at(1)->floatValues.at(1), 2.25);
		ASSERT_EQ(rt0.m_toeprintRecords.size(), 2U);
		EXPECT_EQ(rt0.m_toeprintRecords.at(0)->pinNumber, 1U);
		EXPECT_EQ(rt0.m_toeprintRecords.at(0)->netNumber, 20U);
		EXPECT_EQ(rt0.m_toeprintRecords.at(1)->netNumber,
			std::numeric_limits<unsigned int>::max()); // -1 wrapped, preserved
		EXPECT_EQ(roundTripped.GetAttributeNames().size(), 2U);
		EXPECT_EQ(roundTripped.GetAttributeTextValues().size(), 2U);
		ASSERT_EQ(roundTripped.GetBomDescriptionRecordsByCpn().size(), 1U);
		EXPECT_EQ(roundTripped.GetBomDescriptionRecordsByCpn().at("")->ipn, "1019473");
	}

	TEST(ComponentsFileTests, ProtobufRoundTrip_AbsentOptionals_StayAbsent)
	{
		// A minimal file: every optional stays at its absent/zero state and
		// the round trip must not invent values.
		ComponentsLayerDir dir("roundtrip_absent");
		dir.writeFile("UNITS=MM\nCMP 0 1.5 2.5 0.0 N MIN P\n");

		ComponentsFile original;
		ASSERT_TRUE(original.Parse(dir.layerDir()));
		auto message = original.to_protobuf();
		ASSERT_NE(message, nullptr);

		EXPECT_EQ(message->attributenames_size(), 0);
		EXPECT_EQ(message->attributetextvalues_size(), 0);
		ASSERT_EQ(message->componentrecords_size(), 1);
		EXPECT_FALSE(message->componentrecords(0).has_id());
		EXPECT_EQ(message->componentrecords(0).propertyrecords_size(), 0);
		EXPECT_EQ(message->componentrecords(0).toeprintrecords_size(), 0);
		EXPECT_EQ(message->componentrecords(0).attributelookuptable_size(), 0);
		EXPECT_EQ(message->bomdescriptionrecordsbycpn_size(), 0);
		EXPECT_EQ(message->id(), std::numeric_limits<std::uint32_t>::max()); // sentinel

		ComponentsFile roundTripped;
		roundTripped.from_protobuf(*message);
		auto roundTrippedMessage = roundTripped.to_protobuf();

		ASSERT_EQ(roundTrippedMessage->componentrecords_size(), 1);
		EXPECT_FALSE(roundTrippedMessage->componentrecords(0).has_id());
		EXPECT_EQ(roundTrippedMessage->componentrecords(0).compname(), "MIN");
		EXPECT_EQ(roundTrippedMessage->componentrecords(0).pkgref(), 0U);
		EXPECT_EQ(roundTrippedMessage->bomdescriptionrecordsbycpn_size(), 0);
		EXPECT_EQ(roundTrippedMessage->id(), std::numeric_limits<std::uint32_t>::max());
	}

	// ------------------------------------------------------------------
	// Reused-object behaviour
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, Parse_ReusedObject_SecondParseAccumulatesState)
	{
		// DOCUMENTED CONTRACT: ComponentsFile::Parse never resets member
		// state, so a second Parse on the same object APPENDS component
		// records and attribute names and overwrites units/side/layer.
		// Production calls Parse exactly once per LayerDirectory
		// (LayerDirectory.cpp ParseComponentsFile); pinned so a reset-on-
		// parse change is a conscious decision.
		ComponentsLayerDir dirTop("reuse_top");
		dirTop.writeFile(
			"UNITS=INCH\n"
			"@0 .a_name\n"
			"CMP 0 0 0 0 N RA PA\n");

		ComponentsLayerDir dirBottom("reuse_bottom", ComponentsFile::BOTTOM_COMPONENTS_LAYER_NAME);
		dirBottom.writeFile(
			"UNITS=MM\n"
			"@0 .b_name\n"
			"CMP 1 0 0 0 N RB1 PB1\n"
			"CMP 2 0 0 0 N RB2 PB2\n");

		ComponentsFile components;
		ASSERT_TRUE(components.Parse(dirTop.layerDir()));
		ASSERT_EQ(components.GetComponentRecords().size(), 1U);

		ASSERT_TRUE(components.Parse(dirBottom.layerDir()));

		// records accumulated across both parses, indices keep increasing
		const auto& records = components.GetComponentRecords();
		ASSERT_EQ(records.size(), 3U);
		EXPECT_EQ(records.at(0)->compName, "RA");
		EXPECT_EQ(records.at(0)->index, 0U);
		EXPECT_EQ(records.at(1)->compName, "RB1");
		EXPECT_EQ(records.at(1)->index, 1U);
		EXPECT_EQ(records.at(2)->compName, "RB2");
		EXPECT_EQ(records.at(2)->index, 2U);

		// @ tables accumulated from both files
		expectVectorsEqual(components.GetAttributeNames(), { ".a_name", ".b_name" });

		// scalars overwritten by the second parse
		EXPECT_EQ(components.GetUnits(), "MM");
		EXPECT_EQ(components.GetSide(), BoardSide::Bottom);
		EXPECT_EQ(components.GetLayerName(), ComponentsFile::BOTTOM_COMPONENTS_LAYER_NAME);
	}

	// ------------------------------------------------------------------
	// ComponentHeightTracer (consumed by Parse and to_protobuf)
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, ComponentHeightTracer_TracedComponentAlwaysTraced)
	{
		// With the component explicitly registered, shouldTrace is true
		// regardless of the failure budget; with the budget at 0 an
		// untracked component is never traced. Both assertions are
		// independent of any accumulated failure count (deterministic
		// under --gtest_repeat). The default budget (20,
		// ComponentHeightTracer.cpp m_maxFailuresToTrace) is restored.
		auto& tracer = ComponentHeightTracer::instance();
		tracer.addComponentToTrace("CFTEST_TRACED_COMPONENT");

		EXPECT_TRUE(tracer.shouldTrace("CFTEST_TRACED_COMPONENT", 48U));

		tracer.setMaxFailuresToTrace(0);
		EXPECT_FALSE(tracer.shouldTrace("CFTEST_UNTRACKED_COMPONENT", 0U));

		tracer.setMaxFailuresToTrace(20); // documented default
	}

	TEST(ComponentsFileTests, ComponentHeightTracer_FailureLimit_GatesFailureTracing)
	{
		// shouldTraceFailure compares the accumulated failure count against
		// the budget; a budget of 0 disables it absolutely (even right
		// after markFailure), a maximal budget enables it. markFailure
		// itself must not throw.
		auto& tracer = ComponentHeightTracer::instance();

		tracer.setMaxFailuresToTrace(0);
		tracer.markFailure();
		EXPECT_FALSE(tracer.shouldTraceFailure());

		tracer.setMaxFailuresToTrace(std::numeric_limits<int>::max());
		EXPECT_TRUE(tracer.shouldTraceFailure());

		tracer.setMaxFailuresToTrace(20); // documented default
	}

	// ------------------------------------------------------------------
	// Real-corpus pin (through the FileArchive production pipeline)
	// ------------------------------------------------------------------

	TEST(ComponentsFileTests, RealDesigns_TopComponentsFile_ParsesCorpusFirstComponent)
	{
		// REAL-CORPUS pin: the main step's comp_+_top of
		// designodb_rigidflex.tgz has 610 CMP records; the first one is
		// "CMP 48 1.6755908 0.9277626 90.0 N R56 1000-0243
		// ;0=0.010236,1=1,2=9,3=0;ID=3896" with 21 PRP and 2 TOP children,
		// and the file-level ID=48 proves the canonical "components" file
		// was chosen over its identical-size "components2" twin (ID=974992).
		//
		// Parsed from an isolated copy: extraction happens next to the archive, and
		// the shared test-data directory stays read-only (it races under ctest -j).
		const auto pIsolated = Odb::Test::Fixtures::IsolatedDesignArchive::TryCopy("designodb_rigidflex.tgz");
		if (pIsolated == nullptr)
		{
			GTEST_SKIP() << "designodb_rigidflex.tgz not available (ODB_TEST_DATA_DIR unset or archive absent)";
		}

		FileArchive archive(pIsolated->path().string());
		ASSERT_TRUE(archive.ParseFileModel()) << "failed to parse designodb_rigidflex.tgz";

		const auto& stepsByName = archive.GetStepsByName();
		ASSERT_NE(stepsByName.find("cellular_flip-phone"), stepsByName.end())
			<< "main step missing from corpus archive";

		const auto* pTopComponents = stepsByName.at("cellular_flip-phone")->GetTopComponentsFile();
		ASSERT_NE(pTopComponents, nullptr);
		EXPECT_EQ(pTopComponents->GetSide(), BoardSide::Top);
		EXPECT_EQ(pTopComponents->GetUnits(), "INCH");
		EXPECT_EQ(pTopComponents->to_protobuf()->id(), 48U); // "components", not "components2"

		const auto& records = pTopComponents->GetComponentRecords();
		ASSERT_EQ(records.size(), 610U);

		const auto& first = *records.at(0);
		EXPECT_EQ(first.compName, "R56");
		EXPECT_EQ(first.partName, "1000-0243");
		EXPECT_EQ(first.pkgRef, 48U);
		EXPECT_DOUBLE_EQ(first.locationX, 1.6755908);
		EXPECT_DOUBLE_EQ(first.locationY, 0.9277626);
		EXPECT_DOUBLE_EQ(first.rotation, 90.0);
		EXPECT_FALSE(first.mirror);
		EXPECT_EQ(first.index, 0U);
		ASSERT_TRUE(first.id.has_value());
		EXPECT_EQ(*first.id, 3896U);

		ASSERT_EQ(first.m_propertyRecords.size(), 21U);
		EXPECT_EQ(first.m_propertyRecords.at(0)->name, "PART_NO");
		EXPECT_EQ(first.m_propertyRecords.at(0)->value, "1000-0243");

		ASSERT_EQ(first.m_toeprintRecords.size(), 2U);
		EXPECT_EQ(first.m_toeprintRecords.at(0)->pinNumber, 1U);
		EXPECT_EQ(first.m_toeprintRecords.at(0)->netNumber, 20U);
		EXPECT_EQ(first.m_toeprintRecords.at(0)->subnetNumber, 44U);
		EXPECT_EQ(first.m_toeprintRecords.at(1)->pinNumber, 0U);
		EXPECT_EQ(first.m_toeprintRecords.at(1)->netNumber, 190U);

		// .comp_height at index 0 with the height value under key "0"
		const auto& attributeNames = pTopComponents->GetAttributeNames();
		ASSERT_EQ(attributeNames.size(), 4U);
		EXPECT_EQ(attributeNames.at(0), ".comp_height");
		EXPECT_EQ(attributeNames.at(1), ".comp_mount_type");

		const auto table = snapshotLookupTable(first);
		EXPECT_EQ(table.at("0"), "0.010236");
		EXPECT_EQ(table.at("1"), "1");
		EXPECT_EQ(table.at("2"), "9");
		EXPECT_EQ(table.at("3"), "0");
	}
}
