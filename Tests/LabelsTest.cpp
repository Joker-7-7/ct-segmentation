#include "UI/Adapters/LabelListModel.hpp"
#include "Backend/Segmentation/ManualSegmentationManager.hpp"
#include "Backend/Segmentation/LabelMeshBuilder.hpp"
#include "Backend/Overlay/BrushWatershedPipeline.h"
#include "Backend/Overlay/PaintbrushInteractorStyle.hpp"
#include <QCoreApplication>
#include <vtkImageData.h>
#include <vtkPointData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPolyDataConnectivityFilter.h>
#include <vtkProperty.h>
#include <vtkShaderProperty.h>
#include <vtkUniforms.h>
#include <array>
#include <iostream>
#include <set>
#include <stdexcept>

void check(bool value, const char* message)
{
    if (value == false)
    {
        throw std::runtime_error(message);
    }
}

void CheckPaintSpans()
{
    using Mask = SegmentationMask::RLE3Type;
    SegmentationMask storage;
    storage.mask = Mask::New();
    storage.mask->SetRegions(Mask::RegionType({ { 5, 6, 7 } }, { { 8, 1, 1 } }));
    storage.mask->Allocate(true);
    auto& line = storage.mask->GetBuffer()->GetPixel({ { 6, 7 } });
    const Mask::RLLine runs{ { 2, 0 }, { 3, 1 }, { 1, 2 }, { 2, 0 } };
    const std::array<unsigned short, 8> original{ 0, 0, 1, 1, 1, 2, 0, 0 };

    // Compare every clipped, empty and in-bounds span against a dense row.
    for (int first = 4; first <= 13; ++first)
    {
        for (int last = 4; last <= 13; ++last)
        {
            for (unsigned short value = 0; value <= 3; ++value)
            {
                line = runs;
                storage.dirtyLabels = { 9 };
                auto expected = original;
                std::set<unsigned short> dirty{ 9 };
                for (int x = 5; x <= 12; ++x)
                {
                    if (first <= x && x <= last && expected[x - 5] != value)
                    {
                        dirty.insert(expected[x - 5]);
                        dirty.insert(value);
                        expected[x - 5] = value;
                    }
                }
                dirty.erase(0);
                const bool changed = storage.PaintSegment(6, 7, first, last, value);
                check(changed == (expected != original), "incorrect span change flag");
                check(storage.dirtyLabels == dirty, "incorrect dirty labels");
                std::size_t offset = 0;
                int previous = -1;
                for (const auto& [count, label] : line)
                {
                    check(count && label != previous, "non-canonical painted row");
                    previous = label;
                    for (int i = 0; i < count; ++i)
                    {
                        check(offset < expected.size() && expected[offset] == label, "wrong voxel");
                        ++offset;
                    }
                }
                check(offset == expected.size(), "incomplete painted row");
            }
        }
    }
}

void CheckWatershedWindows()
{
    using Projection = ManualSegmentationManager::ProjectionType;
    using Region = BrushWatershedPipeline::ImageType3D::RegionType;
    auto volume = vtkSmartPointer<vtkImageData>::New();
    volume->SetDimensions(40, 42, 44);
    volume->AllocateScalars(VTK_FLOAT, 1);
    auto* pixels = static_cast<float*>(volume->GetScalarPointer());
    for (int i = 0; i < 40 * 42 * 44; ++i)
    {
        pixels[i] = static_cast<float>(i % 40);
    }
    auto reader = SegmentationMask::VTK2ITKFilterType::New();
    reader->SetInput(volume);
    reader->Update();

    BrushWatershedPipeline pipeline;
    pipeline.SetReader(reader);
    const auto window = [&](Projection view, int x, int y, int slice, int width) {
        pipeline.projectionType = view;
        pipeline.PrecomputeWatersheds(x, y, slice, width);
        return pipeline.GetFilter()->GetOutput()->GetLargestPossibleRegion();
    };

    // Both even and odd window parameters use inclusive bounds around the center.
    const Region small({ { 14, 15, 16 } }, { { 11, 11, 11 } });
    check(window(Projection::Axial, 19, 20, 21, 10) == small, "even watershed window");
    check(window(Projection::Axial, 19, 20, 21, 11) == small, "odd watershed window");
    check(
        window(Projection::Coronal, 19, 21, 20, 37) == Region({ { 1, 2, 3 } }, { { 37, 37, 37 } }),
        "coronal watershed axes"
    );
    check(
        window(Projection::Sagittal, 41, 20, 0, 21) ==
            Region({ { 0, 31, 10 } }, { { 11, 11, 21 } }),
        "sagittal watershed clipping"
    );
}

