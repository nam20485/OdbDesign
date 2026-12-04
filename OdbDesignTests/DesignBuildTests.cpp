// DesignBuildTests.cpp
//
// Product-model (OdbDesignLib/ProductModel) test suite — work item U6 /
// milestone M4 of the test-coverage-and-evaluation-validation plan, 5.5.
//
// Covers:
//   - exact relationships: the product model built from the real sample_design
//     fixture must match its FileModel input record-for-record (net/package/
//     component/part rosters, package pin rosters, and EVERY net pin
//     connection vs. the toeprint records that produced it)
//   - known-vector spot checks transcribed from the fixture's raw files
//     (component J11's twelve toeprints: nets, package pin names, subnet
//     ordinals; GND's connection count)
//   - lookup misses return nullptr (GetNet/GetComponent/GetNoneNet/Package
//     pin by name and by index)
//   - the $NONE$ net resolves and is the roster's first entry
//   - normalized-list flavors: the pruned flavor gates the nets/packages/
//     components/parts repeated fields AND their ByName maps; the full flavor
//     carries exact roster sizes; protobuf round trip preserves the rosters
//   - clipped vs. unclipped serialization (ClipFileModel)
//   - an empty/default Design and Build(nullptr)
//   - synthetic Package/Pin/Part/Via/Component/Net units: sequential pin
//     indices, duplicate pin names, optional component id, protobuf round
//     trips, and the derived Connectivity view of a hand-built net connection
//
// The sample_design expectations are independent oracles: fixture record
// counts/names (644 NET records, 71 PKG records, 440 top + 373 bottom CMP
// records, 143 distinct part names) and J11's toeprint lines were transcribed
// from the raw eda/data and components files of the fixture archive, not
// derived from the code under test.
//
// NOTE on protobuf Map fields: every map in this file is accessed by
// ITERATION ONLY (AGENTS.md issue #599) — no find/at/operator[]/contains on
// google::protobuf::Map.

#include <gtest/gtest.h>
#include <gmock/gmock-matchers.h>

#include "Fixtures/FileArchiveLoadFixture.h"
#include "ProductModel/Design.h"
#include "ProductModel/Net.h"
#include "ProductModel/Component.h"
#include "ProductModel/Package.h"
#include "ProductModel/Part.h"
#include "ProductModel/Pin.h"
#include "ProductModel/PinConnection.h"
#include "ProductModel/Via.h"
#include "FileModel/Design/FileArchive.h"
#include "FileModel/Design/EdaDataFile.h"
#include "FileModel/Design/ComponentsFile.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

using namespace Odb::Lib;
using namespace Odb::Lib::FileModel;
using namespace Odb::Lib::FileModel::Design;
using namespace Odb::Lib::ProductModel;
using namespace Odb::Test::Fixtures;
using namespace testing;

// 'Design' names both the FileModel::Design namespace and the product-model
// class once the using-directives above are in force; this alias names the
// class unambiguously (issue is Cosmetic; the tests use it everywhere the
// PRODUCT model class is meant).
using ProductModelDesign = Odb::Lib::ProductModel::Design;

namespace
{
	// ---- sample_design fixture constants, transcribed from the raw archive ----

	constexpr std::size_t kNetRecordCount = 644;        // NET records in steps/step/eda/data
	constexpr std::size_t kPackageRecordCount = 71;     // PKG records in steps/step/eda/data
	constexpr std::size_t kTopComponentCount = 440;     // CMP records in layers/comp_+_top/components
	constexpr std::size_t kBottomComponentCount = 373;  // CMP records in layers/comp_+_bot/components
	constexpr std::size_t kTotalComponentCount = kTopComponentCount + kBottomComponentCount;
	constexpr std::size_t kDistinctPartNameCount = 143; // distinct part names over all CMP records
	constexpr unsigned int kGndNetIndex = 8;            // 9th NET record: "GND"
	constexpr std::size_t kGndConnectionCount = 543;    // toeprints with netNumber 8 (313 top + 230 bottom)

	constexpr unsigned int kJ11ComponentId = 61481;     // CMP ... N J11 P10-FSI-MATE ;1=1;ID=61481
	constexpr unsigned int kU20ComponentId = 62804;     // CMP ... N U20 G8370240-001 ;0=...;ID=62804

	std::shared_ptr<const StepDirectory> getFirstStep(const FileArchive& fileArchive)
	{
		const auto& steps = fileArchive.GetStepsByName();
		if (steps.empty())
		{
			return nullptr;
		}
		return steps.begin()->second;
	}

	// The (net ordinal, refDes, package pin name, subnet ordinal) tuple set
	// the FILE MODEL input demands: one tuple per toeprint with a real net
	// number, across both components layers. This is the independent oracle
	// for the product model's pin connections.
	void collectExpectedConnectionsFromToeprints(const FileArchive& fileArchive,
		std::vector<std::tuple<unsigned int, std::string, std::string, unsigned int>>& expectedOut)
	{
		const auto pStep = getFirstStep(fileArchive);
		ASSERT_NE(pStep, nullptr);
		const auto& edaData = pStep->GetEdaDataFile();
		const auto& packageRecords = edaData.GetPackageRecords();

		for (const ComponentsFile* pComponentsFile :
			{ pStep->GetTopComponentsFile(), pStep->GetBottomComponentsFile() })
		{
			ASSERT_NE(pComponentsFile, nullptr);
			for (const auto& pComponentRecord : pComponentsFile->GetComponentRecords())
			{
				ASSERT_LT(pComponentRecord->pkgRef, packageRecords.size())
					<< "fixture CMP pkgRef out of package roster range";
				const auto& pPackageRecord = packageRecords[pComponentRecord->pkgRef];
				for (const auto& pToeprintRecord : pComponentRecord->m_toeprintRecords)
				{
					// netNumber == -1 marks an unconnected toeprint: it must
					// produce NO connection anywhere in the product model.
					if (pToeprintRecord->netNumber == static_cast<unsigned int>(-1))
					{
						continue;
					}
					ASSERT_LT(pToeprintRecord->pinNumber, pPackageRecord->m_pinRecords.size())
						<< pComponentRecord->compName << ": toeprint pin number out of package range";
					expectedOut.emplace_back(pToeprintRecord->netNumber,
						pComponentRecord->compName,
						pPackageRecord->m_pinRecords[pToeprintRecord->pinNumber]->name,
						pToeprintRecord->subnetNumber);
				}
			}
		}
	}

