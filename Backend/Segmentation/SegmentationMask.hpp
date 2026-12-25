#pragma once
#include "Backend/RLEImage/RLEImage.h"
#include <itkVTKImageToImageFilter.h>
#include <array>
#include <map>
#include <optional>
#include <set>
#include <vector>

// Render-thread voxel storage. No actors or UI state.
class SegmentationMask
{
public:
    using RLE3Type = RLEImage<unsigned short, 3>;
    using Buffer2D = typename RLE3Type::BufferType;
    using RLLine = typename RLE3Type::RLLine;
    using RLSegment = typename RLE3Type::RLSegment;
    using ImageType3D = itk::Image<float, 3>;
    using FloatImageType3D = itk::Image<float, 3>;
    using VTK2ITKFilterType = itk::VTKImageToImageFilter<ImageType3D>;

    // Inclusive absolute CT indices. An empty box means there is no local edit to replay.
    struct Bounds
    {
        std::array<int, 3> low{};
        std::array<int, 3> high{ -1, -1, -1 };

        bool Empty() const
        {
            return high[0] < low[0];
        }
        void Include(const Bounds& other);
    };

    // The first write to a CT row captures its original runs for the whole edit.
    struct Changes
    {
        explicit Changes(std::size_t limit) :
            limit(limit)
        {
        }
        void Record(int y, int z, const RLLine& line);
        void Touch(unsigned short label);
        void Discard();

        std::map<std::pair<int, int>, RLLine> rows;
        std::set<unsigned short> labels;
        Bounds bounds;
        std::size_t bytes = 0;
        std::size_t limit;
        bool discarded = false;
    };

    // Absolute CT index of the label voxel closest to its centroid, or none for an empty label.
    [[nodiscard]] std::optional<RLE3Type::IndexType> FindLabelCenter(unsigned short label) const;
    bool IsPixelSet(int x, int y, int z, unsigned short expectedValue);
    bool IsSegmentSet(int x1, int x2, int y, int z, unsigned short expectedValue);
    bool PaintSegment(
        int y, int z, int x1, int x2, unsigned short value, Changes* changes = nullptr
    );
    std::vector<std::pair<int, int>> FindUncoveredIntervalsInLine(
        int x1, int x2, int y, int z, unsigned short expectedValue
    );
    std::vector<std::pair<int, int>> FindIntervalsWithValue(
        int x1, int x2, int y, int z, unsigned short targetValue
    );
    void CreateEmptyMask(VTK2ITKFilterType::Pointer reader);
    void RemoveLabel(unsigned short label, Changes* changes = nullptr);
    RLE3Type::Pointer mask;
    VTK2ITKFilterType::Pointer maskReader;
    std::set<unsigned short> dirtyLabels;
    Bounds dirtyBounds;
};