bool HasHighlight(vtkActor* actor)
{
    int selected = 0;
    auto* uniforms = actor->GetShaderProperty()->GetFragmentCustomUniforms();
    check(uniforms->GetUniformi("labelSelected", selected), "Missing label selection uniform");
    return selected != 0;
}

void CheckToothSurface()
{
    SegmentationMask storage;
    storage.mask = SegmentationMask::RLE3Type::New();
    SegmentationMask::RLE3Type::RegionType region;
    region.SetSize({ { 28, 16, 18 } });
    storage.mask->SetRegions(region);
    storage.mask->Allocate(true);
    storage.mask->FillBuffer(0);
    constexpr unsigned short label = 11;
    // Two blocks of the same label with one empty column and a narrow cusp.
    for (int z = 2; z <= 12; ++z)
    {
        for (int y = 2; y <= 13; ++y)
        {
            storage.PaintSegment(y, z, 2, 12, label);
            storage.PaintSegment(y, z, 14, 24, label);
        }
    }
    for (int y = 6; y <= 8; ++y)
    {
        storage.PaintSegment(y, 13, 6, 8, label);
        storage.PaintSegment(y, 14, 6, 8, label);
    }
    const auto mesh = LabelMeshBuilder::Build(storage, { label }, { label }).at(label);
    auto components = vtkSmartPointer<vtkPolyDataConnectivityFilter>::New();
    components->SetInputData(mesh);
    components->SetExtractionModeToAllRegions();
    components->Update();
    check(components->GetNumberOfExtractedRegions() == 2, "Smoothing closed a one-voxel gap");
    check(mesh->GetBounds()[5] > 14.0, "Smoothing erased the tooth cusp");
}

void CheckLabelGroups()
{
    LabelListModel anatomy;
    anatomy.replace({ { 12, "Upper tooth class 1", QColor(0xFD0007), true, true, 1 },
                      { 15, "Upper Teeth", QColor(0x22FE07), true, true } });
    anatomy.rename(12, "Edited");
    anatomy.setVisible(12, false);
    check(
        anatomy.data(anatomy.index(0), LabelListModel::ToothClassRole).toInt() == 1 &&
            anatomy.data(anatomy.index(1), LabelListModel::IsToothRole).toBool() &&
            anatomy.data(anatomy.index(1), LabelListModel::ToothClassRole).toInt() == 0,
        "tooth classification changed after editing"
    );
    check(
        anatomy.activeItem().value("caption") == "Edited" &&
            !anatomy.activeItem().value("labelVisible").toBool(),
        "stale active label details"
    );
    int visibilityChanges = 0;
    QObject::connect(&anatomy, &LabelListModel::labelsChanged, [&visibilityChanges] {
        ++visibilityChanges;
    });
    anatomy.setGroupVisible({ 12, 15, 65000 }, false);
    anatomy.setGroupVisible({ 12, 15 }, false);
    check(
        visibilityChanges == 1 && !anatomy.items()[1].isVisible,
        "group visibility must issue one refresh per change"
    );
    anatomy.setGroupVisible({ 12, 15 }, true);
    check(
        visibilityChanges == 2 && anatomy.items()[0].isVisible && anatomy.items()[1].isVisible,
        "batch visibility did not restore the full group"
    );
    anatomy.remove(12);
    check(anatomy.activeItem().value("caption") == "Upper Teeth", "stale selection after removal");
    anatomy.add(QColor(0xFD0007));
    anatomy.rename(12, "Upper tooth class 1");
    check(
        !anatomy.data(anatomy.index(1), LabelListModel::IsToothRole).toBool() &&
            anatomy.data(anatomy.index(1), LabelListModel::ToothClassRole).toInt() == 0,
        "manual label inherited tooth identity"
    );
    anatomy.clear();
    check(anatomy.activeItem().isEmpty(), "stale active label after reset");
}

