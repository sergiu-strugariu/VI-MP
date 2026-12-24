// Pays cash into the player's pocket through the game's own transaction call, so that it can be spent in the game's
// shops, vending machines and vendors.
//
// Adapted from Kerosene, src/wallet.cpp (cashOf, credit and what they call), https://github.com/ACDevkit/Kerosene,
// Copyright (c) 2026 ACDevkit and the Kerosene contributors, MIT (third_party/licenses/Kerosene-LICENSE.txt). As that
// file says: the method (paying an inventory through its transaction query) is worldsmith's, and woxa99 found the
// addresses in 1.0.2.1. Changed: only the player's own pocket, no waiting (a second payment is refused while the
// first is being booked), no HUD message, VI:MP's error strings.
#include "native_wallet.h"

#include <windows.h>
#include <cstddef>
#include <cstring>

namespace native_wallet {
namespace {

constexpr uint32_t kBuild = 1794606036u;
constexpr uintptr_t kPedEntity     = 0x0526E340;  // entity* (const 16-byte ped reference*)
constexpr uintptr_t kFromHandle    = 0x050AB0D0;  // inventory* (uint32 entity handle)
constexpr uintptr_t kReady         = 0x00129270;  // uint32 (uint32 id, uint64 storage)
constexpr uintptr_t kInventoryCash = 0x00B7CA10;  // int64 (inventory*)
constexpr uintptr_t kPay           = 0x011FC930;  // void (query*, uint32* transaction, uint32 item, int64 amount, uint32 reason, const uint8* flags)
constexpr uintptr_t kNoTransaction = 0x0AB3CD80;  // uint32: the id the game uses for "none"

constexpr uintptr_t kEntityHandle = 0x9C;         // entity -> its handle
constexpr uintptr_t kInventoryId = 0x0C, kInventoryStorage = 0x10, kInventoryQuery = 0x198;

constexpr uint32_t kCashItem = 0x7C407083u;       // joaat("currency_cash")
constexpr uint32_t kPayReason = 0xBC9403C8u;      // what the game files a cash credit under
constexpr int64_t kMostCash = 2000000000LL;       // more than this is not a pocket: we read the wrong thing

uintptr_t g_base = 0;  // 0: off (another build, or a call faulted)
uint64_t g_paidAt = 0;
int64_t g_paidBefore = 0;

struct Signature {
    const char* name;
    uintptr_t rva;
    uint8_t bytes[12];
};
const Signature kSignatures[] = {
    {"ped_entity", kPedEntity, {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x86, 0x8F, 0x1C, 0xFB, 0x48, 0x85}},
    {"from_handle", kFromHandle, {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0}},
    {"inventory_ready", kReady, {0x48, 0x89, 0xD0, 0x48, 0x85, 0xD2, 0x74, 0x0A, 0x89, 0xCA, 0x48, 0x89}},
    {"inventory_cash", kInventoryCash, {0x48, 0x85, 0xC9, 0x74, 0x10, 0xBA, 0x83, 0x70, 0x40, 0x7C, 0x41, 0xB8}},
    {"pay", kPay, {0x4D, 0x85, 0xC9, 0x0F, 0x8F, 0xA7, 0x7E, 0xCC, 0x01, 0x8B, 0x05, 0x41}},
};

struct Pocket {
    uintptr_t inventory, query;
    uint64_t storage;
    uint32_t id;
};

bool matches(uintptr_t at, const uint8_t (&bytes)[12]) {
    __try {
        return !std::memcmp(reinterpret_cast<const void*>(at), bytes, sizeof bytes);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

const char* faulted() {
    g_base = 0;
    return "game_fault";
}

// The player's inventory and the cash in it. No C++ objects live in the functions with __try.
const char* readRaw(const void* ped, Pocket& out, int64_t& amount) {
    using PedEntity = uintptr_t(*)(const void*);
    using FromHandle = uintptr_t(*)(uint32_t);
    using Ready = uint32_t(*)(uint32_t, uint64_t);
    using Cash = int64_t(*)(uintptr_t);
    alignas(16) uint8_t ref[16];
    __try {
        std::memcpy(ref, ped, sizeof ref);
        const uintptr_t entity = reinterpret_cast<PedEntity>(g_base + kPedEntity)(ref);
        if (!entity) return "no_player";
        const uint32_t handle = *reinterpret_cast<const uint32_t*>(entity + kEntityHandle);
        if (!handle) return "no_player";
        out.inventory = reinterpret_cast<FromHandle>(g_base + kFromHandle)(handle);
        if (!out.inventory) return "no_wallet";
        out.id = *reinterpret_cast<const uint32_t*>(out.inventory + kInventoryId);
        out.storage = *reinterpret_cast<const uint64_t*>(out.inventory + kInventoryStorage);
        out.query = *reinterpret_cast<const uintptr_t*>(out.inventory + kInventoryQuery);
        if (!out.query) return "no_wallet";
        if (!reinterpret_cast<Ready>(g_base + kReady)(out.id, out.storage)) return "not_ready";
        amount = reinterpret_cast<Cash>(g_base + kInventoryCash)(out.inventory);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return faulted();
    }
    return amount < 0 || amount > kMostCash ? "no_wallet" : nullptr;
}

const char* payRaw(const Pocket& pocket, int64_t amount) {
    using Pay = void (*)(uintptr_t, uint32_t*, uint32_t, int64_t, uint32_t, const uint8_t*);
    __try {
        const uint32_t none = *reinterpret_cast<const uint32_t*>(g_base + kNoTransaction);
        uint32_t transaction = none;
        const uint8_t flags = 0;
        reinterpret_cast<Pay>(g_base + kPay)(pocket.query, &transaction, kCashItem, amount, kPayReason, &flags);
        return transaction == none ? "refused" : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return faulted();
    }
}

// Items: Kerosene's addItems (same file, same license), one kind of item at a time.
constexpr uintptr_t kNewTransaction = 0x02EC2410;  // tx* (query*, uint32 reason, uint8 flags, uint32 zero)
constexpr uintptr_t kFindSlots      = 0x008F8C70;  // uint8 (query*, uint32 item, int64 amount, SlotList*, null, null)
constexpr uintptr_t kMakeChange     = 0x02EBA520;
constexpr uintptr_t kAddChange      = 0x015A4F20;  // void (tx*, change*, uint8 flags)
constexpr uintptr_t kFreeChange     = 0x00BFE920;  // void (change*)
constexpr uintptr_t kCommit         = 0x00DAABA0;  // void (query*, uint32* transaction, tx**): the game owns tx from here
constexpr uintptr_t kFree           = 0x04D9C130;  // void (void*)
constexpr uintptr_t kNoItemId       = 0x0ABB6900;  // 16 bytes: the instance id for "a new one"
constexpr uintptr_t kTxChanges      = 0x16C;       // tx -> how many changes it holds
constexpr uint32_t kSlotSize = 0x38;

const Signature kItemSignatures[] = {
    {"new_transaction", kNewTransaction, {0x48, 0x83, 0xEC, 0x28, 0x89, 0xD0, 0x48, 0x8D, 0x54, 0x24, 0x27, 0x44}},
    {"find_slots", kFindSlots, {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81}},
    {"make_change", kMakeChange, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x48}},
    {"add_change", kAddChange, {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x18, 0x02, 0x00, 0x00}},
    {"free_change", kFreeChange, {0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48}},
    {"commit", kCommit, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xD6, 0x49, 0x8B}},
    {"free", kFree, {0xE9, 0x1B, 0x00, 0x00, 0x00, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},
};
bool g_items = false;

struct alignas(16) SlotList {
    uint32_t capacity, count;
    uint8_t* data;
    uint8_t own[4 * kSlotSize];
};
static_assert(offsetof(SlotList, data) == 0x08 && offsetof(SlotList, own) == 0x10, "slot list layout");

const char* addItemRaw(const Pocket& pocket, uint32_t item, int count, int& added) {
    using NewTransaction = uintptr_t(*)(uintptr_t, uint32_t, uint8_t, uint32_t);
    using FindSlots = uint8_t(*)(uintptr_t, uint32_t, int64_t, SlotList*, void*, void*);
    using MakeChange = void (*)(void*, uint32_t, int64_t, const uint8_t*, uint32_t, uint8_t, uint32_t, const uint8_t*, uint64_t, uint8_t);
    using AddChange = void (*)(uintptr_t, void*, uint8_t);
    using FreeChange = void (*)(void*);
    using Commit = void (*)(uintptr_t, uint32_t*, uintptr_t*);
    using Free = void (*)(void*);
    using DeleteTransaction = void (*)(uintptr_t, uint32_t);
    __try {
        const uint32_t none = *reinterpret_cast<const uint32_t*>(g_base + kNoTransaction);
        uint32_t transaction = none;
        uintptr_t tx = reinterpret_cast<NewTransaction>(g_base + kNewTransaction)(pocket.query, kPayReason, 0, 0);
        if (!tx) return "refused";
        for (int i = 0; i < count; ++i) {
            SlotList slots;
            slots.capacity = 4;
            slots.count = 0;
            slots.data = slots.own;
            const bool found = reinterpret_cast<FindSlots>(g_base + kFindSlots)(pocket.query, item, 1, &slots, nullptr, nullptr) != 0;
            alignas(16) uint8_t slot[kSlotSize] = {};
            uint32_t slotId = 0;
            for (uint32_t k = 0; found && slots.data && k < slots.count && k < 8; ++k) {
                const uint8_t* at = slots.data + k * kSlotSize;
                const uint32_t id = *reinterpret_cast<const uint32_t*>(at + 0x30);
                if (!id || !*reinterpret_cast<const uint64_t*>(at) || !*reinterpret_cast<const uint64_t*>(at + 8)) continue;
                std::memcpy(slot, at, kSlotSize);
                slotId = id;
                break;
            }
            if (slots.data && slots.data != slots.own) reinterpret_cast<Free>(g_base + kFree)(slots.data);
            if (!slotId) break;
            alignas(16) uint8_t change[0x200] = {};
            alignas(16) uint8_t id[16];
            std::memcpy(id, reinterpret_cast<const void*>(g_base + kNoItemId), sizeof id);
            reinterpret_cast<MakeChange>(g_base + kMakeChange)(change, item, 1, slot, slotId, 0, kPayReason, id, 0, 1);
            reinterpret_cast<AddChange>(g_base + kAddChange)(tx, change, 0);
            reinterpret_cast<FreeChange>(g_base + kFreeChange)(change);
            ++added;
        }
        if (*reinterpret_cast<const uint32_t*>(tx + kTxChanges))
            reinterpret_cast<Commit>(g_base + kCommit)(pocket.query, &transaction, &tx);
        else
            (*reinterpret_cast<DeleteTransaction**>(tx))[3](tx, 1);
        if (transaction != none) return nullptr;
        const bool noPlace = !added;
        added = 0;
        return noPlace ? "no_place" : "refused";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        added = 0;
        g_items = false;
        return faulted();
    }
}

}  // namespace

const char* itemsInit() {
    g_items = false;
    if (!g_base) return "game_build";
    for (const Signature& s : kItemSignatures)
        if (!matches(g_base + s.rva, s.bytes)) return s.name;
    g_items = true;
    return nullptr;
}

const char* addItem(const void* ped, uint32_t item, int count, int& added) {
    added = 0;
    if (!item || count < 1 || count > kMostItems) return "invalid_amount";
    if (!g_base || !g_items) return "unsupported";
    Pocket pocket{};
    int64_t cashNow = 0;
    if (const char* error = readRaw(ped, pocket, cashNow)) return error;
    return addItemRaw(pocket, item, count, added);
}

const char* init(uintptr_t image, uint32_t build) {
    g_base = 0;
    if (!image || build != kBuild) return "game_build";
    for (const Signature& s : kSignatures)
        if (!matches(image + s.rva, s.bytes)) return s.name;
    g_base = image;
    return nullptr;
}

const char* cash(const void* ped, int64_t& amount) {
    if (!g_base) return "unsupported";
    Pocket pocket{};
    return readRaw(ped, pocket, amount);
}

const char* add(const void* ped, int64_t amount, int64_t& paid) {
    paid = 0;
    if (amount < 1) return "invalid_amount";
    if (!g_base) return "unsupported";
    Pocket pocket{};
    int64_t before = 0;
    if (const char* error = readRaw(ped, pocket, before)) return error;
    const uint64_t now = GetTickCount64();
    if (booking(g_paidAt, g_paidBefore, now, before)) return "busy";
    const int64_t part = fits(before, amount);
    if (!part) return "wallet_full";
    if (const char* error = payRaw(pocket, part)) return error;
    g_paidAt = now;
    g_paidBefore = before;
    paid = part;
    return nullptr;
}

}  // namespace native_wallet
