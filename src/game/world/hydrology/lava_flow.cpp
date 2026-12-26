#include "world/hydrology/lava_flow.hpp"

#include <algorithm>

#include "world/consts.hpp"
#include "world/world_wrap.hpp"

namespace {
constexpr int Rate = LavaFlow::UnitsPerSecond;
constexpr int Full = LavaFlow::Full;

int delivery(int head, int sill, int area) {
    if (head <= sill || !area) return 0;
    // One unit is the minimum positive delivery. The same face is checked
    // again next second, against the committed upstream and downstream heads.
    return std::max(1,
                    Rate * area * std::min(Full, head - sill) / (Full * Full));
}

LavaFlow::PosKey slab(TilePos pos) {
    constexpr int size = WorldWrap::ChunkSize;
    return {pos.x / size, pos.y / size, pos.z / size};
}

uint64_t coolingDelay(int amount) { return 30 + 4 * amount; }
}  // namespace

int LavaFlow::Crater::head() const {
    int volume = remaining;
    for (const auto& [y, count] : area) {
        if (!count) continue;
        if (volume <= count * Full) return y * Full + volume / count;
        volume -= count * Full;
    }
    return 0;
}

uint8_t LavaFlow::Crater::fill(TilePos pos) const {
    return fillAt(pos, head());
}

uint8_t LavaFlow::Crater::fillAt(TilePos pos, int head) const {
    if (excluded.contains(key(pos))) return 0;
    return uint8_t(std::clamp(head - pos.y * Full, 0, Full));
}

void LavaFlow::Crater::exclude(TilePos pos) {
    if (excluded.emplace(key(pos)).second) --area.at(pos.y);
}

const LavaFlow::Crater* LavaFlow::crater(uint64_t id) const {
    const auto it = craters.find(id);
    return it == craters.end() ? nullptr : &it->second;
}

void LavaFlow::define(uint64_t id, std::map<int, int> area) {
    if (area.empty() || craters.contains(id)) return;
    int volume = 0;
    for (const auto& [_, count] : area) volume += count * Full;
    craters.emplace(id, Crater{std::move(area), volume, {}});
    ++revision_;
}

uint8_t LavaFlow::local(TilePos pos) const {
    const auto it = deposits.find(key(pos));
    return it == deposits.end() ? 0 : it->second.volume;
}

void LavaFlow::schedule(PosKey pos, bool mouth, uint64_t due) {
    auto [it, fresh] = deadlines.try_emplace({pos, mouth}, due);
    if (!fresh && it->second <= due) return;
    if (!fresh) events.erase({it->second, pos, mouth});
    it->second = due;
    events.emplace(due, pos, mouth);
    ++revision_;
}

void LavaFlow::wake(TilePos pos, uint64_t now) {
    const auto k = key(pos);
    if (deposits.contains(k)) schedule(k, false, now + 1);
    if (mouths.contains(k)) schedule(k, true, now + 1);
}

void LavaFlow::track(PosKey p) { tracked[slab(position(p))].insert(p); }

void LavaFlow::eraseDeposit(PosKey p) {
    deposits.erase(p);
    if (mouths.contains(p)) return;
    const auto it = tracked.find(slab(position(p)));
    it->second.erase(p);
    if (it->second.empty()) tracked.erase(it);
}

bool LavaFlow::touchesSlab(TilePos base) const {
    return tracked.contains(slab(base));
}

void LavaFlow::wakeBox(TilePos lo, TilePos hi, uint64_t now) {
    const auto [x0, y0, z0] = slab(lo);
    const auto [x1, y1, z1] = slab(hi);
    for (int z = z0; z <= z1; ++z)
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const auto it = tracked.find({x, y, z});
                if (it == tracked.end()) continue;
                for (const auto p : it->second) {
                    const auto [px, py, pz] = p;
                    if (px >= lo.x && px <= hi.x && py >= lo.y && py <= hi.y &&
                        pz >= lo.z && pz <= hi.z)
                        wake(position(p), now);
                }
            }
}