	// The (net ordinal, refDes, package pin name, subnet ordinal) tuple set
	// the PRODUCT MODEL actually holds.
	void collectActualConnectionsFromDesign(const ProductModelDesign& design,
		std::vector<std::tuple<unsigned int, std::string, std::string, unsigned int>>& actualOut)
	{
		for (const auto& pNet : design.GetNets())
		{
			for (const auto& pPinConnection : pNet->GetPinConnections())
			{
				ASSERT_NE(pPinConnection->GetComponent(), nullptr);
				ASSERT_NE(pPinConnection->GetPin(), nullptr);
				actualOut.emplace_back(pNet->GetIndex(),
					pPinConnection->GetComponent()->GetRefDes(),
					pPinConnection->GetPin()->GetName(),
					pPinConnection->GetSubnetNumber());
			}
		}
	}
}

namespace Odb::Test
{
	class DesignBuildTests : public FileArchiveLoadFixture
	{
	protected:
		std::shared_ptr<ProductModelDesign> getSampleDesign()
		{
			auto pDesign = m_pDesignCache->GetDesign("sample_design");
			EXPECT_NE(pDesign, nullptr) << "sample_design product model failed to build";
			return pDesign;
		}

		std::shared_ptr<FileArchive> getSampleFileArchive()
		{
			auto pFileArchive = m_pDesignCache->GetFileArchive("sample_design");
			EXPECT_NE(pFileArchive, nullptr) << "sample_design file model failed to load";
			return pFileArchive;
		}
	};

	// ---- rosters vs. the FileModel input ----

	TEST_F(DesignBuildTests, Build_NetRoster_MatchesFileModelRecords)
	{
		const auto pDesign = getSampleDesign();
		ASSERT_NE(pDesign, nullptr);
		const auto pFileArchive = getSampleFileArchive();
		ASSERT_NE(pFileArchive, nullptr);
		const auto pStep = getFirstStep(*pFileArchive);
		ASSERT_NE(pStep, nullptr);

		const auto& netRecords = pStep->GetEdaDataFile().GetNetRecords();
		ASSERT_EQ(netRecords.size(), kNetRecordCount);

		const auto& nets = pDesign->GetNets();
		ASSERT_EQ(nets.size(), netRecords.size())
			<< "the net roster must mirror the eda/data NET records one-to-one";

		// Every net, in file order, carries its record's name and ordinal.
		for (std::size_t i = 0; i < netRecords.size(); ++i)
		{
			ASSERT_NE(nets[i], nullptr);
			EXPECT_EQ(nets[i]->GetName(), netRecords[i]->name) << "net roster position " << i;
			EXPECT_EQ(nets[i]->GetIndex(), netRecords[i]->index) << "net roster position " << i;
			EXPECT_EQ(nets[i]->GetIndex(), static_cast<unsigned int>(i))
				<< "the eda parser assigns dense ordinals; the roster must keep them";
		}

		// By-name lookup resolves to the same net objects; the fixture has no
		// duplicate net names (644 distinct), so the map is the same size.
		EXPECT_EQ(pDesign->GetNetsByName().size(), kNetRecordCount);
		const auto pNoneLookup = pDesign->GetNet("$NONE$");
		ASSERT_NE(pNoneLookup, nullptr);
		EXPECT_EQ(pNoneLookup->GetIndex(), 0u);
		const auto pGndLookup = pDesign->GetNet("GND");
		ASSERT_NE(pGndLookup, nullptr);
		EXPECT_EQ(pGndLookup->GetIndex(), kGndNetIndex);
		EXPECT_EQ(nets[kGndNetIndex]->GetName(), "GND");
		EXPECT_EQ(pDesign->GetNet("no_such_net_in_sample_design"), nullptr);

		// The $NONE$ net is the roster head (first NET record in eda/data).
		const auto pNoneNet = pDesign->GetNoneNet();
		ASSERT_NE(pNoneNet, nullptr);
		EXPECT_EQ(pNoneNet->GetName(), "$NONE$");
		EXPECT_EQ(pNoneNet->GetIndex(), 0u);
		EXPECT_GT(pNoneNet->GetPinConnections().size(), std::size_t(0))
			<< "sample_design's $NONE$ net collects the netNumber-0 toeprints";
	}

