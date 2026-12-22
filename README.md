Nasdaq TotalView-ITCH 5.0 level 3 order book
---

A C++23 implementation of a NASDAQ TotalView-ITCH 5.0 binary feed parser and Level 3 (L3) order book reconstruction engine. It reads historical exchange data, decodes individual order events, and incrementally reconstructs the order book for each symbol.

Unlike a Level 2 book, which maintains aggregate quantities at each price, this implementation tracks individual resting orders, their quantities, and their FIFO position within each price level.

## Feed Parsing and Processing

The engine reads the length-prefixed binary ITCH feed directly from disk using `mmap`, with `madvise(MADV_SEQUENTIAL)` to advise the operating system about sequential access.

Each record consists of a two-byte big-endian message length followed by the message body. The parser decodes the relevant fields using explicit big-endian integer conversion and constructs a compact `Order` representation.

The following order-related message types are handled:

| Message | Operation | Description |
|---|---|---|
| A | Add | Add a new order |
| F | Add with MPID | Add an order with market participant identifier |
| E | Execute | Execute a specified quantity of an existing order |
| C | Execute with Price | Process an execution message containing an execution price |
| X | Cancel | Reduce the remaining quantity of an order |
| D | Delete | Remove an existing order entirely |
| U | Replace | Replace an existing order with a new reference number, quantity, and potentially a different price |

Unsupported message types are skipped. The parser extracts the fields required for order book reconstruction rather than maintaining every category of ITCH market data.

### Individual Order Tracking
All message types are stored in the same 'Order' struct containing a reference number, price, remaining shares, stock ID, side, price-level ID, and other relevant fields
needed for specific message types.

```cpp
struct alignas(64) Order {
    uint64_t t_ingress;
    uint64_t reference_number;
    uint64_t new_reference_number;
    uint32_t price_level;
    uint32_t prev = INVALID_ID;
    uint32_t next = INVALID_ID;
    uint32_t shares;
    uint32_t price;
    uint16_t stock_locate;
    char type;
    char side;
};
```

## Order Book Architecture

### Symbol and Order Lookup

Each symbol is accessed through its 16-bit Stock Locate identifier. A fixed array of 65,536 pointers provides direct symbol-to-order-book lookup without requiring a separate symbol hash table.

Active orders are indexed by their 64-bit reference numbers using Abseil's `flat_hash_map`:

`reference_number -> order_id`

The hash map stores 32-bit allocator IDs rather than pointers to order objects.

### Price-Level Indexing

Each symbol maintains separate bid and ask price indexes.

Instead of maintaining sorted vectors or tree-based price maps, the implementation uses a three-level sparse price index.

```text
 Bit:  31 30 29 28 27 26 25 24 23 22 | 21 20 19 18 17 16 15 14 13 12 11 10  9  8  7  6 |  5  4  3  2  1  0
      +-------------------------------+-----------------------------------------------+---------------------+
      |              L2               |                      L1                       |         L0          |
      +-------------------------------+-----------------------------------------------+---------------------+
      |            10 bits             |                   16 bits                    |       6 bits        |
      +-------------------------------+-----------------------------------------------+---------------------+
```

| Level | Bit positions | Width | Index calculation |
|---|---|---:|---|
| L2 | 31–22 | 10 bits | `price >> 22` |
| L1 | 21–6 | 16 bits | `(price >> 6) & 0xFFFF` |
| L0 | 5–0 | 6 bits | `price & 0x3F` |

- **L2:** Selects a large price block.
- **L1:** Selects one of 65,536 64-price sub-blocks within L2.
- **L0:** Selects one of 64 individual price slots within L1.


- **L2:** Selects a large price block using `price / 2^22`.
- **L1:** Selects a 64-price block within L2 using `(price % 2^22) / 64`.
- **L0:** Selects the individual price slot using `price % 64`.

L1 blocks maintain bitmaps identifying populated child blocks. L0 blocks maintain a 64-bit bitmap indicating which individual price levels are occupied.

Each occupied price slot stores an ID referencing its corresponding `PriceLevel`.

This structure provides direct price-to-level indexing while allocating lower-level blocks only when they are needed.

