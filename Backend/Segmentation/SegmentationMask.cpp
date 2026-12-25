#include "SegmentationMask.hpp"

#include <itkImageRegionConstIterator.h>
#include <itkImageRegionIterator.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>

namespace
{
    void AppendRun(SegmentationMask::RLLine& line, SegmentationMask::RLSegment run)
    {
        if (!line.empty() && line.back().second == run.second)
        {
            line.back().first += run.first;
        }
        else
        {
            line.push_back(run);
        }
    }
}

void SegmentationMask::Bounds::Include(const Bounds& other)
{
    if (other.Empty())
    {
        return;
    }
    if (Empty())
    {
        *this = other;
        return;
    }
    for (int axis = 0; axis < 3; ++axis)
    {
        low[axis] = std::min(low[axis], other.low[axis]);
        high[axis] = std::max(high[axis], other.high[axis]);
    }
}

void SegmentationMask::CreateEmptyMask(VTK2ITKFilterType::Pointer reader)
{
    dirtyLabels.clear();
    dirtyBounds = {};
    maskReader = reader;
    ImageType3D::RegionType region = reader->GetOutput()->GetLargestPossibleRegion();

    mask = SegmentationMask::RLE3Type::New();
    mask->SetLargestPossibleRegion(region);
    mask->SetBufferedRegion(region); // buffered region must cover full X-lines
    mask->Allocate(true);            // fill with default PixelType() == 0
    mask->SetOnTheFlyCleanup(true);  // merge adjacent runs with the same value
    mask->SetSpacing(reader->GetOutput()->GetSpacing());
    mask->SetOrigin(reader->GetOutput()->GetOrigin());
    mask->SetDirection(reader->GetOutput()->GetDirection());
}

void SegmentationMask::Changes::Discard()
{
    rows.clear();
    labels.clear();
    discarded = true;
}

void SegmentationMask::Changes::Touch(unsigned short label)
{
    if (!discarded && label)
    {
        try
        {
            if (labels.insert(label).second)
            {
                bytes += sizeof(label) + 4 * sizeof(void*);
            }
        }
        catch (const std::bad_alloc&)
        {
            Discard();
        }
    }
}

void SegmentationMask::Changes::Record(int y, int z, const RLLine& line)
{
    if (discarded)
    {
        return;
    }
    try
    {
        if (rows.try_emplace({ y, z }, line).second)
        {
            // Include estimated tree node overhead in the retained payload budget.
            bytes += sizeof(decltype(rows)::value_type) + 4 * sizeof(void*) +
                     line.size() * sizeof(RLSegment);
            if (bytes > limit)
            {
                Discard();
            }
        }
    }
    catch (const std::bad_alloc&)
    {
        Discard();
    }
}

void SegmentationMask::RemoveLabel(unsigned short label, Changes* changes)
{
    if (mask)
    {
        auto buffer = mask->GetBuffer();
        itk::ImageRegionIterator<Buffer2D> it(buffer, buffer->GetBufferedRegion());
        for (it.GoToBegin(); it.IsAtEnd() == false; ++it)
        {
            auto& line = buffer->GetPixel(it.GetIndex());
            if (std::none_of(line.begin(), line.end(), [label](const auto& run) {
                    return run.second == label;
                }))
            {
                continue;
            }
            if (changes)
            {
                changes->Record(it.GetIndex()[0], it.GetIndex()[1], line);
                changes->Touch(label);
            }
            std::size_t count = 0;
            for (auto run : line)
            {
                if (run.second == label)
                {
                    run.second = 0;
                }
                if (count && line[count - 1].second == run.second)
                {
                    line[count - 1].first += run.first;
                }
                else
                {
                    line[count++] = run;
                }
            }
            line.resize(count);
        }
        mask->Modified();
    }
    dirtyLabels.erase(label);
}

