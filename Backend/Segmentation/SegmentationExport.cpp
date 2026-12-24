#include "SegmentationExport.hpp"

#include "LabelMeshBuilder.hpp"
#include "SegmentationProjectIO.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTemporaryDir>

#include <vtkErrorCode.h>
#include <vtkNew.h>
#include <vtkPLYWriter.h>
#include <vtkSTLWriter.h>

#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

namespace
{
    using Mask = SegmentationMask::RLE3Type;
    using Project = SegmentationProjectIO::Project;
    using Scope = SegmentationExport::Scope;

    struct Part
    {
        QString name;
        const LabelMetaData* label; // Null for a shared main NIfTI label map.
    };

    struct Plan
    {
        std::vector<Part> parts;
        std::vector<int> values;
        QJsonArray labels;
    };

    bool Nifti(const QString& suffix)
    {
        return suffix == "nii" || suffix == "nii.gz";
    }

    // Validate runs before requesting a mesh. Empty labels do not get empty files.
    void Scan(const Mask& mask, const std::vector<int>& values, std::vector<bool>& present)
    {
        if (mask.GetBufferedRegion() != mask.GetLargestPossibleRegion())
        {
            throw std::runtime_error("Incomplete segmentation.");
        }
        const auto rows = mask.GetBuffer();
        const auto count = rows->GetBufferedRegion().GetNumberOfPixels();
        for (std::size_t row = 0; row < count; ++row)
        {
            auto remaining = mask.GetBufferedRegion().GetSize()[0];
            for (const auto& [length, id] : rows->GetBufferPointer()[row])
            {
                if (!length || length > remaining || id >= values.size() || values[id] < 0)
                {
                    throw std::runtime_error("Invalid segmentation row.");
                }
                present[id] = true;
                remaining -= length;
            }
            if (remaining)
            {
                throw std::runtime_error("Incomplete segmentation row.");
            }
        }
    }

    Plan MakePlan(const Project& project, const SegmentationExport::Options& options)
    {
        const bool single = options.scope == Scope::Active;
        const bool nifti = Nifti(options.suffix);
        const auto& metadata = project.metadata;
        Plan plan;
        plan.values.assign(LabelMetaData::Palette().size() + 1, -1);
        plan.values[0] = 0;
        std::set<unsigned short> ids;
        for (const auto& item : metadata.labels)
        {
            if (!item.label || item.label >= plan.values.size() || !ids.insert(item.label).second)
            {
                throw std::runtime_error("Invalid or duplicate label ID.");
            }
            if (!item.pulpForTooth)
            {
                plan.values[item.label] = 0;
            }
        }
        std::vector<bool> present(plan.values.size());
        Scan(*project.mask, plan.values, present);
        bool mainPlanned = false;
        for (const auto& item : metadata.labels)
        {
            if ((single && item.label != metadata.activeLabel) ||
                (options.scope == Scope::Visible && !item.isVisible))
            {
                continue;
            }
            if (item.pulpForTooth)
            {
                Scan(
                    project.CanalMask(item.label),
                    SegmentationProjectIO::BinaryLayer(item.label),
                    present
                );
            }
            if (!present[item.label])
            {
                continue;
            }
            const bool main = nifti && !item.pulpForTooth;
            const int value = single || item.pulpForTooth ? 1 : item.label;
            const auto base =
                main ? QStringLiteral("segmentation") : QString("label-%1").arg(item.label);
            const auto name = base + "." + options.suffix;
            if (main)
            {
                plan.values[item.label] = value;
            }
            if (!main || !mainPlanned)
            {
                plan.parts.push_back({ name, main ? nullptr : &item });
                mainPlanned |= main;
            }
            QJsonObject entry{ { "id", item.label },
                               { "name", item.name },
                               { "color", item.color.name() },
                               { "isTooth", item.isTooth },
                               { "toothClass", item.toothClass },
                               { "pulpForTooth", item.pulpForTooth },
                               { "file", name } };
            if (nifti)
            {
                entry.insert("value", value);
            }
            plan.labels.append(entry);
        }
        if (plan.parts.empty())
        {
            throw std::runtime_error(
                single ? "The active label has no voxels."
                       : "No non-empty labels match the export selection."
            );
        }
        return plan;
    }

    void WriteMesh(
        const QString& path, const Project& project, const LabelMetaData& label, bool ply
    )
    {
        SegmentationMask storage;
        storage.mask = label.pulpForTooth ? project.pulpLayers.at(label.label).mask : project.mask;
        std::set<unsigned short> teeth;
        if (label.isTooth)
        {
            teeth.insert(label.label);
        }
        const auto meshes = LabelMeshBuilder::Build(
            storage,
            { label.label },
            teeth,
            label.pulpForTooth != 0,
            {},
            LabelMeshBuilder::Layout::SingleMesh
        );
        const auto& mesh = meshes.at(label.label).pieces.at(LabelMeshBuilder::Whole);
        const auto faces = mesh->GetNumberOfPolys();
        if (!faces || faces > std::numeric_limits<int>::max() ||
            mesh->GetNumberOfPoints() > std::numeric_limits<int>::max())
        {
            throw std::runtime_error("The surface is empty or too large to export.");
        }
        const auto write = [&](auto& writer) {
            writer->SetFileName(path.toUtf8().constData());
            writer->SetInputData(mesh);
            writer->SetFileTypeToBinary();
            if (!writer->Write() || writer->GetErrorCode() != vtkErrorCode::NoError)
            {
                throw std::runtime_error("Could not write the surface file.");
            }
        };
        if (ply)
        {
            vtkNew<vtkPLYWriter> writer;
            writer->SetDataByteOrderToLittleEndian();
            writer->SetColorModeToUniformPointColor();
            writer->SetColor(label.color.red(), label.color.green(), label.color.blue());
            write(writer);
        }
        else
        {
            vtkNew<vtkSTLWriter> writer;
            write(writer);
        }
        // Some VTK writers don't propagate short writes. Check the binary payload size.
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
        {
            throw std::runtime_error("Cannot verify the exported surface.");
        }
        qint64 expected = 84LL + 50LL * faces;
        if (ply)
        {
            // XYZ and RGB, optional float normals, then three int32 indices per triangle.
            int stride = 15;
            while (true)
            {
                const auto line = file.readLine();
                if (line.isEmpty())
                {
                    throw std::runtime_error("Incomplete PLY header.");
                }
                if (line.trimmed() == "end_header")
                {
                    break;
                }
                if (line.trimmed() == "property float nx")
                {
                    stride += 12;
                }
            }
            expected = file.pos() + qint64(stride) * mesh->GetNumberOfPoints() + 13LL * faces;
        }
        if (file.size() != expected)
        {
            throw std::runtime_error("Incomplete surface file. Check free disk space.");
        }
    }

