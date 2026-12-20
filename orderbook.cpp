#include <cstdint>
#include <iostream>
#include <vector>
#include "orderbook.h"
#include "indexed_slab_allocator.h"
#include <iomanip>
#include <optional>
#include <format>
#include <cstring>
#include <algorithm>
#include <immintrin.h>

// (*(*RD.L2[price / 32768]).child_blocks[(price % 32768)/64])(prices % 64)
const std::array<SymbolBook*, 65536>& OrderBook::get_symbol_books() const {
    return symbol_books;
}

constexpr std::size_t block_size = 1 << 22;
constexpr std::size_t bit_group_size = 1 << 6;
constexpr std::size_t word_size = 1 << 6;

void OrderBook::add_order(Order& add_order) {
    // if (isFirstOrder == false) {
    //     isFirstOrder =  true;
    //     first_reference[add_order.stock_locate] = add_order.reference_number;
    // } else {
    //     max_difference[add_order.stock_locate] = std::max<uint64_t>(max_difference[add_order.stock_locate], std::max<uint64_t>((add_order.reference_number - first_reference[add_order.stock_locate]), 0ULL));
    //     std::cout << "max diff: " << max_difference[add_order.stock_locate] << "bit width" << std::bit_width(max_difference[add_order.stock_locate]) << '\n';
    // }
    // std::cout << "size" << size() << '\n';
    uint32_t order_id = order_pool.allocate(add_order);
    const auto inserted = orders.emplace(add_order.reference_number, order_id).second;
    if (!inserted) [[unlikely]] {
        order_pool.deallocate(order_id);
        assert(false && "Duplicate order reference");
        return;
    }
    Order* add_order_ptr = order_pool.get(order_id);

    SymbolBook* sb_ptr = symbol_books[add_order.stock_locate];
    // std::cout << "sbptr" << sb_ptr << '\n';
    const auto is_bid = add_order.side == 'B';
    // std::cout << "stock locate number " << add_order.stock_locate << '\n';
    // std::cout << "reference number " << add_order.reference_number << '\n';


    std::size_t L2_index = add_order.price / block_size;
    // std::cout << "L2 index"  << L2_index << '\n';
    std::size_t L1_index = (add_order.price % block_size) / word_size;
    // std::cout << "L1_index" << L1_index << '\n';
    std::size_t L0_index = (add_order.price % word_size);
    // std::cout << "add order block" << '\n';
    if (sb_ptr == nullptr) {
        sb_ptr = rd_pool.allocate(); // default construct a SymbolBook
        auto& L2 = is_bid ? sb_ptr->L2Bid : sb_ptr->L2Ask;
        // __builtin_prefetch(&L2[L2_index], 1, 3);
        // std::cout << "sbptr new" << sb_ptr << '\n';
        symbol_books[add_order.stock_locate] = sb_ptr;
        auto l1 = l1_pool.allocate();
        // __builtin_prefetch(&l1->child_blocks[L1_index], 1, 3);
        // __builtin_prefetch(&l1->bitmap[L1_index / 64], 1, 3);
        // std::cout << "Lenght" << L2.size() << '\n';
        L2[L2_index] = l1;
        auto l0 = l0_pool.allocate();
        // __builtin_prefetch(&l0->pl_ptrs[L0_index], 1, 3);
        // __builtin_prefetch(&l0->prices, 1, 3);

        l1->child_blocks[L1_index] = l0;
        l1->bitmap[L1_index / bit_group_size] |= (1ULL << (L1_index % bit_group_size));
        ++l1->nonempty_blocks;
        uint32_t pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[L0_index] = pl_id;
        l0->prices |= (1ULL << (L0_index));

        // std::cout << "symbolbook block ran" << '\n';
    }
    auto& L2 = is_bid ? sb_ptr->L2Bid : sb_ptr->L2Ask;
    // __builtin_prefetch(&L2[L2_index], 1, 3);
    auto l1 = L2[L2_index];
    if (l1 == nullptr) {
        l1 = l1_pool.allocate();
        L2[L2_index] = l1;
        auto l0 = l0_pool.allocate();
        l1->child_blocks[L1_index] = l0;
        l1->bitmap[L1_index / bit_group_size] |= (1ULL << (L1_index % bit_group_size));
        ++l1->nonempty_blocks;
        uint32_t pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[L0_index] = pl_id;
        l0->prices |= (1ULL << L0_index);
        // std::cout << "l1 block ran" << '\n';
    }
    auto l0 = l1->child_blocks[L1_index];
    // std::cout << "pointer" << l0 << '\n';
    if (l0 == nullptr) {
        // std::cout << "executed?" << '\n';
        l0 = l0_pool.allocate();
        // std::cout << "allocated ptr?" << l0 << '\n';
        l1->child_blocks[L1_index] = l0;
        l1->bitmap[L1_index / bit_group_size] |= (1ULL << (L1_index % bit_group_size));
        ++l1->nonempty_blocks;
        uint32_t pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[L0_index] = pl_id;
        l0->prices |= (1ULL << L0_index);
        // std::cout << "l0 block ran" << '\n';
    }
    auto pl_id = l0->pl_ptrs[L0_index];

    if (pl_id == INVALID_ID) {
        pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[L0_index] = pl_id;
        l0->prices |= (1ULL << L0_index);
    }
    auto pl_ptr = pl_pool.get(pl_id);
    pl_ptr->total_shares += add_order.shares;
    ++pl_ptr->order_count;

    add_order_ptr->price_level = pl_id;
    add_order_ptr->prev = pl_ptr->tail;
    uint32_t* link = (pl_ptr->tail != INVALID_ID) ? &order_pool.get(pl_ptr->tail)->next : &pl_ptr->head;
    *link = order_id;
    pl_ptr->tail = order_id;
}


