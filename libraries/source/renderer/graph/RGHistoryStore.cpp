#include "renderer/graph/RGHistoryStore.h"

#include "RGCheck.h"
#include "rhi/RHI.h"

#include <algorithm>
#include <format>

namespace sparkle
{
void RGHistoryStore::BeginGraph()
{
    RGCheck(!serving_, "a history store serves one graph at a time");
    serving_ = true;
    graph_++;
}

RGHistoryStore::Images RGHistoryStore::Acquire(const std::string &key, const RHIImage::Attribute &attribute)
{
    auto found = std::ranges::find(entries_, key, &Entry::key);
    if (found == entries_.end())
    {
        found = entries_.insert(entries_.end(), Entry{.key = key, .attribute = {}, .images = {}});
    }
    auto &entry = *found;
    RGCheck(entry.last_graph != graph_, "history {} is used twice in one graph", key);

    const bool same_images = entry.attribute == attribute;
    if (!same_images)
    {
        entry.attribute = attribute;
        for (auto index = 0u; index < entry.images.size(); index++)
        {
            entry.images[index] = rhi_->CreateImage(attribute, std::format("{}{}", key, index));
        }
    }

    const bool valid = same_images && entry.last_graph + 1 == graph_ && entry.last_graph > invalidated_graph_;
    entry.current = 1 - entry.current;
    entry.last_graph = graph_;
    return {.current = entry.images[entry.current], .previous = entry.images[1 - entry.current], .valid = valid};
}

void RGHistoryStore::EndGraph()
{
    serving_ = false;
    std::erase_if(entries_,
                  [this](const Entry &entry) { return graph_ - entry.last_graph >= UnusedGraphsBeforeRelease; });
}
} // namespace sparkle
