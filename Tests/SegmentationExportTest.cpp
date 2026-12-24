#include "Backend/Segmentation/SegmentationExport.hpp"
#include "Backend/Segmentation/SegmentationProjectIO.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <itkImageFileReader.h>
#include <vtkCellArray.h>
#include <vtkDataArray.h>
#include <vtkFeatureEdges.h>
#include <vtkMath.h>
#include <vtkNew.h>
#include <vtkPLYReader.h>
#include <vtkPointData.h>
#include <vtkPolyData.h>
#include <vtkSTLReader.h>
#include <vtkTriangle.h>

#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>

namespace
{
    namespace Export = SegmentationExport;
    using Export::Scope;
    using Mask = SegmentationMask::RLE3Type;
    using Image = itk::Image<unsigned short, 3>;
    using Project = SegmentationProjectIO::Project;

    void Check(bool success, const char* message)
    {
        if (!success)
        {
            throw std::runtime_error(message);
        }
    }

    template <class Action> void MustFail(Action action)
    {
        try
        {
            action();
        }
        catch (const std::exception&)
        {
            return;
        }
        throw std::runtime_error("Invalid export was accepted");
    }

    Project MakeProject()
    {
        SegmentationMask main;
        main.mask = Mask::New();
        main.mask->SetRegions(Mask::RegionType({ { 5, 6, 7 } }, { { 18, 16, 12 } }));
        main.mask->SetOrigin(Mask::PointType{ { 12, -23, 45 } });
        const double spacing[] = { 0.3, 0.4, 1.5 };
        main.mask->SetSpacing(spacing);
        auto direction = main.mask->GetDirection();
        direction[0][0] = direction[1][1] = 0;
        direction[0][1] = -1;
        direction[1][0] = 1;
        main.mask->SetDirection(direction);
        main.mask->Allocate(true);
        main.PaintSegment(10, 9, 6, 12, 12);
        main.PaintSegment(10, 9, 14, 17, 19);
        std::map<unsigned short, SegmentationMask> layers;
        auto& canal = layers[14];
        canal.mask = Mask::New();
        canal.mask->CopyInformation(main.mask);
        canal.mask->SetRegions(Mask::RegionType({ { 7, 8, 8 } }, { { 6, 5, 4 } }));
        canal.mask->Allocate(true);
        canal.PaintSegment(10, 9, 9, 9, 14);
        const auto& palette = LabelMetaData::Palette();
        LabelMetadataStore metadata;
        metadata.labels = { { 12, "Upper tooth", palette.at(11), true, true, 6 },
                            { 14, "Canal / 6", palette.at(13), true, false, 0, 6 },
                            { 19, "Hidden", palette.at(18), false },
                            { 15, "Empty", palette.at(14) } };
        metadata.activeLabel = 14;
        return SegmentationProjectIO::Snapshot(metadata, main, layers);
    }

    Image::Pointer ReadMask(const QString& path)
    {
        auto reader = itk::ImageFileReader<Image>::New();
        reader->SetFileName(path.toStdString());
        reader->Update();
        Image::Pointer image = reader->GetOutput();
        image->DisconnectPipeline();
        Check(
            image->GetBufferedRegion().GetSize() == Image::SizeType{ { 18, 16, 12 } },
            "Export lost the full CT grid"
        );
        const auto point = image->TransformIndexToPhysicalPoint<double>({ { 4, 4, 2 } });
        const auto corner = image->TransformIndexToPhysicalPoint<double>({ { 17, 15, 11 } });
        Check(
            std::abs(point[0] - 8.0) < 1e-4 && std::abs(point[1] + 20.3) < 1e-4 &&
                std::abs(point[2] - 58.5) < 1e-4 && std::abs(corner[0] - 3.6) < 1e-4 &&
                std::abs(corner[1] + 16.4) < 1e-4 && std::abs(corner[2] - 72.0) < 1e-4,
            "Wrong NIfTI landmark coordinates"
        );
        return image;
    }