void OrderBook::add_order_with_mpid(Order& add_order_with_mpid) {
    // if (isFirstOrder == false) {
    //     isFirstOrder =  true;
    //     first_reference[add_order.stock_locate] = add_order.reference_number;
    // } else {
    //     max_difference[add_order.stock_locate] = std::max<uint64_t>(max_difference[add_order.stock_locate], std::max<uint64_t>((add_order.reference_number - first_reference[add_order.stock_locate]), 0ULL));
    //     std::cout << "max diff: " << max_difference[add_order.stock_locate] << "bit width" << std::bit_width(max_difference[add_order.stock_locate]) << '\n';
    // }
    // std::cout << "size" << size() << '\n';
    uint32_t order_id = order_pool.allocate(add_order_with_mpid);
    const auto inserted = orders.emplace(add_order_with_mpid.reference_number, order_id).second;
    if (!inserted) [[unlikely]] {
        order_pool.deallocate(order_id);
        assert(false && "Duplicate order reference");
        return;
    }
    Order* add_order_with_mpid_ptr = order_pool.get(order_id);

    SymbolBook* sb_ptr = symbol_books[add_order_with_mpid.stock_locate];
    // std::cout << "sbptr" << sb_ptr << '\n';
    const auto is_bid = add_order_with_mpid.side == 'B';
    // std::cout << "stock locate number " << add_order.stock_locate << '\n';
    // std::cout << "reference number " << add_order.reference_number << '\n';


    std::size_t L2_index = add_order_with_mpid.price / block_size;
    // std::cout << "L2 index"  << L2_index << '\n';
    std::size_t L1_index = (add_order_with_mpid.price % block_size) / word_size;
    // std::cout << "L1_index" << L1_index << '\n';
    std::size_t L0_index = (add_order_with_mpid.price % word_size);
    // std::cout << "add order block" << '\n';
    if (sb_ptr == nullptr) {
        sb_ptr = rd_pool.allocate(); // default construct a SymbolBook
        auto& L2 = is_bid ? sb_ptr->L2Bid : sb_ptr->L2Ask;
        // __builtin_prefetch(&L2[L2_index], 1, 3);
        // std::cout << "sbptr new" << sb_ptr << '\n';
        symbol_books[add_order_with_mpid.stock_locate] = sb_ptr;
        auto l1 = l1_pool.allocate();
        // __builtin_prefetch(&l1->child_blocks[L1_index], 1, 3);
        // __builtin_prefetch(&l1->bitmap[L1_index / 64], 1, 3);
        // std::cout << "Lenght" << L2.size() << '\n';
        L2[L2_index] = l1;
        auto l0 = l0_pool.allocate();
        // __builtin_prefetch(&l0->pl_ptrs[L0_index], 1, 3);
        // __builtin_prefetch(&l0->prices, 1, 3);

        l1->child_blocks[L1_index] = l0;
        l1->bitmap[L1_index / bit_group_size] |= (1ULL << (L1_index % bit_group_size));
        ++l1->nonempty_blocks;
        uint32_t pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[L0_index] = pl_id;
        l0->prices |= (1ULL << (L0_index));
        // std::cout << "symbolbook block ran" << '\n';
    }
    auto& L2 = is_bid ? sb_ptr->L2Bid : sb_ptr->L2Ask;
    // __builtin_prefetch(&L2[L2_index], 1, 3);
    auto l1 = L2[L2_index];
    if (l1 == nullptr) {
        l1 = l1_pool.allocate();
        L2[L2_index] = l1;
        auto l0 = l0_pool.allocate();
        l1->child_blocks[L1_index] = l0;
        l1->bitmap[L1_index / bit_group_size] |= (1ULL << (L1_index % bit_group_size));
        ++l1->nonempty_blocks;
        uint32_t pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[L0_index] = pl_id;
        l0->prices |= (1ULL << L0_index);
        // std::cout << "l1 block ran" << '\n';
    }
    auto l0 = l1->child_blocks[L1_index];
    // std::cout << "pointer" << l0 << '\n';
    if (l0 == nullptr) {
        // std::cout << "executed?" << '\n';
        l0 = l0_pool.allocate();
        // std::cout << "allocated ptr?" << l0 << '\n';
        l1->child_blocks[L1_index] = l0;
        l1->bitmap[L1_index / bit_group_size] |= (1ULL << (L1_index % bit_group_size));
        ++l1->nonempty_blocks;
        uint32_t pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[L0_index] = pl_id;
        l0->prices |= (1ULL << L0_index);
        // std::cout << "l0 block ran" << '\n';
    }
    auto pl_id = l0->pl_ptrs[L0_index];

    if (pl_id == INVALID_ID) {
        pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[L0_index] = pl_id;
        l0->prices |= (1ULL << L0_index);
    }
    auto pl_ptr = pl_pool.get(pl_id);
    pl_ptr->total_shares += add_order_with_mpid.shares;
    ++pl_ptr->order_count;

    add_order_with_mpid_ptr->price_level = pl_id;
    add_order_with_mpid_ptr->prev = pl_ptr->tail;
    uint32_t* link = (pl_ptr->tail != INVALID_ID) ? &order_pool.get(pl_ptr->tail)->next : &pl_ptr->head;
    *link = order_id;
    pl_ptr->tail = order_id;
}



