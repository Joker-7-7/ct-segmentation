#pragma once
#include <QColor>
#include <QString>
#include <vector>
#include <cstdint>

// Palette and color identities ported from dentomatic-desktop LabelMetaData.
// Zero is background; duplicate palette colors share the first color identity.
struct LabelMetaData
{
    using LabelType = std::uint16_t;
    LabelType label = 0;
    QString name;
    QColor color;
    bool isVisible = true;
    // Both dental models mark teeth explicitly. Names and palette IDs can be reused by hand.
    bool isTooth = false;
    // ToothSeg class 1..32, independent of the palette ID. Zero for all other labels.
    int toothClass = 0;
    // EndoPlanner overlay for this ToothSeg class. Zero for all other labels.
    int pulpForTooth = 0;
    static const std::vector<QColor>& Palette();
    static LabelType EncodeColor(const QColor& color);
};
