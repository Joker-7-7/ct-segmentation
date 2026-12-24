#pragma once
#include "SegmentationMask.hpp"

#include <vtkPolyData.h>
#include <vtkSmartPointer.h>
#include <array>
#include <map>
#include <set>

// Stateless geometry construction; never attaches actors to a renderer.
class LabelMeshBuilder
{
public:
    using Tile = std::array<int, 3>;
    static constexpr Tile Whole{ -1, -1, -1 };
    struct Update
    {
        std::map<Tile, vtkSmartPointer<vtkPolyData>> pieces;
        // Empty for a complete replacement. A local replacement may contain no triangles.
        SegmentationMask::Bounds replacedTiles;
        bool Replaces(const Tile& tile) const;
    };
    using Meshes = std::map<unsigned short, Update>;
    enum class Layout
    {
        Display,
        SingleMesh
    };
    static Meshes Build(
        const SegmentationMask& storage,
        const std::set<unsigned short>& requested,
        const std::set<unsigned short>& teeth = {},
        bool pulp = false,
        const std::set<unsigned short>& tiledLabels = {},
        Layout layout = Layout::Display
    );
};
