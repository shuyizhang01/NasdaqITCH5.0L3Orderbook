#pragma once
#include <cstdint>
#include <iostream>
#include <memory>
#include <new>
#include <utility>
#include <vector>
#include <variant>
#include <cstring>
#include <limits>
#include <new>
#include <sys/mman.h>
#include <cmath>
#include <cassert>
#include <exception>
#include <algorithm>
#include <numeric>
#include <stdexcept>
#include <cstddef>
#include <type_traits>
#include <unistd.h>
inline constexpr std::size_t MAX_RESERVED_BYTES = 16ULL * 1024 * 1024 * 1024;
inline constexpr uint32_t INVALID_ID = UINT32_MAX;


template <typename T>
class Indexed_Pool {

private:

    union Slot {
        uint32_t next;
        T value;

        Slot() noexcept {} // required so std::make_unique<Slot[]>(size) can allocate an array of slots
        ~Slot() {} // required so std::unique_ptr<Slot[]> can free the array without calling ~T() on free slots
    };

    Slot* slot_at(std::size_t id) noexcept {
        return reinterpret_cast<Slot*>(
            m_base + id * sizeof(Slot)
        );
    }
    const Slot* slot_at(std::size_t id) const noexcept {
        return reinterpret_cast<const Slot*>(
            m_base + id * sizeof(Slot)
        );
    }
    struct MmapChunk {
        uint32_t first_slot; // Slot index
        std::size_t slots;
        std::size_t bytes;
    };

    std::vector<MmapChunk> slabs;


    std::size_t m_capacity;
    std::size_t m_chunk_size;
    std::size_t m_live_count; //tracks T*s used by application
    std::size_t m_peak_live_count{0};

    std::byte* m_base{}; //used as the base address to add onto offsets, don't treat as slot array
    // since slots are individually constructed
    uint32_t m_free_head{ INVALID_ID };
    
public:
    Indexed_Pool(std::size_t capacity, std::size_t size) :
    m_capacity{ 0 },
    m_live_count{ 0 },
    m_chunk_size{ size }
    {
        void* raw = mmap(
                nullptr,
                MAX_RESERVED_BYTES,
                PROT_NONE,
                MAP_PRIVATE | MAP_ANONYMOUS,
                -1,
                0
        );
        if (raw == MAP_FAILED) {
                throw std::runtime_error("mmap failed");
        }
        m_base = static_cast<std::byte*>(raw);
        try {
            add_chunk( capacity );
        } catch (...) {
            munmap(m_base, MAX_RESERVED_BYTES);
	    m_base = nullptr;
	    throw;
        }

        // std::memset(m_free_head, 0, m_capacity * 4096);

    }

    Indexed_Pool(const Indexed_Pool&) = delete; // delete copy constructor
    Indexed_Pool& operator=(const Indexed_Pool&) = delete; // delete copy assignment operator
    // if we copy memory we result in two pools pointing to the same block; dangerous 
    ~Indexed_Pool() noexcept {
        static_assert(std::is_trivially_destructible_v<T>,
                      "Inexed_Pool requires trivially destructable types");
        if (!m_base) {
            return;
        }
        munmap(m_base, MAX_RESERVED_BYTES);
    }


    template <typename... Args>
    uint32_t allocate(Args&&... args);


    void deallocate(uint32_t id);
    void add_chunk(std::size_t size);

    T* get(uint32_t id);
    const T* get(uint32_t id) const;
    std::size_t live_count() const;
    std::size_t capacity() const;
    std::size_t available() const;
    std::size_t numChunks() const;
    std::size_t peak_live_count() const;


};