	TEST_F(DesignBuildTests, Build_PackageRoster_MatchesFileModelRecords)
	{
		const auto pDesign = getSampleDesign();
		ASSERT_NE(pDesign, nullptr);
		const auto pFileArchive = getSampleFileArchive();
		ASSERT_NE(pFileArchive, nullptr);
		const auto pStep = getFirstStep(*pFileArchive);
		ASSERT_NE(pStep, nullptr);

		const auto& packageRecords = pStep->GetEdaDataFile().GetPackageRecords();
		ASSERT_EQ(packageRecords.size(), kPackageRecordCount);

		const auto& packages = pDesign->GetPackages();
		ASSERT_EQ(packages.size(), packageRecords.size());
		EXPECT_EQ(pDesign->GetPackagesByName().size(), kPackageRecordCount)
			<< "the fixture has no duplicate package names";

		// Full-roster fidelity: name, ordinal, and the exact pin roster
		// (sequence, per-pin name, per-pin index) for every package.
		for (std::size_t i = 0; i < packageRecords.size(); ++i)
		{
			ASSERT_NE(packages[i], nullptr);
			EXPECT_EQ(packages[i]->GetName(), packageRecords[i]->name) << "package roster position " << i;
			EXPECT_EQ(packages[i]->GetIndex(), packageRecords[i]->index) << "package roster position " << i;
			ASSERT_EQ(packages[i]->GetPins().size(), packageRecords[i]->m_pinRecords.size())
				<< "package " << packageRecords[i]->name << " pin roster size";
			for (std::size_t p = 0; p < packageRecords[i]->m_pinRecords.size(); ++p)
			{
				const auto& pPin = packages[i]->GetPins()[p];
				EXPECT_EQ(pPin->GetName(), packageRecords[i]->m_pinRecords[p]->name)
					<< "package " << packageRecords[i]->name << " pin " << p;
				EXPECT_EQ(pPin->GetIndex(), packageRecords[i]->m_pinRecords[p]->index)
					<< "package " << packageRecords[i]->name << " pin " << p;
			}
		}

		// Known-vector spot check (transcribed PKG block): package ordinal 1
		// is JSH10_2S_01A with twelve pins named "1".."12".
		ASSERT_GT(packages.size(), std::size_t(1));
		EXPECT_EQ(packages[1]->GetName(), "JSH10_2S_01A");
		ASSERT_EQ(packages[1]->GetPins().size(), std::size_t(12));
		for (unsigned int p = 0; p < 12; ++p)
		{
			EXPECT_EQ(packages[1]->GetPins()[p]->GetName(), std::to_string(p + 1));
		}

		// Lookup hits and misses, by name and by index.
		EXPECT_EQ(packages[1]->GetPin("1"), packages[1]->GetPins()[0]);
		EXPECT_EQ(packages[1]->GetPin(11u), packages[1]->GetPins()[11]);
		EXPECT_EQ(packages[1]->GetPin(12u), nullptr) << "an out-of-range pin index is a miss";
		EXPECT_EQ(packages[1]->GetPin("13"), nullptr);
		EXPECT_EQ(packages[1]->GetPin("no_such_pin"), nullptr);
	}

	TEST_F(DesignBuildTests, Build_ComponentRoster_MatchesFileModelRecords)
	{
		const auto pDesign = getSampleDesign();
		ASSERT_NE(pDesign, nullptr);
		const auto pFileArchive = getSampleFileArchive();
		ASSERT_NE(pFileArchive, nullptr);
		const auto pStep = getFirstStep(*pFileArchive);
		ASSERT_NE(pStep, nullptr);

		const auto& packageRecords = pStep->GetEdaDataFile().GetPackageRecords();

		// Expected roster: top records first (BoardSide::Top), then bottom
		// records (BoardSide::Bottom) — the order BuildAllComponents uses.
		struct ExpectedComponent
		{
			std::string refDes;
			std::string partName;
			std::string packageName;
			unsigned int index;
			BoardSide side;
			std::optional<unsigned int> id;
		};
		std::vector<ExpectedComponent> expected;
		std::set<std::string> partNames;
		for (const auto& [pComponentsFile, side] :
			{ std::pair{ pStep->GetTopComponentsFile(), BoardSide::Top },
				std::pair{ pStep->GetBottomComponentsFile(), BoardSide::Bottom } })
		{
			ASSERT_NE(pComponentsFile, nullptr);
			for (const auto& pComponentRecord : pComponentsFile->GetComponentRecords())
			{
				ASSERT_LT(pComponentRecord->pkgRef, packageRecords.size())
					<< "fixture CMP pkgRef out of package roster range";
				expected.push_back({ pComponentRecord->compName, pComponentRecord->partName,
					packageRecords[pComponentRecord->pkgRef]->name, pComponentRecord->index,
					side, pComponentRecord->id });
				partNames.insert(pComponentRecord->partName);
			}
		}
		ASSERT_EQ(expected.size(), kTotalComponentCount);
		EXPECT_EQ(partNames.size(), kDistinctPartNameCount);

		const auto& components = pDesign->GetComponents();
		ASSERT_EQ(components.size(), expected.size());
		EXPECT_EQ(pDesign->GetComponentsByName().size(), kTotalComponentCount)
			<< "the fixture has no duplicate refDes";

		for (std::size_t i = 0; i < expected.size(); ++i)
		{
			const auto& pComponent = components[i];
			ASSERT_NE(pComponent, nullptr);
			const auto& want = expected[i];
			EXPECT_EQ(pComponent->GetRefDes(), want.refDes) << "component roster position " << i;
			EXPECT_EQ(pComponent->GetPartName(), want.partName) << want.refDes;
			EXPECT_EQ(pComponent->GetIndex(), want.index) << want.refDes;
			EXPECT_EQ(pComponent->GetSide(), want.side) << want.refDes;
			EXPECT_EQ(pComponent->GetId(), want.id) << want.refDes << " ;ID= trailer";
			ASSERT_NE(pComponent->GetPackage(), nullptr) << want.refDes;
			EXPECT_EQ(pComponent->GetPackage()->GetName(), want.packageName)
				<< want.refDes << " package ref";
			ASSERT_NE(pComponent->GetPart(), nullptr) << want.refDes;
			EXPECT_EQ(pComponent->GetPart()->GetName(), want.partName)
				<< want.refDes << " part membership";
		}

		// By-name lookup returns the roster element itself.
		EXPECT_EQ(pDesign->GetComponent("J11"), components[4]);
		EXPECT_EQ(pDesign->GetComponent("no_such_refdes"), nullptr);
	}

