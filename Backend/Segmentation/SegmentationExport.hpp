#pragma once

#include <QString>
#include <functional>

namespace SegmentationProjectIO
{
    struct Project;
}

namespace SegmentationExport
{
    enum class Scope
    {
        Active,
        Visible,
        All
    };

    struct Options
    {
        QString suffix;
        Scope scope = Scope::Active;
    };

    struct Result
    {
        QString path;
        int files = 0;
    };

    // Called on the I/O worker between files and before publication. False cancels the export.
    using Progress = std::function<bool(int completed, int total)>;

    bool IsSupported(const QString& suffix);

    // Active writes one file. Visible and All create a new directory inside destination.
    // Use a detached snapshot. Errors throw and cancellation returns an empty result.
    [[nodiscard]] Result Write(
        const QString& destination,
        const SegmentationProjectIO::Project& project,
        const Options& options,
        const Progress& progress = {}
    );
}
