#include "SegmentationHistory.hpp"
#include "ManualSegmentationManager.hpp"

#include <algorithm>
#include <iterator>
#include <new>

namespace
{
    std::size_t LabelBytes(const std::vector<LabelMetaData>& labels)
    {
        std::size_t bytes = labels.capacity() * sizeof(LabelMetaData);
        for (const auto& label : labels)
        {
            bytes += std::max(label.name.size(), label.name.capacity()) * sizeof(QChar);
        }
        return bytes;
    }

    std::size_t CropBytes(const SegmentationMask& crop)
    {
        const auto buffer = crop.mask->GetBuffer();
        const auto count = buffer->GetBufferedRegion().GetNumberOfPixels();
        std::size_t bytes = sizeof(SegmentationMask) + count * sizeof(SegmentationMask::RLLine);
        for (std::size_t i = 0; i < count; ++i)
        {
            bytes += buffer->GetBufferPointer()[i].capacity() * sizeof(SegmentationMask::RLSegment);
        }
        return bytes;
    }
}

SegmentationHistory::SegmentationHistory(ManualSegmentationManager& owner, std::size_t byteLimit) :
    owner_(owner),
    limit_(byteLimit)
{
}

void SegmentationHistory::Reset()
{
    stroke_.reset();
    undo_.clear();
    redo_.clear();
    bytes_ = 0;
    current_ = ++sequence_;
}

SegmentationHistory::State SegmentationHistory::GetState() const
{
    return { current_, !undo_.empty(), !redo_.empty() };
}

void SegmentationHistory::BeginStroke()
{
    EndStroke();
    stroke_.emplace(limit_);
    const auto active = owner_.metadata.activeLabel;
    stroke_->layer = owner_.pulpLayers.count(active) ? active : 0;
}

SegmentationMask::Changes* SegmentationHistory::StrokeChanges()
{
    return stroke_ ? &stroke_->changes : nullptr;
}

void SegmentationHistory::EndStroke()
{
    if (!stroke_ || (stroke_->changes.rows.empty() && !stroke_->changes.discarded))
    {
        stroke_.reset();
        return;
    }
    auto& storage = stroke_->layer ? owner_.pulpLayers.at(stroke_->layer) : owner_.storage;
    storage.mask->Modified();
    Commit(std::move(*stroke_));
    stroke_.reset();
    owner_.maskChanged();
}

void SegmentationHistory::EditLabels(std::vector<LabelMetaData> labels, unsigned short removed)
{
    EndStroke();
    auto& metadata = owner_.metadata;
    Entry edit(limit_);
    edit.selectionBefore = edit.selectionAfter = metadata.activeLabel;
    edit.bytes += std::max(LabelBytes(metadata.labels), LabelBytes(labels));
    if (removed)
    {
        edit.removed = removed;
        edit.crop = owner_.RemoveLabel(removed, &edit.changes);
        if (!edit.crop.empty())
        {
            edit.bytes += CropBytes(edit.crop.mapped());
        }
        if (removed == metadata.activeLabel)
        {
            edit.selectionAfter = labels.empty() ? 0 : labels.front().label;
        }
    }
    else if (labels.size() > metadata.labels.size())
    {
        // LabelListModel appends one item, then selects it.
        edit.added = edit.selectionAfter = labels.back().label;
    }
    edit.labels.emplace(std::move(metadata.labels));
    metadata.labels = std::move(labels);
    metadata.activeLabel = edit.selectionAfter;
    Commit(std::move(edit));
}

void SegmentationHistory::Commit(Entry&& edit)
{
    // Reserve the larger side of each swap so replay never needs to evict a redo step.
    edit.bytes += edit.changes.bytes;
    if (!edit.changes.rows.empty())
    {
        auto& storage = edit.layer ? owner_.pulpLayers.at(edit.layer) : owner_.storage;
        const auto buffer = storage.mask->GetBuffer();
        for (const auto& [index, original] : edit.changes.rows)
        {
            const auto& line = buffer->GetPixel({ { index.first, index.second } });
            edit.bytes += (std::max(line.capacity(), original.capacity()) - original.size()) *
                          sizeof(SegmentationMask::RLSegment);
        }
    }
    if (edit.changes.discarded || edit.bytes > limit_)
    {
        // Skipping an edit would leave older row snapshots unsafe to apply.
        Reset();
        return;
    }
    for (const auto& step : redo_)
    {
        bytes_ -= step.bytes;
    }
    redo_.clear();
    while (bytes_ > limit_ - edit.bytes)
    {
        bytes_ -= undo_.front().bytes;
        undo_.pop_front();
    }
    edit.id = current_;
    try
    {
        undo_.push_back(std::move(edit));
    }
    catch (const std::bad_alloc&)
    {
        Reset();
        return;
    }
    bytes_ += undo_.back().bytes;
    current_ = ++sequence_;
}

bool SegmentationHistory::Undo(std::optional<LabelMetadataStore>& published)
{
    return Replay(true, published);
}

bool SegmentationHistory::Redo(std::optional<LabelMetadataStore>& published)
{
    return Replay(false, published);
}

bool SegmentationHistory::Replay(bool undo, std::optional<LabelMetadataStore>& published)
{
    EndStroke();
    auto& from = undo ? undo_ : redo_;
    auto& to = undo ? redo_ : undo_;
    published.reset();
    if (from.empty())
    {
        return false;
    }
    auto& edit = from.back();
    auto& storage = edit.layer ? owner_.pulpLayers.at(edit.layer) : owner_.storage;
    auto& metadata = owner_.metadata;
    auto dirty = edit.changes.labels;
    if (edit.labels)
    {
        auto selection = metadata.activeLabel;
        if (edit.added || edit.removed)
        {
            selection = undo ? edit.selectionBefore : edit.selectionAfter;
        }
        // Prepare the GUI copy before changing the live volume or advancing the cursor.
        published = LabelMetadataStore{ *edit.labels, selection };
        metadata.labels.swap(*edit.labels);
        metadata.activeLabel = selection;
        const auto removed = undo ? edit.added : edit.removed;
        if (removed)
        {
            edit.crop = owner_.pulpLayers.extract(removed);
            owner_.scene.RemoveLabel(removed);
            storage.dirtyLabels.erase(removed);
            dirty.erase(removed);
        }
        else if (!edit.crop.empty())
        {
            owner_.pulpLayers.insert(std::move(edit.crop));
        }
    }
    if (!edit.changes.rows.empty())
    {
        const auto buffer = storage.mask->GetBuffer();
        for (auto& [index, line] : edit.changes.rows)
        {
            buffer->GetPixel({ { index.first, index.second } }).swap(line);
        }
        storage.dirtyLabels.merge(dirty);
        storage.dirtyBounds.Include(edit.changes.bounds);
        storage.mask->Modified();
    }
    std::swap(current_, edit.id);
    to.splice(to.end(), from, std::prev(from.end()));
    return true;
}