	TEST_F(DesignBuildTests, Build_NetPinConnections_MatchFileModelToeprints)
	{
		const auto pDesign = getSampleDesign();
		ASSERT_NE(pDesign, nullptr);
		const auto pFileArchive = getSampleFileArchive();
		ASSERT_NE(pFileArchive, nullptr);

		// Full-roster relationship oracle: every connected toeprint in the
		// input must appear in the product model as exactly one pin
		// connection on the right net, held by the right component, naming
		// the right package pin, with the toeprint's subnet ordinal.
		std::vector<std::tuple<unsigned int, std::string, std::string, unsigned int>> expected;
		ASSERT_NO_FATAL_FAILURE(collectExpectedConnectionsFromToeprints(*pFileArchive, expected));
		std::vector<std::tuple<unsigned int, std::string, std::string, unsigned int>> actual;
		ASSERT_NO_FATAL_FAILURE(collectActualConnectionsFromDesign(*pDesign, actual));
		ASSERT_GT(expected.size(), std::size_t(0));
		ASSERT_EQ(actual.size(), expected.size())
			<< "the product model must hold exactly one connection per connected toeprint";

		std::sort(expected.begin(), expected.end());
		std::sort(actual.begin(), actual.end());
		EXPECT_EQ(actual, expected) << "pin connections must match the toeprint input exactly";

		// Known-vector check on GND (net ordinal 8).
		const auto pGnd = pDesign->GetNet("GND");
		ASSERT_NE(pGnd, nullptr);
		EXPECT_EQ(pGnd->GetIndex(), kGndNetIndex);
		EXPECT_EQ(pGnd->GetPinConnections().size(), kGndConnectionCount);
	}

	TEST_F(DesignBuildTests, Build_KnownComponentJ11_HasExactNetConnections)
	{
		// J11's twelve toeprint lines, transcribed from the fixture's raw
		// layers/comp_+_top/components (TOP pinNumber x y rot mirror
		// netNumber subnetNumber toeprintName):
		//   TOP 0  ... N 8   2490 1     TOP 6  ... N 104 6    7
		//   TOP 1  ... N 8   2491 2     TOP 7  ... N 20  528  8
		//   TOP 2  ... N 0   4    3     TOP 8  ... N 0   5    9
		//   TOP 3  ... N 20  527  4     TOP 9  ... N 8   2492 10
		//   TOP 4  ... N 102 6    5     TOP 10 ... N 0   6    11
		//   TOP 5  ... N 103 8    6     TOP 11 ... N 0   7    12
		// J11's package (CMP pkgRef 1) is JSH10_2S_01A, whose pins are named
		// "1".."12" — the toeprint pin NUMBER indexes that roster.
		struct ExpectedConnection
		{
			unsigned int netIndex;
			const char* pinName;
			unsigned int subnetNumber;
		};
		const std::vector<ExpectedConnection> expected = {
			{ 8, "1", 2490 }, { 8, "2", 2491 }, { 8, "10", 2492 },
			{ 0, "3", 4 }, { 0, "9", 5 }, { 0, "11", 6 }, { 0, "12", 7 },
			{ 20, "4", 527 }, { 20, "8", 528 },
			{ 102, "5", 6 }, { 103, "6", 8 }, { 104, "7", 6 },
		};

		const auto pDesign = getSampleDesign();
		ASSERT_NE(pDesign, nullptr);

		const auto pJ11 = pDesign->GetComponent("J11");
		ASSERT_NE(pJ11, nullptr);
		EXPECT_EQ(pJ11->GetPackage()->GetName(), "JSH10_2S_01A");
		ASSERT_EQ(pJ11->GetPackage()->GetPins().size(), std::size_t(12));

		// Group the model's actual connections for J11 by net ordinal.
		std::map<unsigned int, std::vector<std::pair<std::string, unsigned int>>> actualByNet;
		for (const auto& pNet : pDesign->GetNets())
		{
			for (const auto& pPinConnection : pNet->GetPinConnections())
			{
				if (pPinConnection->GetComponent()->GetRefDes() == "J11")
				{
					actualByNet[pNet->GetIndex()].emplace_back(
						pPinConnection->GetPin()->GetName(), pPinConnection->GetSubnetNumber());
				}
			}
		}

		// Every transcribed expectation must be met exactly once.
		std::map<unsigned int, std::vector<std::pair<std::string, unsigned int>>> expectedByNet;
		for (const auto& want : expected)
		{
			expectedByNet[want.netIndex].emplace_back(want.pinName, want.subnetNumber);
		}
		EXPECT_EQ(actualByNet, expectedByNet)
			<< "J11's pin connections must mirror its twelve toeprint records exactly";

		// The pins J11 places on GND must be the same Pin objects as the
		// package roster entries (the product model joins, not copies), and
		// the package pin named "1" is the roster head.
		const auto pGnd = pDesign->GetNet("GND");
		ASSERT_NE(pGnd, nullptr);
		for (const auto& pPinConnection : pGnd->GetPinConnections())
		{
			if (pPinConnection->GetComponent()->GetRefDes() == "J11")
			{
				EXPECT_EQ(pPinConnection->GetPin(), pJ11->GetPackage()->GetPin(pPinConnection->GetPin()->GetIndex()))
					<< "a J11 connection's pin must be the package roster pin";
				EXPECT_EQ(pPinConnection->GetPin()->GetName(),
					std::to_string(pPinConnection->GetPin()->GetIndex() + 1u))
					<< "JSH10_2S_01A pins are named \"1\"..\"12\" in roster order";
			}
		}
	}

	// ---- serialization flavors / round trip ----