    void CheckMasks(const QDir& dir, Project project)
    {
        const auto single = dir.filePath("active.nii.gz");
        const auto result = Export::Write(single, project, { "nii.gz", Scope::Active });
        const auto canal = ReadMask(single);
        Check(
            result.files == 1 && result.path == single && canal->GetPixel({ { 4, 4, 2 } }) == 1 &&
                canal->GetPixel({ { 0, 0, 0 } }) == 0 && canal->GetPixel({ { 5, 4, 2 } }) == 0,
            "Active canal is not a zero-padded binary mask"
        );
        project.metadata.activeLabel = 19;
        const auto hidden =
            Export::Write(dir.filePath("hidden.nii"), project, { "nii", Scope::Active });
        const auto binary = ReadMask(hidden.path);
        Check(
            binary->GetPixel({ { 9, 4, 2 } }) == 1 && binary->GetPixel({ { 4, 4, 2 } }) == 0,
            "Active export confused selection and visibility"
        );
        const auto all = Export::Write(dir.path(), project, { "nii.gz", Scope::All });
        const QDir folder(all.path);
        const auto main = ReadMask(folder.filePath("segmentation.nii.gz"));
        const auto layer = ReadMask(folder.filePath("label-14.nii.gz"));
        Check(
            all.files == 2 && main->GetPixel({ { 4, 4, 2 } }) == 12 &&
                main->GetPixel({ { 9, 4, 2 } }) == 19 && layer->GetPixel({ { 4, 4, 2 } }) == 1,
            "Main label and canal overlap was flattened"
        );
        QFile manifest(folder.filePath("labels.json"));
        Check(manifest.open(QIODevice::ReadOnly), "Missing labels.json");
        const auto labels =
            QJsonDocument::fromJson(manifest.readAll()).object()["labels"].toArray();
        Check(
            labels.size() == 3 && labels[0].toObject()["value"] == 12 &&
                labels[1].toObject()["pulpForTooth"] == 6 &&
                labels[1].toObject()["file"] == "label-14.nii.gz" &&
                labels[1].toObject()["name"] == "Canal / 6",
            "Incorrect label map or empty label was included"
        );
        const auto visible = Export::Write(dir.path(), project, { "nii", Scope::Visible });
        const auto filtered = ReadMask(QDir(visible.path).filePath("segmentation.nii"));
        Check(
            visible.path != all.path && folder.exists("segmentation.nii.gz") &&
                filtered->GetPixel({ { 9, 4, 2 } }) == 0 &&
                filtered->GetPixel({ { 4, 4, 2 } }) == 12,
            "Visible selection overwrote a batch or included a hidden label"
        );
    }

    void CheckSurface(vtkPolyData* mesh)
    {
        Check(mesh && mesh->GetNumberOfPolys() > 0, "Empty surface");
        const auto* center = mesh->GetCenter();
        Check(
            std::abs(center[0] - 8.0) < 1e-3 && std::abs(center[1] + 20.3) < 1e-3 &&
                std::abs(center[2] - 58.5) < 1e-3,
            "Surface misplaced the cropped canal"
        );
    }

    void CheckMeshes(const QDir& dir, const Project& project)
    {
        const auto single =
            Export::Write(dir.filePath("canal.stl"), project, { "stl", Scope::Active });
        vtkNew<vtkSTLReader> stl;
        stl->SetFileName(single.path.toUtf8().constData());
        stl->Update();
        CheckSurface(stl->GetOutput());
        const auto visible = Export::Write(dir.path(), project, { "ply", Scope::Visible });
        const QDir folder(visible.path);
        Check(
            visible.files == 2 && folder.exists("label-12.ply") && !folder.exists("label-19.ply"),
            "Incorrect PLY file selection"
        );
        vtkNew<vtkPLYReader> ply;
        ply->SetFileName(folder.filePath("label-14.ply").toUtf8().constData());
        ply->Update();
        CheckSurface(ply->GetOutput());
        auto* rgb = ply->GetOutput()->GetPointData()->GetScalars();
        const auto color = project.metadata.labels[1].color;
        Check(
            rgb && rgb->GetNumberOfComponents() >= 3 && rgb->GetComponent(0, 0) == color.red() &&
                rgb->GetComponent(0, 1) == color.green() && rgb->GetComponent(0, 2) == color.blue(),
            "PLY lost label color"
        );
    }

