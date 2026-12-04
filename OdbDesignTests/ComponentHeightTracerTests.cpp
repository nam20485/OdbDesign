// ComponentHeightTracerTests.cpp
//
// Unit tests for OdbDesignLib/FileModel/Design/ComponentHeightTracer.{h,cpp}
// (work item U6 / milestone M4 of the test-coverage-and-evaluation-validation
// plan, 5.5). The existing ComponentHeightPipelineTests covers the parse ->
// protobuf -> JSON pipeline for a known component; THIS suite covers the
// tracer itself, which that test never touches:
//   - shouldTrace: a named (addComponentToTrace) component is always traced;
//     an untraced component is traced only while the first-N-failures gate is
//     open (failureCount < maxFailuresToTrace); the pkgRef argument does not
//     influence the decision
//   - failure limits: the gate closes exactly when the failure count reaches
//     maxFailuresToTrace and never reopens
//   - populated/missing heights: logParseResult marks exactly one failure per
//     ungated call when ".comp_height" sits at attribute index 0 but lookup
//     key "0" is missing, marks nothing when key "0" is present or the
//     attribute is not at index 0, and marks nothing while the gate is closed
//   - every log* helper runs against populated/missing/empty inputs without
//     mutating tracer state while gated
//
// The tracer is a process-wide SINGLETON with deliberately monotone state
// (m_failureCount never decreases; there is no API to un-trace a component or
// reset the counter — production semantics: a process-lifetime limiter). Each
// test therefore:
//   - calibrates the current failure count through the shouldTraceFailure()
//     oracle (binary search over setMaxFailuresToTrace) instead of assuming 0
//   - uses unique component names (ZZT_*) that no other code ever traces
//   - restores a gate-OPEN maxFailuresToTrace at the end, matching the
//     fresh-process behavior the rest of the binary was built against
//
// No test data or fixtures required.

#include <gtest/gtest.h>

#include "FileModel/Design/ComponentHeightTracer.h"

#include <climits>
#include <map>
#include <string>
#include <vector>

using Odb::Lib::FileModel::Design::ComponentHeightTracer;

namespace
{
	// Headroom that no realistic number of markFailure() calls within one
	// test can exhaust, used to leave the failure gate open on exit.
	constexpr int kGateOpenHeadroom = 1000000;

	// The singleton exposes one observation bit:
	// shouldTraceFailure() == (failureCount < maxFailuresToTrace).
	// maxFailuresToTrace = 0 always reads false (count < 0 is never true),
	// which anchors a binary search for the smallest max that reads true;
	// that max is count + 1. Returns -1 when the oracle is inconsistent.
	int calibrateFailureCount()
	{
		auto& tracer = ComponentHeightTracer::instance();

		tracer.setMaxFailuresToTrace(0);
		if (tracer.shouldTraceFailure())
		{
			return -1; // count < 0 must be false
		}

		const int searchTop = 1 << 24; // no realistic test run marks 16M+ failures
		tracer.setMaxFailuresToTrace(searchTop);
		if (!tracer.shouldTraceFailure())
		{
			return -1; // a fresh-ish process must read true at a huge max
		}

		int lo = 0;          // invariant: false at lo
		int hi = searchTop;  // invariant: true at hi
		while (hi - lo > 1)
		{
			const int mid = lo + (hi - lo) / 2;
			tracer.setMaxFailuresToTrace(mid);
			if (tracer.shouldTraceFailure())
			{
				hi = mid;
			}
			else
			{
				lo = mid;
			}
		}
		return hi - 1;
	}

	// Restores the process to the fresh-state equivalent: the failure gate
	// open (a fresh tracer reads 0 < 20 == true). The failure count itself is
	// monotone by design and cannot be reset.
	void leaveGateOpen(int failureCount)
	{
		ComponentHeightTracer::instance().setMaxFailuresToTrace(failureCount + kGateOpenHeadroom);
	}
}

