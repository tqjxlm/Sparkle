#pragma once

#include "renderer/graph/RGTexturePool.h"
#include "rhi/RHIImage.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace sparkle
{
class RHIContext;

// the images behind RenderGraph::History, kept across the graphs of one owner (the renderer). each key has two images
// that swap roles every graph using it: what one graph writes to `current` is the next graph's `previous`. it serves
// one graph at a time and counts every graph it serves, so a key one graph skips holds no history in the next. keys
// no graph used for UnusedGraphsBeforeRelease graphs are released through deferred deletion.
class RGHistoryStore
{
public:
    static constexpr uint64_t UnusedGraphsBeforeRelease = RGTexturePool::UnusedGraphsBeforeRelease;

    explicit RGHistoryStore(RHIContext *rhi) : rhi_(rhi)
    {
    }

    // no key holds history in the next graph: the view starts anew (CameraRenderProxy::IsHistoryInvalid)
    void Invalidate()
    {
        invalidated_graph_ = graph_;
    }

    [[nodiscard]] size_t GetKeyCount() const
    {
        return entries_.size();
    }

private:
    friend class RenderGraph;

    struct Images
    {
        RHIResourceRef<RHIImage> current;
        RHIResourceRef<RHIImage> previous;
        bool valid;
    };

    void BeginGraph();

    // the images of `key` for the graph being served, recreated when `attribute` changed
    [[nodiscard]] Images Acquire(const std::string &key, const RHIImage::Attribute &attribute);

    void EndGraph();

    struct Entry
    {
        std::string key;
        // of both images
        RHIImage::Attribute attribute;
        std::array<RHIResourceRef<RHIImage>, 2> images;
        // the index of the image the last graph using the key wrote
        uint32_t current = 0;
        uint64_t last_graph = 0;
    };

    RHIContext *rhi_;
    std::vector<Entry> entries_;
    uint64_t graph_ = 0;
    // what this graph and earlier ones wrote holds no history
    uint64_t invalidated_graph_ = 0;
    bool serving_ = false;
};
} // namespace sparkle
