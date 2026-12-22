#pragma once
#include <ModuleManager/include/Interface/tye/module/ExecutionLocationCApi.h>
#include <atomic>
struct LocationBridgeEvidence {
    unsigned Polls = 0, Probes = 0, Stops = 0, Releases = 0;
    unsigned ServiceUnloads = 0, HostUnloads = 0, StorageDestroyed = 0;
    bool ThrowPoll = false;
    std::atomic<bool> FailWake{false};
    unsigned Opens = 0, WrongThreadCalls = 0;
    bool FailOpen = false;
    void (*OnOpen)(void*) = nullptr;
    void* OpenContext = nullptr;
    void (*OnWake)(void*) = nullptr;
    void* WakeContext = nullptr;
    void (*OnPoll)(void*, std::uint64_t deadlineNs) = nullptr;
    void* PollContext = nullptr;
};
