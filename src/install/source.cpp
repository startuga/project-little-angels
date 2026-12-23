#include "install/source.hpp"

#include <windows.h>

#include <bcrypt.h>

#include <algorithm>
#include <cwchar>
#include <functional>
#include <utility>

namespace b2::install {

namespace {

constexpr usize kAesBlock = 16;

void check_crypto(NTSTATUS status) {
    if (status < 0) throw InstallError("Windows refused a cryptography call (is a system file damaged?).");
}

// Opened once and kept until the program ends
BCRYPT_ALG_HANDLE open_algorithm(const wchar_t* name, const wchar_t* chaining) {
    BCRYPT_ALG_HANDLE handle = nullptr;
    check_crypto(BCryptOpenAlgorithmProvider(&handle, name, nullptr, 0));
    if (chaining) {
        check_crypto(BCryptSetProperty(handle, BCRYPT_CHAINING_MODE, reinterpret_cast<u8*>(const_cast<wchar_t*>(chaining)),
                                       static_cast<ULONG>((std::wcslen(chaining) + 1) * sizeof(wchar_t)), 0));
    }
    return handle;
}

void put_be64(u8* out, u64 value) {
    for (int i = 7; i >= 0; --i, value >>= 8) out[i] = static_cast<u8>(value);
}

void aes_ecb(const Key128& key, std::span<u8> data, bool encrypt) {
    if (data.size() % kAesBlock != 0) throw InstallError("Internal error: incomplete AES block.");
    static const BCRYPT_ALG_HANDLE aes = open_algorithm(BCRYPT_AES_ALGORITHM, BCRYPT_CHAIN_MODE_ECB);
    BCRYPT_KEY_HANDLE handle = nullptr;  // One per call: a handle must not be shared between threads
    check_crypto(BCryptGenerateSymmetricKey(aes, &handle, nullptr, 0,
                                            const_cast<u8*>(key.data()), static_cast<ULONG>(key.size()), 0));
    NTSTATUS status = 0;
    for (usize done = 0; done < data.size() && status >= 0;) {
        const ULONG n = static_cast<ULONG>(std::min<usize>(data.size() - done, usize{1} << 30));
        ULONG written = 0;
        u8* p = data.data() + done;
        status = encrypt ? BCryptEncrypt(handle, p, n, nullptr, nullptr, 0, p, n, &written, 0)
                         : BCryptDecrypt(handle, p, n, nullptr, nullptr, 0, p, n, &written, 0);
        done += n;
    }
    BCryptDestroyKey(handle);
    check_crypto(status);
}

class FileSource final : public Source {
public:
    FileSource(HANDLE file, u64 size, std::string name) : Source(size), file_(file), name_(std::move(name)) {}
    ~FileSource() override { CloseHandle(file_); }

protected:
    void do_read(u64 offset, std::span<u8> out) const override {
        while (!out.empty()) {
            OVERLAPPED at{};
            at.Offset = static_cast<DWORD>(offset);
            at.OffsetHigh = static_cast<DWORD>(offset >> 32);
            const DWORD want = static_cast<DWORD>(std::min<usize>(out.size(), usize{1} << 30));
            DWORD got = 0;
            if (!ReadFile(file_, out.data(), want, &got, &at) || got == 0) {
                throw InstallError("Could not read " + name_ + " (Windows error " + std::to_string(GetLastError()) + ").");
            }
            offset += got;
            out = out.subspan(got);
        }
    }

private:
    HANDLE file_;
    std::string name_;
};

class MemorySource final : public Source {
public:
    explicit MemorySource(std::vector<u8> data) : Source(data.size()), data_(std::move(data)) {}

protected:
    void do_read(u64 offset, std::span<u8> out) const override { std::copy_n(data_.begin() + static_cast<i64>(offset), out.size(), out.begin()); }

private:
    std::vector<u8> data_;
};

class SliceSource final : public Source {
public:
    SliceSource(SourcePtr parent, u64 offset, u64 size) : Source(size), parent_(std::move(parent)), offset_(offset) {}

protected:
    void do_read(u64 offset, std::span<u8> out) const override { parent_->read(offset_ + offset, out); }

private:
    SourcePtr parent_;
    u64 offset_;
};

// Calls fn(range, offset, part of `out`) for every range that [offset, offset + out.size()) touches.
template <typename Range, typename Fn>
void for_each_range(const std::vector<Range>& ranges, u64 offset, std::span<u8> out, Fn fn) {
    auto it = std::ranges::upper_bound(ranges, offset, {}, &Range::offset);  // The first range starts at 0
    while (!out.empty()) {
        const u64 end = it == ranges.end() ? ~u64{0} : it->offset;
        const usize n = static_cast<usize>(std::min<u64>(end - offset, out.size()));
        fn(*std::prev(it), offset, out.first(n));
        offset += n;
        out = out.subspan(n);
        if (it != ranges.end()) ++it;
    }
}

template <typename Range>
void check_ranges(const std::vector<Range>& ranges) {
    if (ranges.empty() || ranges.front().offset != 0 || 
        std::ranges::adjacent_find(ranges, std::ranges::greater_equal{}, &Range::offset) != ranges.end()) {
        throw InstallError("The update file is damaged (its table of changes makes no sense).");
    }
}

class CtrSource final : public Source {
public:
    CtrSource(SourcePtr parent, const Key128& key, u64 file_offset, u32 secure_value, std::vector<CtrRange> ranges)
        : Source(parent->size()), parent_(std::move(parent)), key_(key), file_offset_(file_offset),
          secure_value_(secure_value), ranges_(std::move(ranges)) {}

protected:
    void do_read(u64 offset, std::span<u8> out) const override {
        const usize skip = static_cast<usize>(offset % kAesBlock);
        if (skip == 0 && (out.size() % kAesBlock == 0 || offset + out.size() == size())) {
            parent_->read(offset, out);
            decrypt(offset, out);
            return;
        }
        // Counters go by whole blocks, so read from the start of the first one
        std::vector<u8> whole = parent_->read_all(offset - skip, skip + out.size());
        decrypt(offset - skip, whole);
        std::copy_n(whole.begin() + static_cast<i64>(skip), out.size(), out.begin());
    }

private:
    void decrypt(u64 offset, std::span<u8> data) const {
        for_each_range(ranges_, offset, data, [&](const CtrRange& range, u64 at, std::span<u8> part) {
            aes_ctr(key_, u64{secure_value_} << 32 | range.generation, (file_offset_ + at) / kAesBlock, part);
        });
    }

