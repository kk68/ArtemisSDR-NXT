#include "MainWindow.h"
#include "gui/QsoTrialDialog.h"
#include "gui/SendAssistController.h"
#include "gui/PanadapterApplet.h"
#include "models/MeterModel.h"
#include "models/RadioModel.h"
#include "models/SliceModel.h"
#include "models/TransmitModel.h"
#include <QTimer>
#include <memory>
#ifdef AETHER_ASR_ENABLED
#include "gui/CopyAssistController.h"
#endif

namespace AetherSDR {
void MainWindow::showQsoTrial()
{
#ifdef AETHER_ASR_ENABLED
    if (!m_sendAssistController) { return; }
    if (!m_copyAssistController) { showCopyAssist(); }
    if (!m_copyAssistController) { return; }
    if (m_copyAssistApplet) { m_copyAssistApplet->setCopyAssistVisible(true); }
    if (!m_qsoTrial) {
        m_qsoTrial = new QsoTrialDialog(this);
        trackPersistentDialog(m_qsoTrial);
        connect(m_sendAssistController, &QObject::destroyed, m_qsoTrial, &QObject::deleteLater);
        m_qsoTrial->setOwnCall(m_radioModel.callsign());
        connect(m_qsoTrial, &QsoTrialDialog::freshReceiveRequested,
                m_copyAssistController, &CopyAssistController::freshTrialReceive);
        connect(m_copyAssistController, &CopyAssistController::trialTranscript,
                m_qsoTrial, &QsoTrialDialog::receiveText);
        connect(m_copyAssistController, &CopyAssistController::trialActivity,
                m_qsoTrial, &QsoTrialDialog::receiveActivity);
        connect(m_copyAssistController, &CopyAssistController::trialReady,
                m_qsoTrial, &QsoTrialDialog::receiveReady);
        connect(m_copyAssistController, &CopyAssistController::trialInvalidated,
                m_qsoTrial, &QsoTrialDialog::invalidate);
        connect(m_qsoTrial, &QsoTrialDialog::stopRequested, this, [this] {
            if (m_sendAssistController) { m_sendAssistController->stop(); }
        });
        // Recheck at manual approval or the explicitly armed, bounded automatic
        // clarification. Both use the existing serialized Send Assist path.
        const auto available = [this] {
            SliceModel* rx = activeSlice();
            return m_sendAssistController && m_radioModel.isConnected()
                && m_radioModel.slices().size() == 1 && rx && m_radioModel.txSlice() == rx
                && (rx->mode() == QStringLiteral("USB") || rx->mode() == QStringLiteral("LSB"));
        };
        const auto context = [this] {
            SliceModel* rx = activeSlice();
            return rx ? QStringLiteral("%1:%2:%3").arg(rx->sliceId())
                .arg(rx->frequency(), 0, 'f', 9).arg(rx->mode()) : QString();
        };
        const auto observedContext = std::make_shared<QString>(context());
        const auto blocked = [this] {
            const TransmitModel& tx = m_radioModel.transmitModel();
            return !m_sendAssistController || m_sendAssistController->isSpeaking()
                || tx.isMox() || tx.isTuning() || tx.isTransmitting();
        };
        connect(m_qsoTrial, &QsoTrialDialog::approved, this,
                [this, available, blocked, context, observedContext](const QString& text) {
            if (available() && !blocked() && context() == *observedContext) {
                m_sendAssistController->speak(text);
                if (!m_sendAssistController->isSpeaking()) { m_qsoTrial->invalidate(); }
            }
            else { m_qsoTrial->invalidate(); }
        });
        const auto update = [this, available, blocked, context, observedContext] {
            if (*observedContext != context()) {
                *observedContext = context();
                m_qsoTrial->invalidate();
            }
            m_qsoTrial->setAvailable(available());
            m_qsoTrial->setBlocked(blocked());
        };
        connect(m_sendAssistController, &SendAssistController::stopped,
                m_qsoTrial, &QsoTrialDialog::invalidate);
        connect(m_sendAssistController, &SendAssistController::speakingChanged, m_qsoTrial, update);
        connect(&m_radioModel.transmitModel(), &TransmitModel::transmittingChanged, m_qsoTrial, update);
        connect(&m_radioModel.transmitModel(), &TransmitModel::moxChanged, m_qsoTrial, update);
        connect(&m_radioModel.transmitModel(), &TransmitModel::tuneChanged, m_qsoTrial, update);
        connect(&m_radioModel, &RadioModel::connectionStateChanged, m_qsoTrial, update);
        connect(&m_radioModel.meterModel(), &MeterModel::sLevelChanged, m_qsoTrial,
                [this, available](int slice, float dbm) {
            if (available() && activeSlice()->sliceId() == slice) { m_qsoTrial->observeMeter(dbm); }
        });
        // Mode/slice changes gate the view even if there are no meter samples.
        // Retunes already invalidate via CopyAssistController::onRetune.
        auto* timer = new QTimer(m_qsoTrial);
        timer->setInterval(100);
        connect(timer, &QTimer::timeout, m_qsoTrial, update);
        timer->start();
        update();
    }
    m_qsoTrial->show();
    m_qsoTrial->raise();
    m_qsoTrial->activateWindow();
#endif
}
}