### Individual Order Tracking

Every active order is represented by an `Order` containing its reference number, price, remaining shares, Stock Locate, side, and associated price-level ID.

Orders within each price level are maintained through intrusive doubly linked lists. Each order stores 32-bit IDs for its previous and next orders, while each price level maintains head and tail IDs.

A `PriceLevel` tracks:

- Aggregate remaining shares across all orders at that price.
- Number of active orders.
- Head and tail of the FIFO order list.

This allows individual orders to be inserted, updated, and removed without traversing the entire price level.

### Order Lifecycle Management

The order book maintains its state incrementally as messages arrive:

- **Add:** Allocates an order, indexes its reference number, and appends it to the appropriate price level.
- **Execute:** Decreases the order's remaining quantity and updates aggregate price-level volume. Fully executed orders are unlinked and deallocated.
- **Cancel:** Decreases the remaining quantity by the cancelled amount. Orders with zero remaining shares are removed.
- **Delete:** Removes the entire remaining quantity and unlinks the order.
- **Replace:** Updates the original order's reference and quantity when the price is unchanged, or removes the old order and inserts a replacement at the new price when the price changes.

Empty price levels and their associated index blocks are reclaimed when they no longer contain active orders.

## Memory Management

Two custom mmap-backed allocation strategies are used.

**Indexed_Pool (`indexed_slab_allocator.h`)**

Used for `Order` and `PriceLevel` objects. Allocations return 32-bit integer IDs, allowing other structures to reference pooled objects without storing pointers.

The allocator reserves a large virtual address range and makes additional chunks accessible using `mprotect` as capacity grows. Freed slots are returned to an internal free list and reused by subsequent allocations.

**Pool (`slab_allocator.h`)**

Used for `SymbolBook`, `Level0`, and `Level1` objects. It allocates memory in mmap-backed chunks and maintains an intrusive free list of available slots.

Both allocators reuse previously allocated memory to reduce reliance on individual heap allocations during order book updates.

## Producer-Consumer Pipeline

The feed-processing pipeline separates binary parsing from order book reconstruction.

**Producer thread**
- Reads the memory-mapped feed sequentially.
- Extracts message lengths and decodes supported order events.
- Records an ingress timestamp using the CPU timestamp counter (`__rdtsc`).
- Enqueues decoded orders into an SPSC queue.

**Consumer thread**
- Dequeues decoded orders.
- Dispatches each event to its corresponding order book operation.
- Applies the update to the in-memory order book.
- Records periodic producer-to-consumer latency samples.

The SPSC queue uses atomic head and tail counters on separate cache lines, cached index values, and acquire/release memory ordering. When the queue is full or empty, the respective thread spins using `_mm_pause()` rather than sleeping or acquiring a mutex.

The pipeline supports a configurable number of producer and consumer threads and per-consumer order books. The benchmark configuration described below uses one producer, one consumer, and one SPSC queue with a capacity of one order.

## Benchmark

Benchmarked on a complete trading-day NASDAQ TotalView-ITCH 5.0 binary feed:

`S061226-v50.full.bin`

The benchmark was configured to process exactly **1,000,000,000 supported order-book messages** from this feed.

| Metric | Result |
|---|---:|
| Throughput | **1.727 million messages/sec** |
| P99 latency | **2,358.33 ns** |
| P50 latency | **881.667 ns** |
| P1 latency | **291.667 ns** |

### Benchmark Environment

- Platform: AWS EC2
- Memory: 32 GB RAM
- CPU allocation: 4 CPU cores
- Producer threads: 1
- Consumer threads: 1
- SPSC queue capacity: 1
- Execution environment: Linux x86-64

Latency is measured using the CPU timestamp counter. The producer records the timestamp after decoding an event and before enqueueing it. The consumer records the completion timestamp after applying the corresponding order book update. Samples are collected every 128 processed events.

## Build Configuration

The project uses C++23 and CMake.

Dependencies:
- GCC or another compatible C++23 compiler
- CMake 3.20+
- zlib
- Abseil (`flat_hash_map`)
- POSIX threads

Build using:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