	TEST_F(DesignBuildTests, Serialization_FlavorsAndRoundTrip_PreserveExactRosters)
	{
		const auto pDesign = getSampleDesign();
		ASSERT_NE(pDesign, nullptr);

		// Pruned flavor: the normalized repeated fields AND their ByName
		// protobuf maps are absent; the file model and connectivity remain.
		const auto pruned = pDesign->to_protobuf(/*includeNormalizedLists=*/false);
		ASSERT_NE(pruned, nullptr);
		EXPECT_EQ(pruned->nets_size(), 0);
		EXPECT_EQ(pruned->packages_size(), 0);
		EXPECT_EQ(pruned->components_size(), 0);
		EXPECT_EQ(pruned->parts_size(), 0);
		EXPECT_EQ(std::distance(pruned->netsbyname().begin(), pruned->netsbyname().end()), 0)
			<< "the pruned flavor must also gate the ByName maps";
		EXPECT_EQ(std::distance(pruned->packagesbyname().begin(), pruned->packagesbyname().end()), 0);
		EXPECT_EQ(std::distance(pruned->componentsbyname().begin(), pruned->componentsbyname().end()), 0);
		EXPECT_EQ(std::distance(pruned->partsbyname().begin(), pruned->partsbyname().end()), 0);
		EXPECT_TRUE(pruned->has_filemodel());
		EXPECT_TRUE(pruned->has_connectivity());
		EXPECT_EQ(pruned->connectivity().nets_size(), static_cast<int>(kNetRecordCount))
			<< "the connectivity net roster is dense ($NONE$ included) in every flavor";

		// Full flavor: exact roster sizes, vectors and ByName maps aligned.
		const auto full = pDesign->to_protobuf(/*includeNormalizedLists=*/true);
		ASSERT_NE(full, nullptr);
		// Build() does not assign the design name: the assignment is
		// commented out in Design::Build, and to_protobuf serializes m_name
		// as it is. The name is empty on both sides today; pinned as such, so
		// that wiring the name in is a visible change to this test.
		EXPECT_TRUE(full->name().empty());
		EXPECT_TRUE(pDesign->GetName().empty());
		ASSERT_EQ(full->nets_size(), static_cast<int>(kNetRecordCount));
		EXPECT_EQ(full->packages_size(), static_cast<int>(kPackageRecordCount));
		EXPECT_EQ(full->components_size(), static_cast<int>(kTotalComponentCount));
		EXPECT_EQ(full->parts_size(), static_cast<int>(kDistinctPartNameCount));
		EXPECT_EQ(static_cast<std::size_t>(std::distance(full->netsbyname().begin(), full->netsbyname().end())),
			pDesign->GetNetsByName().size());
		EXPECT_EQ(static_cast<std::size_t>(std::distance(full->componentsbyname().begin(), full->componentsbyname().end())),
			pDesign->GetComponentsByName().size());
		EXPECT_EQ(full->nets(8).name(), "GND");
		EXPECT_EQ(full->nets(8).index(), kGndNetIndex);

		// Round trip through from_protobuf: the rebuilt model must carry the
		// same rosters (the fixture-derived counts are the oracle).
		ProductModelDesign rebuilt;
		rebuilt.from_protobuf(*full);
		ASSERT_EQ(rebuilt.GetNets().size(), kNetRecordCount);
		EXPECT_EQ(rebuilt.GetPackages().size(), kPackageRecordCount);
		EXPECT_EQ(rebuilt.GetComponents().size(), kTotalComponentCount);
		EXPECT_EQ(rebuilt.GetParts().size(), kDistinctPartNameCount);
		EXPECT_EQ(rebuilt.GetNets().front()->GetName(), "$NONE$");
		EXPECT_EQ(rebuilt.GetNets().front()->GetIndex(), 0u);
		const auto pRebuiltGnd = rebuilt.GetNet("GND");
		ASSERT_NE(pRebuiltGnd, nullptr);
		EXPECT_EQ(pRebuiltGnd->GetIndex(), kGndNetIndex);
		EXPECT_EQ(pRebuiltGnd->GetPinConnections().size(), kGndConnectionCount)
			<< "serialized pin connections must rehydrate with the full GND roster";

		const auto pRebuiltJ11 = rebuilt.GetComponent("J11");
		ASSERT_NE(pRebuiltJ11, nullptr);
		EXPECT_EQ(pRebuiltJ11->GetPartName(), "P10-FSI-MATE");
		EXPECT_EQ(pRebuiltJ11->GetSide(), BoardSide::Top);
		EXPECT_EQ(pRebuiltJ11->GetId(), std::optional<unsigned int>(kJ11ComponentId))
			<< "the ;ID= UID must survive the round trip (D2: absent stays absent, present stays present)";
		ASSERT_NE(pRebuiltJ11->GetPackage(), nullptr);
		EXPECT_EQ(pRebuiltJ11->GetPackage()->GetName(), "JSH10_2S_01A");
		EXPECT_EQ(pRebuiltJ11->GetPackage()->GetPins().size(), std::size_t(12));
	}

