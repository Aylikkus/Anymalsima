#pragma once

#include "serialization/section_container.hpp"
#include "world/physics/falling_payload.hpp"

namespace falling_codec {

struct Checkpoint {
    std::vector<falling::Record> records;
    unsigned playerHealth = 100;
};

void write(SectionContainer& sections, const Checkpoint& checkpoint);
Checkpoint read(const SectionContainer& sections);

}  // namespace falling_codec