void OrderBook::execute_order(const Order& execute_order) {
    // std::cout << "execute order block" << '\n';

    const auto it = orders.find(execute_order.reference_number);
    if (it == orders.end()) {
        return;
    }

    auto execute_order_ptr = order_pool.get(it->second);
    assert(execute_order.shares <= execute_order_ptr->shares);
    SymbolBook* sb_ptr = symbol_books[execute_order_ptr->stock_locate];
    const auto is_bid = execute_order_ptr->side == 'B';
    const auto price = execute_order_ptr->price;
    auto& L2 = is_bid ? sb_ptr->L2Bid : sb_ptr->L2Ask;

    std::size_t L2_index = price / block_size;
    // std::cout << "L2 index"  << L2_index << '\n';
    std::size_t L1_index = (price % block_size) / word_size;
    std::size_t L0_index = (price % word_size);


    auto l1 = L2[L2_index];
    auto l0 = l1->child_blocks[L1_index];
    auto pl_id = execute_order_ptr->price_level;
    auto pl_ptr = pl_pool.get(pl_id);


    execute_order_ptr->shares -= execute_order.shares;

    pl_ptr->total_shares -= execute_order.shares;

    // uint16_t stock_locate = execute_order_ptr->stock_locate;

    if (execute_order_ptr->shares == 0) {
        --pl_ptr->order_count;

        uint32_t* prev_next = execute_order_ptr->prev != INVALID_ID ? &order_pool.get(execute_order_ptr->prev)->next : &pl_ptr->head;
        uint32_t* next_prev = execute_order_ptr->next != INVALID_ID ? &order_pool.get(execute_order_ptr->next)->prev : &pl_ptr->tail;

        *prev_next = execute_order_ptr->next;
        *next_prev = execute_order_ptr->prev;

        order_pool.deallocate(it->second);
        orders.erase(it);
    }
    if (pl_ptr->order_count == 0) {
        pl_pool.deallocate(pl_id);
        l0->pl_ptrs[L0_index] = INVALID_ID;
        l0->prices &= ~(1ULL << L0_index);
        if (l0->prices == 0) {
            l0_pool.deallocate(l0);
            l1->bitmap[L1_index / bit_group_size] &= ~(1ULL << (L1_index % bit_group_size));
            --l1->nonempty_blocks;
            l1->child_blocks[L1_index] = nullptr;
        }
        if (l1->nonempty_blocks == 0) {
            l1_pool.deallocate(l1);
            L2[L2_index] = nullptr;
        }
    }
}
void OrderBook::execute_order_with_price(const Order& execute_order_with_price) {
   // std::cout << "execute order block" << '\n';

    const auto it = orders.find(execute_order_with_price.reference_number);
    if (it == orders.end()) {
        return;
    }
    auto execute_order_with_price_ptr = order_pool.get(it->second);
    assert(execute_order_with_price.shares <= execute_order_with_price_ptr->shares);
    SymbolBook* sb_ptr = symbol_books[execute_order_with_price_ptr->stock_locate];
    const auto is_bid = execute_order_with_price_ptr->side == 'B';
    const auto price = execute_order_with_price_ptr->price;
    auto& L2 = is_bid ? sb_ptr->L2Bid : sb_ptr->L2Ask;

    std::size_t L2_index = price / block_size;
    // std::cout << "L2 index"  << L2_index << '\n';
    std::size_t L1_index = (price % block_size) / word_size;
    std::size_t L0_index = (price % word_size);


    auto l1 = L2[L2_index];
    auto l0 = l1->child_blocks[L1_index];
    auto pl_id = execute_order_with_price_ptr->price_level;
    auto pl_ptr = pl_pool.get(pl_id);


    execute_order_with_price_ptr->shares -= execute_order_with_price.shares;

    pl_ptr->total_shares -= execute_order_with_price.shares;

    uint16_t stock_locate = execute_order_with_price_ptr->stock_locate;

    if (execute_order_with_price_ptr->shares == 0) {
        --pl_ptr->order_count;

        uint32_t* prev_next = execute_order_with_price_ptr->prev != INVALID_ID ? &order_pool.get(execute_order_with_price_ptr->prev)->next : &pl_ptr->head;
        uint32_t* next_prev = execute_order_with_price_ptr->next != INVALID_ID ? &order_pool.get(execute_order_with_price_ptr->next)->prev : &pl_ptr->tail;

        *prev_next = execute_order_with_price_ptr->next;
        *next_prev = execute_order_with_price_ptr->prev;

        order_pool.deallocate(it->second);
        orders.erase(it);
    }
    if (pl_ptr->order_count == 0) {
        pl_pool.deallocate(pl_id);
        l0->pl_ptrs[L0_index] = INVALID_ID;
        l0->prices &= ~(1ULL << L0_index);
        if (l0->prices == 0) {
            l0_pool.deallocate(l0);
            l1->bitmap[L1_index / bit_group_size] &= ~(1ULL << (L1_index % bit_group_size));
            --l1->nonempty_blocks;
            l1->child_blocks[L1_index] = nullptr;
        }
        if (l1->nonempty_blocks == 0) {
            l1_pool.deallocate(l1);
            L2[L2_index] = nullptr;
        }
    }

}




