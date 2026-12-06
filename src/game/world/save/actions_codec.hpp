#pragma once

#include "actions/action_service.hpp"
#include "serialization/section_container.hpp"

// World-scope actions.dat, a SectionContainer:
//   "ACTN" v1: next action id and revision, then persistent action records
//              (actor, stable action/tool/target/recipe keys, work progress,
//              next deadline, claims, resolved inputs and outputs).
// Unknown sections are kept in `extra`. No ECS, Jolt, bgfx or Luau handle can
// appear here.
namespace actions_codec {

struct File {
    anym::actions::ActionSnapshot actions;
    SectionContainer extra;
};

Bytes encode(const anym::actions::ActionSnapshot& snapshot,
             const SectionContainer& extra = {});
// Throws SerializationError on malformed or unsupported data.
File decode(ByteView bytes);

}  // namespace actions_codec
