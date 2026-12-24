#include "LabelMeshBuilder.hpp"

#include <vtkImageData.h>
#include <vtkImageTransform.h>
#include <vtkMatrix3x3.h>
#include <vtkReverseSense.h>
#include <vtkCellArray.h>
#include <vtkFloatArray.h>
#include <vtkNew.h>
#include <vtkPointData.h>
#include <vtkPoints.h>
#include <vtkImageGaussianSmooth.h>
#include <vtkDiscreteFlyingEdges3D.h>
#include <vtkFlyingEdges3D.h>
#include <vtkPolyData.h>
#include <vtkPolyDataNormals.h>
#include <vtkWindowedSincPolyDataFilter.h>
#include <itkImageRegionConstIterator.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace
{
    using Bounds = SegmentationMask::Bounds;
    using Tile = LabelMeshBuilder::Tile;
    using Update = LabelMeshBuilder::Update;
    constexpr int TileWidth = 48;
    constexpr int Padding = 4;
    constexpr int Iterations = 10;
    // Gaussian support, contour cell, one ring per smoothing pass and the normal stencil.
    constexpr int Halo = Padding + Iterations + 2;

    bool LargeSurface(const Bounds& box)
    {
        double voxels = 1;
        for (int axis = 0; axis < 3; ++axis)
        {
            voxels *= box.high[axis] - box.low[axis] + 1;
        }
        return voxels >= 128 * 128 * 128;
    }

    // Expand once to find all affected output tiles, then again for their input samples.
    Bounds LocalBox(const Bounds& edit, const Bounds& volume, Bounds& tiles)
    {
        Bounds box;
        for (int axis = 0; axis < 3; ++axis)
        {
            const int origin = volume.low[axis] - Padding;
            tiles.low[axis] = std::max(0, edit.low[axis] - Halo - origin) / TileWidth;
            tiles.high[axis] = (edit.high[axis] + Halo - origin) / TileWidth;
            box.low[axis] = std::max(volume.low[axis], origin + tiles.low[axis] * TileWidth - Halo);
            box.high[axis] =
                std::min(volume.high[axis], origin + (tiles.high[axis] + 1) * TileWidth + Halo);
        }
        return box;
    }

    void SetGeometry(vtkImageData& image, const SegmentationMask::RLE3Type& mask)
    {
        double matrix[9];
        const auto direction = mask.GetDirection();
        for (int r = 0; r < 3; ++r)
        {
            for (int c = 0; c < 3; ++c)
            {
                matrix[r * 3 + c] = direction[r][c];
            }
        }
        image.SetSpacing(mask.GetSpacing().GetDataPointer());
        image.SetOrigin(mask.GetOrigin().GetDataPointer());
        image.SetDirectionMatrix(matrix);
    }

    // Assign each original contour triangle to exactly one tile before smoothing moves its
    // vertices. The padded region contributes to filtering but never adds duplicate triangles.
    void SplitSurface(vtkPolyData& contour, vtkPolyData& mesh, const Bounds& volume, Update& update)
    {
        std::map<Tile, std::vector<vtkIdType>> groups;
        auto* cells = contour.GetPolys();
        vtkIdType count;
        const vtkIdType* ids;
        for (vtkIdType cell = 0; cell < cells->GetNumberOfCells(); ++cell)
        {
            cells->GetCellAtId(cell, count, ids);
            if (count != 3)
            {
                throw std::runtime_error("Expected a triangle in the label contour.");
            }
            double points[3][3];
            for (int vertex = 0; vertex < 3; ++vertex)
            {
                contour.GetPoint(ids[vertex], points[vertex]);
            }
            Tile tile;
            for (int axis = 0; axis < 3; ++axis)
            {
                const double center = (points[0][axis] + points[1][axis] + points[2][axis]) / 3;
                tile[axis] =
                    static_cast<int>(std::floor((center - volume.low[axis] + Padding) / TileWidth));
            }
            if (update.Replaces(tile))
            {
                groups[tile].push_back(cell);
            }
        }
        // Keep only referenced points in each actor. Reuse the index table across pieces.
        std::vector<vtkIdType> local(mesh.GetNumberOfPoints(), -1);
        auto* sourceNormals = mesh.GetPointData()->GetNormals();
        for (const auto& [tile, triangles] : groups)
        {
            vtkNew<vtkPoints> points;
            vtkNew<vtkFloatArray> normals;
            normals->SetNumberOfComponents(3);
            vtkNew<vtkCellArray> polys;
            polys->AllocateEstimate(triangles.size(), 3);
            for (const auto cell : triangles)
            {
                cells->GetCellAtId(cell, count, ids);
                vtkIdType triangle[3];
                for (int vertex = 0; vertex < 3; ++vertex)
                {
                    const auto id = ids[vertex];
                    if (local[id] < 0)
                    {
                        local[id] = points->InsertNextPoint(mesh.GetPoint(id));
                        normals->InsertNextTuple(sourceNormals->GetTuple(id));
                    }
                    triangle[vertex] = local[id];
                }
                polys->InsertNextCell(3, triangle);
            }
            for (const auto cell : triangles)
            {
                cells->GetCellAtId(cell, count, ids);
                local[ids[0]] = local[ids[1]] = local[ids[2]] = -1;
            }
            auto piece = vtkSmartPointer<vtkPolyData>::New();
            piece->SetPoints(points);
            piece->SetPolys(polys);
            piece->GetPointData()->SetNormals(normals);
            piece->Squeeze();
            update.pieces.emplace(tile, std::move(piece));
        }
    }
}

