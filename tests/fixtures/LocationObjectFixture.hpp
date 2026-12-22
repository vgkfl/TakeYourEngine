#pragma once
#include <ModuleManager/include/Interface/tye/module/ModuleProtocolCApi.h>
#include <thread>
struct LocationObjectEvidence {
    unsigned Constructs = 0, Binds = 0, Destroys = 0, Unloads = 0;
    unsigned WrongThread = 0, WindowOpen = 0, WindowClosed = 0, ControlDenied = 0;
    bool FailConstruct = false, FailBind = false, ThrowBind = false, CloseConstruct = false, CloseBind = false;
    std::thread::id OwnerThread;
    TyeAbiHostExtensionQueryApi SavedQuery{};
    void* CloseContext = nullptr;
    void (*Close)(void*) = nullptr;
};
