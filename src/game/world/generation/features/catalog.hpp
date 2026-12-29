#pragma once

#include <memory>

#include "definition.hpp"

struct Region;

namespace features {
using Id = uint16_t;

// IDs index keys in lexical order. They are local to this catalog.
struct Rule {
    Id writer;
    std::optional<Id> prerequisite;
    Predicate when;

    // Tests local fields only. Membership reads belong to the stage executor.
    bool matchesFields(const Region& region, bool ocean) const;
};

struct Catalog {
    static constexpr auto TypeName = "features";
    std::vector<std::string> keys;
    std::vector<Rule> torus;
    std::vector<Rule> sphere;
};

std::shared_ptr<const Catalog> compile(std::vector<Definition> definitions);
}  // namespace features