std::optional<SegmentationMask::RLE3Type::IndexType> SegmentationMask::FindLabelCenter(
    unsigned short label
) const
{
    if (!mask || !label)
    {
        return std::nullopt;
    }

    using Index = RLE3Type::IndexType;
    const auto buffer = mask->GetBuffer();
    const auto startX = mask->GetBufferedRegion().GetIndex()[0];
    const auto visitRuns = [&](const auto& visit) {
        itk::ImageRegionConstIterator<Buffer2D> row(buffer, buffer->GetBufferedRegion());
        for (row.GoToBegin(); !row.IsAtEnd(); ++row)
        {
            auto x = startX;
            for (const auto& [length, id] : row.Value())
            {
                if (id == label && length)
                {
                    const auto yz = row.GetIndex();
                    visit(Index{ { x, yz[0], yz[1] } }, length);
                }
                x += length;
            }
        }
    };

    std::array<double, 3> center{};
    double count = 0;
    visitRuns([&](const Index& start, double length) {
        center[0] += (start[0] + (length - 1) / 2) * length;
        center[1] += start[1] * length;
        center[2] += start[2] * length;
        count += length;
    });
    if (count == 0)
    {
        return std::nullopt;
    }
    for (auto& coordinate : center)
    {
        coordinate /= count;
    }

    // The centroid can fall between roots. Test the nearest voxel of each X run.
    const auto x = static_cast<RLE3Type::IndexValueType>(std::round(center[0]));
    const auto& spacing = mask->GetSpacing();
    double best = std::numeric_limits<double>::infinity();
    std::optional<Index> result;
    visitRuns([&](Index candidate, unsigned short length) {
        candidate[0] = std::clamp(x, candidate[0], candidate[0] + length - 1);
        double distanceSquared = 0;
        for (int axis = 0; axis < 3; ++axis)
        {
            const double delta = (candidate[axis] - center[axis]) * spacing[axis];
            distanceSquared += delta * delta;
        }
        if (distanceSquared < best)
        {
            best = distanceSquared;
            result = candidate;
        }
    });
    return result;
}

bool SegmentationMask::IsPixelSet(int x, int y, int z, unsigned short expectedValue)
{
    using BufferType = typename RLE3Type::BufferType;
    using BufferIndexType = typename BufferType::IndexType;
    using RLLine = typename RLE3Type::InternalPixelType;
    using IndexValueType = typename RLE3Type::IndexValueType;

    // Check bounds against the largest region.
    typename SegmentationMask::RLE3Type::RegionType region = mask->GetLargestPossibleRegion();
    typename SegmentationMask::RLE3Type::IndexType idx3;
    idx3[0] = x;
    idx3[1] = y;
    idx3[2] = z;
    if (region.IsInside(idx3) == false)
    {
        return false;
    }
    // Form the buffer index for (y, z).
    BufferIndexType bidx;
    bidx[0] = y;
    bidx[1] = z;

    auto buffer = mask->GetBuffer();
    if (buffer == nullptr)
    {
        return false;
    }
    RLLine& line = buffer->GetPixel(bidx); // RLE line along X

    // Accumulate run lengths until reaching x.
    IndexValueType X = region.GetIndex()[0];
    for (const auto& seg : line)
    {
        IndexValueType count = static_cast<IndexValueType>(seg.first);
        if (x >= static_cast<int>(X) && x < static_cast<int>(X + count))
        {
            // x falls inside this run.
            return seg.second == expectedValue;
        }
        X += count;
    }

    return false;
}

