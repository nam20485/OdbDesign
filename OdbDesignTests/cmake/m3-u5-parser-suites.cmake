# M3 (U5): spec-driven synthetic suites for the product-model file parsers.
#
# One file per parser. Every test writes a synthetic file into its own temp
# directory, parses it through the real parser, and asserts independently
# computed values (oracle: the ODB++ spec 8.1 U4, the stdlib, or a round trip
# against a known vector -- never the parser's own output).
#
# Registered as a fragment (see the hook at the end of CMakeLists.txt) so a
# parallel branch adding other suites never edits the same source list.
target_sources(OdbDesignTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/StepHdrFileTests.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/FeaturesFileTests.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/EdaDataFileTests.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/MiscInfoFileTests.cpp")