void OrderBook::cancel_order(const Order& cancel_order) {
    // std::cout << "cancel order block" << '\n';

    const auto it = orders.find(cancel_order.reference_number);
    if (it == orders.end()) {
        return;
    }
    auto cancel_order_ptr = order_pool.get(it->second);
    assert(cancel_order.shares <= cancel_order_ptr->shares);
    SymbolBook* sb_ptr = symbol_books[cancel_order_ptr->stock_locate];
    const auto is_bid = cancel_order_ptr->side == 'B';
    const auto price = cancel_order_ptr->price;
    auto& L2 = is_bid ? sb_ptr->L2Bid : sb_ptr->L2Ask;

    std::size_t L2_index = price / block_size;
    // std::cout << "L2 index"  << L2_index << '\n';
    std::size_t L1_index = (price % block_size) / word_size;
    std::size_t L0_index = (price % word_size);


    auto l1 = L2[L2_index];
    auto l0 = l1->child_blocks[L1_index];
    auto pl_id = cancel_order_ptr->price_level;
    auto pl_ptr = pl_pool.get(pl_id);


    cancel_order_ptr->shares -= cancel_order.shares;

    pl_ptr->total_shares -= cancel_order.shares;

    uint16_t stock_locate = cancel_order_ptr->stock_locate;

    if (cancel_order_ptr->shares == 0) {
        --pl_ptr->order_count;

        uint32_t* prev_next = cancel_order_ptr->prev != INVALID_ID ? &order_pool.get(cancel_order_ptr->prev)->next : &pl_ptr->head;
        uint32_t* next_prev = cancel_order_ptr->next != INVALID_ID ? &order_pool.get(cancel_order_ptr->next)->prev : &pl_ptr->tail;

        *prev_next = cancel_order_ptr->next;
        *next_prev = cancel_order_ptr->prev;

        order_pool.deallocate(it->second);
        orders.erase(it);
    }
    if (pl_ptr->order_count == 0) {
        // const bool is_bid = side == 'B';
        pl_pool.deallocate(pl_id);
        l0->pl_ptrs[L0_index] = INVALID_ID;
        l0->prices &= ~(1ULL << L0_index);
        if (l0->prices == 0) {
            l0_pool.deallocate(l0);
            l1->bitmap[L1_index / bit_group_size] &= ~(1ULL << (L1_index % bit_group_size));
            --l1->nonempty_blocks;
            l1->child_blocks[L1_index] = nullptr;
        }

        if (l1->nonempty_blocks == 0) {
            l1_pool.deallocate(l1);
            L2[L2_index] = nullptr;
        }
    }
}
void OrderBook::delete_order(const Order& delete_order) {
    // std::cout << "delete order block" << '\n';

    const auto it = orders.find(delete_order.reference_number);
    if (it == orders.end()) {
        return;
    }
    auto delete_order_ptr = order_pool.get(it->second);

    SymbolBook* sb_ptr = symbol_books[delete_order_ptr->stock_locate];
    const auto is_bid = delete_order_ptr->side == 'B';
    const auto price = delete_order_ptr->price;
    auto& L2 = is_bid ? sb_ptr->L2Bid : sb_ptr->L2Ask;

    std::size_t L2_index = price / block_size;
    // std::cout << "L2 index"  << L2_index << '\n';
    std::size_t L1_index = (price % block_size) / word_size;
    std::size_t L0_index = (price % word_size);


    auto l1 = L2[L2_index];
    auto l0 = l1->child_blocks[L1_index];
    auto pl_id = delete_order_ptr->price_level;
    auto pl_ptr = pl_pool.get(pl_id);


    pl_ptr->total_shares -= delete_order_ptr->shares;

    delete_order_ptr->shares = 0 ;



    uint16_t stock_locate = delete_order_ptr->stock_locate;

    --pl_ptr->order_count;

    uint32_t* prev_next = delete_order_ptr->prev != INVALID_ID ? &order_pool.get(delete_order_ptr->prev)->next : &pl_ptr->head;
    uint32_t* next_prev = delete_order_ptr->next != INVALID_ID ? &order_pool.get(delete_order_ptr->next)->prev : &pl_ptr->tail;

    *prev_next = delete_order_ptr->next;
    *next_prev = delete_order_ptr->prev;

    order_pool.deallocate(it->second);
    orders.erase(it);

    if (pl_ptr->order_count == 0) {
        // const bool is_bid = side == 'B';
        pl_pool.deallocate(pl_id);
        l0->pl_ptrs[L0_index] = INVALID_ID;
        l0->prices &= ~(1ULL << L0_index);
        if (l0->prices == 0) {
            l0_pool.deallocate(l0);
            l1->bitmap[L1_index / bit_group_size] &= ~(1ULL << (L1_index % bit_group_size));
            --l1->nonempty_blocks;
            l1->child_blocks[L1_index] = nullptr;
        }

        if (l1->nonempty_blocks == 0) {
            l1_pool.deallocate(l1);
            L2[L2_index] = nullptr;
        }

    }
}

