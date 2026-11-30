#pragma once

#include <QWidget>
#include <QPointer>
#include <QList>

class QComboBox;
class QPushButton;
class QSlider;
class QLabel;

namespace AetherSDR {
class SliceModel;

// Per-receiver WDSP NNR controls shared by every ADSP surface.
class HostNoiseReductionWidget : public QWidget {
    Q_OBJECT
public:
    explicit HostNoiseReductionWidget(QWidget* parent = nullptr);
    void setSlices(const QList<SliceModel*>& slices, bool available);
    void selectSlice(int id);

private:
    SliceModel* selectedSlice() const;
    void sync();
    QComboBox* m_receiver;
    QPushButton* m_enable;
    QSlider* m_level;
    QLabel* m_value;
    QList<QPointer<SliceModel>> m_slices;
    QList<QMetaObject::Connection> m_connections;
};
} // namespace AetherSDR
