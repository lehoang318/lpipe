#pragma once
#include <cstring>
#include <string>
#include "lpipe/common.hpp"
#include "lpipe/shm.hpp"
#include "lpipe/circular_buffer.hpp"

namespace lpipe {

class LpipeContext {
public:
    bool InitializeSender(const char* shm_name, const InterfaceDef* defs, size_t num_defs);
    bool InitializeReceiver(const char* shm_name);
    const InterfaceMetadata* FindInterface(const char* name) const;
    void* Base() const { return manager_.Base(); }
    CircularBuffer OpenBuffer(const char* name);
    template <typename T>
    TypedCircularBuffer<T> OpenTypedBuffer(const char* name) {
        TypedCircularBuffer<T> buf;
        const InterfaceMetadata* meta = FindInterface(name);
        if (meta && Base()) {
            buf.Init(meta, Base());
        }
        return buf;
    }
private:
    ShmManager manager_;
};

} // namespace lpipe