template <typename T>
template <typename... Args>
uint32_t Indexed_Pool<T>::allocate(Args&&... args) {

    // m_peak_live_count = std::max(
    //     m_peak_live_count,
    //     m_live_count
    // );
    if (m_free_head == INVALID_ID) {

        add_chunk(m_chunk_size); //add chunk if no memory is allocated yet
        if (m_chunk_size <= std::numeric_limits<std::size_t>::max() / 2) {
                m_chunk_size *= 2;
        }
    }
    const uint32_t id = m_free_head; //get the Slot pointed to by head
    Slot* slot = slot_at(id);
    const uint32_t next = slot->next;

    std::construct_at(&slot->value, std::forward<Args>(args)...);
    m_free_head = next;
    ++m_live_count;
    m_peak_live_count = std::max(m_peak_live_count, m_live_count);
    return id;
    //return pointer to newly allocated object
    // usage of new: first parenthetical contains build location, second contains args
    // Slot transforms to hold the data
}

template <typename T>
void Indexed_Pool<T>::deallocate(uint32_t id) {
    if (id == INVALID_ID) {
        return;
    }
    assert(id < m_capacity);
    assert(m_live_count > 0);
    Slot* slot = slot_at(id);
    std::destroy_at(&slot->value); //destroy T (technically the object is still left behind as garbage in the Slot)
    std::construct_at(&slot->next, m_free_head); //find memory location in slab
    // Slot now points to the next free Slot
    m_free_head = id;
    --m_live_count;
}




template <typename T> // adds a chunk to memory pool and creates free list of slots
[[gnu::noinline, gnu::cold]]
void Indexed_Pool<T>::add_chunk(std::size_t size) {
    const std::size_t page_size = sysconf(_SC_PAGESIZE);
    const std::size_t slot_quantum = page_size / std::gcd(page_size, sizeof(Slot));
    if (size == 0 || size > std::numeric_limits<std::size_t>::max() - (slot_quantum - 1)) {
        throw std::bad_alloc{};
    }    
    size = ((size + slot_quantum - 1) / slot_quantum) * slot_quantum;
    const std::size_t max_slots = MAX_RESERVED_BYTES / sizeof(Slot);

    if (m_capacity > max_slots || size > max_slots - m_capacity || m_capacity > INVALID_ID || size > static_cast<std::size_t>(INVALID_ID) - m_capacity) {
        throw std::bad_alloc{};
    }
    const std::size_t first_id = m_capacity;
    const std::size_t total_bytes = size * sizeof(Slot);

    void* chunk = m_base + first_id * sizeof(Slot);
    // std::cout << "Adding " << (double) total_bytes / 1000000000.0 << " of Phys Mem" << '\n';
    if (mprotect(chunk, total_bytes, PROT_READ | PROT_WRITE) != 0) {
        throw std::runtime_error("mprotect failed");
    }

    slabs.push_back(MmapChunk{static_cast<uint32_t>(first_id), size, total_bytes});

    for (std::size_t i{ size }; i > 0; --i) {
        const uint32_t id = static_cast<uint32_t>(first_id + i-1);
        Slot* slot = slot_at(id);
        std::construct_at(slot);
        std::construct_at(&slot->next, m_free_head);
        m_free_head = id; //points to first available block of memory
        // m_free_head -> slab[0] -> slab[1] -> slab[2] -> ... -> nullptr
    }
    m_capacity += size;
    // std::cout << "finished allocating first slab of memory";
}
template <typename T>
T* Indexed_Pool<T>::get(uint32_t id) {
        assert(id < m_capacity);
        return std::launder(&slot_at(id)->value);
}
template <typename T>
const T* Indexed_Pool<T>::get(uint32_t id) const {
        assert(id < m_capacity);
        return std::launder(&slot_at(id)->value);
}
template <typename T>
std::size_t Indexed_Pool<T>::live_count() const {
    return m_live_count;
}

template <typename T>
std::size_t Indexed_Pool<T>::capacity() const {
    return m_capacity;
}

template <typename T>
std::size_t Indexed_Pool<T>::available() const {
    return m_capacity - m_live_count;
}

template <typename T>
std::size_t Indexed_Pool<T>::numChunks() const {
    return slabs.size();
}

template <typename T>
std::size_t Indexed_Pool<T>::peak_live_count() const {
    return m_peak_live_count;
}
