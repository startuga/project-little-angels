#pragma once

#include "common/types.hpp"

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

// Read-only views stacked on each other: file -> slice -> decrypted -> patched -> verified.
// Everything here may be read from several threads at once.
namespace b2::install {

// Anything that stops the installation; the text is shown to the user as it is.
struct InstallError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

using Key128 = std::array<u8, 16>;
using Hash256 = std::array<u8, 32>;

Hash256 sha256(std::span<const u8> data);
void aes_ecb_encrypt(const Key128& key, std::span<u8> data);  // Whole blocks, in place
void aes_ecb_decrypt(const Key128& key, std::span<u8> data);
// The counter is `high` followed by the number of the block, both big-endian.
void aes_ctr(const Key128& key, u64 high, u64 first_block, std::span<u8> data);
// XTS with the sector number stored big-endian, as Nintendo does.
void aes_xts_decrypt(const Key128& data_key, const Key128& tweak_key, u64 first_sector, usize sector_size, std::span<u8> data);

class Source {
public:
    explicit Source(u64 size) : size_(size) {}
    virtual ~Source() = default;
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;

    u64 size() const { return size_; }
    void read(u64 offset, std::span<u8> out) const;  // Throws when the range is not inside the source
    std::vector<u8> read_all(u64 offset, u64 size) const;
    template <typename T>
    T read_value(u64 offset) const {
        std::array<u8, sizeof(T)> raw;
        read(offset, raw);
        return read_le_unchecked<T>(raw.data());
    }

protected:
    virtual void do_read(u64 offset, std::span<u8> out) const = 0;

private:
    u64 size_;
};
using SourcePtr = std::shared_ptr<const Source>;

SourcePtr open_file(const std::filesystem::path& path);
SourcePtr memory_source(std::vector<u8> data);
SourcePtr slice(SourcePtr parent, u64 offset, u64 size);

// Part of an encrypted section that uses its own counter (update files change it per range).
struct CtrRange {
    u64 offset;
    u32 generation;
};
// `file_offset` is where `parent` starts in its file, because the counter depends on it.
SourcePtr ctr_source(SourcePtr parent, const Key128& key, u64 file_offset, u32 secure_value, std::vector<CtrRange> ranges);

// Where a range of an updated section comes from: the original game or the update.
struct PatchRange {
    u64 offset;
    u64 source_offset;
    bool from_update;
};
SourcePtr patched_source(SourcePtr original, SourcePtr update, u64 size, std::vector<PatchRange> ranges);

// Compares every block with its hash before handing it out.
SourcePtr verified_source(SourcePtr parent, u64 block_size, std::vector<u8> hashes, bool pad_last_block);

}  // namespace b2::install
