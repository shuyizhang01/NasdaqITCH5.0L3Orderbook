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
#include <type_traits>
#include <limits>
#include <cassert>
#include <algorithm>
#include <new>


template <typename T>
class Pool {

private:

    union Slot {
        Slot* next;
        T value;

        Slot() {} // required so std::make_unique<Slot[]>(size) can allocate an array of slots
        ~Slot() {} // required so std::unique_ptr<Slot[]> can free the array without calling ~T() on free slots
    };
    struct MmapChunk {
        Slot* ptr;
        std::size_t bytes;
    };

    std::vector<MmapChunk> slabs;


    std::size_t m_capacity;
    std::size_t m_chunk_size;
    std::size_t m_live_count; //tracks T*s used by application
    std::size_t m_peak_live_count{0};

    Slot* m_free_head;
public:
    Pool(std::size_t capacity, std::size_t size) :
    m_free_head{ nullptr },
    m_capacity{ 0 },
    m_live_count{ 0 },
    m_chunk_size{ size }
    {
        add_chunk( capacity );

        // std::memset(m_free_head, 0, m_capacity * 4096);

    }

    Pool(const Pool&) = delete; // delete copy constructor
    Pool& operator=(const Pool&) = delete; // delete copy assignment operator
    // if we copy memory we result in two pools pointing to the same block; dangerous
	~Pool() noexcept {
        static_assert(std::is_trivially_destructible_v<T>, "Pool requires trivially destructible types");
	    for (const auto& slab : slabs) {
	    	if (munmap(slab.ptr, slab.bytes) == -1) {
	    		std::terminate();
	    	}
	    }

		
	}

    template <typename... Args>
    T* allocate(Args&&... args);


    void deallocate(T* obj);
    void add_chunk(std::size_t size);

    std::size_t live_count() const;
    std::size_t capacity() const;
    std::size_t available() const;
    std::size_t numChunks() const;
    std::size_t peak_live_count() const;
};

template <typename T>
template <typename... Args>
T* Pool<T>::allocate(Args&&... args) {
    if (m_free_head == nullptr) {
        if (m_chunk_size > std::numeric_limits<std::size_t>::max() - std::max<std::size_t>(1, m_chunk_size / 10)) {
	    throw std::bad_alloc{};
	}
	m_chunk_size += std::max<std::size_t>(1, m_chunk_size / 10);
	add_chunk(m_chunk_size);
    }
    // m_peak_live_count = std::max(
    //     m_peak_live_count,
    //     m_live_count
    // );
    Slot* slot = m_free_head; //get the Slot pointed to by head
    Slot* next = slot->next; //update free head

    T* obj = std::construct_at( 
        &slot->value,
	std::forward<Args>(args)...
    );
    //return pointer to newly allocated object
    // usage of new: first parenthetical contains build location, second contains args
    // Slot transforms to hold the data
    m_free_head = next;
    ++m_live_count;
    m_peak_live_count = std::max(m_peak_live_count, m_live_count);
    return obj;
}

template <typename T>
void Pool<T>::deallocate(T* obj) {
    if (obj == nullptr) {
        return;
    }
    assert(m_live_count > 0);
    
    obj->~T(); //destroy T (technically the object is still left behind as garbage in the Slot)
    Slot* slot = reinterpret_cast<Slot*>(obj); //find memory location in slab
    // Slot now points to the next free Slot
    std::destroy_at(obj);
    std::construct_at(&slot->next, m_free_head);
    m_free_head = slot;
    --m_live_count;
}




template <typename T> // adds a chunk to memory pool and creates free list of slots
[[gnu::noinline, gnu::cold]]
void Pool<T>::add_chunk(std::size_t size) {
    if (size == 0 || size > std::numeric_limits<std::size_t>::max() / sizeof(Slot) || 
    size > std::numeric_limits<std::size_t>::max() - m_capacity) {
        throw std::bad_alloc{};
    }
    

    // auto slab = std::make_unique_for_overwrite<Slot[]>(size);
    // std::memset(reinterpret_cast<void*>(slab.get()), 0, size * sizeof(Slot));
    const std::size_t total_bytes = size * sizeof(Slot);
    // std::cout << "Allocating " << (double) total_bytes / 1000000000.0 << " GiB using mmap" << '\n';
    void* raw_mem = ::mmap( //maps contiguous phys block to virtual block
        nullptr,
        total_bytes,
        PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE,
        -1,
        0);
    if (raw_mem == MAP_FAILED) {
        std::cout << "memory allocation failed" << '\n';
        throw std::bad_alloc();
    }

    Slot* slab = static_cast<Slot*>(raw_mem);
    try {
    	slabs.push_back(MmapChunk{slab, total_bytes});
    } catch (...) {
        munmap(raw_mem, total_bytes);
        throw;
    }
    for (std::size_t i{ size }; i > 0; --i) {
        Slot* slot = slab + (i-1);
        std::construct_at(slot);
        std::construct_at(&slot->next, m_free_head);
        m_free_head = slot;
        
        // m_free_head -> slab[0] -> slab[1] -> slab[2] -> ... -> nullptr
    }
    m_capacity += size;
    // std::cout << "finished allocating first slab of memory";
}
template <typename T>
std::size_t Pool<T>::live_count() const { return m_live_count; }

template <typename T>
std::size_t Pool<T>::capacity() const { return m_capacity; }

template <typename T>
std::size_t Pool<T>::available() const { return m_capacity - m_live_count; }
template <typename T>
std::size_t Pool<T>::numChunks() const { return slabs.size(); }

template <typename T>
std::size_t Pool<T>::peak_live_count() const {
    return m_peak_live_count;
}
