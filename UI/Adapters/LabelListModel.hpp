#pragma once
#include "Backend/Segmentation/LabelMetaData.hpp"
#include <QAbstractListModel>
#include <QVariantList>

// GUI-thread model. Render commands receive value copies, never model references.
class LabelListModel final : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int activeLabel READ activeLabel NOTIFY activeLabelChanged)
    Q_PROPERTY(QVariantMap activeItem READ activeItem NOTIFY activeItemChanged)
    Q_PROPERTY(QVariantList palette READ palette CONSTANT)
public:
    enum Role
    {
        CaptionRole = Qt::UserRole + 1,
        ColorRole,
        LabelRole,
        VisibilityRole,
        IsToothRole,
        ToothClassRole,
        PulpForToothRole
    };
    explicit LabelListModel(QObject* parent = nullptr) :
        QAbstractListModel(parent)
    {
        connect(this, &LabelListModel::activeLabelChanged, this, &LabelListModel::activeItemChanged);
        connect(this, &LabelListModel::labelsChanged, this, &LabelListModel::activeItemChanged);
    }
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    int activeLabel() const
    {
        return activeLabel_;
    }
    QVariantMap activeItem() const;
    QVariantList palette() const;
    const std::vector<LabelMetaData>& items() const
    {
        return items_;
    }
    Q_INVOKABLE int add(QColor color);
    Q_INVOKABLE void select(int label);
    Q_INVOKABLE void rename(int label, QString name);
    Q_INVOKABLE void setVisible(int label, bool visible);
    Q_INVOKABLE void setGroupVisible(const QList<int>& labels, bool visible);
    Q_INVOKABLE void remove(int label);
    Q_INVOKABLE bool containsColor(QColor color) const;
    void clear();
    void replace(std::vector<LabelMetaData> items, int selected = 0);
    void restoreEdit(std::vector<LabelMetaData> items, int selected);
signals:
    void activeLabelChanged();
    void activeItemChanged();
    void labelsChanged(int removedLabel = 0);

private:
    int rowFor(int label) const;
    int activeLabel_ = 0;
    std::vector<LabelMetaData> items_;
};
