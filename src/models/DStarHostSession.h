// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Runs D-STAR receive inside the app for host-DSP radios (SunSDR): installs a
// slice IQ tap on the backend, demodulates on the IQ thread, and turns
// headers, messages and end-of-transmission into the same reports DStarModel
// already shows in the D-STAR page. No codec: voice frames are only counted.

#include <QObject>
#include <QString>

#include <memory>

namespace AetherSDR {

class DStarModel;
class IRadioBackend;

class DStarHostSession : public QObject {
    Q_OBJECT

public:
    explicit DStarHostSession(DStarModel* model, QObject* parent = nullptr);
    ~DStarHostSession() override;

    static bool compiledIn();
    bool start(IRadioBackend* backend, int sliceId, QString* error = nullptr);
    void stop();
    bool active() const { return m_backend != nullptr; }
    int sliceId() const { return m_sliceId; }

    struct Shared;   // shared with the IQ-thread tap; defined in the .cpp

signals:
    // GUI thread. ambe9 holds one 20 ms AMBE frame (9 bytes).
    void voiceFrame(int sliceId, const QByteArray& ambe9);

private:
    DStarModel* m_model;
    IRadioBackend* m_backend{nullptr};
    int m_sliceId{-1};
    std::shared_ptr<Shared> m_shared;
};

} // namespace AetherSDR
