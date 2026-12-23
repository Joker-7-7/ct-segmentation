#pragma once
#include "PaintbrushSettings.hpp"
#include "BrushWatershedPipeline.h"
#include "Backend/Segmentation/ManualSegmentationManager.hpp"
#include <vtkImageData.h>
#include <cmath>

namespace Backend::Overlay
{
    // Painting state and algorithms, independent of mouse events and cursor actors.
    class BrushPaintContext
    {
    public:
        void PaintSquare(int x, int y);
        void PaintCircle(int x, int y);
        void PaintSpan2D(int j_proj, int x1_proj, int x2_proj, int xClicked, int yClicked);
        void PaintSpan3D(int jy, int kz, int x1_proj, int x2_proj, int xClicked, int yClicked);
        void PaintCube(int x, int y, int z);
        void PaintSphere(int x, int y, int z);
        bool DrawPixel(int x, int y, int z);
        bool ErasePixel(int x, int y, int z);
        void ReloadPaintedPixels();

    private:
        friend class PaintbrushInteractorStyle;
        void BlendMask(const SegmentationMask::RLE3Type& mask);
        vtkSmartPointer<vtkImageData> imageData_;
        vtkSmartPointer<vtkImageData> copyImageData_ = vtkSmartPointer<vtkImageData>::New();
        int slice_ = 0;
        bool eraseMode = false;
        bool strokeChanged_ = false;
        BrushWatershedPipeline filterPipeline_;
        PaintbrushSettings settings_;
        ManualSegmentationManager::ProjectionType projectionType_ =
            ManualSegmentationManager::ProjectionType::Axial;
        ManualSegmentationManager* segmentationManager_ =
            nullptr; // Owned by the interactor's shared manager.

        // The watershed pipeline halves this window size to get its inclusive half-width.
        static constexpr int WatershedWindowOffset = 5;

        template <typename SpanFunc> void PaintBrush2D(int x, int y, SpanFunc spanFunc);
        template <typename SpanFunc> void PaintBrush3D(int x, int y, int z, SpanFunc spanFunc);
    };
    template <typename SpanFunc>
    void BrushPaintContext::PaintBrush2D(int x, int y, SpanFunc spanFunc)
    {
        const int radius = static_cast<int>(std::lround(settings_.GetRadius()));
        const auto brush = settings_.GetBrushMode();
        if (eraseMode == false && brush == PaintbrushSettings::BrushMode::Adaptive2D)
        {
            filterPipeline_.PrecomputeWatersheds(x, y, slice_, radius + WatershedWindowOffset);
        }

        for (int j = y - radius; j <= y + radius; ++j)
        {
            const auto [x1, x2] = spanFunc(j, x, y, radius);
            if (x1 > x2)
            {
                continue;
            }

            PaintSpan2D(j, x1, x2, x, y);
        }

        imageData_->Modified();
    }

    template <typename SpanFunc>
    void BrushPaintContext::PaintBrush3D(int x, int y, int z, SpanFunc spanFunc)
    {
        const int radius = static_cast<int>(std::lround(settings_.GetRadius()));
        const auto brush = settings_.GetBrushMode();
        if (eraseMode == false && brush == PaintbrushSettings::BrushMode::Adaptive3D)
        {
            filterPipeline_.PrecomputeWatersheds(x, y, z, radius + WatershedWindowOffset);
        }

        for (int z_proj = z - radius; z_proj <= z + radius; ++z_proj)
        {
            for (int j_proj = y - radius; j_proj <= y + radius; ++j_proj)
            {
                const auto [x1, x2] = spanFunc(j_proj, z_proj, x, y, z, radius);
                if (x1 > x2)
                {
                    continue;
                }

                PaintSpan3D(j_proj, z_proj, x1, x2, x, y);
            }
        }

        imageData_->Modified();
    }

}
