// Parser-only public surface smoke test.
//
// This translation unit deliberately includes ONLY OdbDesignParser.h (plus
// gtest, C++ standard headers, and the declaration-only
// Fixtures/IsolatedDesignArchive.h, which itself includes nothing but standard
// headers): no App/ headers and no Crow HTTP headers.
// It proves a customer can parse an ODB++ archive and build the ProductModel
// through the parser-only entry point, without the embedded server surface.

#include "OdbDesignParser.h"

#include "Fixtures/IsolatedDesignArchive.h"

#include <gtest/gtest.h>

#include <memory>

TEST(ParserOnlyHeaderTests, ParseSampleDesign_WithoutAppHeaders)
{
	// An isolated copy: parsing extracts next to the archive, and the shared
	// test-data directory must stay read-only (it races under ctest -j).
	const auto pIsolated = Odb::Test::Fixtures::IsolatedDesignArchive::TryCopy("sample_design.tgz");
	if (pIsolated == nullptr)
	{
		GTEST_SKIP() << "sample_design.tgz not available (ODB_TEST_DATA_DIR unset or archive absent); skipping parser-only smoke test";
	}

	auto pFileArchive = std::make_shared<Odb::Lib::FileModel::Design::FileArchive>(pIsolated->path().string());
	ASSERT_TRUE(pFileArchive->ParseFileModel()) << "failed to parse sample_design.tgz";

	auto pDesign = std::make_shared<Odb::Lib::ProductModel::Design>();
	ASSERT_TRUE(pDesign->Build(pFileArchive)) << "failed to build ProductModel from sample_design.tgz";

	// Design::Build() does not populate the design name (the cache assigns it
	// from the archive filename); assert on the built product model contents.
	EXPECT_FALSE(pDesign->GetNets().empty());
	EXPECT_FALSE(pDesign->GetPackages().empty());
}