void OrderBook::replace_order(Order& order_replace) {
    // std::cout << "replace order block" << '\n';

    const auto it_old = orders.find(order_replace.reference_number);
    if (orders.contains(order_replace.new_reference_number)) [[unlikely]] {
        assert(false && "Duplicate replacement reference");
        return;
    }

    if (it_old == orders.end()) {
        return;
    }
    // if (it_old->second == nullptr) {
    //     std::cout << "isnullptr" << '\n';
    // }
    auto old_order_id = it_old->second;
    auto old_order_ptr = order_pool.get(old_order_id);

    SymbolBook* sb_ptr = symbol_books[old_order_ptr->stock_locate];



    char side = old_order_ptr->side;
    uint32_t price = old_order_ptr->price;
    uint16_t stock_locate = old_order_ptr->stock_locate;

    std::size_t old_L2_index = price / block_size;
    // std::cout << "L2 index"  << L2_index << '\n';
    std::size_t old_L1_index = (price % block_size) / word_size;
    std::size_t old_L0_index = (price % word_size);



    auto& L2 = side == 'B' ? sb_ptr->L2Bid : sb_ptr->L2Ask;

    auto l1 = L2[old_L2_index];
    auto l0 = l1->child_blocks[old_L1_index];



    const auto old_pl_id = old_order_ptr->price_level;
    const auto old_pl_ptr = pl_pool.get(old_pl_id);

    uint32_t* prev_next = old_order_ptr->prev != INVALID_ID ? &order_pool.get(old_order_ptr->prev)->next : &old_pl_ptr->head;
    uint32_t* next_prev = old_order_ptr->next != INVALID_ID ? &order_pool.get(old_order_ptr->next)->prev : &old_pl_ptr->tail;

    *prev_next = old_order_ptr->next;
    *next_prev = old_order_ptr->prev;



    if (old_order_ptr->price == order_replace.price) {
        // trivial update PL+Order and modify reference number if replace order resizes an existing order
        old_pl_ptr->total_shares = old_pl_ptr->total_shares - old_order_ptr->shares + order_replace.shares;
        old_order_ptr->shares = order_replace.shares;

        orders.erase(it_old);
        //set order back to default state and change reference number
        old_order_ptr->reference_number = order_replace.new_reference_number;
        old_order_ptr->next = INVALID_ID;
        old_order_ptr->prev = INVALID_ID;

        // don't deallocate, we still have the order in memory, we just need to change the updated order's reference number

        old_order_ptr->prev = old_pl_ptr->tail;
        // add_order_with_mpid_ptr->next = nullptr;
        uint32_t* link = old_pl_ptr->tail != INVALID_ID ? &order_pool.get(old_pl_ptr->tail)->next : &old_pl_ptr->head;
        *link = old_order_id;
        old_pl_ptr->tail = old_order_id;


        const auto inserted = orders.emplace(order_replace.new_reference_number, old_order_id).second;
        assert(inserted);

        return;
    }

    old_pl_ptr->total_shares -= old_order_ptr->shares;
    --old_pl_ptr->order_count;


    order_pool.deallocate(it_old->second);
    orders.erase(it_old);






    if (old_pl_ptr->order_count == 0) {
        // const bool is_bid = side == 'B';
        pl_pool.deallocate(old_pl_id);
        l0->pl_ptrs[old_L0_index] = INVALID_ID;
        l0->prices &= ~(1ULL << old_L0_index);
        if (l0->prices == 0) {
            l0_pool.deallocate(l0);
            l1->bitmap[old_L1_index / bit_group_size] &= ~(1ULL << (old_L1_index % bit_group_size));
            --l1->nonempty_blocks;
            l1->child_blocks[old_L1_index] = nullptr;
        }

        if (l1->nonempty_blocks == 0) {
            l1_pool.deallocate(l1);
            L2[old_L2_index] = nullptr;
        }
    }


    //insert replacement order
    std::size_t new_L2_index = order_replace.price / block_size;
    // std::cout << "L2 index"  << L2_index << '\n';
    std::size_t new_L1_index = (order_replace.price % block_size) / word_size;
    std::size_t new_L0_index = (order_replace.price % word_size);



    auto replace_order_id =  order_pool.allocate(Order{
        .reference_number = order_replace.new_reference_number,
        .shares =  order_replace.shares,
        .price = order_replace.price,
        .stock_locate = stock_locate,
        .side = side,
    });
    const auto inserted= orders.emplace(order_replace.new_reference_number, replace_order_id).second;
    if (!inserted) [[unlikely]] {
        order_pool.deallocate(replace_order_id);
        assert(false && "Duplicate order reference");
        return;
    }

    auto replace_order_ptr = order_pool.get(replace_order_id);


    l1 = L2[new_L2_index];
    if (l1 == nullptr) {
        l1 = l1_pool.allocate(
            Level1{}
        );
        L2[new_L2_index] = l1;
        l0 = l0_pool.allocate(
            Level0{}
        );
        l1->child_blocks[new_L1_index] = l0;
        l1->bitmap[new_L1_index / bit_group_size] |= (1ULL << (new_L1_index % bit_group_size));
        ++l1->nonempty_blocks;
        auto replace_pl_id = pl_pool.allocate(
            0, 0);
        l0->pl_ptrs[new_L0_index] = replace_pl_id;
        l0->prices |= (1ULL << (new_L0_index));
    }
    l0 = l1->child_blocks[new_L1_index];
    if (l0 == nullptr) {
        l0 = l0_pool.allocate(
            Level0{}
        );
        l1->child_blocks[new_L1_index] = l0;
        l1->bitmap[new_L1_index / bit_group_size] |= (1ULL << (new_L1_index % bit_group_size));
        ++l1->nonempty_blocks;
        auto replace_pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[new_L0_index] = replace_pl_id;
        l0->prices |= (1ULL << (new_L0_index));
    }
    auto replace_pl_id = l0->pl_ptrs[new_L0_index];
    if (replace_pl_id == INVALID_ID) {
        replace_pl_id = pl_pool.allocate(
        0, 0);
        l0->pl_ptrs[new_L0_index] = replace_pl_id;
        l0->prices |= (1ULL << new_L0_index);
    }
    auto replace_pl_ptr = pl_pool.get(replace_pl_id);
    replace_pl_ptr->total_shares += order_replace.shares;
    ++replace_pl_ptr->order_count;


    //
    //
    //
    // const bool is_bid = add_order.side == 'B';
    // auto& levels = symbol_book.sides[is_bid];
    //
    // // std::cout << "Ask size: " << symbol_book.asks.size() << "Bid size" << symbol_book.bids.size() << '\n';
    // auto pl_it = symbol_book.find(add_order.price, is_bid);
    //
    // if (pl_it != levels.end() && pl_it->price == add_order.price) [[likely]] {
    //     pl_it->price_level->total_shares += add_order.shares;
    //     ++pl_it->price_level->order_count;
    // } else {
    //     PriceLevel* pl_ptr = symbol_book.pl_pool.allocate(
    //         add_order.shares,
    //         1);
    //     pl_it = levels.emplace(pl_it, add_order.price, pl_ptr); //insert with {} compiles down to the same Assembly during optimization
    // }
    // add_order_ptr->price_level = pl_it->price_level; //keep price level for future reference
    //
    replace_order_ptr->price_level = replace_pl_id;
    replace_order_ptr->prev = replace_pl_ptr->tail;
    // add_order_with_mpid_ptr->next = nullptr;
    uint32_t* link = replace_pl_ptr->tail != INVALID_ID ? &order_pool.get(replace_pl_ptr->tail)->next : &replace_pl_ptr->head;
    *link = replace_order_id;
    replace_pl_ptr->tail = replace_order_id;

}
std::size_t OrderBook::size() const {
    return orders.size();
}