bool LavaFlow::excludeCrater(uint64_t id, TilePos pos) {
    auto it = craters.find(id);
    if (it == craters.end()) return false;
    auto& body = it->second;
    if (body.excluded.contains(key(pos))) return false;
    const auto amount = body.fill(pos);
    body.remaining -= amount;
    body.exclude(pos);
    buried += amount;
    ++revision_;
    return true;
}

LavaFlow::Surface LavaFlow::surface() const {
    Surface result{revision_, craters, {}};
    for (const auto& [pos, deposit] : deposits) {
        const auto [x, y, z] = pos;
        auto& top = result.tops[{x, z}];
        // The position map visits each column in ascending height order.
        if (!top.volume || top.y + 1 != y) top.bottom = y;
        top.y = y;
        top.volume = deposit.volume;
        top.feeder = deposit.feeder;
    }
    return result;
}

void LavaFlow::connect(uint64_t id, TilePos source, TilePos target,
                       uint64_t now) {
    if (!craters.contains(id)) return;
    const auto k = key(target);
    const auto [first, last] = mouths.equal_range(k);
    for (auto it = first; it != last; ++it)
        if (it->second.owner == id && it->second.source == source) {
            schedule(k, true, now + 1);
            return;
        }
    mouths.emplace(k, Mouth{id, source});
    ++mouthCounts[id];
    track(k);
    schedule(k, true, now + 1);
}

void LavaFlow::receive(TilePos pos, int amount, uint64_t step,
                       const Access& access) {
    const auto k = key(pos);
    auto [it, inundated] = deposits.try_emplace(k);
    if (inundated) track(k);
    auto& deposit = it->second;
    deposit.volume += amount;
    deposit.coolAt =
        std::max(deposit.coolAt, step + coolingDelay(deposit.volume));
    schedule(key(pos), false, step + 1);
    access.changed(pos, inundated);
}

void LavaFlow::stepMouth(PosKey k, uint64_t step, int seconds,
                         const Access& access) {
    const auto target = position(k);
    const auto capacity = access.capacity(target);
    if (!capacity || !*capacity || access.craterCell(target)) return;
    const bool wet = access.water(target);
    const int floor = Full - *capacity;
    const int fill = local(target);
    int received = 0;
    TilePos feeder{};
    int lastDelivery = 0;
    const auto [first, last] = mouths.equal_range(k);
    if (first != last && std::next(first) != last) seconds = 1;
    for (auto it = first; it != last; ++it)
        if (mouthCounts.at(it->second.owner) > 1) seconds = 1;
    bool deferred = false;
    bool yieldNextSecond = false;
    for (auto it = first; it != last; ++it) {
        const auto [owner, source] = it->second;
        auto& body = craters.at(owner);
        if (access.capacity(source).value_or(0) != Full || !body.fill(source))
            continue;
        const auto [sill, area] = access.opening(source, target);
        if (!area || body.fill(source) <= sill) continue;
        if (wet) {
            const auto amount = body.fill(source);
            if (!access.solidify(source, amount)) continue;
            body.remaining -= amount;
            body.exclude(source);
            cooled += amount;
        } else {
            const int before = received;
            for (int elapsed = 0; elapsed < seconds; ++elapsed) {
                const auto when = step + elapsed;
                if (when < body.outflowStep ||
                    (when == body.outflowStep &&
                     body.outflowUsed == CraterUnitsPerSecond)) {
                    deferred = true;
                    break;
                }
                if (when != body.outflowStep) {
                    body.outflowStep = when;
                    body.outflowUsed = 0;
                }
                const int downstream = floor + fill + received;
                const int head = body.head() - target.y * Full;
                const int amount =
                    std::min({delivery(head, std::max(sill, downstream), area),
                              CraterUnitsPerSecond - int(body.outflowUsed),
                              Full - downstream, head - downstream,
                              int(body.fill(source)) - sill, body.remaining});
                if (amount <= 0) break;
                body.outflowUsed += unsigned(amount);
                body.remaining -= amount;
                received += amount;
                lastDelivery = std::max(lastDelivery, elapsed);
            }
            if (before == received) continue;
            feeder = source;
            if (access.transferred)
                access.transferred(source, target, uint8_t(received - before));
            yieldNextSecond |= mouthCounts.at(owner) > 2;
        }
        access.craterChanged(owner);
        ++revision_;
    }
    if (received) {
        const auto deliveredAt = step + lastDelivery;
        receive(target, received, deliveredAt, access);
        deposits.at(k).feeder = feeder;
        schedule(k, true, deliveredAt + (yieldNextSecond ? 2 : 1));
    } else if (deferred) {
        schedule(k, true, step + 1);
    }
}

