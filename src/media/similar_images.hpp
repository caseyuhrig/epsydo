#pragma once

#include "media/image_io.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

// Groups visually similar images and picks which copies are safe to clean up.
struct SimilarCandidate {
    PerceptualHash hash;
    int width = 0;
    int height = 0;
    uint64_t fileSize = 0;
    uint64_t lastWriteTime = UINT64_MAX;
};

struct SimilarGroup {
    // One image that can go, and the image staying behind that it was directly compared with.
    struct Redundant {
        size_t index = 0;
        size_t keptIndex = 0;
    };

    std::vector<size_t> members;  // Every image in the group, best copy first.
    std::vector<Redundant> redundant;
};

// Images are grouped in chains for viewing: if A matches B and B matches C, all three are shown together.
// Cleanup is stricter: an image is only redundant if it directly matches one that is kept, so C stays
// unless it matches A itself. Results hold indices into `candidates`; only groups of 2 or more are returned.
std::vector<SimilarGroup> groupSimilarImages(const std::vector<SimilarCandidate>& candidates);
