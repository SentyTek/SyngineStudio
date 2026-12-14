// ╒════════════════════════ Process.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-09-07                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include "Process.hpp"
#include "Syngine/Core/Logger.h"

namespace SynEditor {

Process::~Process() { m_process.reset(); }

void Process::Start(std::string command, std::string workingDirectory) {
    m_process.reset();
    {
        std::lock_guard lock(m_outputMutex);
        m_output.clear();
    }
    m_process = std::make_unique<TinyProcessLib::Process>(
        command,
        workingDirectory,
        [this](const char* bytes, size_t n) {
            std::lock_guard lock(m_outputMutex);
            m_output.append(bytes, n);
        },
        [this](const char* bytes, size_t n) {
            std::lock_guard lock(m_outputMutex);
            m_output.append(bytes, n);
        });
}

void Process::Kill() {
    if (m_process) {
        m_process->kill();
    }
    m_process.reset();
}

bool Process::IsRunning() const {
    if (!m_process) {
        return false;
    }
    int exitStatus = 0;
    return !m_process->try_get_exit_status(exitStatus);
}

int Process::GetExitCode() const {
    if (!m_process) {
        return -1;
    }
    int exitStatus = 0;
    return m_process->try_get_exit_status(exitStatus) ? exitStatus : -1;
}

void Process::Wait() {
    if (m_process) {
        m_process->get_exit_status();
    }
}

std::string Process::Output() const {
    std::lock_guard lock(m_outputMutex);
    return m_output;
}

} // namespace SynEditor