void LavaFlow::stepDeposit(PosKey k, uint64_t step, int seconds,
                           const Access& access) {
    const auto pos = position(k);
    auto it = deposits.find(k);
    if (it == deposits.end()) return;
    auto& deposit = it->second;
    const auto capacity = access.capacity(pos);
    if (!capacity) return;
    if (deposit.feeder) {
        deposit.feeder.reset();
        ++revision_;
    }
    if (!*capacity) {
        buried += deposit.volume;
        eraseDeposit(k);
        access.changed(pos, false);
        ++revision_;
        return;
    }
    if (deposit.volume > *capacity) {
        buried += deposit.volume - *capacity;
        deposit.volume = uint8_t(*capacity);
        access.changed(pos, false);
        ++revision_;
    }
    struct Outlet {
        TilePos pos;
        int room;
        int drop;
        Passage opening;
        int fill;
        int received = 0;
        int lastDelivery = 0;
    };
    std::array<Outlet, 5> outlets{};
    size_t count = 0;
    const int floor = Full - *capacity;
    for (const auto offset : Neighbors) {
        if (offset.y > 0) break;
        const auto next = access.canonical(
            {pos.x + offset.x, pos.y + offset.y, pos.z + offset.z});
        const auto room = access.capacity(next);
        if (!room || !*room || access.craterCell(next)) continue;
        const auto opening = access.opening(pos, next);
        if (!opening.area ||
            (!offset.y && floor + deposit.volume <= opening.sill))
            continue;
        if (access.water(next)) {
            // Quench at the interface before this cell can export its lava
            // along another open face, including a drop.
            if (access.solidify(pos, deposit.volume)) {
                cooled += deposit.volume;
                eraseDeposit(k);
                access.changed(pos, false);
                ++revision_;
                return;
            }
            continue;
        }
        outlets[count++] = {next, *room, -offset.y * Full, opening,
                            local(next)};
    }
    const auto connected = std::span(outlets).first(count);
    const int before = deposit.volume;
    // A known opening can do several seconds of volume arithmetic without
    // fetching geometry or publishing intermediate states. Stop at the
    // deposit's cooling deadline even if the requested jump goes past it.
    const auto untilCooling = deposit.coolAt > step ? deposit.coolAt - step : 1;
    seconds = int(std::min(uint64_t(seconds), untilCooling));
    int lastDelivery = 0;
    for (int elapsed = 0; elapsed < seconds && deposit.volume; ++elapsed) {
        const int start = deposit.volume;
        int supply = std::min(start, Rate);
        for (auto& out : connected) {
            if (!supply) break;
            const int head = floor + deposit.volume + out.drop;
            const int downstream = Full - out.room + out.fill + out.received;
            const int difference = head - downstream;
            const int balance = out.drop ? difference : difference / 2;
            const int amount =
                std::min({supply, Full - downstream, balance,
                          delivery(head, std::max(out.opening.sill, downstream),
                                   out.opening.area)});
            if (amount <= 0) continue;
            supply -= amount;
            deposit.volume -= amount;
            out.received += amount;
            out.lastDelivery = elapsed;
        }
        if (start == deposit.volume) break;
        lastDelivery = elapsed;
    }
    const auto movedAt = step + lastDelivery;
    if (before != deposit.volume) {
        for (const auto& out : connected)
            if (out.received) {
                receive(out.pos, out.received, step + out.lastDelivery, access);
                deposits.at(key(out.pos)).feeder = pos;
                if (access.transferred)
                    access.transferred(pos, out.pos, uint8_t(out.received));
            }
        access.changed(pos, false);
        if (mouths.contains(k)) schedule(k, true, movedAt + 1);
        for (const auto offset : Neighbors)
            wake(access.canonical(
                     {pos.x + offset.x, pos.y + offset.y, pos.z + offset.z}),
                 movedAt);
        ++revision_;
    }
    if (!deposit.volume) {
        eraseDeposit(k);
        return;
    }
    if (step >= deposit.coolAt) {
        if (access.solidify(pos, deposit.volume)) {
            cooled += deposit.volume;
            eraseDeposit(k);
            access.changed(pos, false);
            ++revision_;
        } else if (before != deposit.volume) {
            schedule(k, false, step + 1);
        }
        return;
    }
    schedule(k, false, before != deposit.volume ? movedAt + 1 : deposit.coolAt);
}