namespace Odb::Test
{
	TEST(ComponentHeightTracerTests, ShouldTrace_NamedComponent_ReturnsTrueEvenWhenFailureGateClosed)
	{
		const int count = calibrateFailureCount();
		ASSERT_GE(count, 0) << "tracer counter oracle broke";

		auto& tracer = ComponentHeightTracer::instance();
		tracer.addComponentToTrace("ZZT_NAMED_COMPONENT");

		// Close the failure gate exactly: only named components trace.
		tracer.setMaxFailuresToTrace(count);
		ASSERT_FALSE(tracer.shouldTraceFailure());

		// The name list branch ignores the gate AND the pkgRef argument.
		EXPECT_TRUE(tracer.shouldTrace("ZZT_NAMED_COMPONENT", 0u));
		EXPECT_TRUE(tracer.shouldTrace("ZZT_NAMED_COMPONENT", 12345u));

		leaveGateOpen(count);
	}

	TEST(ComponentHeightTracerTests, ShouldTrace_UnnamedComponent_FollowsFailureGate)
	{
		const int count = calibrateFailureCount();
		ASSERT_GE(count, 0) << "tracer counter oracle broke";

		auto& tracer = ComponentHeightTracer::instance();

		// Gate closed: an unnamed component is not traced, whatever pkgRef.
		tracer.setMaxFailuresToTrace(count);
		ASSERT_FALSE(tracer.shouldTraceFailure());
		EXPECT_FALSE(tracer.shouldTrace("ZZT_UNNAMED_COMPONENT", 0u));
		EXPECT_FALSE(tracer.shouldTrace("ZZT_UNNAMED_COMPONENT", 999u));

		// Gate open: the same component traces (first-N-failures branch).
		tracer.setMaxFailuresToTrace(count + 1);
		ASSERT_TRUE(tracer.shouldTraceFailure());
		EXPECT_TRUE(tracer.shouldTrace("ZZT_UNNAMED_COMPONENT", 0u));

		leaveGateOpen(count);
	}

	TEST(ComponentHeightTracerTests, FailureLimit_GateClosesAtExactLimit_AndStaysClosed)
	{
		const int count = calibrateFailureCount();
		ASSERT_GE(count, 0) << "tracer counter oracle broke";

		auto& tracer = ComponentHeightTracer::instance();
		tracer.setMaxFailuresToTrace(count + 3);
		ASSERT_TRUE(tracer.shouldTraceFailure()) << "below the limit the gate must be open";

		tracer.markFailure(); // count+1
		tracer.markFailure(); // count+2
		EXPECT_TRUE(tracer.shouldTraceFailure()) << "still one failure short of the limit";

		tracer.markFailure(); // count+3 == limit
		EXPECT_FALSE(tracer.shouldTraceFailure()) << "at the limit the gate must close";

		// The gate never reopens: further marks keep it closed (the limiter
		// bounds the FIRST N failures of the process).
		tracer.markFailure();
		tracer.markFailure();
		EXPECT_FALSE(tracer.shouldTraceFailure());

		leaveGateOpen(count + 5);
	}

	TEST(ComponentHeightTracerTests, LogParseResult_MissingHeightKey0_MarksExactlyOneFailurePerUngatedCall)
	{
		const int count = calibrateFailureCount();
		ASSERT_GE(count, 0) << "tracer counter oracle broke";

		auto& tracer = ComponentHeightTracer::instance();

		// The exact anomaly the production parser looks for: ".comp_height"
		// at attribute index 0, but the lookup table has no "0" entry.
		const std::vector<std::string> attributeNames = { ".comp_height", ".comp_mount_type" };
		const std::map<std::string, std::string> missingKey0 = { { "1", "2" } };

		// Two units of budget: the first ungated call must consume exactly
		// one, the second must close the gate, the third must be a no-op.
		tracer.setMaxFailuresToTrace(count + 2);
		ASSERT_TRUE(tracer.shouldTraceFailure());

		tracer.logParseResult("ZZT_MISSING_KEY0", 1u, missingKey0, attributeNames);
		EXPECT_TRUE(tracer.shouldTraceFailure())
			<< "one ungated missing-key0 call must mark exactly one failure";

		tracer.logParseResult("ZZT_MISSING_KEY0", 1u, missingKey0, attributeNames);
		EXPECT_FALSE(tracer.shouldTraceFailure())
			<< "the second call must have consumed the last unit of budget";

		tracer.logParseResult("ZZT_MISSING_KEY0", 1u, missingKey0, attributeNames);
		EXPECT_FALSE(tracer.shouldTraceFailure())
			<< "a gated call must not mark (the count saturates the limit)";

		leaveGateOpen(count + 3);
	}

