#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

// CPU copies of the last write to each constant buffer (core.cpp ConstantSnapshot), and the mapped pointers between
// Map and Unmap.
//
// Until 2026-11-22 core.cpp kept both behind ONE mutex: every constant write of every recording thread took it twice
// (Map, Unmap) and allocated and freed two map nodes per pair. The game writes one constant buffer per draw, so in a
// 10k-draw shadow pass recorded on several threads this lock was taken tens of thousands of times a frame by
// threads that have nothing to do with each other (LegacyStore below is that code, kept for tools/burg40_test).
//
// Store: the copies sit in 64 shards by buffer address, the pending maps in 32 shards by context address. A context
// is recorded by one thread at a time, so its pending shard is almost never contended, and two threads only meet on
// a copy shard when their buffers hash together. Contents and per-buffer write order are the same as before; the
// keys are opaque addresses (never dereferenced).
namespace ccap
{
struct Mapped
{
    const void* buffer = nullptr; // null: nothing pending
    void* data = nullptr;
    uint32_t size = 0;
    uint32_t type = 0;
};

#pragma warning(push)
#pragma warning(disable : 4324) // padded due to alignment specifier
// Second round (2026-11-23, in-game: 14.6k Map/Unmap pairs per frame, 0.15 us each in our hooks): no mutex and no
// hash lookup on the common path.
//   - Pending maps live in a per-context record (a fixed table claimed once per context by compare-and-swap; the
//     thread remembers its context's record). One uncontended spin flag guards it, so a context that changes threads
//     between Map and Unmap still works.
//   - Each buffer's copy is a Slot that is never erased; a thread remembers the slots of the buffers it wrote last
//     (direct-mapped by address), so a write is: slot flag, memcpy.
// Contexts beyond the table (256) and everything about readers go through the sharded maps as before.
class Store
{
public:
    Store() : m_id(NextId().fetch_add(1) + 1) {}
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    // Map hook: `resource` is the pointer Unmap will be called with, `buffer` the key of the copy.
    void OnMap(const void* context, const void* resource, const void* buffer, void* data, uint32_t size, uint32_t type)
    {
        if (ContextRecord* r = RecordOf(context))
        {
            Guard guard(r->busy);
            for (uint32_t i = 0; i < r->count; ++i)
                if (r->maps[i].mapped.buffer == buffer)
                {
                    r->maps[i].resource = resource;
                    r->maps[i].mapped = { buffer, data, size, type };
                    return;
                }
            if (r->count < kInline)
            {
                r->maps[r->count] = { context, resource, { buffer, data, size, type } };
                r->pending.store(++r->count + static_cast<uint32_t>(r->overflow.size()), std::memory_order_relaxed);
                return;
            }
            for (Pending& p : r->overflow)
                if (p.mapped.buffer == buffer)
                {
                    p.resource = resource;
                    p.mapped = { buffer, data, size, type };
                    return;
                }
            r->overflow.push_back({ context, resource, { buffer, data, size, type } });
            r->pending.store(r->count + static_cast<uint32_t>(r->overflow.size()), std::memory_order_relaxed);
            return;
        }
        PendingShard& shard = PendingOf(context);
        std::lock_guard lock(shard.mutex);
        for (Pending& p : shard.maps)
            if (p.context == context && p.mapped.buffer == buffer)
            {
                p.resource = resource;
                p.mapped = { buffer, data, size, type };
                return;
            }
        shard.maps.push_back({ context, resource, { buffer, data, size, type } });
    }

