#pragma once

#include "bwsl_defs.h"
#include <cassert>
#include <cstring>

namespace BWSL {

// Mix high bits into the bucket index. Node kinds and float exponents often
// differ only in the high byte.
inline u32 HashU32(u32 key) {
    key ^= key >> 16;
    key *= 0x85EBCA6Bu;
    key ^= key >> 13;
    key *= 0xC2B2AE35u;
    return key ^ (key >> 16);
}

// Arena-backed map from arbitrary 32-bit keys to nonzero IDs. A zero value
// marks an empty bucket, leaving all key patterns (including ~0u) available.
struct U32Map {
    template <typename Arena>
    void Init(Arena* arena, u32 initialCapacity) {
        assert(initialCapacity && !(initialCapacity & (initialCapacity - 1)));
        capacity = initialCapacity;
        count = 0;
        slots = static_cast<Entry*>(arena->Allocate(sizeof(Entry) * capacity, 64));
        memset(slots, 0, sizeof(Entry) * capacity);
    }

    template <typename Arena>
    void Set(Arena* arena, u32 key, u32 value) {
        assert(value != 0);
        if ((count + 1) * 4 > capacity * 3) {
            const auto old = *this;
            Init(arena, capacity ? capacity * 2 : 16);
            for (u32 i = 0; i < old.capacity; ++i) {
                if (old.slots[i].value) Insert(old.slots[i]);
            }
        }
        Insert({key, value});
    }

    u32 Find(u32 key) const {
        return capacity ? slots[Slot(key)].value : 0;
    }

    // Only needed for the occasional reverse lookup of a wave lane ID.
    bool FindKey(u32 value, u32* key) const {
        if (!value) return false;
        for (u32 i = 0; i < capacity; ++i) {
            if (slots[i].value == value) {
                *key = slots[i].key;
                return true;
            }
        }
        return false;
    }

private:
    struct Entry { u32 key, value; };
    Entry* slots = nullptr;
    u32 count = 0;
    u32 capacity = 0;

    u32 Slot(u32 key) const {
        u32 slot = HashU32(key) & (capacity - 1);
        while (slots[slot].value && slots[slot].key != key)
            slot = (slot + 1) & (capacity - 1);
        return slot;
    }

    void Insert(Entry item) {
        Entry& slot = slots[Slot(item.key)];
        if (!slot.value) ++count;
        slot = item;
    }
};

} // namespace BWSL
