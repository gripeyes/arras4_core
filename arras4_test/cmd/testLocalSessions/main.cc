// Copyright 2023-2024 DreamWorks Animation LLC and Intel Corporation
// SPDX-License-Identifier: Apache-2.0

#include <client/local/LocalSessions.h>
#include <client/local/SessionError.h>
#include <network/IPCSocketPeer.h>
#include <shared_impl/RegistrationData.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <fcntl.h>
#include <unistd.h>

namespace {

using namespace arras4;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Predicate>
void waitFor(Predicate ready, const char* message)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!ready()) {
        require(std::chrono::steady_clock::now() < deadline, message);
        std::this_thread::sleep_for(5ms);
    }
}

// This executable also acts as execComp so the test needs no renderer or Rez.
int runChild(const char* configPath)
{
    std::ifstream input(configPath);
    api::Object config;
    input >> config;
    unlink(configPath);

    const auto mode = config["config"]["retirement"]["testMode"].asString();
    if (mode == "never connects") return 1;

    network::IPCSocketPeer peer;
    const auto socket = config["ipc"].asString();
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    for (;;) {
        try {
            peer.connect(socket);
            break;
        } catch (const std::exception&) {
            if (std::chrono::steady_clock::now() >= deadline) {
                throw;
            }
            std::this_thread::sleep_for(5ms);
        }
    }

    impl::RegistrationData registration(mode == "bad registration" ? 0 : 4, 0, 0);
    registration.mType = impl::REGISTRATION_EXECUTOR;
    peer.send_or_throw(&registration, sizeof(registration), "testLocalSessions::runChild");
    if (mode == "stop" || mode == "abandon") {
        std::this_thread::sleep_for(5s);
    }
    return 0;
}

unsigned descriptorCount()
{
    unsigned count = 0;
    for (int fd = 0; fd < 1024; ++fd) {
        if (fcntl(fd, F_GETFD) != -1) {
            ++count;
        }
    }
    return count;
}

struct Observations
{
    std::atomic<unsigned> calls{0};
    std::atomic<bool> expected{false};
    std::atomic<bool> releaseCallback{false};
};

void runSessions(const char* binary)
{
    const auto temp = fs::temp_directory_path();
    auto pattern = (temp / "arras-local-retirement-XXXXXX").string();
    auto* directory = mkdtemp(pattern.data());
    require(directory, "Cannot create test directory");
    const fs::path root(directory);
    struct Cleanup
    {
        fs::path path;
        ~Cleanup()
        {
            std::error_code error;
            fs::remove_all(path, error);
        }
    } cleanup{root};
    fs::create_symlink(fs::absolute(binary), root / "execComp");
    const auto* path = std::getenv("PATH");
    const auto searchPath = root.string() + ":" + (path ? path : "");
    require(setenv("PATH", searchPath.c_str(), 1) == 0, "Cannot set test PATH");

    api::Object definition;
    definition["computations"]["(client)"] = api::emptyObject;
    auto& computation = definition["computations"]["retirement"];
    computation["environment"] = api::emptyObject;
    computation["requirements"]["packaging_system"] = "current-environment";
    computation["requirements"]["resources"]["cores"] = 1;
    computation["requirements"]["resources"]["memoryMB"] = 64;

    impl::ProcessManager manager(0, false, false, false, false);
    unsigned baseline = 0;
    std::unique_ptr<client::LocalSessions> sessions;
    for (unsigned index = 0; index < 201; ++index) {
        // Mix reconnects on the same registry with registry teardown.
        if (index % 25 == 0) {
            sessions = std::make_unique<client::LocalSessions>(manager);
        }
        const auto mode = index % 3 == 0 ? "stop" : index % 3 == 1 ? "abandon" : "early";
        computation["testMode"] = mode;
        const auto id = api::UUID::generate();
        auto observations = std::make_shared<Observations>();
        auto session = sessions->createSession(definition, id.toString(),
            [observations, holdCallback = index == 0](bool expected, api::ObjectConstRef) {
                observations->expected = expected;
                ++observations->calls;
                if (holdCallback) {
                    waitFor([&] { return observations->releaseCallback.load(); },
                            "Timed out waiting to release the termination callback");
                }
            });
        const auto computationId = session->address().computation;
        std::weak_ptr<client::LocalSession> retired = session;
        if (index % 3 != 2) {
            if (index % 3 == 1) {
                sessions->abandonSession(id);
            }
            sessions->stopSession(id);
        }
        session.reset();

        if (index == 0) {
            waitFor([&] { return observations->calls != 0; }, "Stop callback did not run");
            auto abandon = std::async(std::launch::async, [&] { sessions->abandonSession(id); });
            const auto state = abandon.wait_for(50ms);
            observations->releaseCallback = true;
            abandon.get();
            require(state == std::future_status::timeout,
                    "Abandon could not find a session with an active termination callback");
        }

        waitFor([&] { return retired.expired() && !manager.getProcess(computationId); },
                "Finished session or process still retained");
        require(observations->calls == (index % 3 == 1 ? 0u : 1u),
                "Termination callback was missing or duplicated");
        if (index % 3 != 1) {
            require(observations->expected == (index % 3 == 0), "Unexpected stop flag");
        }
        if (index == 0) {
            baseline = descriptorCount();
        }
    }
    waitFor([&] { return descriptorCount() <= baseline; },
            "Local session descriptors accumulated");

    for (bool abandon : {false, true}) {
        auto observations = std::make_shared<Observations>();
        {
            impl::ProcessManager closing(0, false, false, false, false);
            client::LocalSessions registry(closing);
            computation["testMode"] = "abandon";
            const auto id = api::UUID::generate();
            auto child = registry.createSession(definition, id.toString(),
                [observations](bool, api::ObjectConstRef) { ++observations->calls; });
            if (abandon) registry.abandonSession(id);
            // No explicit stop. Immediate destruction must reap the child.
        }
        require(observations->calls == (abandon ? 0u : 1u), "Wrong shutdown callback count");
    }

    computation["testMode"] = "never connects";
    const auto started = std::chrono::steady_clock::now();
    std::string reason;
    try {
        sessions->createSession(definition, api::UUID::generate().toString(), {});
    } catch (const client::SessionError& error) {
        reason = error.what();
    }
    require(reason == "Computation exited before it connected", "Exited child was not reported");
    require(std::chrono::steady_clock::now() - started < 2s, "Waited for a child that had exited");

    computation["testMode"] = "bad registration";
    try {
        sessions->createSession(definition, api::UUID::generate().toString(), {});
    } catch (const client::SessionError& error) {
        require(std::string(error.what()) == "Computation sent invalid registration data",
                "Child failed before the expected registration error");
        return;
    }
    throw std::runtime_error("Invalid child registration succeeded");
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (fs::path(argv[0]).filename() == "execComp") {
            require(argc > 1, "Missing child config");
            return runChild(argv[argc - 1]);
        }
        runSessions(argv[0]);
        std::cout << "Local session retirement passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
