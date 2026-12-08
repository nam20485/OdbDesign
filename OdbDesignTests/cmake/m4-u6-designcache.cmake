# Work item U6 / milestone M4 (test-coverage plan 5.5 "DesignCache"):
# resilience + deterministic-concurrency contract tests for
# OdbDesignLib/App/DesignCache: bulk load/save methods, throwing observers,
# response-payload commit guards racing eviction/Clear, lazy serialization
# budget gates, generation bumps, background-load lifecycle and destructor
# draining.
target_sources(OdbDesignTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/DesignCacheContractTests.cpp")
