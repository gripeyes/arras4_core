// Copyright 2023-2024 DreamWorks Animation LLC and Intel Corporation
// SPDX-License-Identifier: Apache-2.0

#include "LocalSessions.h"

namespace arras4 {
    namespace client {

LocalSessions::LocalSessions(impl::ProcessManager& procMan) :
    mProcessManager(procMan),
    mRegistry(std::make_shared<Registry>())
{}


std::shared_ptr<LocalSession> 
LocalSessions::createSession(api::ObjectConstRef definition,
                             const std::string& aSessionId,
                             LocalSession::TerminateFunc tf)
{
    std::shared_ptr<LocalSession> sp = std::make_shared<LocalSession>(mProcessManager, aSessionId);
    sp->setDefinition(definition);
    const auto sessionId = sp->address().session;
    sp->mRetire = [registry = std::weak_ptr<Registry>(mRegistry),
                   session = std::weak_ptr<LocalSession>(sp), sessionId] {
        if (auto state = registry.lock()) {
            std::lock_guard<std::mutex> lock(state->mutex);
            auto it = state->sessions.find(sessionId);
            if (it != state->sessions.end() && it->second == session.lock()) {
                state->sessions.erase(it);
            }
        }
    };
    try {
        sp->start(sp,tf);
        std::lock_guard<std::mutex> lock(mRegistry->mutex);
        // If the callback already finished, there is nothing to register.
        // Otherwise retirement will erase the entry after the callback returns.
        if (!sp->mTerminated) {
            mRegistry->sessions[sessionId] = sp;
        }
    } catch (...) {
        // The client cannot find an unregistered session during teardown.
        sp->abandon();
        // The manager can be destroyed as soon as createSession throws.
        // Reap the failed child while its monitor and accounting still exist.
        if (sp->mProcess.lock()) mProcessManager.removeProcess(sp->mAddress.computation);
        throw;
    }
    return sp;
}

std::shared_ptr<LocalSession>
LocalSessions::getSession(const api::UUID& sessionId)
{
    std::lock_guard<std::mutex> lock(mRegistry->mutex);
    auto it = mRegistry->sessions.find(sessionId);
    if (it != mRegistry->sessions.end()) {
        return it->second;
    }
    return std::shared_ptr<LocalSession>();
}

void
LocalSessions::stopSession(const api::UUID& sessionId)
{
    std::shared_ptr<LocalSession> sp = getSession(sessionId);
    if (sp) sp->stop();
}

void
LocalSessions::pauseSession(const api::UUID& sessionId)
{
    std::shared_ptr<LocalSession> sp = getSession(sessionId);
    if (sp) sp->pause();
}

void
LocalSessions::resumeSession(const api::UUID& sessionId)
{
    std::shared_ptr<LocalSession> sp = getSession(sessionId);
    if (sp) sp->resume();
}

void
LocalSessions::abandonSession(const api::UUID& sessionId)
{
    auto sp = getSession(sessionId);
    if (sp) {
        sp->abandon();
    }
}

}
}