	TEST_F(DesignBuildTests, ClipFileModel_RemovesFileModel_KeepsNormalizedAndConnectivity)
	{
		const auto pFileArchive = getSampleFileArchive();
		ASSERT_NE(pFileArchive, nullptr);

		// Build two PRIVATE Design instances over the same parsed archive
		// (never the cache-resident one: ClipFileModel mutates its instance).
		auto pUnclipped = std::make_shared<ProductModelDesign>();
		ASSERT_TRUE(pUnclipped->Build(pFileArchive));
		EXPECT_NE(pUnclipped->GetFileModel(), nullptr)
			<< "Build must keep the file model (CLIP_FILEMODEL_AFTER_BUILD is false)";

		auto pClipped = std::make_shared<ProductModelDesign>();
		ASSERT_TRUE(pClipped->Build(pFileArchive));
		pClipped->ClipFileModel();
		EXPECT_EQ(pClipped->GetFileModel(), nullptr);

		// Clipped serialization: no filemodel field, everything else intact.
		const auto clippedMsg = pClipped->to_protobuf(/*includeNormalizedLists=*/true);
		ASSERT_NE(clippedMsg, nullptr);
		EXPECT_FALSE(clippedMsg->has_filemodel())
			<< "the clipped flavor must not fabricate an empty filemodel";
		EXPECT_TRUE(clippedMsg->has_connectivity());
		EXPECT_EQ(clippedMsg->nets_size(), static_cast<int>(kNetRecordCount));
		EXPECT_EQ(clippedMsg->components_size(), static_cast<int>(kTotalComponentCount));

		const auto clippedPruned = pClipped->to_protobuf(/*includeNormalizedLists=*/false);
		ASSERT_NE(clippedPruned, nullptr);
		EXPECT_FALSE(clippedPruned->has_filemodel());
		EXPECT_TRUE(clippedPruned->has_connectivity());

		// Control: the unclipped twin still serializes its file model.
		const auto unclippedMsg = pUnclipped->to_protobuf(/*includeNormalizedLists=*/false);
		ASSERT_NE(unclippedMsg, nullptr);
		EXPECT_TRUE(unclippedMsg->has_filemodel());
	}

	// ---- empty / null-input model ----

	TEST(DesignBuildUnitTests, EmptyDesign_BuildNullFileModel_FailsAndAccessorsMiss)
	{
		ProductModelDesign design;
		EXPECT_EQ(design.GetFileModel(), nullptr);
		EXPECT_TRUE(design.GetNets().empty());
		EXPECT_TRUE(design.GetPackages().empty());
		EXPECT_TRUE(design.GetComponents().empty());
		EXPECT_TRUE(design.GetParts().empty());
		EXPECT_TRUE(design.GetName().empty());
		EXPECT_EQ(design.GetNet("any"), nullptr);
		EXPECT_EQ(design.GetComponent("any"), nullptr);
		EXPECT_EQ(design.GetNoneNet(), nullptr) << "no roster means no $NONE$ net";

		EXPECT_FALSE(design.Build(std::shared_ptr<FileArchive>()))
			<< "Build(nullptr) must fail cleanly";

		// Empty-design serialization: no filemodel, connectivity still on
		// (decision D4), and nothing else fabricated.
		const auto message = design.to_protobuf(/*includeNormalizedLists=*/true);
		ASSERT_NE(message, nullptr);
		EXPECT_FALSE(message->has_filemodel());
		EXPECT_TRUE(message->has_connectivity());
		EXPECT_EQ(message->nets_size(), 0);
		EXPECT_EQ(message->connectivity().nets_size(), 0);
		EXPECT_EQ(message->connectivity().components_size(), 0);
	}

	// ---- synthetic atomic-element units ----

	TEST(DesignBuildUnitTests, Package_AddPin_SequentialIndicesLookupAndDuplicates)
	{
		Package package("unit-pkg", 3);
		EXPECT_EQ(package.GetName(), "unit-pkg");
		EXPECT_EQ(package.GetIndex(), 3u);
		EXPECT_TRUE(package.GetPins().empty());

		package.AddPin("A");
		package.AddPin("B");
		package.AddPin("A"); // duplicate name
		ASSERT_EQ(package.GetPins().size(), std::size_t(3));

		// Vector indices are dense and sequential regardless of names.
		EXPECT_EQ(package.GetPins()[0]->GetName(), "A");
		EXPECT_EQ(package.GetPins()[0]->GetIndex(), 0u);
		EXPECT_EQ(package.GetPins()[1]->GetName(), "B");
		EXPECT_EQ(package.GetPins()[1]->GetIndex(), 1u);
		EXPECT_EQ(package.GetPins()[2]->GetName(), "A");
		EXPECT_EQ(package.GetPins()[2]->GetIndex(), 2u);

		// By-name lookup over a std::map: the LAST same-named pin wins.
		const auto pA = package.GetPin("A");
		ASSERT_NE(pA, nullptr);
		EXPECT_EQ(pA->GetIndex(), 2u);
		EXPECT_EQ(package.GetPin("B"), package.GetPins()[1]);
		EXPECT_EQ(package.GetPin("C"), nullptr) << "an unknown pin name is a miss";
		EXPECT_EQ(package.GetPin(3u), nullptr) << "an out-of-range pin index is a miss";

		// pinsbyname map is deduped: two distinct names.
		EXPECT_EQ(package.GetPinsByName().size(), std::size_t(2));

		// Protobuf round trip preserves the vector and the deduped map.
		const auto pMessage = package.to_protobuf();
		ASSERT_NE(pMessage, nullptr);
		EXPECT_EQ(pMessage->pins_size(), 3);
		EXPECT_EQ(static_cast<std::size_t>(std::distance(pMessage->pinsbyname().begin(),
			pMessage->pinsbyname().end())), std::size_t(2));

		Package reparsed("", 0);
		reparsed.from_protobuf(*pMessage);
		EXPECT_EQ(reparsed.GetName(), "unit-pkg");
		EXPECT_EQ(reparsed.GetIndex(), 3u);
		ASSERT_EQ(reparsed.GetPins().size(), std::size_t(3));
		EXPECT_EQ(reparsed.GetPins()[2]->GetName(), "A");
		EXPECT_EQ(reparsed.GetPins()[2]->GetIndex(), 2u);
		EXPECT_EQ(reparsed.GetPinsByName().size(), std::size_t(2));
	}

