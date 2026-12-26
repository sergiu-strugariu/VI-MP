// Puts the garments of streetclothes.h on the people of the street near our player, one by one, the way
// SetPlayerOutfitPiece does for our own ped (outfitsync.h). Each game dresses the people it shows, its own and the copies
// of other games' people: nothing is sent, as the pick is the same everywhere. Nothing runs until a resource gives a list.
// Included by vimp.cpp inside its namespace, after npcsync.h and cellPos. Log: "street clothes:" lines.
//
// Left as they are: players and their copies, peds of resources and missions, animals, the dead, whoever wears something
// of that kind already, and whoever wears a uniform's gear.
#pragma once
#include "streetclothes.h"

namespace streetclothessync {

using namespace streetclothes;
constexpr float kNear = 75.f, kHeight = 40.f;  // of our ped (metres)
constexpr size_t kAtOnce = 3, kMostWaiting = 24;
constexpr uint64_t kLookEvery = 120;      // one person is looked at each time (ms)
constexpr uint64_t kIdWait = 4000;        // for the server to give a person an id
constexpr uint64_t kCopyWait = 2500;      // for a copy to be dressed as its owner says first
constexpr uint64_t kGiveUp = 15000, kLoadWait = 12000;

Wardrobe g_wardrobe;
int g_dressed = 0, g_refused = 0;

struct Someone {
    uint64_t firstSeen = 0, seen = 0;
    bool settled = false;  // dressed, or not to be
};
std::unordered_map<uintptr_t, Someone> g_people;

struct Piece {
    Ped ped{};
    uintptr_t ptr = 0;
    uint32_t item = 0;
    Place place = OUTER;
    alignas(16) uint8_t key[16]{};
    uint64_t started = 0, retry = 0;
};
std::vector<Piece> g_pieces;

// SetStreetClothes: nullptr, or why not.
const char* set(const std::string& resource, bool female, int place, std::vector<uint32_t> items) {
    if (!osync::on() || !osync::g_body || !ometa::pieceReady() || !vimp::gamehost::has_native({ometa::kWearNative})) return "not available";
    outfit::List all;
    for (uint32_t hash : items) all.push_back({hash, 0, 0});
    if (const char* error = g_wardrobe.set(resource, female, place, std::move(items))) return error;
    osync::allow("the street", all, GetTickCount64());
    for (auto& [ptr, one] : g_people) one.settled = false;
    return nullptr;
}
int dressed() { return g_dressed; }
void resourceStopped(const std::string& resource) {
    if (!g_wardrobe.stopped(resource)) return;
    g_pieces.clear();
    g_people.clear();
}

// What the game's slot names say about somebody's clothes.
enum Kind { WARM, HEAD, SHORT, WORK, kKinds };
const std::unordered_set<uint32_t>& slotsOf(Kind kind) {
    static const auto make = [](std::initializer_list<const char*> names) {
        std::unordered_set<uint32_t> s;
        for (const char* n : names)
            for (const char* prefix : {"", "alt", "proxy"}) s.insert(joaatName(std::string(prefix) + n));
        return s;
    };
    static const std::unordered_set<uint32_t> sets[kKinds] = {
        make({"sweatshirts", "hoodies", "jackets", "coats", "gilets", "vests"}),
        make({"hats", "helmets", "haircaps"}),
        make({"shorts", "skirts", "cycling"}),
        make({"armortorso", "holstersleg", "holstersarm", "holstersshoulder", "patches", "badges", "fullbody", "costume", "dress"}),
    };
    return sets[kind];
}

// A person's id on the server, the same in every game; 0 while it has none.
uint32_t sharedId(uintptr_t ptr, const Ped& ped, bool& copy, bool& player) {
    copy = player = false;
    if (auto it = npcsync::g.byPtr.find(ptr); it != npcsync::g.byPtr.end())
        if (auto m = npcsync::g.mine.find(it->second); m != npcsync::g.mine.end()) return m->second.net;
    for (auto& [id, rm] : g_remotes) {
        if (!rm.spawned || rm.ped.a != ped.a || rm.ped.b != ped.b) continue;
        copy = rm.kind == ENTITY_PED;
        player = !copy;
        return id;
    }
    return 0;
}

// One person: true once there is nothing more to decide.
bool dress(uintptr_t ptr, const Ped& ped, const Ped& me, uint64_t since, uint64_t now) {
    if ((ped.a == me.a && ped.b == me.b) || PED::IS_PED_A_PLAYER(ped)) return true;
    bool copy = false, player = false;
    uint32_t id = sharedId(ptr, ped, copy, player);
    if (player) return true;
    // Without an id nobody else sees this person as a shared one: any number does.
    if (!id && npcsync::active() && now - since < kIdWait) return false;
    if (!id) id = static_cast<uint32_t>(ptr >> 4) ^ 0x5A17u;
    if (!copy && ENTITY::IS_ENTITY_A_MISSION_ENTITY(ped)) return true;  // a resource's or a mission's
    if (copy && now - since < kCopyWait) return false;
    if (!PED::IS_PED_HUMAN(ped) || ENTITY::IS_ENTITY_DEAD(ped)) return true;
    outfit::List worn;
    if (!pedOrdersOk(ped) || !osync::wears(ped, worn)) return now - since > kGiveUp;
    bool has[kKinds] = {};
    for (const outfit::Item& it : worn) {
        const uint32_t slot = osync::nSlot(it.hash);
        for (int k = 0; k < kKinds; ++k) has[k] = has[k] || slotsOf(static_cast<Kind>(k)).count(slot) != 0;
    }
    for (const Pick& p : g_wardrobe.pick(!PED::IS_PED_MALE(ped), id, {has[WARM], has[HEAD], has[SHORT], has[WORK]})) {
        Piece piece;
        piece.ped = ped;
        piece.ptr = ptr;
        piece.item = p.item;
        piece.place = p.place;
        if (ometa::anyPieceKey(ped, p.item, outfit::piecePack(0), osync::nSlot(p.item) != 0, piece.key)) g_pieces.push_back(piece);
        else ++g_refused;
    }
    return true;
}

// Long trousers are on: what was short comes off.
void takeOffShort(const Piece& p) {
    outfit::List worn;
    if (!osync::wears(p.ped, worn)) return;
    for (const outfit::Item& it : worn)
        if (it.hash != p.item && slotsOf(SHORT).count(osync::nSlot(it.hash))) osync::removeLocalPiece(p.ped, it.hash);
}

// The garments under way: a few at once, each asked for, and put on when it is loaded.
void stepPieces(uint64_t now) {
    size_t busy = 0;
    for (size_t i = 0; i < g_pieces.size() && busy < kAtOnce;) {
        Piece& p = g_pieces[i];
        bool done = false, on = false;
        if (!ENTITY::DOES_ENTITY_EXIST(p.ped) || resolveEntity(&p.ped) != p.ptr || !pedOrdersOk(p.ped) || !osync::hasClothes(p.ped)) {
            done = true;
        } else if (!p.started) {
            p.started = now;
            done = !ometa::pieceResident(p.key) && !ometa::pieceRequest(p.key);
        } else if (now - p.started > kLoadWait) {
            done = true;
        } else if (now >= p.retry && ometa::pieceResident(p.key)) {
            on = osync::wearLocalPiece(p.ped, p.key);
            done = on || p.retry != 0;
            p.retry = now + 600;
        }
        if (on && p.place == LEGS) takeOffShort(p);
        if (done) {
            ++(on ? g_dressed : g_refused);
            g_pieces.erase(g_pieces.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++busy;
            ++i;
        }
    }
}

void step(Ped me, uint64_t now) {
    static uint64_t lookAt = 0, saidAt = 0;
    static int said = 0;
    if (!g_wardrobe.wanted()) return;
    stepPieces(now);
    if (now - lookAt < kLookEvery || g_pieces.size() >= kMostWaiting) return;
    lookAt = now;
    const Vector3 at = ENTITY::GET_ENTITY_COORDS(me, FALSE);
    bool looked = false;
    for (uintptr_t ptr : poolEntries(3, 8192)) {
        float x, y, z;
        if (!cellPos(ptr, x, y, z) || !(std::hypot(x - at.x, y - at.y) < kNear) || !(std::fabs(z - at.z) < kHeight)) continue;
        Someone& one = g_people[ptr];
        if (now - one.seen > 1000) one = {now, now, false};  // somebody else may have this place by now
        one.seen = now;
        if (looked || one.settled || now - one.firstSeen < 700) continue;
        looked = true;
        Entity ref;
        if (clearworld::refOf(ptr, ref)) one.settled = dress(ptr, ref, me, one.firstSeen, now);
    }
    for (auto it = g_people.begin(); it != g_people.end();) it = now - it->second.seen > 3000 ? g_people.erase(it) : std::next(it);
    if (now - saidAt > 60000) {
        saidAt = now;
        if (g_dressed + g_refused != said)
            logf("street clothes: %d garments put on, %d not, %zu waiting, %zu people near", g_dressed, g_refused, g_pieces.size(), g_people.size());
        said = g_dressed + g_refused;
    }
}

}  // namespace streetclothessync
