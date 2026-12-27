// Copyright 2026 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

namespace arras4::log::localTrace {

inline const char* path()
{
    const char* file = std::getenv("MOONRAY_VIEWPORT_TRACE");
    return file && *file ? file : nullptr;
}

inline uint64_t now()
{
    timespec stamp{};
    if (clock_gettime(CLOCK_MONOTONIC, &stamp) != 0) return 0;
    return uint64_t(stamp.tv_sec) * 1000000000 + stamp.tv_nsec;
}

inline void event(const char* file, const char* phase, const char* session,
                  const char* key, uint64_t timestamp)
{
    if (!file || !session || !*session || !timestamp) return;
    char line[256];
    const int size = std::snprintf(line, sizeof(line), "viewport_trace %s %s %s %llu\n",
                                   phase, session, key, static_cast<unsigned long long>(timestamp));
    if (size <= 0 || size >= static_cast<int>(sizeof(line))) return;
    const int fd = open(file, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return;
    // One append keeps concurrent events from separate local processes intact.
    (void)write(fd, line, size);
    close(fd);
}

inline void event(const char* file, const char* phase, const char* session,
                  uint32_t syncId, uint64_t timestamp)
{
    if (!file) return;
    char key[16];
    std::snprintf(key, sizeof(key), "%u", syncId);
    event(file, phase, session, key, timestamp);
}

} // namespace arras4::log::localTrace