	TEST(DesignBuildUnitTests, Component_AccessorsAndOptionalId_RoundTrip)
	{
		auto pPackage = std::make_shared<Package>("unit-pkg", 7);
		pPackage->AddPin("P1");
		auto pPart = std::make_shared<Part>("unit-part");

		Component traced("IC1", "unit-part", pPackage, 5, BoardSide::Top, pPart, 77u);
		EXPECT_EQ(traced.GetRefDes(), "IC1");
		EXPECT_EQ(traced.GetPartName(), "unit-part");
		EXPECT_EQ(traced.GetIndex(), 5u);
		EXPECT_EQ(traced.GetSide(), BoardSide::Top);
		EXPECT_EQ(traced.GetPackage(), pPackage);
		EXPECT_EQ(traced.GetPart(), pPart);
		EXPECT_EQ(traced.GetId(), std::optional<unsigned int>(77u));

		const auto pMessage = traced.to_protobuf();
		ASSERT_NE(pMessage, nullptr);
		EXPECT_EQ(pMessage->refdes(), "IC1");
		EXPECT_EQ(pMessage->partname(), "unit-part");
		EXPECT_EQ(pMessage->index(), 5u);
		EXPECT_EQ(pMessage->side(), static_cast<Odb::Lib::Protobuf::BoardSide>(BoardSide::Top));
		EXPECT_TRUE(pMessage->has_id());
		EXPECT_EQ(pMessage->id(), 77u);
		EXPECT_EQ(pMessage->package().name(), "unit-pkg");

		Component reparsed;
		reparsed.from_protobuf(*pMessage);
		EXPECT_EQ(reparsed.GetRefDes(), "IC1");
		EXPECT_EQ(reparsed.GetId(), std::optional<unsigned int>(77u));
		EXPECT_EQ(reparsed.GetSide(), BoardSide::Top);
		ASSERT_NE(reparsed.GetPackage(), nullptr);
		EXPECT_EQ(reparsed.GetPackage()->GetName(), "unit-pkg");
		ASSERT_NE(reparsed.GetPart(), nullptr);
		EXPECT_EQ(reparsed.GetPart()->GetName(), "unit-part");

		// Absent id stays absent across the round trip (decision D2).
		Component anonymous("R9", "part", pPackage, 6, BoardSide::Bottom, pPart);
		EXPECT_EQ(anonymous.GetId(), std::nullopt);
		const auto pAnonymousMsg = anonymous.to_protobuf();
		ASSERT_NE(pAnonymousMsg, nullptr);
		EXPECT_FALSE(pAnonymousMsg->has_id());
		Component anonymousReparsed;
		anonymousReparsed.from_protobuf(*pAnonymousMsg);
		EXPECT_EQ(anonymousReparsed.GetId(), std::nullopt);
		EXPECT_EQ(anonymousReparsed.GetSide(), BoardSide::Bottom);
	}

	TEST(DesignBuildUnitTests, Component_DefaultConstructed_HasEmptyDefaults)
	{
		Component component;
		EXPECT_EQ(component.GetRefDes(), "");
		EXPECT_EQ(component.GetPartName(), "");
		EXPECT_EQ(component.GetPackage(), nullptr);
		EXPECT_EQ(component.GetPart(), nullptr);
		EXPECT_EQ(component.GetSide(), BoardSide::BsNone);
		EXPECT_EQ(component.GetId(), std::nullopt);

		// Accessor-only: to_protobuf() dereferences the package/part pointers
		// and is not callable on a default-constructed component (observed
		// production behavior, not asserted here to avoid a crash test).
	}

	TEST(DesignBuildUnitTests, Pin_Part_ProtobufRoundTrip_PreservesNameAndIndex)
	{
		Pin pin("pin7", 41);
		EXPECT_EQ(pin.GetName(), "pin7");
		EXPECT_EQ(pin.GetIndex(), 41u);

		const auto pPinMessage = pin.to_protobuf();
		ASSERT_NE(pPinMessage, nullptr);
		EXPECT_EQ(pPinMessage->name(), "pin7");
		EXPECT_EQ(pPinMessage->index(), 41u);
		Pin reparsedPin("", 0);
		reparsedPin.from_protobuf(*pPinMessage);
		EXPECT_EQ(reparsedPin.GetName(), "pin7");
		EXPECT_EQ(reparsedPin.GetIndex(), 41u);

		Part part("unit-part");
		EXPECT_EQ(part.GetName(), "unit-part");
		const auto pPartMessage = part.to_protobuf();
		ASSERT_NE(pPartMessage, nullptr);
		EXPECT_EQ(pPartMessage->name(), "unit-part");
		Part reparsedPart("");
		reparsedPart.from_protobuf(*pPartMessage);
		EXPECT_EQ(reparsedPart.GetName(), "unit-part");
	}

	TEST(DesignBuildUnitTests, Via_DefaultsAndRoundTrip)
	{
		// Defaults: empty name, top side.
		Via via;
		EXPECT_EQ(via.GetName(), "");
		EXPECT_EQ(via.GetSide(), BoardSide::Top);

		const auto pDefaultMessage = via.to_protobuf();
		ASSERT_NE(pDefaultMessage, nullptr);
		EXPECT_EQ(pDefaultMessage->name(), "");
		EXPECT_EQ(pDefaultMessage->boardside(), Odb::Lib::Protobuf::BoardSide::Top);

		// Via has no setters: from_protobuf is the only way to populate it.
		Odb::Lib::Protobuf::ProductModel::Via viaMessage;
		viaMessage.set_name("via-1");
		viaMessage.set_boardside(Odb::Lib::Protobuf::BoardSide::Bottom);
		Via populated;
		populated.from_protobuf(viaMessage);
		EXPECT_EQ(populated.GetName(), "via-1");
		EXPECT_EQ(populated.GetSide(), BoardSide::Bottom);

		const auto pPopulatedMessage = populated.to_protobuf();
		ASSERT_NE(pPopulatedMessage, nullptr);
		EXPECT_EQ(pPopulatedMessage->name(), "via-1");
		EXPECT_EQ(pPopulatedMessage->boardside(), Odb::Lib::Protobuf::BoardSide::Bottom);
	}