size_t LavaFlow::advance(uint64_t now, size_t budget, const Access& access) {
    size_t processed = 0;
    while (budget-- && !events.empty() && std::get<0>(*events.begin()) <= now) {
        const auto [step, pos, mouth] = *events.begin();
        events.erase(events.begin());
        deadlines.erase({pos, mouth});
        ++revision_;
        ++processed;
        // Normal time keeps one-second steps. A backlog uses bounded
        // windows, and every new frontier cell still needs its own event.
        const auto backlog = now - step;
        const int seconds =
            backlog < 60 ? 1 : int(std::min<uint64_t>(128, backlog / 8));
        if (mouth)
            stepMouth(pos, step, seconds, access);
        else
            stepDeposit(pos, step, seconds, access);
    }
    return processed;
}

Bytes LavaFlow::encode() const {
    BinaryWriter out;
    const auto writePos = [&](PosKey key) {
        const auto [x, y, z] = key;
        out.write(int32_t(x));
        out.write(int32_t(y));
        out.write(int32_t(z));
    };
    out.write(cooled);
    out.write(buried);
    out.write(uint32_t(craters.size()));
    for (const auto& [id, crater] : craters) {
        out.write(id);
        out.write(int32_t(crater.remaining));
        out.write(uint32_t(crater.area.size()));
        for (const auto& [height, area] : crater.area) {
            out.write(int32_t(height));
            out.write(int32_t(area));
        }
        out.write(uint32_t(crater.excluded.size()));
        for (const auto& pos : crater.excluded) writePos(pos);
    }
    out.write(uint32_t(deposits.size()));
    for (const auto& [pos, deposit] : deposits) {
        writePos(pos);
        out.write(deposit.volume);
        out.write(deposit.coolAt);
    }
    out.write(uint32_t(mouths.size()));
    for (const auto& [pos, mouth] : mouths) {
        writePos(pos);
        out.write(mouth.owner);
        writePos(key(mouth.source));
    }
    out.write(uint32_t(events.size()));
    for (const auto& [step, pos, mouth] : events) {
        out.write(step);
        writePos(pos);
        out.write(uint8_t(mouth));
    }
    out.write(uint32_t(craters.size()));
    for (const auto& [id, crater] : craters) {
        out.write(id);
        out.write(crater.outflowStep);
        out.write(uint8_t(crater.outflowUsed));
    }
    return out.take();
}