    bool PublishFile(
        const QString& source,
        const QString& destination,
        const SegmentationExport::Progress& progress
    )
    {
        QFile input(source);
        QSaveFile output(destination);
        if (!input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly))
        {
            throw std::runtime_error("Cannot open the export file for writing.");
        }
        while (!input.atEnd())
        {
            const auto block = input.read(1024 * 1024);
            if (block.isEmpty() || output.write(block) != block.size())
            {
                throw std::runtime_error("Could not copy the exported data.");
            }
        }
        if (progress && !progress(1, 1))
        {
            return false;
        }
        if (input.error() != QFileDevice::NoError || !output.commit())
        {
            throw std::runtime_error("Could not commit the export file.");
        }
        return true;
    }
}

bool SegmentationExport::IsSupported(const QString& suffix)
{
    return Nifti(suffix) || suffix == "stl" || suffix == "ply";
}

SegmentationExport::Result SegmentationExport::Write(
    const QString& destination,
    const Project& project,
    const Options& options,
    const Progress& progress
)
{
    const bool single = options.scope == Scope::Active;
    const auto& suffix = options.suffix;
    const QFileInfo target(destination);
    if (!project.mask || !IsSupported(suffix) || !target.isAbsolute() ||
        (!single && options.scope != Scope::Visible && options.scope != Scope::All) ||
        (single && (target.isDir() || !destination.endsWith("." + suffix, Qt::CaseInsensitive))) ||
        (!single && !target.isDir()))
    {
        throw std::runtime_error("Invalid export destination or format.");
    }
    const auto plan = MakePlan(project, options);
    const auto total = static_cast<int>(plan.parts.size());
    const QDir parent(single ? target.absolutePath() : destination);
    QTemporaryDir staging(parent.filePath(".ctseg-export-XXXXXX"));
    if (!staging.isValid())
    {
        throw std::runtime_error("Cannot create a temporary folder at the export destination.");
    }
    // On Windows the NIfTI library opens narrow paths. Let Qt move each completed file
    // into the Unicode destination, keeping at most one extra file on the system drive.
    std::optional<QTemporaryDir> scratch;
#ifdef Q_OS_WIN
    if (staging.path().toUtf8().size() != staging.path().size())
    {
        scratch.emplace();
        if (!scratch->isValid())
        {
            throw std::runtime_error("Cannot create a temporary folder for export.");
        }
    }
#endif
    int completed = 0;
    for (const auto& part : plan.parts)
    {
        if (progress && !progress(completed, total))
        {
            return {};
        }
        const auto path = (scratch ? *scratch : staging).filePath(part.name);
        if (Nifti(suffix))
        {
            if (part.label)
            {
                SegmentationProjectIO::WriteNiftiMask(
                    path,
                    *project.mask,
                    project.CanalMask(part.label->label),
                    SegmentationProjectIO::BinaryLayer(part.label->label)
                );
            }
            else
            {
                SegmentationProjectIO::WriteNiftiMask(
                    path, *project.mask, *project.mask, plan.values
                );
            }
        }
        else
        {
            WriteMesh(path, project, *part.label, suffix == "ply");
        }
        if (single)
        {
            return PublishFile(path, destination, progress) ? Result{ destination, 1 } : Result{};
        }
        if (scratch && !QFile::rename(path, staging.filePath(part.name)))
        {
            throw std::runtime_error("Could not move the temporary export file.");
        }
        ++completed;
    }
    if (progress && !progress(total, total))
    {
        return {};
    }

    QJsonObject manifest{ { "format", suffix }, { "labels", plan.labels } };
    if (!Nifti(suffix))
    {
        manifest.insert("coordinates", "LPS");
        manifest.insert("units", "mm");
    }
    QSaveFile index(staging.filePath("labels.json"));
    const auto json = QJsonDocument(manifest).toJson();
    if (!index.open(QIODevice::WriteOnly) || index.write(json) != json.size() || !index.commit())
    {
        throw std::runtime_error("Could not write labels.json.");
    }
    const auto base = QString("segmentation-%1").arg(Nifti(suffix) ? "nifti" : suffix);
    auto output = parent.filePath(base);
    for (int i = 2; QFileInfo::exists(output); ++i)
    {
        output = parent.filePath(QString("%1-%2").arg(base).arg(i));
    }
    if (!QDir().rename(staging.path(), output))
    {
        throw std::runtime_error("Could not publish the export folder.");
    }
    staging.setAutoRemove(false);
    return { output, total };
}
