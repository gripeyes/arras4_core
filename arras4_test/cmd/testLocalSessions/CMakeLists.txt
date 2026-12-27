# Copyright 2023-2024 DreamWorks Animation LLC and Intel Corporation
# SPDX-License-Identifier: Apache-2.0

add_executable(testLocalSessions main.cc)
target_link_libraries(testLocalSessions PRIVATE ${PROJECT_NAME}::client_local)

ArrasCore_cxx_compile_definitions(testLocalSessions)
ArrasCore_cxx_compile_features(testLocalSessions)
ArrasCore_cxx_compile_options(testLocalSessions)
ArrasCore_link_options(testLocalSessions)