// std::optional<uint32_t> SymbolBook::get_best_bid() const {
//     if (!sides[1].empty()) {
//         return sides[1].end()->price;
//     } else {
//         return std::nullopt;
//     }
//
// }
// std::optional<uint32_t> SymbolBook::get_best_ask() const {
//     if (!sides[0].empty()) {
//         return sides[0].end()->price;
//     } else {
//         return std::nullopt;
//     }
// }
// std::optional<uint32_t> SymbolBook::get_spread() const {
//     if (!sides[0].empty() && !sides[1].empty()) {
//         return sides[0].end()->price-sides[1].end()->price;
//     } else {
//         return std::nullopt;
//     }
// }
// std::optional<uint32_t> SymbolBook::get_midprice() const {
//     if (!sides[0].empty() && !sides[1].empty()) {
//         return (sides[0].end()->price+sides[1].end()->price) / static_cast<uint32_t>(2);
//     } else {
//         return std::nullopt;
//     }
// }
// uint64_t SymbolBook::get_bid_depth() const {
//     uint64_t biddepth{};
//     for (const auto& ple : sides[0]) {
//         biddepth += ple.price_level->total_shares;
//     }
//     return biddepth;
// }
// uint64_t SymbolBook::get_ask_depth() const {
//     uint64_t askdepth{};
//     for (const auto& ple : sides[0]) {
//         askdepth += ple.price_level->total_shares;
//     }
//     return askdepth;
// }
// std::optional<double> SymbolBook::get_imbalance() const {
//     if (!sides[0].empty() && !sides[1].empty()) {
//         const auto biddepth = static_cast<double>(get_bid_depth());
//         const auto askdepth = static_cast<double>(get_ask_depth());
//         return (biddepth - askdepth) / (biddepth + askdepth);
//     } else {
//         return std::nullopt;
//     }
// }






