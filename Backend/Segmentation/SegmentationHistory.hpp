#pragma once

#include "LabelMetadataStore.hpp"
#include "SegmentationMask.hpp"

#include <list>
#include <optional>

class ManualSegmentationManager;

// Render thread only. Entries store the side of each change that is not currently displayed.
class SegmentationHistory
{
public:
    struct State
    {
        std::uint64_t id = 0;
        bool canUndo = false;
        bool canRedo = false;
    };

    explicit SegmentationHistory(ManualSegmentationManager& owner, std::size_t byteLimit);
    SegmentationHistory(const SegmentationHistory&) = delete;
    SegmentationHistory& operator=(const SegmentationHistory&) = delete;
    void Reset();
    State GetState() const;

    void BeginStroke();
    SegmentationMask::Changes* StrokeChanges();
    void EndStroke();
    void EditLabels(std::vector<LabelMetaData> labels, unsigned short removed);
    bool Undo(std::optional<LabelMetadataStore>& published);
    bool Redo(std::optional<LabelMetadataStore>& published);

private:
    struct Entry
    {
        explicit Entry(std::size_t limit) :
            changes(limit)
        {
        }

        SegmentationMask::Changes changes;
        unsigned short layer = 0;
        std::optional<std::vector<LabelMetaData>> labels;
        unsigned short added = 0;
        unsigned short removed = 0;
        unsigned short selectionBefore = 0;
        unsigned short selectionAfter = 0;
        std::map<unsigned short, SegmentationMask>::node_type crop;
        std::uint64_t id = 0;
        std::size_t bytes = sizeof(Entry) + 2 * sizeof(void*);
    };

    void Commit(Entry&& entry);
    bool Replay(bool undo, std::optional<LabelMetadataStore>& published);

    ManualSegmentationManager& owner_;
    const std::size_t limit_;
    std::size_t bytes_ = 0;
    std::uint64_t current_ = 0;
    std::uint64_t sequence_ = 0;
    std::optional<Entry> stroke_;
    std::list<Entry> undo_;
    std::list<Entry> redo_;
};
