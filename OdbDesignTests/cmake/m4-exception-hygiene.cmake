# Per-workstream test registration fragment — exception hygiene (closure wave
# follow-up): what callers are told when a design fails to load.
#   ClientFacingErrorTests.cpp  — the gRPC status a client receives
#   ExceptionPropagationTests.cpp — the exception type and message a library
#                                  caller receives
#   ExceptionStatusTests.cpp   — the status text the service prepares from a
#                                  caught exception, and that preparing it never
#                                  throws
target_sources(OdbDesignTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/ClientFacingErrorTests.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ExceptionPropagationTests.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ExceptionStatusTests.cpp")
