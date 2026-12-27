#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

struct ThumbGpuSlot {
    bool occupied = false;
    std::string key;            // Which picture this is: the file and its modified time.
    int width = 0;
    int height = 0;
    bool bottomIsLight = false;
    bool isFullFrameThumb = false;
    size_t fileIndex = 0;       // Only meaningful while ThumbSlots::find(fileIndex) returns this slot.
    uint64_t lastUsedTick = 0;
};

// The size of the GPU thumbnail texture: a stack of 1024 px layers that each hold several pictures.
//
// Several, because Filament counts the layers of a texture in 8 bits. With more than 255, tiles show each other's
// pictures.
struct ThumbAtlasSize {
    int firstMip = 0;     // Room per picture: 0 = 512 px, 1 = 256 px, 2 = 128 px.
    uint32_t layers = 0;

    static constexpr uint32_t LAYER_DIM = 1024;
    static constexpr uint32_t MAX_LAYERS = 255;
    static constexpr uint32_t FIXED_SLOTS = 3;  // The hover preview and the two placeholder pictures.

    static bool isSmallTile(int cellSize) { return cellSize <= 144; }
    static uint32_t picturesPerSide(int firstMip) { return 2u << firstMip; }
    static uint32_t picturesPerLayer(int firstMip) { return picturesPerSide(firstMip) * picturesPerSide(firstMip); }
    static uint64_t layerBytes() { return uint64_t{LAYER_DIM} * LAYER_DIM * 4 * 85 / 64; }  // With 3 smaller copies.

    uint32_t slots() const { return layers * picturesPerLayer(firstMip); }
    uint64_t bytes() const { return layers * layerBytes(); }

    // Room for two screens of tiles, so the next page is ready when scrolling. If that takes too much memory there is
    // less room to preload, and then smaller pictures, but a screen of tiles always fits.
    static constexpr uint64_t MAX_BYTES = 512ull * 1024 * 1024;
    static ThumbAtlasSize choose(int cellSize, size_t tilesOnScreen);
};

// Keeps track of which picture is in which slot of the GPU thumbnail texture.
//
// Pictures from other folders stay loaded until their slot is needed, so going back to a folder is instant.
// find() only ever returns pictures of the current folder.
class ThumbSlots {
public:
    // Forgets everything. Use when the texture is new.
    void reset(uint32_t capacity);

    uint32_t capacity() const { return static_cast<uint32_t>(slots_.size()); }
    std::optional<uint32_t> find(size_t fileIndex) const;
    const ThumbGpuSlot& at(uint32_t slot) const { return slots_[slot]; }

    // Marks a picture as needed at `tick`. Pictures with the lowest tick are replaced first.
    void touch(size_t fileIndex, uint64_t tick);

    // Picks the slot to upload a picture to. Returns nothing when every slot holds a picture that is needed
    // at least as much, so preloading can never push out what is on screen.
    std::optional<uint32_t> place(size_t fileIndex, ThumbGpuSlot info, uint64_t tick);

    // Call when the list of files changes. Loaded pictures are matched to the new list by key.
    void setFiles(const std::vector<std::string>& keys, uint64_t tick);

    // Forgets the pictures of the current folder, so they are loaded again.
    void forgetCurrentFolder();

private:
    bool inCurrentFolder(uint32_t slot) const;
    void release(uint32_t slot);

    std::vector<ThumbGpuSlot> slots_;
    std::unordered_map<size_t, uint32_t> fileToSlot_;
};
