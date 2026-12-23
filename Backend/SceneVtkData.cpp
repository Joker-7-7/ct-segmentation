#include "SceneVtkData.hpp"
#include "Backend/DicomRenderModule/SceneInteractionParameters/LayersConfiguration.hpp"
#include "Backend/ThirdParty/String.hpp"

#include <QCryptographicHash>
#include <QDebug>
#include <QDir>

#include <vtkColorTransferFunction.h>
#include <vtkDICOMMetaData.h>
#include <vtkDICOMReader.h>
#include <vtkDICOMUtilities.h>
#include <vtkImageCast.h>
#include <vtkImageData.h>
#include <vtkInteractorStyleTrackballCamera.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkPiecewiseFunction.h>
#include <vtkRenderer.h>
#include <vtkStringArray.h>
#include <vtkVolumeCollection.h>

#include <cmath>
#include <utility>

namespace
{
    QByteArray SeriesKey(vtkDICOMReader& reader)
    {
        auto* metadata = reader.GetMetaData();
        const int depth = reader.GetOutput()->GetDimensions()[2];
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (int slice = 0; slice < depth; ++slice)
        {
            const int file = metadata->GetFileIndex(slice);
            const int frame = metadata->GetFrameIndex(slice);
            if (file < 0 || frame < 0)
            {
                return {};
            }
            for (auto tag : { DC::StudyInstanceUID,
                              DC::SeriesInstanceUID,
                              DC::FrameOfReferenceUID,
                              DC::SOPInstanceUID })
            {
                const auto uid = QByteArray::fromStdString(metadata->Get(file, tag).AsString());
                if (uid.isEmpty() && tag != DC::FrameOfReferenceUID)
                {
                    return {};
                }
                hash.addData(uid + '\n');
            }
            hash.addData(QByteArray::number(frame) + '\n');
        }
        return hash.result().toHex();
    }
}

SceneVtkData::SceneVtkData() :
    _backgroundColor{ 0.055, 0.082, 0.125 },
    _renderer{ vtkSmartPointer<vtkRenderer>::New() }
{
}

void SceneVtkData::InitSceneVTKData(vtkRenderWindow* renderWindow)
{
#ifndef _DEBUG
    vtkObject::GlobalWarningDisplayOff();
#endif

    _renderWindow = renderWindow;
    SetupRender();

    CreateRepresentations();
}

void SceneVtkData::SetupRender()
{
    vtkNew<vtkInteractorStyleTrackballCamera> style;
    style->SetDefaultRenderer(_renderer);

    _renderWindow->GetInteractor()->SetInteractorStyle(style);
    _renderWindow->SetSize(_renderWindow->GetScreenSize());
    _renderWindow->AddRenderer(_renderer);
    _renderWindow->SetWindowName("MainWindow");

    _renderer->SetBackground(_backgroundColor);
    _renderer->SetBackground2(0.17, 0.22, 0.29);
    _renderer->GradientBackgroundOn();
}

void SceneVtkData::SetupGPU() const noexcept
{
    // Setup Volume property
    vtkNew<vtkColorTransferFunction> m_ptrColorFunction;
    vtkNew<vtkPiecewiseFunction> m_ptrOpacityFunction;
    volumeProperty->SetColor(m_ptrColorFunction);
    volumeProperty->SetScalarOpacity(m_ptrOpacityFunction);
    volumeProperty->SetInterpolationTypeToLinear();
    volumeProperty->ShadeOn();
    volumeProperty->SetAmbient(0.1);
    volumeProperty->SetDiffuse(0.8);
    volumeProperty->SetSpecular(0.25);
    volumeProperty->SetSpecularPower(40);

    LayersConfiguration::SetColorAndOpacityFunction(
        volumeProperty, viewSettings.lLevel, viewSettings.wLevel
    );
    _volume->SetProperty(volumeProperty);
}

