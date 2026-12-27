# Copyright 2023-2024 DreamWorks Animation LLC and Intel Corporation
# SPDX-License-Identifier: Apache-2.0


add_subdirectory(testClient)

if(${PROJECT_NAME_UPPER}_BUILD_TESTING)
    add_subdirectory(testLocalSessions)
    add_subdirectory(testPeerMessageEndpoint)
endif()
