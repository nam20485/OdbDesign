# Tests for the test harness itself. Currently IsolatedDesignArchive, the
# isolated-copy helper that keeps real-design tests from writing into the
# shared ODB_TEST_DATA_DIR (see Fixtures/IsolatedDesignArchive.h).
target_sources(OdbDesignTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/IsolatedDesignArchiveTests.cpp")
