# M3/U5 workstream (branch nam/w2b-netlist-matrix): specification-driven
# suites for NetlistFile (new) and MatrixFile (spec-oriented synthetic-file
# tests; the four fixture-based pre-existing tests stay in MatrixFileTests.cpp,
# which is registered in CMakeLists.txt itself -- never re-register it here).
target_sources(OdbDesignTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/NetlistFileTests.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/MatrixFileSpecTests.cpp")
