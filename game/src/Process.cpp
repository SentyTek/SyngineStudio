// ╒════════════════════════ Process.cpp ═╕
// │ Syngine Studio                       │
// │ Created 2026-09-07                   │
// ├──────────────────────────────────────┤
// │ Copyright (c) SentyTek 2025-2026     │
// │ Licensed under the MIT License       │
// ╰──────────────────────────────────────╯

#include "Process.hpp"

namespace SynEditor {

Process::~Process() { m_process.reset(); }

void Process::Start(std::string command, std::string workingDirectory) {
    m_process.reset();
    m_exitCode.reset();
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
    if (m_process->get_id() == 0
#ifndef _WIN32
        || m_process->get_id() < 0
#endif
    ) {
        m_exitCode = -1;
    }
}

void Process::Kill() {
    if (m_process) {
        m_process->kill();
    }
    m_process.reset();
    m_exitCode.reset();
}

bool Process::IsRunning() const {
    if (!m_process || m_exitCode) {
        return false;
    }
    int exitStatus = 0;
    if (!m_process->try_get_exit_status(exitStatus)) {
        return true;
    }
    m_exitCode = exitStatus;
    return false;
}

int Process::GetExitCode() const {
    if (IsRunning() || !m_exitCode) {
        return -1;
    }
    return *m_exitCode;
}

void Process::Wait() {
    if (m_process && !m_exitCode) {
        m_exitCode = m_process->get_exit_status();
    }
}

std::string Process::Output() const {
    std::lock_guard lock(m_outputMutex);
    return m_output;
}

} // namespace SynEditor
