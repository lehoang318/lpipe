#pragma once

#include "endpoint.hpp"
#include "lpipe/common.hpp"
#include "lpipe/error.hpp"

#include <memory>

namespace lpipe {
namespace internal {

class Provider {
public:
    // Auto-configured from generated code (kServiceConfig).
    explicit Provider(const ServiceConfig& cfg)
        : ep_(cfg.defs, cfg.count, Role::Provider, cfg.shm_name) {}

    // Manual config for testing / benchmarks (no generated headers).
    Provider(const AttributeDef* defs, uint32_t count, const char* shm_name)
        : ep_(defs, count, Role::Provider, shm_name) {}

    Provider(Provider&&) = default;
    Provider& operator=(Provider&&) = default;

    // ------------------------------------------------------------------
    // Low-level index-based API
    // These are the primitives used by the code generator to implement
    // Provider wrappers. End-user code should prefer:
    //   - Provider (compile-time type-safe, e.g. typed.write_temperature(t))
    //   - write_by_name() (runtime lookup by attribute name)
    // ------------------------------------------------------------------
    // ------------------------------------------------------------------
    // Write a record to attribute #index.
    //
    // The `index` parameter is the ATTRIBUTE index — 0-based, corresponding
    // to the order of attributes in the JSON config's "attributes" array.
    // It is NOT a record index within the ring buffer.
    //
    // These are low-level primitives used by the code generator.
    // End-user code should prefer the generated Provider wrapper.
    // ------------------------------------------------------------------
    template<typename T>
    Error write(uint32_t index, const T& data) {
        return ep_.write(index, data);
    }

    // Rvalue write overload — SFINAE-constrained
    template<typename T>
    std::enable_if_t<!std::is_lvalue_reference_v<T>, Error>
    write(uint32_t index, T&& data) {
        return ep_.write(index, std::forward<T>(data));
    }

    // ------------------------------------------------------------------
    // Read a record from attribute #index.
    //
    // The `index` parameter is the ATTRIBUTE index — 0-based, corresponding
    // to the order of attributes in the JSON config's "attributes" array.
    // It is NOT a record index within the ring buffer.
    //
    // These are low-level primitives used by the code generator.
    // End-user code should prefer the generated Consumer wrapper.
    // ------------------------------------------------------------------
    template<typename T>
    Error read(uint32_t index, T& data,
               uint64_t* out_timestamp_ns = nullptr,
               uint8_t*  out_counter = nullptr) {
        return ep_.read(index, data, out_timestamp_ns, out_counter);
    }

    // Name-based write
    template<typename T>
    Error write_by_name(const char* name, const T& data) {
        return ep_.write_by_name(name, data);
    }

    // Rvalue write_by_name overload — SFINAE-constrained
    template<typename T>
    std::enable_if_t<!std::is_lvalue_reference_v<T>, Error>
    write_by_name(const char* name, T&& data) {
        return ep_.write_by_name(name, std::forward<T>(data));
    }

    // Name-based read (diagnostic)
    template<typename T>
    Error read_by_name(const char* name, T& data,
                       uint64_t* out_timestamp_ns = nullptr,
                       uint8_t*  out_counter = nullptr) {
        return ep_.read_by_name(name, data, out_timestamp_ns, out_counter);
    }

    // Name lookup
    uint32_t index_of(const char* name) const {
        return ep_.index_of(name);
    }

    uint32_t count() const noexcept { return ep_.count(); }
    const ShmHeader* header() const { return ep_.header(); }

    // Smart pointer read — returns std::unique_ptr<T> (nullptr on error)
    template<typename T>
    std::unique_ptr<T> read_ptr(uint32_t index,
                                 uint64_t* out_timestamp_ns = nullptr,
                                 uint8_t* out_counter = nullptr) {
        return ep_.template read_ptr<T>(index, out_timestamp_ns, out_counter);
    }

    // Smart pointer read with discriminated error
    template<typename T>
    std::unique_ptr<T> read_ptr(uint32_t index, Error* out_err,
                                 uint64_t* out_timestamp_ns = nullptr,
                                 uint8_t* out_counter = nullptr) {
        return ep_.template read_ptr<T>(index, out_err, out_timestamp_ns, out_counter);
    }

    // Name-based smart pointer read
    template<typename T>
    std::unique_ptr<T> read_ptr_by_name(const char* name,
                                         uint64_t* out_timestamp_ns = nullptr,
                                         uint8_t* out_counter = nullptr) {
        return ep_.template read_ptr_by_name<T>(name, out_timestamp_ns, out_counter);
    }

    // Name-based smart pointer read with discriminated error
    template<typename T>
    std::unique_ptr<T> read_ptr_by_name(const char* name, Error* out_err,
                                         uint64_t* out_timestamp_ns = nullptr,
                                         uint8_t* out_counter = nullptr) {
        return ep_.template read_ptr_by_name<T>(name, out_err, out_timestamp_ns, out_counter);
    }

private:
    Endpoint ep_;
};

} // namespace internal
} // namespace lpipe
