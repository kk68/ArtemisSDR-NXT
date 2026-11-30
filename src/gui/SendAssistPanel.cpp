#include "gui/SendAssistPanel.h"
#include "core/TxKeyingMarker.h"
#include "gui/GuardedSlider.h"

#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>

namespace AetherSDR {

SendAssistPanel::SendAssistPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("SendAssistPanel"));
    setAccessibleName(tr("Send Assist"));
    setAccessibleDescription(tr("Text-to-speech: type an over, pick a voice, and Speak "
                                "keys the transmitter with the rendered speech."));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(4);

    // --- Text + transport ---------------------------------------------------
    auto* top = new QHBoxLayout;
    m_text = new QPlainTextEdit(this);
    m_text->setObjectName(QStringLiteral("SendAssistText"));
    m_text->setAccessibleName(tr("Text to speak"));
    m_text->setAccessibleDescription(tr("Enter speaks the text; Shift+Enter starts a new line"));
    m_text->setPlaceholderText(tr("Type what to say — Enter speaks, Shift+Enter for a new line"));
    m_text->setTabChangesFocus(true);
    m_text->installEventFilter(this);
    top->addWidget(m_text, 1);

    auto* transport = new QVBoxLayout;
    m_speak = new QPushButton(tr("Speak"), this);
    markTxKeying(m_speak);
    m_speak->setObjectName(QStringLiteral("SendAssistSpeak"));
    m_speak->setAccessibleName(tr("Speak and transmit"));
    m_speak->setToolTip(tr("Render the text and key the transmitter with it"));
    m_speak->setFocusPolicy(Qt::TabFocus);
    connect(m_speak, &QPushButton::clicked, this, [this] { emit speakRequested(text()); });
    transport->addWidget(m_speak);

    m_stop = new QPushButton(tr("Stop"), this);
    m_stop->setObjectName(QStringLiteral("SendAssistStop"));
    m_stop->setAccessibleName(tr("Stop speaking and unkey"));
    m_stop->setToolTip(tr("Stop playback and unkey the transmitter"));
    m_stop->setFocusPolicy(Qt::TabFocus);
    m_stop->setEnabled(false);
    connect(m_stop, &QPushButton::clicked, this, &SendAssistPanel::stopRequested);
    transport->addWidget(m_stop);

    m_preview = new QPushButton(tr("Preview"), this);
    m_preview->setObjectName(QStringLiteral("SendAssistPreview"));
    m_preview->setAccessibleName(tr("Preview locally"));
    m_preview->setToolTip(tr("Hear the text in the chosen voice without transmitting"));
    m_preview->setFocusPolicy(Qt::TabFocus);
    connect(m_preview, &QPushButton::clicked, this, [this] { emit previewRequested(text()); });
    transport->addWidget(m_preview);
    transport->addStretch(1);
    top->addLayout(transport);
    root->addLayout(top, 1);

    // --- Voice row ----------------------------------------------------------
    auto* voiceRow = new QHBoxLayout;
    auto* voiceLabel = new QLabel(tr("Voice:"), this);
    voiceRow->addWidget(voiceLabel);
    m_voice = new QComboBox(this);
    m_voice->setObjectName(QStringLiteral("SendAssistVoice"));
    m_voice->setAccessibleName(tr("Voice"));
    m_voice->setToolTip(tr("Which voice speaks. Add cloned and designed voices in settings."));
    m_voice->setMinimumWidth(180);
    m_voice->setFocusPolicy(Qt::TabFocus);
    connect(m_voice, &QComboBox::currentIndexChanged, this, [this](int) {
        emit voiceChanged(currentVoice());
    });
    voiceRow->addWidget(m_voice);

    voiceRow->addSpacing(12);
    auto* styleLabel = new QLabel(tr("Style:"), this);
    voiceRow->addWidget(styleLabel);
    m_style = new QLineEdit(this);
    m_style->setObjectName(QStringLiteral("SendAssistStyle"));
    m_style->setAccessibleName(tr("Delivery style"));
    m_style->setAccessibleDescription(tr("Plain-English direction, e.g. calm and unhurried"));
    m_style->setPlaceholderText(tr("calm, unhurried, slight smile"));
    m_style->setClearButtonEnabled(true);
    connect(m_style, &QLineEdit::editingFinished, this, [this] {
        emit styleChanged(m_style->text().trimmed());
    });
    voiceRow->addWidget(m_style, 1);

    voiceRow->addSpacing(12);
    auto* speedLabel = new QLabel(tr("Speed:"), this);
    voiceRow->addWidget(speedLabel);
    m_speed = new GuardedSlider(Qt::Horizontal, this);
    m_speed->setObjectName(QStringLiteral("SendAssistSpeed"));
    m_speed->setAccessibleName(tr("Speaking speed percent"));
    m_speed->setRange(50, 200);
    m_speed->setValue(100);
    m_speed->setSingleStep(5);
    m_speed->setFixedWidth(90);
    m_speed->setFocusPolicy(Qt::TabFocus);
    voiceRow->addWidget(m_speed);
    m_speedValue = new QLabel(tr("100%"), this);
    m_speedValue->setFixedWidth(40);
    voiceRow->addWidget(m_speedValue);
    connect(m_speed, &QSlider::valueChanged, this, [this](int pct) {
        m_speedValue->setText(tr("%1%").arg(pct));
    });
    connect(m_speed, &QSlider::sliderReleased, this, [this] { emit speedChanged(m_speed->value()); });
    connect(m_speed, &QSlider::actionTriggered, this, [this](int action) {
        if (action != QAbstractSlider::SliderMove) {
            emit speedChanged(m_speed->value());
        }
    });

    // --- Speech service light + Start ---------------------------------------
    voiceRow->addSpacing(12);
    m_serviceLed = new QLabel(QString::fromUtf8("●"), this);
    m_serviceLed->setObjectName(QStringLiteral("SendAssistServiceLed"));
    m_serviceLed->setAccessibleName(tr("Speech service light"));
    voiceRow->addWidget(m_serviceLed);
    m_serviceText = new QLabel(this);
    m_serviceText->setObjectName(QStringLiteral("SendAssistServiceState"));
    m_serviceText->setAccessibleName(tr("Speech service state"));
    voiceRow->addWidget(m_serviceText);
    m_serviceStart = new QPushButton(tr("Start TTS"), this);
    m_serviceStart->setObjectName(QStringLiteral("SendAssistServiceStart"));
    m_serviceStart->setAccessibleName(tr("Start the local speech service"));
    m_serviceStart->setFocusPolicy(Qt::TabFocus);
    connect(m_serviceStart, &QPushButton::clicked, this, &SendAssistPanel::startServiceRequested);
    voiceRow->addWidget(m_serviceStart);
    setServiceState(ServiceState::Unknown, QString());

    voiceRow->addSpacing(12);
    m_settings = new QPushButton(QString::fromUtf8("⚙"), this);
    m_settings->setObjectName(QStringLiteral("SendAssistSettings"));
    m_settings->setAccessibleName(tr("Send Assist settings"));
    m_settings->setToolTip(tr("Speech server, voice library, phonetics and macros"));
    m_settings->setFocusPolicy(Qt::TabFocus);
    connect(m_settings, &QPushButton::clicked, this, &SendAssistPanel::settingsRequested);
    voiceRow->addWidget(m_settings);
    root->addLayout(voiceRow);

    // --- Macro row ----------------------------------------------------------
    auto* macroRow = new QHBoxLayout;
    for (int i = 0; i < kMacroCount; ++i) {
        m_macros[i] = new QPushButton(tr("M%1").arg(i + 1), this);
        markTxKeying(m_macros[i]);
        m_macros[i]->setObjectName(QStringLiteral("SendAssistMacro%1").arg(i + 1));
        m_macros[i]->setAccessibleName(tr("Speak macro %1").arg(i + 1));
        m_macros[i]->setToolTip(tr("Empty — set the text in settings"));
        m_macros[i]->setFocusPolicy(Qt::TabFocus);
        m_macros[i]->setEnabled(false);
        connect(m_macros[i], &QPushButton::clicked, this, [this, i] { emit macroRequested(i); });
        macroRow->addWidget(m_macros[i]);
    }