    // Unmap hook: the pending map of (context, resource), removed. buffer == nullptr when there is none.
    Mapped TakeMapped(const void* context, const void* resource)
    {
        if (ContextRecord* r = RecordOf(context))
        {
            if (r->pending.load(std::memory_order_relaxed) == 0)
                return {}; // nothing mapped through us on this context (textures, small buffers, vertex data)
            Guard guard(r->busy);
            for (uint32_t i = 0; i < r->count; ++i)
                if (r->maps[i].resource == resource)
                {
                    const Mapped m = r->maps[i].mapped;
                    r->maps[i] = r->maps[--r->count];
                    r->pending.store(r->count + static_cast<uint32_t>(r->overflow.size()), std::memory_order_relaxed);
                    return m;
                }
            for (size_t i = 0; i < r->overflow.size(); ++i)
                if (r->overflow[i].resource == resource)
                {
                    const Mapped m = r->overflow[i].mapped;
                    r->overflow[i] = r->overflow.back();
                    r->overflow.pop_back();
                    r->pending.store(r->count + static_cast<uint32_t>(r->overflow.size()), std::memory_order_relaxed);
                    return m;
                }
            return {};
        }
        PendingShard& shard = PendingOf(context);
        std::lock_guard lock(shard.mutex);
        for (size_t i = 0; i < shard.maps.size(); ++i)
            if (shard.maps[i].context == context && shard.maps[i].resource == resource)
            {
                const Mapped m = shard.maps[i].mapped;
                shard.maps[i] = shard.maps.back();
                shard.maps.pop_back();
                return m;
            }
        return {};
    }

    // The copy of `buffer` becomes `total` bytes long; [offset, offset + bytes) is overwritten.
    void Write(const void* buffer, const void* data, size_t offset, size_t bytes, size_t total)
    {
        Slot& slot = SlotOf(buffer);
        Guard guard(slot.busy);
        slot.bytes.resize(total);
        if (offset <= total && bytes <= total - offset)
            std::memcpy(slot.bytes.data() + offset, data, bytes);
    }

    // First `bytes` of the last write; false if unknown or shorter.
    bool Read(const void* buffer, void* out, size_t bytes)
    {
        Slot* slot = FindSlot(buffer);
        if (!slot)
            return false;
        Guard guard(slot->busy);
        if (slot->bytes.size() < bytes)
            return false;
        std::memcpy(out, slot->bytes.data(), bytes);
        return true;
    }

    bool Copy(const void* buffer, std::vector<std::byte>& out)
    {
        Slot* slot = FindSlot(buffer);
        if (!slot)
            return false;
        Guard guard(slot->busy);
        if (slot->bytes.empty())
            return false; // created by a writer that has not copied yet: same as unknown
        out = slot->bytes;
        return true;
    }

private:
    static constexpr uint32_t kInline = 4;
    static constexpr size_t kRecords = 256;
    static constexpr size_t kSlotCache = 128;
    struct Guard // uncontended in practice: one context / one buffer is written by one thread at a time
    {
        explicit Guard(std::atomic_flag& f) : flag(f)
        {
            while (flag.test_and_set(std::memory_order_acquire))
                std::this_thread::yield();
        }
        ~Guard() { flag.clear(std::memory_order_release); }
        std::atomic_flag& flag;
    };
    struct Pending
    {
        const void* context;
        const void* resource;
        Mapped mapped;
    };
    struct alignas(64) ContextRecord
    {
        std::atomic<const void*> context{ nullptr };
        std::atomic<uint32_t> pending{ 0 }; // count + overflow.size(), readable without the flag
        std::atomic_flag busy = ATOMIC_FLAG_INIT;
        uint32_t count = 0;
        Pending maps[kInline]{};
        std::vector<Pending> overflow;
    };
    struct Slot
    {
        std::atomic_flag busy = ATOMIC_FLAG_INIT;
        std::vector<std::byte> bytes;
    };
    struct alignas(64) PendingShard
    {
        std::mutex mutex;
        std::vector<Pending> maps;
    };
    struct alignas(64) CopyShard
    {
        std::mutex mutex;
        std::unordered_map<const void*, Slot> slots; // nodes never move and are never erased
    };
    static std::atomic<uint64_t>& NextId()
    {
        static std::atomic<uint64_t> id{ 0 };
        return id;
    }
    static size_t Hash(const void* p, unsigned bits)
    {
        return static_cast<size_t>(((reinterpret_cast<uintptr_t>(p) >> 4) * 0x9E3779B97F4A7C15ull) >> (64 - bits));
    }
    PendingShard& PendingOf(const void* context) { return m_pending[Hash(context, 5)]; }
    CopyShard& CopyOf(const void* buffer) { return m_copies[Hash(buffer, 6)]; }