// uint64_t read_be(const uint8_t* data, size_t n) {
//     uint64_t value{};
//     for (size_t i{}; i < n; ++i) {
//         value = (value << 8) | data[i];
//     }
//     return value;
// }


//optimized: specify type of order field and use template func read_be to read bytes in little endian
Order decode_add_order(const std::span<const uint8_t>& message) {
    // std::span does not impliiclty convert to pointer, so do .data() on it
    // uint16_t stock_locate = read_be(message.data() + 1, 2);
    // uint64_t order_reference_num = read_be(message.data()+11, 8);
    // uint64_t buy_sell = read_be(message.data()+19, 1);
    // uint64_t shares = read_be(message.data()+20, 4);
    // uint64_t price = read_be(message.data() + 32, 4);
    return Order{
        .reference_number = read_be<uint64_t>(message.data() + 11),
        .shares = read_be<uint32_t>(message.data() + 20),
        .price = read_be<uint32_t>(message.data() + 32),
        .stock_locate = read_be<uint16_t>(message.data()+1),
        .type = 'A',
        .side = static_cast<char>(message[19]),
    };
}
    // std::memcpy(add_order_with_MPID.stock.data(), message.data() + 24, 8);
    // std::memcpy(add_order_with_MPID.market_participant_id.data(), message.data() + 36, 4);

    //





