#include "media/similar_images.hpp"

#include <algorithm>
#include <numeric>

namespace {

constexpr int MAX_DHASH_DIST = 14;  // Out of 128 bits (~89%+ structural similarity)
constexpr float MAX_ASPECT_RATIO_DIFF = 1.25f;

float aspectOf(const SimilarCandidate& c) {
    if (c.width <= 0 || c.height <= 0) return 1.0f;
    return static_cast<float>(c.width) / static_cast<float>(c.height);
}

bool directlySimilar(const SimilarCandidate& a, const SimilarCandidate& b) {
    if (!a.hash.valid || !b.hash.valid) return false;
    const float aspectA = aspectOf(a);
    const float aspectB = aspectOf(b);
    if (std::max(aspectA, aspectB) / std::max(0.01f, std::min(aspectA, aspectB)) > MAX_ASPECT_RATIO_DIFF) {
        return false;
    }
    return perceptualHashDistance(a.hash, b.hash) <= MAX_DHASH_DIST;
}

// Highest pixel count, then largest file, then oldest. Index last, so results never depend on chance.
bool isBetterCopy(const std::vector<SimilarCandidate>& all, const size_t a, const size_t b) {
    const auto pixels = [&](const size_t i) {
        return static_cast<uint64_t>(std::max(0, all[i].width)) * static_cast<uint64_t>(std::max(0, all[i].height));
    };
    if (pixels(a) != pixels(b)) return pixels(a) > pixels(b);
    if (all[a].fileSize != all[b].fileSize) return all[a].fileSize > all[b].fileSize;
    if (all[a].lastWriteTime != all[b].lastWriteTime) return all[a].lastWriteTime < all[b].lastWriteTime;
    return a < b;
}

}  // namespace

std::vector<SimilarGroup> groupSimilarImages(const std::vector<SimilarCandidate>& candidates) {
    const size_t n = candidates.size();
    std::vector<size_t> parent(n);
    std::iota(parent.begin(), parent.end(), size_t{0});
    const auto findRoot = [&](size_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };

    for (size_t i = 0; i < n; i++) {
        if (!candidates[i].hash.valid) continue;
        for (size_t j = i + 1; j < n; j++) {
            if (directlySimilar(candidates[i], candidates[j])) {
                parent[findRoot(i)] = findRoot(j);
            }
        }
    }

    std::vector<std::vector<size_t>> membersByRoot(n);
    for (size_t i = 0; i < n; i++) {
        if (candidates[i].hash.valid) membersByRoot[findRoot(i)].push_back(i);
    }

    std::vector<SimilarGroup> groups;
    for (std::vector<size_t>& members : membersByRoot) {
        if (members.size() < 2) continue;
        std::sort(members.begin(), members.end(),
                [&](const size_t a, const size_t b) { return isBetterCopy(candidates, a, b); });

        SimilarGroup group;
        std::vector<size_t> kept;
        for (const size_t idx : members) {
            const auto match = std::find_if(kept.begin(), kept.end(),
                    [&](const size_t k) { return directlySimilar(candidates[k], candidates[idx]); });
            if (match == kept.end()) {
                kept.push_back(idx);
            } else {
                group.redundant.push_back({idx, *match});
            }
        }
        group.members = std::move(members);
        groups.push_back(std::move(group));
    }
    return groups;
}
