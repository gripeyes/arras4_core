# Copyright 2026 DreamWorks Animation LLC and Intel Corporation
# SPDX-License-Identifier: Apache-2.0

find_package(Threads REQUIRED)
add_executable(testPeerMessageEndpoint main.cc)
target_link_libraries(testPeerMessageEndpoint PRIVATE ${PROJECT_NAME}::message_impl Threads::Threads)

ArrasCore_cxx_compile_definitions(testPeerMessageEndpoint)
ArrasCore_cxx_compile_features(testPeerMessageEndpoint)
ArrasCore_cxx_compile_options(testPeerMessageEndpoint)
ArrasCore_link_options(testPeerMessageEndpoint)
