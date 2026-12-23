#include "Backend/SceneVtkData.hpp"
#include "Backend/Segmentation/InferenceMaskReader.hpp"
#include "Backend/Segmentation/LabelMeshBuilder.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>

#include <itkImageFileWriter.h>
#include <vtkDICOMCTGenerator.h>
#include <vtkDICOMWriter.h>
#include <vtkImageData.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>

#include <cmath>
#include <iostream>
#include <stdexcept>

vtkStandardNewMacro(SceneVtkData);

namespace
{
    using Image = SceneVtkData::ImageType3D;

    void Check(bool success, const char* message)
    {
        if (!success)
        {
            throw std::runtime_error(message);
        }
    }

    void CheckExternalMask(const Image& ct, const QString& path)
    {
        using Labels = itk::Image<unsigned short, 3>;
        auto labels = Labels::New();
        labels->SetRegions(Labels::SizeType{ { 10, 8, 3 } });
        const double spacing[] = { 0.3, 0.4, 1.5 };
        labels->SetSpacing(spacing);
        auto direction = labels->GetDirection();
        direction[0][0] = direction[1][1] = 0;
        direction[0][1] = -1;
        direction[1][0] = 1;
        labels->SetDirection(direction);
        labels->SetOrigin(Labels::PointType{ { 12, -23, 45 } });
        labels->Allocate(true);
        labels->SetPixel({ { 1, 2, 1 } }, 1);
        auto writer = itk::ImageFileWriter<Labels>::New();
        writer->SetFileName(path.toStdString());
        writer->SetInput(labels);
        writer->Update();
        SegmentationMask imported;
        imported.mask = ReadInferenceMask(path, ct, { { 7, "Marker", QColor(Qt::red) } });
        Check(imported.IsPixelSet(1, 2, 1, 7), "Aligned NIfTI landmark moved");
        labels->SetOrigin(Labels::PointType{ { 13, -23, 45 } });
        writer->Update();
        try
        {
            (void)ReadInferenceMask(path, ct, { { 7, "Marker", QColor(Qt::red) } });
        }
        catch (const std::runtime_error&)
        {
            return;
        }
        throw std::runtime_error("Accepted a shifted NIfTI mask");
    }

    void CheckSeries(bool rotated)
    {
        QTemporaryDir directory;
        Check(directory.isValid(), "Cannot create synthetic CT directory");
        vtkNew<vtkImageData> data;
        data->SetDimensions(10, 8, 3);
        data->SetSpacing(0.3, 0.4, 1.5);
        data->AllocateScalars(VTK_SHORT, 1);
        for (int i = 0; i < 240; ++i)
        {
            static_cast<short*>(data->GetScalarPointer())[i] = static_cast<short>(i);
        }
        vtkNew<vtkMatrix4x4> transform;
        if (rotated)
        {
            transform->SetElement(0, 0, 0);
            transform->SetElement(1, 1, 0);
            transform->SetElement(0, 1, -1);
            transform->SetElement(1, 0, 1);
            transform->SetElement(0, 3, 12);
            transform->SetElement(1, 3, -23);
            transform->SetElement(2, 3, 45);
        }
        vtkNew<vtkDICOMCTGenerator> generator;
        vtkNew<vtkDICOMWriter> writer;
        writer->SetGenerator(generator);
        writer->SetInputData(data);
        writer->SetMemoryRowOrderToFileNative();
        writer->SetPatientMatrix(transform);
        writer->SetRescaleIntercept(-1024);
        writer->SetRescaleSlope(1);
        writer->SetFilePrefix(directory.path().toStdString().c_str());
        writer->SetFilePattern("%s/%d.dcm");
        writer->Write();
        Check(writer->GetErrorCode() == 0, "Cannot write synthetic CT");

        vtkNew<SceneVtkData> scene;
        Check(scene->OpenDirectory(directory.path()), "Cannot open synthetic CT");
        const auto key = scene->seriesKey;
        Check(
            !key.isEmpty() && scene->OpenDirectory(directory.path()) && scene->seriesKey == key,
            "Missing or unstable series identity"
        );
        const auto* image = scene->vtk2itk->GetOutput();
        const Image::IndexType voxel{ { 1, 2, 1 } };
        const Image::PointType expected = rotated ? Image::PointType{ { 11.2, -22.7, 46.5 } }
                                                  : Image::PointType{ { 0.3, 0.8, 1.5 } };
        Check(image->GetPixel(voxel) == 101 - 1024, "Unexpected CT intensity or row order");
        Check(
            image->TransformIndexToPhysicalPoint<double>(voxel).EuclideanDistanceTo(expected) <
                1e-6,
            "Incorrect DICOM patient coordinates"
        );
        SegmentationMask storage;
        storage.CreateEmptyMask(scene->vtk2itk);
        Check(storage.PaintSegment(2, 1, 1, 1, 7), "Cannot paint landmark");
        const auto surfaces = LabelMeshBuilder::Build(storage, { 7 }, {}, true);
        const auto* center = surfaces.at(7).pieces.at(LabelMeshBuilder::Whole)->GetCenter();
        for (int axis = 0; axis < 3; ++axis)
        {
            Check(std::abs(center[axis] - expected[axis]) < 0.01, "Misplaced 3D landmark");
        }

        const auto files = QDir(directory.path()).entryList(QDir::Files, QDir::Name);
        if (rotated)
        {
            CheckExternalMask(*image, directory.filePath("marker.nii.gz"));
        }
        Check(
            files.size() == 3 && scene->OpenSingleFile(directory.filePath(files[1])),
            "Cannot open middle CT slice"
        );
        image = scene->vtk2itk->GetOutput();
        Check(
            !scene->seriesKey.isEmpty() && scene->seriesKey != key,
            "A single slice must not match the entire series"
        );
        const Image::IndexType pixel{ { 1, 2, 0 } };
        Check(image->GetPixel(pixel) == 101 - 1024, "Unexpected single-file intensity");
        Check(
            image->TransformIndexToPhysicalPoint<double>(pixel).EuclideanDistanceTo(expected) <
                1e-6,
            "Incorrect single-file patient coordinates"
        );
    }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try
    {
        CheckSeries(false);
        CheckSeries(true);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