	TEST(ComponentHeightTracerTests, LogParseResult_PresentHeightOrOtherAttribute_DoesNotMarkFailure)
	{
		const int count = calibrateFailureCount();
		ASSERT_GE(count, 0) << "tracer counter oracle broke";

		auto& tracer = ComponentHeightTracer::instance();

		// One unit of budget: the gate is the only way the failure count can
		// be observed, and with a single unit one wrongly marked call closes
		// it. (With more units every call below could mark and each check
		// would still read open.)
		tracer.setMaxFailuresToTrace(count + 1);
		ASSERT_TRUE(tracer.shouldTraceFailure());

		// Populated height: ".comp_height" at index 0 AND key "0" present.
		const std::vector<std::string> attributeNames = { ".comp_height" };
		const std::map<std::string, std::string> populated = { { "0", "0.022000" } };
		tracer.logParseResult("ZZT_POPULATED", 1u, populated, attributeNames);
		tracer.logParseResult("ZZT_POPULATED", 1u, populated, attributeNames);
		EXPECT_TRUE(tracer.shouldTraceFailure())
			<< "a resolvable height value must not mark a failure";

		// Missing key "0", but ".comp_height" is NOT at index 0: the anomaly
		// condition does not apply, so nothing is marked.
		const std::vector<std::string> otherAttributeFirst = { ".comp_mount_type", ".comp_height" };
		const std::map<std::string, std::string> missingKey0 = { { "1", "2" } };
		tracer.logParseResult("ZZT_NO_COMP_HEIGHT_AT_0", 1u, missingKey0, otherAttributeFirst);
		EXPECT_TRUE(tracer.shouldTraceFailure())
			<< "without .comp_height at index 0 a missing key \"0\" is not a failure";

		// No attributes at all: likewise no mark.
		tracer.logParseResult("ZZT_NO_ATTRIBUTES", 1u, populated, {});
		EXPECT_TRUE(tracer.shouldTraceFailure());

		leaveGateOpen(count);
	}

	TEST(ComponentHeightTracerTests, LogHelpers_GatedCalls_PopulatedAndMissingInputsDoNotMutateState)
	{
		const int count = calibrateFailureCount();
		ASSERT_GE(count, 0) << "tracer counter oracle broke";

		auto& tracer = ComponentHeightTracer::instance();
		tracer.setMaxFailuresToTrace(count); // gate closed
		ASSERT_FALSE(tracer.shouldTraceFailure());

		// Exercise every helper against populated, missing-height, and empty
		// inputs for an UNNAMED component: all calls are gated no-ops and
		// must leave the failure count (and thus the gate) untouched.
		const std::vector<std::string> attributeNames = { ".comp_height" };
		const std::map<std::string, std::string> populated = { { "0", "0.022000" } };
		const std::map<std::string, std::string> missingKey0 = { { "1", "2" } };
		const std::map<std::string, std::string> emptyTable;

		const auto* comp = "ZZT_GATED_COMPONENT";
		tracer.logParseStart(comp, 1u, ";0=0.022000,1=2");
		tracer.logParseResult(comp, 1u, populated, attributeNames);
		tracer.logParseResult(comp, 1u, missingKey0, attributeNames);
		tracer.logParseResult(comp, 1u, emptyTable, {});
		tracer.logSerialization(comp, 1u, populated, attributeNames);
		tracer.logSerialization(comp, 1u, missingKey0, attributeNames);
		tracer.logGrpcResponse(comp, 1u, emptyTable, {});
		tracer.logRestResponse(comp, 1u, populated, attributeNames);

		// With the gate closed, an unnamed component is not traced.
		EXPECT_FALSE(tracer.shouldTrace("ZZT_GATED_COMPONENT", 1u));

		// Whether the calls consumed budget is observable only through the
		// gate, and a gate closed at `count` reads closed for any count:
		// `count + k < count` is false for every k. One unit of budget makes
		// the difference visible: with the limit at `count + 1` the gate
		// reads open exactly while nothing was marked.
		tracer.setMaxFailuresToTrace(count + 1);
		EXPECT_TRUE(tracer.shouldTraceFailure())
			<< "gated logging consumed failure budget (missing key0 included): "
			   "the failure count is now " << calibrateFailureCount() << ", was " << count;

		leaveGateOpen(count);
	}
}