bool LabelMeshBuilder::Update::Replaces(const Tile& tile) const
{
    if (replacedTiles.Empty())
    {
        return true;
    }
    for (int axis = 0; axis < 3; ++axis)
    {
        if (tile[axis] < replacedTiles.low[axis] || tile[axis] > replacedTiles.high[axis])
        {
            return false;
        }
    }
    return true;
}

LabelMeshBuilder::Meshes LabelMeshBuilder::Build(
    const SegmentationMask& storage,
    const std::set<unsigned short>& requested,
    const std::set<unsigned short>& teeth,
    bool pulp,
    const std::set<unsigned short>& tiledLabels,
    Layout layout
)
{
    const auto& mask = storage.mask;
    if (mask == nullptr || requested.empty())
    {
        return {};
    }
    using Buffer2D = SegmentationMask::Buffer2D;
    const auto region = mask->GetLargestPossibleRegion();
    const auto start = region.GetIndex();
    const auto size = region.GetSize();
    Bounds volume;
    for (int axis = 0; axis < 3; ++axis)
    {
        volume.low[axis] = start[axis];
        volume.high[axis] = start[axis] + static_cast<int>(size[axis]) - 1;
    }
    Meshes rebuilt;
    std::map<unsigned short, Bounds> bounds;
    auto full = requested;
    if (layout == Layout::Display && !pulp && !storage.dirtyBounds.Empty())
    {
        for (const auto id : tiledLabels)
        {
            if (full.erase(id))
            {
                bounds[id] = LocalBox(storage.dirtyBounds, volume, rebuilt[id].replacedTiles);
            }
        }
    }
    auto buffer = mask->GetBuffer();
    itk::ImageRegionConstIterator<Buffer2D> it(buffer, buffer->GetBufferedRegion());
    for (it.GoToBegin(); !full.empty() && !it.IsAtEnd(); ++it)
    {
        const auto index = it.GetIndex();
        int x = static_cast<int>(start[0]);
        for (const auto& run : it.Value())
        {
            if (run.second != 0 && full.count(run.second))
            {
                auto [pos, inserted] = bounds.try_emplace(run.second);
                if (inserted)
                {
                    pos->second = { { x, static_cast<int>(index[0]), static_cast<int>(index[1]) },
                                    { x + run.first - 1,
                                      static_cast<int>(index[0]),
                                      static_cast<int>(index[1]) } };
                }
                else
                {
                    pos->second.low[0] = std::min(pos->second.low[0], x);
                    pos->second.high[0] = std::max(pos->second.high[0], x + run.first - 1);
                    pos->second.low[1] = std::min(pos->second.low[1], static_cast<int>(index[0]));
                    pos->second.high[1] = std::max(pos->second.high[1], static_cast<int>(index[0]));
                    pos->second.low[2] = std::min(pos->second.low[2], static_cast<int>(index[1]));
                    pos->second.high[2] = std::max(pos->second.high[2], static_cast<int>(index[1]));
                }
            }
            x += run.first;
        }
    }

    for (const auto label : requested)
    {
        const auto found = bounds.find(label);
        if (found == bounds.end())
        {
            continue;
        }
        const auto& box = found->second;
        auto& update = rebuilt[label];
        const bool local = !update.replacedTiles.Empty();
        bool tiled = local || (!pulp && LargeSurface(box));
        int low[3], high[3];
        for (int axis = 0; axis < 3; ++axis)
        {
            // Keep the Gaussian kernel away from the cropped image boundary.
            low[axis] = box.low[axis] - Padding;
            high[axis] = box.high[axis] + Padding;
        }
        auto image = vtkSmartPointer<vtkImageData>::New();
        image->SetExtent(low[0], high[0], low[1], high[1], low[2], high[2]);
        if (!tiled)
        {
            SetGeometry(*image, *mask);
        }
        image->AllocateScalars(VTK_FLOAT, 1);
        for (int z = low[2]; z <= high[2]; ++z)
        {
            for (int y = low[1]; y <= high[1]; ++y)
            {
                auto* pixels = static_cast<float*>(image->GetScalarPointer(low[0], y, z));
                std::fill_n(pixels, high[0] - low[0] + 1, 0.0f);
                if (y < start[1] || y >= start[1] + static_cast<int>(size[1]) || z < start[2] ||
                    z >= start[2] + static_cast<int>(size[2]))
                {
                    continue;
                }
                Buffer2D::IndexType index = { { y, z } };
                int x = static_cast<int>(start[0]);
                for (const auto& run : buffer->GetPixel(index))
                {
                    if (run.second == label)
                    {
                        const int from = std::max(x, low[0]);
                        const int to = std::min(x + static_cast<int>(run.first), high[0] + 1);
                        if (from < to)
                        {
                            std::fill_n(pixels + (from - low[0]), to - from, 1.0f);
                        }
                    }
                    x += run.first;
                }
            }
        }
        const bool isTooth = teeth.count(label) != 0;
        auto blurred = vtkSmartPointer<vtkImageGaussianSmooth>::New();
        blurred->SetInputData(image);
        // Keep a one-voxel gap below the 0.5 isovalue between parallel tooth surfaces.
        blurred->SetStandardDeviation(isTooth ? 0.55 : 1.4);
        blurred->SetRadiusFactor(2.0);

        auto contour = vtkSmartPointer<vtkFlyingEdges3D>::New();
        if (pulp)
        {
            // A Gaussian can erase thin canal branches even if the chamber survives.
            contour->SetInputData(image);
        }
        else
        {
            contour->SetInputConnection(blurred->GetOutputPort());
        }
        contour->SetValue(0, 0.5);
        contour->ComputeScalarsOff();
        contour->ComputeGradientsOff();
        contour->ComputeNormalsOff();
        contour->Update();
        vtkSmartPointer<vtkPolyData> surface = contour->GetOutput();
        if (surface->GetNumberOfPoints() == 0)
        {
            if (local)
            {
                // A missing patch can mean the eraser removed the entire local surface.
                continue;
            }
            if (tiled)
            {
                tiled = false;
                SetGeometry(*image, *mask);
            }
            // Very small labels can disappear at the 0.5 contour level.
            auto discrete = vtkSmartPointer<vtkDiscreteFlyingEdges3D>::New();
            discrete->SetInputData(image);
            discrete->SetValue(0, 1);
            discrete->ComputeScalarsOff();
            discrete->ComputeGradientsOff();
            discrete->ComputeNormalsOff();
            discrete->Update();
            surface = discrete->GetOutput();
        }
        auto smooth = vtkSmartPointer<vtkWindowedSincPolyDataFilter>::New();
        smooth->SetInputData(surface);
        smooth->SetNumberOfIterations(Iterations);
        smooth->SetPassBand(isTooth || pulp ? 0.2 : 0.03);
        // Local and full builds must use the same coordinate system, independent of crop bounds.
        smooth->SetNormalizeCoordinates(!tiled);
        smooth->BoundarySmoothingOff();
        smooth->FeatureEdgeSmoothingOff();
        auto normals = vtkSmartPointer<vtkPolyDataNormals>::New();
        normals->SetInputConnection(smooth->GetOutputPort());
        normals->SetConsistency(!tiled);
        normals->SplittingOff();
        // Flying Edges already winds the triangles consistently. An open crop has no inside
        // for the global orientation heuristic.
        normals->SetAutoOrientNormals(!tiled);
        normals->Update();
        auto* mesh = normals->GetOutput();
        if (tiled)
        {
            vtkNew<vtkImageData> geometry;
            SetGeometry(*geometry, *mask);
            vtkImageTransform::TransformPointSet(geometry, mesh);
            if (layout == Layout::Display)
            {
                SplitSurface(*surface, *mesh, volume, update);
                continue;
            }
            // Export the connected mesh before tiling duplicates boundary vertices.
            // vtkImageTransform flips normals with the determinant of a mirrored CT basis.
            if (geometry->GetDirectionMatrix()->Determinant() < 0)
            {
                vtkNew<vtkReverseSense> reverse;
                reverse->SetInputData(mesh);
                reverse->ReverseCellsOn();
                reverse->ReverseNormalsOn();
                reverse->Update();
                update.pieces.emplace(Whole, reverse->GetOutput());
                continue;
            }
        }
        update.pieces.emplace(Whole, mesh);
    }
    return rebuilt;
}