Order decode_add_order_with_MPID(const std::span<const uint8_t>& message) {
    // uint16_t stock_locate = read_be(message.data() + 1, 2);
    // uint64_t order_reference_num = read_be(message.data()+11, 8);
    // uint64_t buy_sell = read_be(message.data()+19, 1);
    // uint64_t shares = read_be(message.data()+20, 4);
    // uint64_t price = read_be(message.data() + 32, 4);
    // Order add_order_with_mpid {
    //     .reference_number = read_be<uint64_t>(message.data() + 11),
    //     .stock_locate = read_be<uint16_t>(message.data()+1),
    //     .side = static_cast<char>(message[19]),
    //     .shares = read_be<uint32_t>(message.data() + 20),
    //     .price = read_be<uint32_t>(message.data() + 32),
    // };
    return Order{
        .reference_number = read_be<uint64_t>(message.data() + 11),
        .shares = read_be<uint32_t>(message.data() + 20),
        .price = read_be<uint32_t>(message.data() + 32),
        // .market_participant_id = read_be<uint32_t>(message.data() + 36),
        .stock_locate = read_be<uint16_t>(message.data()+1),
        .type = 'F',
        .side = static_cast<char>(message[19]),
    };
}


Order decode_order_executed(const std::span<const uint8_t>& message) {
    // uint16_t stock_locate = read_be(message.data() + 1, 2);
    // uint64_t order_reference_num = read_be(message.data()+11, 8);
    // uint64_t executed_shares = read_be(message.data()+19, 4);
    // uint64_t match_number = read_be(message.data() + 23, 8);
    return Order{
        .reference_number = read_be<uint64_t>(message.data() + 11),
        .shares = read_be<uint32_t>(message.data() + 19),
        // .price = read_be<uint32_t>(message.data() + 32),
        // .market_participant_id = read_be<uint32_t>(message.data() + 36),
        .stock_locate = read_be<uint16_t>(message.data()+1),
        .type = 'E'
        // .side = static_cast<char>(message[19]),
    };
}
Order decode_order_executed_with_price(const std::span<const uint8_t>& message) {
    // uint16_t stock_locate = read_be(message.data() + 1, 2);
    // uint64_t order_reference_num = read_be(message.data()+11, 8);
    // uint64_t executed_shares = read_be(message.data()+19, 4);
    // uint64_t match_number = read_be(message.data()+23, 8);
    // char printable = static_cast<char>(read_be(message.data()+31, 1));
    // uint64_t execution_price = read_be(message.data() + 32, 4);
    return Order{
        .reference_number = read_be<uint64_t>(message.data() + 11),
        .shares = read_be<uint32_t>(message.data() + 19),
        .price = read_be<uint32_t>(message.data() + 32),
        // .market_participant_id = read_be<uint32_t>(message.data() + 36),
        .stock_locate = read_be<uint16_t>(message.data()+1),
        .type = 'C',
    };
}
Order decode_order_cancel(const std::span<const uint8_t>& message) {
    // uint64_t order_reference_num = read_be(message.data()+11, 8);
    // uint64_t cancelled_shares = read_be(message.data()+19, 4);
    return Order{
        .reference_number = read_be<uint64_t>(message.data()+11),
        .shares = read_be<uint32_t>(message.data()+19),
        .type = 'X'
    };
}
Order decode_order_delete(const std::span<const uint8_t>& message) {
    // uint64_t order_reference_num = read_be(message.data()+11, 8);
    return Order{
        .reference_number = read_be<uint64_t>(message.data()+11),
        .type = 'D'
    };
}
Order decode_order_replace(const std::span<const uint8_t>& message) {

    // uint16_t stock_locate = read_be(message.data() + 1, 2);
    // uint64_t original_reference_num = read_be(message.data()+11, 8);
    // uint64_t new_reference_num = read_be(message.data()+19, 8);
    // uint64_t shares = read_be(message.data()+27, 4);
    // uint64_t price = read_be(message.data() + 31, 4);

    return Order{
        .reference_number = read_be<uint64_t>(message.data()+11),
        .new_reference_number = read_be<uint64_t>(message.data()+19),
        .shares = read_be<uint32_t>(message.data()+27),
        .price = read_be<uint32_t>(message.data()+31),
        .stock_locate = read_be<uint16_t>(message.data()+1),
        .type = 'U'
    };
}
