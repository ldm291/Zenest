idf_component_register(SRCS "paradise_adapter.c" INCLUDE_DIRS "include" REQUIRES esp_timer h717_cpu_c paradise_headers)
target_link_libraries(${COMPONENT_LIB} INTERFACE idf::h717_cpu_c)
