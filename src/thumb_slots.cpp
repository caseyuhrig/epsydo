#include "thumb_slots.h"

#include <algorithm>
#include <utility>

ThumbAtlasSize ThumbAtlasSize::choose(const int cellSize, const size_t tilesOnScreen) {
    ThumbAtlasSize size;
    for (size.firstMip = isSmallTile(cellSize) ? 1 : 0;; size.firstMip++) {
        const auto layersFor = [&](const size_t tiles) {
            const uint32_t perLayer = picturesPerLayer(size.firstMip);
            return static_cast<uint32_t>(std::min<size_t>((tiles + FIXED_SLOTS + perLayer - 1) / perLayer, MAX_LAYERS));
        };
        const uint32_t enough = layersFor(tilesOnScreen + tilesOnScreen / 4);
        const uint32_t affordable = static_cast<uint32_t>(std::min<uint64_t>(MAX_BYTES / layerBytes(), MAX_LAYERS));
        if (affordable < enough && size.firstMip < 2) continue;
        const uint32_t twoScreens = layersFor(std::max<size_t>(tilesOnScreen * 2, 64));
        size.layers = std::max(std::min(twoScreens, affordable), layersFor(tilesOnScreen));
        return size;
    }
}

void ThumbSlots::reset(const uint32_t capacity) {
    slots_.assign(capacity, {});
    fileToSlot_.clear();
}

std::optional<uint32_t> ThumbSlots::find(const size_t fileIndex) const {
    const auto it = fileToSlot_.find(fileIndex);
    return it == fileToSlot_.end() ? std::nullopt : std::optional<uint32_t>(it->second);
}

bool ThumbSlots::inCurrentFolder(const uint32_t slot) const {
    return slots_[slot].occupied && find(slots_[slot].fileIndex) == slot;
}

void ThumbSlots::release(const uint32_t slot) {
    if (inCurrentFolder(slot)) fileToSlot_.erase(slots_[slot].fileIndex);
    slots_[slot] = {};
}

void ThumbSlots::touch(const size_t fileIndex, const uint64_t tick) {
    if (const auto slot = find(fileIndex)) slots_[*slot].lastUsedTick = tick;
}

std::optional<uint32_t> ThumbSlots::place(const size_t fileIndex, ThumbGpuSlot info, const uint64_t tick) {
    std::optional<uint32_t> slot = find(fileIndex);
    if (!slot.has_value()) {
        // A free slot first, then the oldest one from another folder, then the oldest one from this folder.
        const auto rank = [this](const uint32_t i) {
            return !slots_[i].occupied ? 0 : (inCurrentFolder(i) ? 2 : 1);
        };
        int bestRank = 3;
        for (uint32_t i = 0; i < capacity() && bestRank > 0; i++) {
            const int r = rank(i);
            if (r < bestRank || (r == bestRank && slots_[i].lastUsedTick < slots_[*slot].lastUsedTick)) {
                bestRank = r;
                slot = i;
            }
        }
        if (!slot.has_value() || (bestRank == 2 && slots_[*slot].lastUsedTick >= tick)) return std::nullopt;
        release(*slot);
    }
    info.occupied = true;
    info.fileIndex = fileIndex;
    info.lastUsedTick = tick;
    slots_[*slot] = std::move(info);
    fileToSlot_[fileIndex] = *slot;
    return slot;
}

void ThumbSlots::setFiles(const std::vector<std::string>& keys, const uint64_t tick) {
    std::unordered_map<std::string, uint32_t> byKey;
    for (uint32_t i = 0; i < capacity(); i++) {
        if (slots_[i].occupied && !slots_[i].key.empty()) byKey[slots_[i].key] = i;
    }
    fileToSlot_.clear();
    for (size_t index = 0; index < keys.size(); index++) {
        const auto it = byKey.find(keys[index]);
        if (it == byKey.end()) continue;
        slots_[it->second].fileIndex = index;
        slots_[it->second].lastUsedTick = tick;
        fileToSlot_[index] = it->second;
    }
}

void ThumbSlots::forgetCurrentFolder() {
    for (uint32_t i = 0; i < capacity(); i++) {
        if (inCurrentFolder(i)) release(i);
    }
}