#ifdef AETHER_ASR_ENABLED
    auto* trial = new QPushButton(tr("QSO trial…"), this);
    trial->setObjectName(QStringLiteral("QsoTrialOpen"));
    connect(trial, &QPushButton::clicked, this, &SendAssistPanel::qsoTrialRequested);
    macroRow->addWidget(trial);
#endif
    macroRow->addStretch(1);
    m_status = new QLabel(tr("Idle"), this);
    m_status->setObjectName(QStringLiteral("SendAssistStatus"));
    m_status->setAccessibleName(tr("Send Assist status"));
    macroRow->addWidget(m_status);
    root->addLayout(macroRow);

    refreshButtons();
}

bool SendAssistPanel::eventFilter(QObject* obj, QEvent* event)
{
    if (obj == m_text && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        const bool enter = ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter;
        if (enter && !(ke->modifiers() & Qt::ShiftModifier)) {
            if (m_speak->isEnabled()) {
                emit speakRequested(text());
            }
            return true;
        }
    }
    return QWidget::eventFilter(obj, event);
}

void SendAssistPanel::setVoices(const QList<QPair<QString, QString>>& voices)
{
    const QString keep = currentVoice();
    const QSignalBlocker block(m_voice);
    m_voice->clear();
    for (const auto& v : voices) {
        m_voice->addItem(v.second, v.first);
    }
    if (!keep.isEmpty()) {
        const int idx = m_voice->findData(keep);
        if (idx >= 0) {
            m_voice->setCurrentIndex(idx);
        }
    }
}