void CheckPulpLayer(ManualSegmentationManager& manager)
{
    const auto saved = manager.metadata;
    constexpr unsigned short tooth = 12, pulp = 15;
    manager.metadata.labels = { { tooth, "Tooth", QColor(0xFD0007), true, true, 6 },
                                { pulp, "Canals", QColor(0x22FE07), true, false, 0, 6 } };
    manager.metadata.activeLabel = pulp;
    auto& layer = manager.pulpLayers[pulp];
    layer.mask = SegmentationMask::RLE3Type::New();
    layer.mask->CopyInformation(manager.storage.mask);
    layer.mask->SetRegions(SegmentationMask::RLE3Type::RegionType({ { 1, 2, 1 } }, { { 4, 3, 3 } })
    );
    layer.mask->Allocate(true);
    manager.PaintSegment(3, 1, 2, 2, pulp);
    check(
        manager.IsPixelSet(2, 3, 1, pulp) && manager.storage.IsPixelSet(2, 3, 1, tooth),
        "Pulp painting overwrote the tooth"
    );
    for (int normal = 0; normal < 3; ++normal)
    {
        const int ijk[3] = { 2, 3, 1 };
        auto rgba = vtkSmartPointer<vtkImageData>::New();
        rgba->SetDimensions(8, 8, 1);
        rgba->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
        std::fill_n(static_cast<unsigned char*>(rgba->GetScalarPointer()), 8 * 8 * 4, 100);
        auto style = vtkSmartPointer<Backend::Overlay::PaintbrushInteractorStyle>::New();
        style->SetManager(std::shared_ptr<ManualSegmentationManager>(&manager, [](auto*) {
        }));
        style->SetData(rgba);
        style->SetProjectionType(static_cast<ManualSegmentationManager::ProjectionType>(normal));
        style->SetSlice(ijk[normal]);
        const auto pixel = [&] {
            return static_cast<unsigned char*>(
                rgba->GetScalarPointer(ijk[normal == 0 ? 1 : 0], ijk[normal == 2 ? 1 : 2], 0)
            );
        };
        check(pixel()[1] > pixel()[0], "Missing cropped pulp overlay");
        manager.metadata.labels[1].isVisible = false;
        style->RefreshLabels();
        check(pixel()[0] > pixel()[1], "Hidden pulp did not reveal the tooth");
        manager.metadata.labels[1].isVisible = true;
    }
    manager.scene.sceneRenderer = vtkSmartPointer<vtkRenderer>::New();
    manager.RenderMask();
    const auto parent = manager.scene.labelActors.at(tooth);
    check(
        manager.scene.labelActors.count(pulp) && parent->GetProperty()->GetOpacity() < 1,
        "Pulp surface is absent or occluded"
    );
    const auto canals = manager.scene.labelActors.at(pulp);
    check(HasHighlight(canals) && !HasHighlight(parent), "Wrong active pulp surface");
    manager.metadata.activeLabel = tooth;
    manager.UpdateLabelAppearance();
    check(
        HasHighlight(parent) && !HasHighlight(canals) && parent->GetProperty()->GetOpacity() < 1,
        "Selecting the tooth hid the canals or left them highlighted"
    );
    manager.metadata.activeLabel = 0;
    manager.UpdateLabelAppearance();
    check(!HasHighlight(parent) && !HasHighlight(canals), "Stale highlight after deselection");
    manager.metadata.labels[1].isVisible = false;
    manager.UpdateLabelAppearance();
    check(parent->GetProperty()->GetOpacity() == 1, "Tooth did not regain opacity");
    manager.RemoveLabel(pulp);
    check(
        manager.pulpLayers.empty() && manager.storage.IsPixelSet(2, 3, 1, tooth),
        "Deleting pulp removed the tooth"
    );
    manager.ClearSurfaces();
    manager.metadata = saved;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try
    {
        CheckPaintSpans();
        CheckWatershedWindows();
        CheckToothSurface();
        CheckLabelGroups();
        LabelListModel model;
        check(model.add(QColor("#123456")) == 0, "non-palette color accepted");
        check(model.add(QColor()) == 0, "invalid color accepted");
        const auto red = model.add(QColor(0xFD0007));
        const auto green = model.add(QColor(0x22FE07));
        check(red == 12 && green == 15, "source palette identities changed");
        model.add(QColor(0xFD0007));
        check(model.rowCount() == 2 && model.activeLabel() == red, "duplicate color identity");
        model.rename(green, "  Green  ");
        check(
            model.data(model.index(1), LabelListModel::CaptionRole).toString() == "Green", "rename"
        );
        model.rename(green, "   ");
        check(
            model.data(model.index(1), LabelListModel::CaptionRole).toString() == "Green",
            "empty rename"
        );
        model.select(65000);
        check(model.activeLabel() == red, "invalid selection");

        ManualSegmentationManager manager;
        auto volume = vtkSmartPointer<vtkImageData>::New();
        volume->SetDimensions(8, 6, 4);
        volume->AllocateScalars(VTK_FLOAT, 1);
        std::fill_n(static_cast<float*>(volume->GetScalarPointer()), 8 * 6 * 4, 0.0f);
        auto reader = SegmentationMask::VTK2ITKFilterType::New();
        reader->SetInput(volume);
        reader->Update();
        manager.CreateEmptyMask(reader);
        manager.metadata.labels = model.items();
        manager.PaintSegment(-1, 0, 0, 2, red);
        manager.PaintSegment(0, 0, -5, 20, red);
        check(manager.IsSegmentSet(0, 7, 0, 0, red), "edge span clipping");
        manager.RemoveLabel(red);
        manager.metadata.activeLabel = red;
        check(manager.CanPaint(), "visible label not paintable");
        // All projections must rebuild from the original grayscale, without accumulating tint.
        manager.PaintSegment(3, 1, 2, 2, red);
        for (int normal = 0; normal < 3; ++normal)
        {
            const int dimensions[3] = { 8, 6, 4 };
            const int ijk[3] = { 2, 3, 1 };
            const int horizontal = normal == 0 ? 1 : 0;
            const int vertical = normal == 2 ? 1 : 2;
            auto rgba = vtkSmartPointer<vtkImageData>::New();
            rgba->SetDimensions(dimensions[horizontal], dimensions[vertical], 1);
            rgba->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
            auto* begin = static_cast<unsigned char*>(rgba->GetScalarPointer());
            std::fill_n(begin, dimensions[horizontal] * dimensions[vertical] * 4, 100);
            auto style = vtkSmartPointer<Backend::Overlay::PaintbrushInteractorStyle>::New();
            style->SetManager(std::shared_ptr<ManualSegmentationManager>(&manager, [](auto*) {
            }));
            style->SetData(rgba);
            style->SetProjectionType(static_cast<ManualSegmentationManager::ProjectionType>(normal)
            );
            style->SetSlice(ijk[normal]);
            auto* pixel = static_cast<unsigned char*>(
                rgba->GetScalarPointer(ijk[horizontal], ijk[vertical], 0)
            );
            const auto expected = (253 * 80 + 100 * 175) / 255;
            check(pixel[0] == expected, "wrong projection overlay");
            style->RefreshLabels();
            pixel = static_cast<unsigned char*>(
                rgba->GetScalarPointer(ijk[horizontal], ijk[vertical], 0)
            );
            check(pixel[0] == expected, "overlay tint accumulated");
            manager.metadata.labels[0].isVisible = false;
            style->RefreshLabels();
            pixel = static_cast<unsigned char*>(
                rgba->GetScalarPointer(ijk[horizontal], ijk[vertical], 0)
            );
            check(pixel[0] == 100, "hidden overlay was not cleared");
            manager.metadata.labels[0].isVisible = true;
            style->SetSlice(dimensions[normal]); // One past end must not read an RLE line.
        }
        CheckPulpLayer(manager);
        manager.RemoveLabel(red);
        manager.PaintSegment(2, 1, 1, 5, red);
        check(manager.PaintSegment(2, 1, 3, 4, green), "new label span was not written");
        check(
            manager.PaintSegment(2, 1, 3, 4, green) == false,
            "unchanged span was reported as modified"
        );
        check(
            manager.storage.dirtyLabels.count(red) && manager.storage.dirtyLabels.count(green),
            "overwritten label was not marked dirty"
        );
        check(
            manager.IsPixelSet(1, 2, 1, red) && manager.IsPixelSet(3, 2, 1, green),
            "overlapping label ownership"
        );
        auto intervals = manager.FindIntervalsWithValue(0, 7, 2, 1, red);
        for (auto span : intervals)
        {
            manager.PaintSegment(2, 1, span.first, span.second, 0);
        }
        check(
            manager.IsPixelSet(3, 2, 1, green) && manager.IsPixelSet(1, 2, 1, 0),
            "erase touched another label"
        );
        manager.PaintSegment(2, 1, 0, 1, red);
        manager.RemoveLabel(red);
        check(
            manager.IsPixelSet(0, 2, 1, 0) && manager.IsPixelSet(3, 2, 1, green),
            "delete touched another label"
        );
        const auto& line = manager.storage.mask->GetBuffer()->GetPixel({ { 2, 1 } });
        int count = 0;
        unsigned short previous = 65535;
        for (auto run : line)
        {
            check(run.first && run.second != previous, "invalid RLE after delete");
            count += run.first;
            previous = run.second;
        }
        check(count == 8, "RLE line length changed");
        model.setVisible(red, false);
        manager.metadata.labels = model.items();
        check(
            manager.CanPaint() == false && manager.ColorFor(red).a == 0, "hidden label paintable"
        );
        check(manager.ColorFor(green).g == 254, "palette color mismatch");
        manager.scene.sceneRenderer = vtkSmartPointer<vtkRenderer>::New();
        manager.RenderMask();
        check(
            manager.scene.labelActors.count(green) == 1 &&
                manager.scene.labelActors.count(red) == 0,
            "per-label surfaces"
        );
        const auto actor = manager.scene.labelActors.at(green);
        const auto mesh = vtkPolyDataMapper::SafeDownCast(actor->GetMapper())->GetInput();
        check(mesh && mesh->GetPointData()->GetNormals(), "label mesh has no smooth normals");
        check(
            actor->GetProperty()->GetInterpolation() == VTK_PHONG, "label actor is not Phong shaded"
        );
        check(manager.storage.dirtyLabels.empty(), "rendered labels remained dirty");
        manager.PaintSegment(4, 2, 5, 5, red);
        manager.RenderMask();
        check(
            manager.scene.labelActors.at(green) == actor && manager.scene.labelActors.count(red),
            "unchanged label surface was rebuilt"
        );
        const auto active = manager.scene.labelActors.at(red);
        check(!active->GetVisibility() && !HasHighlight(active), "Hidden label highlighted");
        manager.metadata.labels[0].isVisible = true;
        manager.UpdateLabelAppearance();
        check(
            active->GetVisibility() && HasHighlight(active) && !HasHighlight(actor) &&
                manager.scene.labelActors.at(red) == active && manager.storage.dirtyLabels.empty(),
            "Showing the active label did not restore its highlight in place"
        );
        manager.metadata.labels[0].isTooth = true;
        manager.ClearToothSurfaces();
        check(
            manager.scene.labelActors.count(red) == 0 &&
                manager.scene.renderedLabels.count(red) == 0 &&
                manager.scene.labelActors.at(green) == actor,
            "clearing teeth affected a preserved surface or retained the old tooth"
        );
        manager.RenderMask();
        check(
            manager.scene.labelActors.at(green) == actor &&
                HasHighlight(manager.scene.labelActors.at(red)),
            "Rebuilt tooth lost its highlight or changed another surface"
        );
        manager.PaintSegment(4, 2, 5, 5, 0);
        manager.RenderMask();
        check(
            manager.scene.labelActors.at(green) == actor &&
                manager.scene.labelActors.count(red) == 0,
            "erased label surface was retained"
        );
        model.setVisible(green, false);
        manager.metadata.labels = model.items();
        manager.UpdateLabelAppearance();
        check(manager.scene.labelActors.at(green)->GetVisibility() == 0, "3D visibility");
        manager.CreateEmptyMask(reader);
        check(
            manager.IsPixelSet(3, 2, 1, 0) && manager.scene.labelActors.empty(),
            "reload retained mask/surfaces"
        );
        model.remove(red);
        check(model.activeLabel() == green && model.rowCount() == 1, "selection after delete");
        model.remove(green);
        check(model.activeLabel() == 0 && model.rowCount() == 0, "last label removal");
        std::cout
            << "Label model, palette, mask, erase, deletion, visibility and reload tests passed\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