    SourcePtr parent_;
    Key128 key_;
    u64 file_offset_;
    u32 secure_value_;
    std::vector<CtrRange> ranges_;
};

class PatchedSource final : public Source {
public:
    PatchedSource(SourcePtr original, SourcePtr update, u64 size, std::vector<PatchRange> ranges)
        : Source(size), original_(std::move(original)), update_(std::move(update)), ranges_(std::move(ranges)) {}

protected:
    void do_read(u64 offset, std::span<u8> out) const override {
        for_each_range(ranges_, offset, out, [&](const PatchRange& range, u64 at, std::span<u8> part) {
            (range.from_update ? update_ : original_)->read(range.source_offset + (at - range.offset), part);
        });
    }

private:
    SourcePtr original_;
    SourcePtr update_;
    std::vector<PatchRange> ranges_;
};

class VerifiedSource final : public Source {
public:
    VerifiedSource(SourcePtr parent, u64 block_size, std::vector<u8> hashes, bool pad_last_block)
        : Source(parent->size()), parent_(std::move(parent)), block_size_(block_size), hashes_(std::move(hashes)),
          pad_last_block_(pad_last_block) {}

protected:
    void do_read(u64 offset, std::span<u8> out) const override {
        const u64 first = offset / block_size_;
        const u64 last = (offset + out.size() + block_size_ - 1) / block_size_;
        const u64 start = first * block_size_;
        const u64 data_size = std::min(last * block_size_, size()) - start;
        const bool whole_blocks = start == offset && data_size == out.size() && !(pad_last_block_ && data_size % block_size_ != 0);
        std::vector<u8> copy;
        std::span<u8> data = out;
        if (!whole_blocks) {
            copy.resize(static_cast<usize>(pad_last_block_ ? (last - first) * block_size_ : data_size));  // Padded with zeros
            data = copy;
        }
        parent_->read(start, data.first(static_cast<usize>(data_size)));
        for (u64 block = first; block < last; ++block) {
            const usize at = static_cast<usize>((block - first) * block_size_);
            const Hash256 hash = sha256(data.subspan(at, std::min(static_cast<usize>(block_size_), data.size() - at)));
            if (!std::equal(hash.begin(), hash.end(), hashes_.begin() + static_cast<i64>(block * hash.size()))) {
                throw InstallError("The game files are damaged: a check failed. Dump the game or the update again.");
            }
        }
        if (!whole_blocks) std::copy_n(copy.begin() + static_cast<i64>(offset - start), out.size(), out.begin());
    }

private:
    SourcePtr parent_;
    u64 block_size_;
    std::vector<u8> hashes_;
    bool pad_last_block_;
};

}  // namespace

Hash256 sha256(std::span<const u8> data) {
    static const BCRYPT_ALG_HANDLE sha = open_algorithm(BCRYPT_SHA256_ALGORITHM, nullptr);
    Hash256 out{};
    BCRYPT_HASH_HANDLE hash = nullptr;
    check_crypto(BCryptCreateHash(sha, &hash, nullptr, 0, nullptr, 0, 0));
    NTSTATUS status = BCryptHashData(hash, const_cast<u8*>(data.data()), static_cast<ULONG>(data.size()), 0);
    if (status >= 0) status = BCryptFinishHash(hash, out.data(), static_cast<ULONG>(out.size()), 0);
    BCryptDestroyHash(hash);
    check_crypto(status);
    return out;
}

void aes_ecb_encrypt(const Key128& key, std::span<u8> data) { aes_ecb(key, data, true); }
void aes_ecb_decrypt(const Key128& key, std::span<u8> data) { aes_ecb(key, data, false); }

void aes_ctr(const Key128& key, u64 high, u64 first_block, std::span<u8> data) {
    std::vector<u8> stream((data.size() + kAesBlock - 1) / kAesBlock * kAesBlock);
    for (usize i = 0; i < stream.size(); i += kAesBlock) {
        put_be64(&stream[i], high);
        put_be64(&stream[i + 8], first_block++);
    }
    aes_ecb(key, stream, true);
    for (usize i = 0; i < data.size(); ++i) data[i] ^= stream[i];
}

void aes_xts_decrypt(const Key128& data_key, const Key128& tweak_key, u64 first_sector, usize sector_size, std::span<u8> data) {
    if (sector_size % kAesBlock != 0 || data.size() % sector_size != 0) throw InstallError("Internal error: incomplete sector.");
    std::vector<u8> tweaks(data.size());
    for (usize at = 0; at < data.size(); at += sector_size) {
        Key128 tweak{};
        put_be64(&tweak[8], first_sector++);
        aes_ecb(tweak_key, tweak, true);
        for (usize i = 0; i < sector_size; i += kAesBlock) {
            std::ranges::copy(tweak, tweaks.begin() + static_cast<i64>(at + i));
            u8 carry = 0;  // Times 2 in GF(2^128)
            for (u8& b : tweak) b = static_cast<u8>(b << 1 | std::exchange(carry, static_cast<u8>(b >> 7)));
            if (carry) tweak[0] ^= 0x87;
        }
    }
    for (usize i = 0; i < data.size(); ++i) data[i] ^= tweaks[i];
    aes_ecb(data_key, data, false);
    for (usize i = 0; i < data.size(); ++i) data[i] ^= tweaks[i];
}

void Source::read(u64 offset, std::span<u8> out) const {
    if (offset > size_ || out.size() > size_ - offset) throw InstallError("A game file is incomplete or damaged (data past its end).");
    if (!out.empty()) do_read(offset, out);
}

std::vector<u8> Source::read_all(u64 offset, u64 size) const {
    if (offset > size_ || size > size_ - offset) throw InstallError("A game file is incomplete or damaged (data past its end).");
    std::vector<u8> out(static_cast<usize>(size));
    read(offset, out);
    return out;
}

SourcePtr open_file(const std::filesystem::path& path) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    LARGE_INTEGER size{};
    if (file == INVALID_HANDLE_VALUE) throw InstallError("Could not open " + path.string() + ".");
    if (!GetFileSizeEx(file, &size)) {
        CloseHandle(file);
        throw InstallError("Could not read " + path.string() + ".");
    }
    return std::make_shared<FileSource>(file, static_cast<u64>(size.QuadPart), path.string());
}