void SendAssistPanel::setCurrentVoice(const QString& id, const QString& fallbackLabel)
{
    if (id.isEmpty()) {
        return;
    }
    const QSignalBlocker block(m_voice);
    int idx = m_voice->findData(id);
    if (idx < 0) {
        m_voice->addItem(fallbackLabel.isEmpty() ? id : fallbackLabel, id);
        idx = m_voice->count() - 1;
    }
    m_voice->setCurrentIndex(idx);
}

QString SendAssistPanel::currentVoice() const
{
    return m_voice->currentData().toString();
}

void SendAssistPanel::setStyle(const QString& text)
{
    const QSignalBlocker block(m_style);
    m_style->setText(text);
}

QString SendAssistPanel::style() const
{
    return m_style->text().trimmed();
}

void SendAssistPanel::setSpeedPct(int pct)
{
    const QSignalBlocker block(m_speed);
    m_speed->setValue(pct);
    m_speedValue->setText(tr("%1%").arg(m_speed->value()));
}

int SendAssistPanel::speedPct() const
{
    return m_speed->value();
}

void SendAssistPanel::setMacro(int idx, const QString& name, const QString& text)
{
    if (idx < 0 || idx >= kMacroCount) {
        return;
    }
    m_macroText[idx] = text.trimmed();
    const QString label = name.trimmed().isEmpty() ? tr("M%1").arg(idx + 1) : name.trimmed();
    m_macros[idx]->setText(label);
    m_macros[idx]->setToolTip(m_macroText[idx].isEmpty()
                                  ? tr("Empty — set the text in settings")
                                  : m_macroText[idx]);
    refreshButtons();
}

void SendAssistPanel::setStatus(const QString& text)
{
    m_status->setText(text);
}

void SendAssistPanel::setServiceState(ServiceState state, const QString& detail)
{
    m_serviceState = state;
    // Fixed colours on purpose: this panel is ThemeManager-free so the
    // offscreen test can build it, and a traffic light reads the same in
    // every theme.
    const char* colour = "#8a93a5";
    QString label;
    QString button = tr("Start TTS");
    bool startable = true;
    switch (state) {
    case ServiceState::Unknown:  label = tr("TTS: checking…"); colour = "#8a93a5"; break;
    case ServiceState::Down:     label = tr("TTS: down");      colour = "#d9534f"; break;
    case ServiceState::Starting: label = tr("TTS: starting…"); colour = "#e0a53a"; startable = false; button = tr("Starting…"); break;
    case ServiceState::Loading:  label = tr("TTS: loading…");  colour = "#e0a53a"; startable = false; button = tr("Loading…"); break;
    case ServiceState::Ready:    label = tr("TTS: ready");     colour = "#4caf50"; startable = false; button = tr("TTS up"); break;
    case ServiceState::Failed:   label = tr("TTS: failed");    colour = "#d9534f"; break;
    }
    m_serviceLed->setStyleSheet(QStringLiteral("QLabel { color: %1; font-size: 15px; background: transparent; }")
                                    .arg(QLatin1String(colour)));
    m_serviceText->setText(label);
    m_serviceStart->setText(button);
    m_serviceStart->setEnabled(startable);
    const QString tip = detail.trimmed().isEmpty() ? label : QStringLiteral("%1\n%2").arg(label, detail.trimmed());
    m_serviceLed->setToolTip(tip);
    m_serviceText->setToolTip(tip);
    m_serviceStart->setToolTip(startable
        ? tr("Launch the local speech service in WSL (first start installs the runtime and downloads the models)")
        : tip);
}

void SendAssistPanel::setSpeaking(bool on)
{
    m_speaking = on;
    refreshButtons();
}

void SendAssistPanel::setBusy(bool on)
{
    m_busy = on;
    refreshButtons();
}

void SendAssistPanel::setTransmitAllowed(bool allowed)
{
    m_txAllowed = allowed;
    refreshButtons();
}

void SendAssistPanel::refreshButtons()
{
    const bool canSpeak = m_txAllowed && !m_speaking && !m_busy;
    m_speak->setEnabled(canSpeak);
    m_stop->setEnabled(m_speaking || m_busy);
    m_preview->setEnabled(!m_speaking && !m_busy);
    for (int i = 0; i < kMacroCount; ++i) {
        m_macros[i]->setEnabled(canSpeak && !m_macroText[i].isEmpty());
    }
}

QString SendAssistPanel::text() const
{
    return m_text->toPlainText().trimmed();
}

void SendAssistPanel::setText(const QString& text)
{
    m_text->setPlainText(text);
}

QPushButton* SendAssistPanel::macroButton(int idx) const
{
    return (idx >= 0 && idx < kMacroCount) ? m_macros[idx] : nullptr;
}

} // namespace AetherSDR