    // This context's record, claimed on first use; nullptr when the table is full (then the sharded path, always:
    // records are never given back, so a context never changes path).
    ContextRecord* RecordOf(const void* context)
    {
        struct Last
        {
            uint64_t store = 0;
            const void* context = nullptr;
            ContextRecord* record = nullptr;
        };
        thread_local Last last;
        if (last.store == m_id && last.context == context)
            return last.record;
        ContextRecord* found = nullptr;
        const size_t start = Hash(context, 8);
        for (size_t i = 0; i < kRecords; ++i)
        {
            ContextRecord& r = m_records[(start + i) & (kRecords - 1)];
            const void* key = r.context.load(std::memory_order_acquire);
            if (!key)
            {
                const void* expected = nullptr;
                if (r.context.compare_exchange_strong(expected, context, std::memory_order_acq_rel))
                    key = context;
                else
                    key = expected;
            }
            if (key == context)
            {
                found = &r;
                break;
            }
        }
        last = { m_id, context, found };
        return found;
    }

    Slot* FindSlot(const void* buffer)
    {
        CopyShard& shard = CopyOf(buffer);
        std::lock_guard lock(shard.mutex);
        const auto found = shard.slots.find(buffer);
        return found == shard.slots.end() ? nullptr : &found->second;
    }

    Slot& SlotOf(const void* buffer)
    {
        struct Cached
        {
            uint64_t store = 0;
            const void* buffer = nullptr;
            Slot* slot = nullptr;
        };
        thread_local Cached cache[kSlotCache];
        Cached& c = cache[Hash(buffer, 7)];
        if (c.store == m_id && c.buffer == buffer)
            return *c.slot;
        CopyShard& shard = CopyOf(buffer);
        std::lock_guard lock(shard.mutex);
        Slot& slot = shard.slots[buffer];
        c = { m_id, buffer, &slot };
        return slot;
    }

    const uint64_t m_id; // a thread's remembered pointers belong to one Store (tests create several)
    ContextRecord m_records[kRecords];
    PendingShard m_pending[32];
    CopyShard m_copies[64];
};
#pragma warning(pop)

// The code before 2026-11-22, same interface: reference for the test and the lock-contention benchmark.
class LegacyStore
{
public:
    void OnMap(const void* context, const void*, const void* buffer, void* data, uint32_t size, uint32_t type)
    {
        std::lock_guard lock(m_mutex);
        m_mapped[context][buffer] = { buffer, data, size, type };
    }
    // The legacy code looked the pending map up by buffer (QueryInterface of the resource); the test passes the
    // buffer key as `resource`.
    Mapped TakeMapped(const void* context, const void* buffer)
    {
        std::lock_guard lock(m_mutex);
        const auto c = m_mapped.find(context);
        if (c == m_mapped.end())
            return {};
        const auto m = c->second.find(buffer);
        if (m == c->second.end())
            return {};
        const Mapped out = m->second;
        // The legacy code copied here, under the lock, and erased both nodes.
        std::vector<std::byte>& copy = m_writes[buffer];
        copy.resize(out.size);
        std::memcpy(copy.data(), out.data, out.size);
        c->second.erase(m);
        if (c->second.empty())
            m_mapped.erase(c);
        return out;
    }
    void Write(const void* buffer, const void* data, size_t offset, size_t bytes, size_t total)
    {
        std::lock_guard lock(m_mutex);
        std::vector<std::byte>& copy = m_writes[buffer];
        copy.resize(total);
        if (offset <= total && bytes <= total - offset)
            std::memcpy(copy.data() + offset, data, bytes);
    }
    bool Read(const void* buffer, void* out, size_t bytes)
    {
        std::lock_guard lock(m_mutex);
        const auto found = m_writes.find(buffer);
        if (found == m_writes.end() || found->second.size() < bytes)
            return false;
        std::memcpy(out, found->second.data(), bytes);
        return true;
    }

private:
    std::mutex m_mutex;
    std::unordered_map<const void*, std::vector<std::byte>> m_writes;
    std::unordered_map<const void*, std::unordered_map<const void*, Mapped>> m_mapped;
};
}