SourcePtr memory_source(std::vector<u8> data) { return std::make_shared<MemorySource>(std::move(data)); }

SourcePtr slice(SourcePtr parent, u64 offset, u64 size) {
    if (offset > parent->size() || size > parent->size() - offset) {
        throw InstallError("A game file is incomplete or damaged (a part goes past its end).");
    }
    return std::make_shared<SliceSource>(std::move(parent), offset, size);
}

SourcePtr ctr_source(SourcePtr parent, const Key128& key, u64 file_offset, u32 secure_value, std::vector<CtrRange> ranges) {
    check_ranges(ranges);
    if (file_offset % kAesBlock != 0 || std::ranges::any_of(ranges, [](const CtrRange& r) { return r.offset % kAesBlock != 0; })) {
        throw InstallError("The game file is damaged (an encrypted part starts in the middle of a block).");
    }
    return std::make_shared<CtrSource>(std::move(parent), key, file_offset, secure_value, std::move(ranges));
}

SourcePtr patched_source(SourcePtr original, SourcePtr update, u64 size, std::vector<PatchRange> ranges) {
    check_ranges(ranges);
    return std::make_shared<PatchedSource>(std::move(original), std::move(update), size, std::move(ranges));
}

SourcePtr verified_source(SourcePtr parent, u64 block_size, std::vector<u8> hashes, bool pad_last_block) {
    if (block_size == 0 || (parent->size() + block_size - 1) / block_size * sizeof(Hash256) > hashes.size()) {
        throw InstallError("The game file is damaged (its table of checks is too small).");
    }
    return std::make_shared<VerifiedSource>(std::move(parent), block_size, std::move(hashes), pad_last_block);
}

}  // namespace b2::install
