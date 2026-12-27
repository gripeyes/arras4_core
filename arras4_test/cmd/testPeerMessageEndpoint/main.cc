// Copyright 2026 DreamWorks Animation LLC and Intel Corporation
// SPDX-License-Identifier: Apache-2.0

#include <exceptions/ShutdownException.h>
#include <message_impl/OpaqueContent.h>
#include <message_impl/PeerMessageEndpoint.h>

#include <condition_variable>
#include <cstring>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

using namespace arras4;
using namespace std::chrono_literals;

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

// A loopback byte stream. Stop the first sender inside its frame-header write,
// after the length is known and before the writer starts streaming payload.
class GatedPeer : public network::Peer
{
public:
    bool send(const void* data, size_t size) override
    {
        std::unique_lock<std::mutex> lock(mMutex);
        if (mStopped) return false;
        const auto* bytes = static_cast<const unsigned char*>(data);
        mBytes.insert(mBytes.end(), bytes, bytes + size);
        if (!mFirstWrite) {
            mFirstWrite = true;
            mChanged.notify_all();
            wait(lock, [&] { return mReleased || mStopped; });
        }
        mChanged.notify_all();
        return !mStopped;
    }

    bool receive_all(void* buffer, size_t size, unsigned int) override
    {
        std::unique_lock<std::mutex> lock(mMutex);
        if (mBytes.size() - mReadOffset < size) {
            mReadWaiting = true;
            mChanged.notify_all();
            wait(lock, [&] { return mBytes.size() - mReadOffset >= size || mStopped; });
        }
        if (mStopped) return false;
        std::memcpy(buffer, mBytes.data() + mReadOffset, size);
        mReadOffset += size;
        return true;
    }

    void threadSafeShutdown() override
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mStopped = true;
        mChanged.notify_all();
    }

    void waitForFirstWrite()
    {
        std::unique_lock<std::mutex> lock(mMutex);
        wait(lock, [&] { return mFirstWrite; });
    }

    void waitForBlockedReader()
    {
        std::unique_lock<std::mutex> lock(mMutex);
        wait(lock, [&] { return mReadWaiting; });
    }

    void releaseFirstWrite()
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mReleased = true;
        mChanged.notify_all();
    }

    void shutdown() override { threadSafeShutdown(); }
    void shutdown_send() override { threadSafeShutdown(); }
    void shutdown_receive() override { threadSafeShutdown(); }
    size_t receive(void*, size_t) override { throw std::logic_error("Unexpected receive"); }
    size_t peek(void*, size_t) override { throw std::logic_error("Unexpected peek"); }
    bool poll(bool, bool&, bool, bool&, unsigned int) override { throw std::logic_error("Unexpected poll"); }
    size_t bytesRead() const override { return mReadOffset; }
    size_t bytesWritten() const override { return mBytes.size(); }

private:
    template <class Predicate>
    void wait(std::unique_lock<std::mutex>& lock, Predicate ready)
    {
        require(mChanged.wait_for(lock, 5s, ready), "Timed out waiting for the test peer");
    }

    std::mutex mMutex;
    std::condition_variable mChanged;
    std::vector<unsigned char> mBytes;
    size_t mReadOffset = 0;
    bool mFirstWrite = false;
    bool mReadWaiting = false;
    bool mReleased = false;
    bool mStopped = false;
};

impl::Envelope envelope(const std::string& payload)
{
    auto buffer = std::make_shared<network::Buffer>(payload.size());
    buffer->write(reinterpret_cast<const unsigned char*>(payload.data()), payload.size());
    return impl::Envelope(std::make_shared<impl::OpaqueContent>(api::UUID(), 1, buffer));
}

std::string readPayload(impl::PeerMessageEndpoint& endpoint)
{
    const auto content = endpoint.getEnvelope().contentAs<impl::OpaqueContent>();
    require(content != nullptr, "Missing envelope payload");
    std::string payload;
    content->dataBuffer()->copyIntoString(payload);
    return payload;
}

template <class Operation>
bool wasShutdown(Operation operation)
{
    try {
        operation();
    } catch (const impl::ShutdownException&) {
        return true;
    }
    return false;
}

void testConcurrentWrites(const impl::Envelope& scene, const std::string& scenePayload,
                          const impl::Envelope& credit, const std::string& creditPayload)
{
    GatedPeer peer;
    impl::PeerMessageEndpoint endpoint(peer, false, "concurrent sends test");
    auto largeWrite = std::async(std::launch::async, [&] { endpoint.putEnvelope(scene); });
    peer.waitForFirstWrite();
    std::promise<void> creditStarted;
    auto smallWrite = std::async(std::launch::async, [&] {
        creditStarted.set_value();
        endpoint.putEnvelope(credit);
    });
    creditStarted.get_future().wait();
    const auto creditStatus = smallWrite.wait_for(250ms);
    peer.releaseFirstWrite();
    largeWrite.get();
    smallWrite.get();
    require(creditStatus == std::future_status::timeout, "Credit wrote during a partial scene frame");
    require(readPayload(endpoint) == scenePayload, "Scene frame was corrupted");
    require(readPayload(endpoint) == creditPayload, "Credit frame was corrupted");
}

void testShutdown(const impl::Envelope& scene, const impl::Envelope& credit)
{
    GatedPeer peer;
    impl::PeerMessageEndpoint endpoint(peer, false, "shutdown test");
    auto writer = std::async(std::launch::async, [&] {
        return wasShutdown([&] { endpoint.putEnvelope(scene); });
    });
    peer.waitForFirstWrite();
    auto reader = std::async(std::launch::async, [&] {
        return wasShutdown([&] { endpoint.getEnvelope(); });
    });
    peer.waitForBlockedReader();
    std::promise<void> creditStarted;
    auto queuedWriter = std::async(std::launch::async, [&] {
        creditStarted.set_value();
        return wasShutdown([&] { endpoint.putEnvelope(credit); });
    });
    creditStarted.get_future().wait();
    const auto creditStatus = queuedWriter.wait_for(250ms);
    endpoint.shutdown();
    require(creditStatus == std::future_status::timeout, "Credit was not queued behind scene write");
    require(writer.get() && reader.get() && queuedWriter.get(), "Shutdown did not interrupt all I/O");
}

}

int main()
{
    try {
        const std::string scenePayload(2 * 1024 * 1024, 's');
        const std::string creditPayload = "credit";
        const auto scene = envelope(scenePayload);
        const auto credit = envelope(creditPayload);
        testConcurrentWrites(scene, scenePayload, credit, creditPayload);
        std::cout << "Concurrent scene and credit frames arrived intact\n";
        testShutdown(scene, credit);
        std::cout << "Shutdown released the blocked reader and both writers\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