bool SegmentationMask::IsSegmentSet(int x1, int x2, int y, int z, unsigned short expectedValue)
{
    using BufferType = typename SegmentationMask::RLE3Type::BufferType;
    using BufferIndexType = typename BufferType::IndexType;
    using RLLine = typename SegmentationMask::RLE3Type::InternalPixelType;
    using IndexValueType = typename SegmentationMask::RLE3Type::IndexValueType;

    // Check 3D bounds.
    typename SegmentationMask::RLE3Type::RegionType region = mask->GetLargestPossibleRegion();
    typename SegmentationMask::RLE3Type::IndexType idx3;
    idx3[0] = x1;
    idx3[1] = y;
    idx3[2] = z;
    if (region.IsInside(idx3) == false)
    {
        return false;
    }
    idx3[0] = x2;
    if (region.IsInside(idx3) == false)
    {
        return false;
    }
    BufferIndexType bidx;
    bidx[0] = y;
    bidx[1] = z;

    auto buffer = mask->GetBuffer();
    if (buffer == nullptr)
    {
        return false;
    }
    RLLine& line = buffer->GetPixel(bidx);

    IndexValueType X = region.GetIndex()[0];
    for (const auto& seg : line)
    {
        IndexValueType count = static_cast<IndexValueType>(seg.first);
        IndexValueType segStart = X;
        IndexValueType segEnd = X + count - 1;

        if (segEnd < x1)
        {
            X += count;
            continue;
        }
        if (segStart > x2)
        {
            break;
        }
        // Run intersection with [x1..x2].
        IndexValueType interL = std::max<IndexValueType>(segStart, x1);
        IndexValueType interR = std::min<IndexValueType>(segEnd, x2);

        // A different value in the intersection means the interval is not fully set.
        if (seg.second != expectedValue)
        {
            return false;
        }
        X += count;
    }

    // All intersecting runs match expectedValue (or there were none).
    return true;
}

bool SegmentationMask::PaintSegment(
    int y, int z, int x1, int x2, unsigned short value, Changes* changes
)
{
    if (mask == nullptr)
    {
        return false;
    }
    const auto region = mask->GetLargestPossibleRegion();
    const auto start = region.GetIndex();
    const auto size = region.GetSize();
    if (y < start[1] || y >= start[1] + static_cast<int>(size[1]) || z < start[2] ||
        z >= start[2] + static_cast<int>(size[2]))
    {
        return false;
    }
    x1 = std::max(x1, static_cast<int>(start[0]));
    x2 = std::min(x2, static_cast<int>(start[0] + size[0] - 1));
    if (x2 < x1)
    {
        return false;
    }
    auto& line = mask->GetBuffer()->GetPixel({ { y, z } });

    // Locate the half-open run range intersecting the inclusive voxel span [x1, x2].
    std::size_t first = 0;
    std::int64_t position = start[0];
    while (first < line.size() && position + line[first].first <= x1)
    {
        position += line[first].first;
        ++first;
    }
    if (first == line.size())
    {
        return false;
    }

    const auto left = x1 - position;
    std::size_t end = first;
    bool changed = false;
    std::set<unsigned short> pending;
    const auto markDirty = [&](unsigned short label) {
        if (changes)
        {
            changes->Touch(label);
        }
        if (label != 0 && dirtyLabels.count(label) == 0)
        {
            pending.insert(label);
        }
    };
    while (end < line.size() && position <= x2)
    {
        const auto& run = line[end];
        if (run.second != value)
        {
            changed = true;
            markDirty(run.second);
        }
        position += run.first;
        ++end;
    }
    if (!changed)
    {
        return false;
    }
    markDirty(value);

    // Include the neighboring runs so equal labels coalesce across both boundaries.
    const auto right = position - x2 - 1;
    RLLine replacement;
    replacement.reserve(5);
    if (first > 0)
    {
        AppendRun(replacement, line[first - 1]);
    }
    if (left > 0)
    {
        AppendRun(replacement, { static_cast<unsigned short>(left), line[first].second });
    }
    AppendRun(replacement, { static_cast<unsigned short>(x2 - x1 + 1), value });
    if (right > 0)
    {
        AppendRun(replacement, { static_cast<unsigned short>(right), line[end - 1].second });
    }
    if (end < line.size())
    {
        AppendRun(replacement, line[end]);
        ++end;
    }
    if (first > 0)
    {
        --first;
    }

    // Allocate before invalidating iterators. The remaining operations transfer existing nodes
    // and move pairs of unsigned shorts within the reserved row.
    line.reserve(line.size() - (end - first) + replacement.size());
    const Bounds span{ { x1, y, z }, { x2, y, z } };
    dirtyBounds.Include(span);
    if (changes)
    {
        changes->Record(y, z, line);
        changes->bounds.Include(span);
    }
    const auto insertAt = line.erase(line.begin() + first, line.begin() + end);
    line.insert(insertAt, replacement.begin(), replacement.end());
    dirtyLabels.merge(pending);
    return true;
}

