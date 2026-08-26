idf_component_register(
    SRCS "test_jk_protocol.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES unity bms_protocol
    WHOLE_ARCHIVE)
