# Per-workstream test registration fragment — work item U6 / milestone M4
# (StreamSpoolCache, Design/ProductModel, ComponentHeightTracer).
# Included from OdbDesignTests/CMakeLists.txt; see the fragment contract there.

target_sources(OdbDesignTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/StreamSpoolCacheTests.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/DesignBuildTests.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ComponentHeightTracerTests.cpp")
