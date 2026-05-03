#include "lpipe/lpipe.hpp"

namespace lpipe {

bool LpipeContext::InitializeSender(const char* shm_name, const InterfaceDef* defs, size_t num_defs) {
    return manager_.Initialize(shm_name, defs, num_defs);
}

bool LpipeContext::InitializeReceiver(const char* shm_name) {
    return manager_.Attach(shm_name);
}

const InterfaceMetadata* LpipeContext::FindInterface(const char* name) const {
    return manager_.FindInterface(name);
}

CircularBuffer LpipeContext::OpenBuffer(const char* name) {
    CircularBuffer buf;
    const InterfaceMetadata* meta = FindInterface(name);
    if (meta && Base()) {
        buf.Init(reinterpret_cast<uint8_t*>(Base()) + meta->data_offset,
                 meta->max_records, meta->record_size, meta->user_struct_offset_in_record);
    }
    return buf;
}

} // namespace lpipe