void SceneVtkData::AddDataSet(vtkSmartPointer<vtkImageReader2> reader)
{
    RemoveDataSet();

    SetupReader(reader);

    _renderer->ResetCamera();
}

void SceneVtkData::RemoveDataSet() const
{
    vtkProp* volume = _renderer->GetVolumes()->GetLastProp();
    if (volume != nullptr)
    {
        _renderer->RemoveVolume(volume);
    }
}

void SceneVtkData::SetupReader(vtkSmartPointer<vtkImageReader2> reader)
{
}

bool SceneVtkData::OpenDirectory(QString directory)
{
    qInfo() << "Opening DICOM directory";

    const QString path = Viewer::Utils::String::WithoutUrlPrefix(directory);
    const QDir root(path);
    const QFileInfoList files = root.entryInfoList(QDir::Files);
    auto dcmFiles = vtkSmartPointer<vtkStringArray>::New();
    for (const QFileInfo& info : files)
    {
        const auto file = info.absoluteFilePath().toStdString();
        if (vtkDICOMUtilities::IsDICOMFile(file.c_str()))
        {
            dcmFiles->InsertNextValue(file);
        }
    }

    if (dcmFiles->GetNumberOfValues() == 0)
    {
        qWarning() << "No valid DICOM files found in directory";
        return false;
    }

    vtkNew<vtkDICOMReader> reader;
    reader->SetFileNames(dcmFiles);
    return ReadDicom(std::move(reader));
}

bool SceneVtkData::OpenSingleFile(QString singleFile)
{
    const auto path = Viewer::Utils::String::WithoutUrlPrefix(singleFile);
    vtkNew<vtkDICOMReader> reader;
    reader->SetFileName(path.toStdString().c_str());
    return ReadDicom(std::move(reader));
}

bool SceneVtkData::ReadDicom(vtkSmartPointer<vtkDICOMReader> reader)
{
    reader->SetMemoryRowOrderToFileNative();
    reader->Update();
    return CheckReader(std::move(reader), nullptr);
}

bool SceneVtkData::CheckReader(
    vtkSmartPointer<vtkDICOMReader> reader, vtkSmartPointer<vtkImageReader2> dataSet
)
{
    const bool valid = reader->GetErrorCode() == 0 && reader->GetOutput()->GetNumberOfPoints() > 0;
    if (valid)
    {
        dataSet = reader;
    }

    if (!dataSet)
    {
        return false;
    }

    vtkNew<vtkImageCast> cast;
    cast->SetInputConnection(dataSet->GetOutputPort());
    cast->SetOutputScalarTypeToFloat();
    cast->Update();
    auto* image = cast->GetOutput();
    if (valid)
    {
        // vtk-dicom keeps patient placement separate from the file-native pixel grid.
        // Set it on the VTK input so subsequent ITK pipeline updates retain it.
        auto* patient = reader->GetPatientMatrix();
        if (!patient || std::abs(patient->Determinant()) < 1e-8)
        {
            return false;
        }
        double direction[9];
        double origin[3];
        for (int row = 0; row < 3; ++row)
        {
            origin[row] = patient->GetElement(row, 3);
            const auto spacing = image->GetSpacing()[row];
            if (!std::isfinite(origin[row]) || !std::isfinite(spacing) || spacing <= 0)
            {
                return false;
            }
            for (int column = 0; column < 3; ++column)
            {
                const double value = patient->GetElement(row, column);
                if (!std::isfinite(value))
                {
                    return false;
                }
                direction[3 * row + column] = value;
            }
        }
        image->SetOrigin(origin);
        image->SetDirectionMatrix(direction);
    }
    auto converted = VTK2ITKFilterType::New();
    converted->SetInput(image);
    converted->Update();
    seriesKey = valid ? SeriesKey(*reader) : QByteArray{};
    vtk2itk = std::move(converted);
    return true;
}

void SceneVtkData::CreateRepresentations() noexcept
{
    _representation =
        std::make_shared<Representation>(_renderWindow->GetInteractor(), _renderer.Get());
}