std::vector<std::pair<int, int>> SegmentationMask::FindUncoveredIntervalsInLine(
    int x1, int x2, int y, int z, unsigned short expectedValue
)
{
    using BufferType = typename SegmentationMask::RLE3Type::BufferType;
    using BufferIndexType = typename BufferType::IndexType;
    using RLLine = typename SegmentationMask::RLE3Type::InternalPixelType;
    using IndexValueType = typename SegmentationMask::RLE3Type::IndexValueType;

    std::vector<std::pair<int, int>> intervals;
    if (x2 < x1)
    {
        return {};
    }

    typename SegmentationMask::RLE3Type::RegionType region = mask->GetLargestPossibleRegion();
    typename SegmentationMask::RLE3Type::IndexType idx3;
    idx3[0] = x1;
    idx3[1] = y;
    idx3[2] = z;
    if (region.IsInside(idx3) == false)
    {
        return {};
    }
    idx3[0] = x2;
    if (region.IsInside(idx3) == false)
    {
        return {};
    }

    BufferIndexType bidx;
    bidx[0] = y;
    bidx[1] = z;

    auto buffer = mask->GetBuffer();
    if (buffer == nullptr)
    {
        return {};
    }

    RLLine& line = buffer->GetPixel(bidx);

    int cur = x1;
    IndexValueType X = region.GetIndex()[0];
    for (const auto& seg : line)
    {
        IndexValueType count = static_cast<IndexValueType>(seg.first);
        int segStart = static_cast<int>(X);
        int segEnd = static_cast<int>(X + count - 1);

        if (segEnd < x1)
        {
            X += count;
            continue;
        }

        // Stop when the run starts beyond the requested range.
        if (segStart > x2)
        {
            break;
        }

        // Run intersection with [x1..x2].
        int interL = std::max(segStart, x1);
        int interR = std::min(segEnd, x2);

        // A gap before the intersection is not covered by earlier runs.
        if (cur < interL)
        {
            // A valid RLE line has no gaps; report one as uncovered if present.
            intervals.emplace_back(cur, interL - 1);
        }

        // An intersection with a different value is uncovered.
        if (seg.second != expectedValue)
        {
            intervals.emplace_back(interL, interR);
        }

        // Advance cur past the intersection.
        cur = interR + 1;

        X += count;
        if (cur > x2)
        {
            break;
        }
    }

    // Handle the tail after the last run within [x1..x2].
    if (cur <= x2)
    {
        // Treat a tail not covered by RLE as uncovered.
        intervals.emplace_back(cur, x2);
    }
    return intervals;
}

std::vector<std::pair<int, int>> SegmentationMask::FindIntervalsWithValue(
    int x1, int x2, int y, int z, unsigned short targetValue
)
{
    std::vector<std::pair<int, int>> intervals;

    if (x2 < x1)
    {
        return {};
    }

    typename SegmentationMask::RLE3Type::RegionType region = mask->GetLargestPossibleRegion();
    typename SegmentationMask::RLE3Type::IndexType idx3;
    idx3[0] = x1;
    idx3[1] = y;
    idx3[2] = z;
    if (region.IsInside(idx3) == false)
    {
        return {};
    }
    idx3[0] = x2;
    if (region.IsInside(idx3) == false)
    {
        return {};
    }

    using BufferType = SegmentationMask::RLE3Type::BufferType;
    BufferType::IndexType bidx;
    bidx[0] = y;
    bidx[1] = z;

    auto buffer = mask->GetBuffer();
    if (buffer == nullptr)
    {
        return {};
    }

    auto& line = buffer->GetPixel(bidx);

    int X = static_cast<int>(region.GetIndex()[0]);
    for (auto& seg : line)
    {
        int segStart = X;
        int segEnd = X + seg.first - 1;

        if (segEnd < x1)
        {
            X += seg.first;
            continue;
        }
        if (segStart > x2)
        {
            break;
        }

        if (seg.second == targetValue)
        {
            int a = std::max(segStart, x1);
            int b = std::min(segEnd, x2);
            intervals.emplace_back(a, b);
        }

        X += seg.first;
    }
    return intervals;
}
