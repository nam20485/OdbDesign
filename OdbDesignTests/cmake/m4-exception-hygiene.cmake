# Per-workstream test registration fragment — exception hygiene (closure wave
# follow-up): what a gRPC client is told when a design fails to load.
target_sources(OdbDesignTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/ClientFacingErrorTests.cpp")
