#pragma once
// Fixed-capacity byte storage addressed by physical offset. Two backends:
//  * MemoryByteStore: one VirtualAlloc'd committed region (deterministic, no growth)
//  * FileByteStore:   a delete-on-close temp file (opt-in disk-backed replay buffer)

#include "core/Util.h"

#include <cstdint>
#include <memory>
#include <string>

namespace lc {

class ByteStore {
public:
    virtual ~ByteStore() = default;
    virtual uint64_t Capacity() const = 0;
    // Offsets/sizes never cross the end; ReplayBuffer splits wrapped ranges.
    virtual bool Write(uint64_t offset, const void* data, size_t size) = 0;
    virtual bool Read(uint64_t offset, void* dst, size_t size) const = 0;
    virtual bool IsDiskBacked() const = 0;
    // Bytes of process RAM held by this store (RAM backend: committed size).
    virtual uint64_t ResidentBytes() const = 0;
};

class MemoryByteStore final : public ByteStore {
public:
    // Returns nullptr when the allocation fails (insufficient memory).
    static std::unique_ptr<MemoryByteStore> Create(uint64_t capacity);
    ~MemoryByteStore() override;
    uint64_t Capacity() const override { return capacity_; }
    bool Write(uint64_t offset, const void* data, size_t size) override;
    bool Read(uint64_t offset, void* dst, size_t size) const override;
    bool IsDiskBacked() const override { return false; }
    uint64_t ResidentBytes() const override { return capacity_; }

private:
    MemoryByteStore(uint8_t* base, uint64_t capacity) : base_(base), capacity_(capacity) {}
    uint8_t* base_;
    uint64_t capacity_;
};

class FileByteStore final : public ByteStore {
public:
    // Creates a hidden temporary file in directory that the OS deletes when it is closed (also if
    // the process crashes). Returns nullptr and sets *error on failure.
    static std::unique_ptr<FileByteStore> Create(const std::wstring& directory, uint64_t capacity, std::wstring* error);
    ~FileByteStore() override = default;
    uint64_t Capacity() const override { return capacity_; }
    bool Write(uint64_t offset, const void* data, size_t size) override;
    bool Read(uint64_t offset, void* dst, size_t size) const override;
    bool IsDiskBacked() const override { return true; }
    uint64_t ResidentBytes() const override { return 0; }
    const std::wstring& Path() const { return path_; }

private:
    FileByteStore(UniqueHandle h, std::wstring path, uint64_t capacity)
        : file_(std::move(h)), path_(std::move(path)), capacity_(capacity) {}
    UniqueHandle file_;
    std::wstring path_;
    uint64_t capacity_;
};

}  // namespace lc
