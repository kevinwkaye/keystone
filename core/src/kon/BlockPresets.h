// Konsole (0.7.2): named starting points for each block
#pragma once

#include "Block.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace ks::kon
{
struct BlockPreset
{
    const char* name;
    std::vector<std::pair<const char*, float>> set;   // control id, value; anything not named is its default
};

const std::vector<BlockPreset>& blockPresets (const std::string& type);   // empty when it has none
std::vector<float> presetValues (const BlockDef& d, const BlockPreset& p);
} // namespace ks::kon