    void CheckWholeSurface(const QDir& dir)
    {
        SegmentationMask storage;
        storage.mask = Mask::New();
        storage.mask->SetRegions(Mask::SizeType{ { 144, 144, 144 } });
        auto direction = storage.mask->GetDirection();
        direction[2][2] = -1;
        storage.mask->SetDirection(direction);
        storage.mask->Allocate(true);
        for (int z = 6; z < 138; ++z)
        {
            for (int y = 6; y < 138; ++y)
            {
                storage.PaintSegment(y, z, 6, 137, 12);
            }
        }
        const LabelMetadataStore metadata{ { { 12, "Large", QColor(0xFD0007) } }, 12 };
        const auto project = SegmentationProjectIO::Snapshot(metadata, storage, {});
        const auto result =
            Export::Write(dir.filePath("large.ply"), project, { "ply", Scope::Active });
        vtkNew<vtkPLYReader> reader;
        reader->SetFileName(result.path.toUtf8().constData());
        vtkNew<vtkFeatureEdges> edges;
        edges->SetInputConnection(reader->GetOutputPort());
        edges->BoundaryEdgesOn();
        edges->FeatureEdgesOff();
        edges->ManifoldEdgesOff();
        edges->NonManifoldEdgesOff();
        edges->Update();
        auto* mesh = reader->GetOutput();
        Check(
            mesh->GetNumberOfPolys() > 0 && edges->GetOutput()->GetNumberOfCells() == 0,
            "Exported surface has open tile seams"
        );
        // On this convex solid both triangle winding and vertex normals must point outwards.
        const vtkIdType* ids = nullptr;
        vtkIdType count = 0;
        mesh->GetPolys()->GetCellAtId(0, count, ids);
        Check(count == 3 && mesh->GetPointData()->GetNormals(), "Missing PLY triangles or normals");
        double point[3], radial[3], face[3], normal[3];
        mesh->GetPoint(ids[0], point);
        vtkMath::Subtract(point, mesh->GetCenter(), radial);
        vtkTriangle::ComputeNormal(mesh->GetPoints(), 3, ids, face);
        mesh->GetPointData()->GetNormals()->GetTuple(ids[0], normal);
        Check(vtkMath::Dot(radial, face) > 0, "Mirrored CT inverted exported triangles");
        Check(vtkMath::Dot(radial, normal) > 0, "Mirrored CT inverted PLY vertex normals");
    }

    void CheckPaths(const QDir& dir, const Project& project)
    {
        const auto folder = QStringLiteral(u"\u041c\u0430\u0441\u043a\u0438 \u041a\u0422");
        Check(dir.mkdir(folder), "Could not create a Unicode directory");
        const QDir output(dir.filePath(folder));
        for (const auto& suffix : { "nii.gz", "stl", "ply" })
        {
            const auto single = output.filePath(folder + "." + suffix);
            Check(
                Export::Write(single, project, { suffix, Scope::Active }).files == 1 &&
                    QFileInfo(single).size() > 0,
                "Unicode export failed"
            );
            const auto batch = Export::Write(output.path(), project, { suffix, Scope::Visible });
            Check(QDir(batch.path).exists("labels.json"), "Unicode batch export failed");
        }
    }

    void CheckFailures(const QDir& dir, Project project)
    {
        const auto destination = dir.filePath("keep.stl");
        QFile existing(destination);
        Check(
            existing.open(QIODevice::WriteOnly) && existing.write("safe") == 4,
            "Fixture write failed"
        );
        existing.close();
        const auto before = dir.entryList(QDir::AllEntries | QDir::Hidden);
        const auto cancel = [](int done, int) {
            return done == 0;
        };
        Check(
            Export::Write(destination, project, { "stl", Scope::Active }, cancel).path.isEmpty(),
            "Cancelled single file was published"
        );
        Check(
            Export::Write(dir.path(), project, { "ply", Scope::All }, cancel).path.isEmpty(),
            "Cancelled batch was published"
        );
        MustFail([&] {
            (void)Export::Write(destination, project, { "ply", Scope::Active });
        });
        project.metadata.activeLabel = 15;
        MustFail([&] {
            (void)Export::Write(destination, project, { "stl", Scope::Active });
        });
        for (auto& item : project.metadata.labels)
        {
            item.isVisible = false;
        }
        MustFail([&] {
            (void)Export::Write(dir.path(), project, { "nii", Scope::Visible });
        });
        project.pulpLayers.at(14).mask->SetOrigin(Mask::PointType{ { 0, 0, 0 } });
        MustFail([&] {
            (void)Export::Write(dir.path(), project, { "nii", Scope::All });
        });
        Check(
            existing.open(QIODevice::ReadOnly) && existing.readAll() == "safe" &&
                dir.entryList(QDir::AllEntries | QDir::Hidden) == before,
            "Failed export changed the target or leaked temporary files"
        );
    }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try
    {
        QTemporaryDir temporary;
        Check(temporary.isValid(), "Cannot create export fixture");
        const QDir dir(temporary.path());
        const auto project = MakeProject();
        CheckMasks(dir, project);
        CheckMeshes(dir, project);
        CheckWholeSurface(dir);
        CheckPaths(dir, project);
        CheckFailures(dir, project);
        std::cout << "Segmentation exports passed\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
