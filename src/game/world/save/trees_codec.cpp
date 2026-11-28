#include "world/save/trees_codec.hpp"

#include <algorithm>
#include <cmath>

#include "world/consts.hpp"

namespace trees_codec {
namespace {
// v2 adds a flags byte after the headroom (bit 0: removed); v3 a cut plane
// byte after each cut (+-1..3: a grid plane; older cuts are perpendicular);
// v4 the cut face normal as three floats instead (TreeCut::normal).
constexpr uint16_t SectionVersion = 4;
constexpr uint32_t MaxTrees = 1u << 22;
constexpr uint16_t MaxCuts = 4096;
}  // namespace

Bytes encode(const TreeOverrideMap& trees, const SectionContainer& extra) {
    std::vector<const TreeRecord*> sorted;
    sorted.reserve(trees.size());
    for (const auto& [key, record] : trees) sorted.push_back(&record);
    std::sort(sorted.begin(), sorted.end(),
              [](const auto* a, const auto* b) { return a->key < b->key; });
    BinaryWriter out;
    out.write(uint32_t(sorted.size()));
    for (const auto* r : sorted) {
        if (r->cuts.size() > MaxCuts)
            throw SerializationError("too many cuts on a tree");
        out.write(r->key);
        out.write(r->species);
        out.write(r->seed);
        out.write(int32_t(r->anchor.x));
        out.write(int32_t(r->anchor.y));
        out.write(int32_t(r->anchor.z));
        out.write(r->birthDay);
        out.write(r->headroom);
        out.write(uint8_t(r->removed ? 1 : 0));
        out.write(uint16_t(r->cuts.size()));
        for (const auto& cut : r->cuts) {
            out.write(int32_t(cut.segment));
            out.write(cut.t);
            out.write(cut.age);
            out.write(cut.normal.x);
            out.write(cut.normal.y);
            out.write(cut.normal.z);
        }
    }
    SectionContainer container = extra;
    container.put("TREE", SectionVersion, out.take());
    return container.encode();
}

File decode(ByteView bytes) {
    File file;
    file.extra = SectionContainer::decode(bytes);
    if (const auto* section = file.extra.find("TREE")) {
        if (section->version < 1 || section->version > SectionVersion)
            throw SerializationError("unsupported TREE version");
        BinaryReader in(section->data);
        const auto count = in.read<uint32_t>();
        if (count > MaxTrees) throw SerializationError("too many trees");
        for (uint32_t i = 0; i < count; ++i) {
            TreeRecord r;
            r.key = in.read<uint64_t>();
            r.species = in.read<uint8_t>();
            r.seed = in.read<uint32_t>();
            r.anchor.x = in.read<int32_t>();
            r.anchor.y = in.read<int32_t>();
            r.anchor.z = in.read<int32_t>();
            r.birthDay = in.read<int32_t>();
            r.headroom = in.read<float>();
            if (section->version >= 2) {
                const auto flags = in.read<uint8_t>();
                if (flags & ~1u) throw SerializationError("bad tree flags");
                r.removed = flags & 1;
            }
            const auto cuts = in.read<uint16_t>();
            if (cuts > MaxCuts) throw SerializationError("too many cuts");
            if (r.planted() && r.species == 0)
                throw SerializationError("planted tree without species");
            if (r.anchor.x < 0 || r.anchor.z < 0 || r.anchor.y < -4096 ||
                r.anchor.y > 4096 || !std::isfinite(r.headroom) ||
                r.headroom < 0 || r.headroom > 4096)
                throw SerializationError("tree record out of range");
            r.cuts.resize(cuts);
            for (auto& cut : r.cuts) {
                cut.segment = in.read<int32_t>();
                cut.t = in.read<float>();
                cut.age = in.read<float>();
                bool badPlane = false;
                if (section->version >= 4) {
                    cut.normal.x = in.read<float>();
                    cut.normal.y = in.read<float>();
                    cut.normal.z = in.read<float>();
                    const float n2 = cut.normal.dot(cut.normal);
                    badPlane = !std::isfinite(n2) ||
                               (n2 != 0 && std::abs(n2 - 1) > 0.01f);
                } else if (section->version == 3) {
                    const auto plane = in.read<int8_t>();
                    badPlane = plane < -3 || plane > 3;
                    cut.normal = treeCutNormal(plane);
                }
                if (cut.segment < 0 || !std::isfinite(cut.t) || cut.t < 0 ||
                    cut.t > 1 || !std::isfinite(cut.age) || badPlane)
                    throw SerializationError("bad tree cut");
            }
            if (!file.trees.emplace(r.key, std::move(r)).second)
                throw SerializationError("duplicate tree");
        }
        if (!in.atEnd()) throw SerializationError("trailing TREE data");
    }
    file.extra.remove("TREE");
    return file;
}

}  // namespace trees_codec
