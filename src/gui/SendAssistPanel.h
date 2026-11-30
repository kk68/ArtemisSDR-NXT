#pragma once

#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QWidget>

class QComboBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSlider;

namespace AetherSDR {

// Send Assist: the docked text-to-speech panel under the waterfall, the
// transmit-side twin of CopyAssistPanel. A pure view: it emits intent and
// renders what it is given, links no network or audio code, and stays
// ThemeManager-free so it builds in the offscreen unit test. The controller
// owns the speech client, the TX keying and the settings.
class SendAssistPanel : public QWidget {
    Q_OBJECT
public:
    static constexpr int kMacroCount = 8;

    // Speech service state as the panel's light shows it. Down/Failed
    // enable the Start button; Starting/Loading/Ready disable it.
    enum class ServiceState { Unknown, Down, Starting, Loading, Ready, Failed };

    explicit SendAssistPanel(QWidget* parent = nullptr);

    // Voice picker: (id, label) pairs, cloned/designed first as the server
    // orders them. setCurrentVoice() with an unknown id adds a placeholder
    // entry so a remembered voice still reads right before the library loads.
    void setVoices(const QList<QPair<QString, QString>>& voices);
    void setCurrentVoice(const QString& id, const QString& fallbackLabel = QString());
    QString currentVoice() const;

    void setStyle(const QString& text);
    QString style() const;
    void setSpeedPct(int pct);
    int  speedPct() const;

    void setMacro(int idx, const QString& name, const QString& text);
    void setStatus(const QString& text);
    // Light + short label + Start button in the voice row; `detail` goes to
    // the tooltip (the server's own words, e.g. "Connection refused").
    void setServiceState(ServiceState state, const QString& detail);
    ServiceState serviceState() const { return m_serviceState; }
    // Speaking: Speak disabled, Stop lit. Busy: a render is in flight (Preview
    // disabled) without the transmitter keyed.
    void setSpeaking(bool on);
    void setBusy(bool on);
    void setTransmitAllowed(bool allowed);   // gate reflected on Speak + macros

    QString text() const;
    void setText(const QString& text);
    QPushButton* speakButton() const { return m_speak; }
    QPushButton* stopButton() const { return m_stop; }
    QPushButton* settingsButton() const { return m_settings; }
    QPushButton* serviceButton() const { return m_serviceStart; }
    QPushButton* macroButton(int idx) const;

signals:
    void speakRequested(const QString& text);
    void stopRequested();
    void previewRequested(const QString& text);
    void macroRequested(int idx);
    void voiceChanged(const QString& id);
    void styleChanged(const QString& text);
    void speedChanged(int pct);
    void settingsRequested();
    void qsoTrialRequested();
    void startServiceRequested();

protected:
    bool eventFilter(QObject* obj, QEvent* event) override;

private:
    QPlainTextEdit* m_text{nullptr};
    QPushButton*    m_speak{nullptr};
    QPushButton*    m_stop{nullptr};
    QPushButton*    m_preview{nullptr};
    QPushButton*    m_settings{nullptr};
    QComboBox*      m_voice{nullptr};
    QLineEdit*      m_style{nullptr};
    QSlider*        m_speed{nullptr};
    QLabel*         m_speedValue{nullptr};
    QLabel*         m_status{nullptr};
    QLabel*         m_serviceLed{nullptr};
    QLabel*         m_serviceText{nullptr};
    QPushButton*    m_serviceStart{nullptr};
    ServiceState    m_serviceState{ServiceState::Unknown};
    QPushButton*    m_macros[kMacroCount]{};
    QString         m_macroText[kMacroCount];
    bool            m_speaking{false};
    bool            m_busy{false};
    bool            m_txAllowed{true};

    void refreshButtons();
};

} // namespace AetherSDR