void LavaFlow::restore(ByteView bytes) {
    BinaryReader in(bytes);
    const auto readPos = [&]() {
        const auto x = in.read<int32_t>();
        const auto y = in.read<int32_t>();
        const auto z = in.read<int32_t>();
        if (x < 0 || z < 0 || y < 0 || y >= WORLD_HEIGHT_Y)
            throw SerializationError("Invalid lava position");
        return PosKey{x, y, z};
    };
    LavaFlow next;
    next.cooled = in.read<uint64_t>();
    next.buried = in.read<uint64_t>();
    const auto craterCount = in.read<uint32_t>();
    for (uint32_t i = 0; i < craterCount; ++i) {
        const auto id = in.read<uint64_t>();
        Crater crater;
        crater.remaining = in.read<int32_t>();
        const auto levels = in.read<uint32_t>();
        int capacity = 0;
        if (!id || !levels || levels > WORLD_HEIGHT_Y)
            throw SerializationError("Invalid lava crater");
        for (uint32_t level = 0; level < levels; ++level) {
            const auto y = in.read<int32_t>();
            const auto area = in.read<int32_t>();
            if (y < 0 || y >= WORLD_HEIGHT_Y || area < 0 || area > 441 ||
                !crater.area.emplace(y, area).second)
                throw SerializationError("Invalid lava storage band");
            capacity += area * Full;
        }
        const auto excluded = in.read<uint32_t>();
        for (uint32_t n = 0; n < excluded; ++n) {
            const auto pos = readPos();
            if (!crater.area.contains(std::get<1>(pos)) ||
                !crater.excluded.emplace(pos).second)
                throw SerializationError("Invalid cooled crater cell");
        }
        if (crater.remaining < 0 || crater.remaining > capacity ||
            !next.craters.emplace(id, std::move(crater)).second)
            throw SerializationError("Invalid lava storage");
    }
    const auto depositCount = in.read<uint32_t>();
    for (uint32_t i = 0; i < depositCount; ++i) {
        const auto pos = readPos();
        const auto amount = in.read<uint8_t>();
        const auto coolAt = in.read<uint64_t>();
        if (!amount || !coolAt ||
            !next.deposits.emplace(pos, Deposit{amount, coolAt}).second)
            throw SerializationError("Invalid lava deposit");
        next.track(pos);
    }
    const auto mouthCount = in.read<uint32_t>();
    for (uint32_t i = 0; i < mouthCount; ++i) {
        const auto pos = readPos();
        const auto id = in.read<uint64_t>();
        const auto source = readPos();
        if (!next.craters.contains(id))
            throw SerializationError("Unknown lava source");
        next.mouths.emplace(pos, Mouth{id, position(source)});
        ++next.mouthCounts[id];
        next.track(pos);
    }
    const auto eventCount = in.read<uint32_t>();
    for (uint32_t i = 0; i < eventCount; ++i) {
        const auto step = in.read<uint64_t>();
        const auto pos = readPos();
        const auto mouth = in.read<uint8_t>();
        if (mouth > 1 || next.deadlines.contains({pos, bool(mouth)}))
            throw SerializationError("Invalid lava deadline");
        next.schedule(pos, mouth, step);
    }
    if (!in.atEnd()) {
        const auto count = in.read<uint32_t>();
        if (count != next.craters.size())
            throw SerializationError("Invalid lava discharge ledger");
        std::set<uint64_t> seen;
        for (uint32_t i = 0; i < count; ++i) {
            const auto id = in.read<uint64_t>();
            const auto crater = next.craters.find(id);
            const auto step = in.read<uint64_t>();
            const auto amount = in.read<uint8_t>();
            if (crater == next.craters.end() || !seen.insert(id).second ||
                amount > CraterUnitsPerSecond)
                throw SerializationError("Invalid crater discharge allowance");
            crater->second.outflowStep = step;
            crater->second.outflowUsed = amount;
        }
    }
    if (!in.atEnd()) throw SerializationError("Trailing lava data");
    next.revision_ = revision_ + 1;
    *this = std::move(next);
}