	TEST(DesignBuildUnitTests, Net_AddPinConnection_BuildsNamedConnectionWithSubnet)
	{
		auto pPackage = std::make_shared<Package>("unit-pkg", 0);
		pPackage->AddPin("A1");
		pPackage->AddPin("A2");
		auto pPart = std::make_shared<Part>("unit-part");
		auto pComponent = std::make_shared<Component>("U1", "unit-part", pPackage, 0, BoardSide::Top, pPart);

		Net net("net9", 9);
		EXPECT_EQ(net.GetName(), "net9");
		EXPECT_EQ(net.GetIndex(), 9u);
		EXPECT_TRUE(net.GetPinConnections().empty());

		// Pin index 1 is package pin "A2"; the connection name is
		// MakeName(refDes, pin name).
		EXPECT_TRUE(net.AddPinConnection(pComponent, pPackage->GetPin(1u), 12u));
		ASSERT_EQ(net.GetPinConnections().size(), std::size_t(1));
		const auto& pConnection = net.GetPinConnections().front();
		EXPECT_EQ(pConnection->GetComponent(), pComponent);
		EXPECT_EQ(pConnection->GetPin(), pPackage->GetPin(1u));
		EXPECT_EQ(pConnection->GetPin()->GetName(), "A2");
		EXPECT_EQ(pConnection->GetSubnetNumber(), 12u);
		EXPECT_EQ(PinConnection::MakeName(*pComponent, *pConnection->GetPin()), "U1-A2");

		EXPECT_TRUE(net.AddPinConnection(pComponent, pPackage->GetPin("A1"), 3u));
		EXPECT_EQ(net.GetPinConnections().size(), std::size_t(2));

		// Protobuf round trip: connections rehydrate as standalone
		// component/pin objects carrying the same identity.
		const auto pMessage = net.to_protobuf();
		ASSERT_NE(pMessage, nullptr);
		ASSERT_EQ(pMessage->pinconnections_size(), 2);
		EXPECT_EQ(pMessage->pinconnections(0).name(), "U1-A2");

		Net reparsed("", 0);
		reparsed.from_protobuf(*pMessage);
		EXPECT_EQ(reparsed.GetName(), "net9");
		EXPECT_EQ(reparsed.GetIndex(), 9u);
		ASSERT_EQ(reparsed.GetPinConnections().size(), std::size_t(2));
		EXPECT_EQ(reparsed.GetPinConnections()[0]->GetComponent()->GetRefDes(), "U1");
		EXPECT_EQ(reparsed.GetPinConnections()[0]->GetPin()->GetName(), "A2");
		EXPECT_EQ(reparsed.GetPinConnections()[0]->GetPin()->GetIndex(), 1u);
	}

	TEST(DesignBuildUnitTests, Connectivity_SyntheticSingleNetConnection_DerivesNetMember)
	{
		// Hand-build the protobuf input for one design with one net and one
		// placed pin connection (the from_protobuf -> to_protobuf chain is
		// the only public way to populate a Design without a file model).
		Odb::Lib::Protobuf::ProductModel::Design designMessage;
		auto* pNetMessage = designMessage.add_nets();
		pNetMessage->set_name("net9");
		pNetMessage->set_index(9);
		auto* pConnectionMessage = pNetMessage->add_pinconnections();
		pConnectionMessage->set_name("U1-A1");
		pConnectionMessage->mutable_component()->set_refdes("U1");
		pConnectionMessage->mutable_component()->set_index(0);
		pConnectionMessage->mutable_pin()->set_name("A1");
		pConnectionMessage->mutable_pin()->set_index(0);

		ProductModelDesign design;
		design.from_protobuf(designMessage);
		ASSERT_EQ(design.GetNets().size(), std::size_t(1));
		EXPECT_EQ(design.GetNets().front()->GetName(), "net9");
		EXPECT_EQ(design.GetNets().front()->GetIndex(), 9u);
		ASSERT_EQ(design.GetNets().front()->GetPinConnections().size(), std::size_t(1));

		// The derived Connectivity view must resolve the connection into a
		// net member: net 9, member refDes U1, pin number 0.
		const auto pMessage = design.to_protobuf(/*includeNormalizedLists=*/false);
		ASSERT_NE(pMessage, nullptr);
		ASSERT_TRUE(pMessage->has_connectivity());
		ASSERT_EQ(pMessage->connectivity().nets_size(), 1);
		EXPECT_EQ(pMessage->connectivity().nets(0).ordinal(), 9u);
		EXPECT_EQ(pMessage->connectivity().nets(0).name(), "net9");
		EXPECT_EQ(pMessage->connectivity().components_size(), 0)
			<< "no components were delivered, so the placed-component roster is empty";
		ASSERT_EQ(pMessage->connectivity().netmembers_size(), 1);
		EXPECT_EQ(pMessage->connectivity().netmembers(0).net(), 9u);
		ASSERT_EQ(pMessage->connectivity().netmembers(0).members_size(), 1);
		EXPECT_EQ(pMessage->connectivity().netmembers(0).members(0).refdes(), "U1");
		ASSERT_EQ(pMessage->connectivity().netmembers(0).members(0).pin_size(), 1);
		EXPECT_EQ(pMessage->connectivity().netmembers(0).members(0).pin(0), 0u);
	}
}
