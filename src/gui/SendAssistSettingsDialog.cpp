#include "tts/HamSpeechText.h"
#include "gui/SendAssistSettingsDialog.h"
#include "gui/GuardedSlider.h"

#include "tts/TtsClient.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QVBoxLayout>

namespace AetherSDR {

namespace {
constexpr int kKindRole = Qt::UserRole + 1;
constexpr int kBuiltinRole = Qt::UserRole + 2;
constexpr int kNameRole = Qt::UserRole + 3;
} // namespace

SendAssistSettingsDialog::SendAssistSettingsDialog(QWidget* parent)
    : PersistentDialog(tr("Send Assist Settings"),
                       QStringLiteral("SendAssistSettingsDialogGeometry"),
                       parent, /*toolWindow=*/true)
{
    setObjectName(QStringLiteral("SendAssistSettingsDialog"));

    auto* root = new QVBoxLayout(bodyWidget());

    // --- Server -------------------------------------------------------------
    auto* serverBox = new QGroupBox(tr("Speech server"), this);
    auto* serverForm = new QFormLayout(serverBox);
    serverForm->setLabelAlignment(Qt::AlignRight);
    auto* urlRow = new QHBoxLayout;
    m_serverUrl = new QLineEdit(this);
    m_serverUrl->setObjectName(QStringLiteral("SendAssistServerUrl"));
    m_serverUrl->setAccessibleName(tr("Speech server URL"));
    m_serverUrl->setAccessibleDescription(tr("Base URL of an OpenAI-compatible speech server"));
    m_serverUrl->setPlaceholderText(QStringLiteral("http://127.0.0.1:17865"));
    m_serverUrl->setMinimumWidth(280);
    connect(m_serverUrl, &QLineEdit::editingFinished, this, [this] {
        emit serverUrlChanged(m_serverUrl->text().trimmed());
    });
    urlRow->addWidget(m_serverUrl, 1);
    m_startService = new QPushButton(tr("Start local service"), this);
    m_startService->setAccessibleName(tr("Start the local speech service"));
    m_startService->setToolTip(tr("Launch tts_server.py in WSL (installs the runtime and "
                                  "downloads the models on first use)"));
    connect(m_startService, &QPushButton::clicked, this,
            &SendAssistSettingsDialog::startServiceRequested);
    urlRow->addWidget(m_startService);
    serverForm->addRow(tr("URL:"), urlRow);
    m_serverStatus = new QLabel(tr("Not checked"), this);
    m_serverStatus->setAccessibleName(tr("Speech server status"));
    m_serverStatus->setWordWrap(true);
    serverForm->addRow(tr("Status:"), m_serverStatus);
    root->addWidget(serverBox);

    // --- Voice library ------------------------------------------------------
    auto* libBox = new QGroupBox(tr("Voice library"), this);
    auto* libOuter = new QVBoxLayout(libBox);
    auto* libLayout = new QHBoxLayout;
    libOuter->addLayout(libLayout);
    m_voices = new QListWidget(this);
    m_voices->setObjectName(QStringLiteral("SendAssistVoiceList"));
    m_voices->setAccessibleName(tr("Voices"));
    m_voices->setMinimumHeight(160);
    connect(m_voices, &QListWidget::currentRowChanged, this,
            [this](int) { refreshLibraryButtons(); });
    connect(m_voices, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        if (!selectedVoice().isEmpty()) {
            emit previewVoiceRequested(selectedVoice());
        }
    });
    libLayout->addWidget(m_voices, 1);

    auto* libButtons = new QVBoxLayout;
    auto addButton = [this, libButtons](QPushButton*& slot, const QString& text,
                                        const QString& tip) {
        slot = new QPushButton(text, this);
        slot->setAccessibleName(text);
        slot->setToolTip(tip);
        libButtons->addWidget(slot);
    };
    addButton(m_refresh, tr("Refresh"), tr("Reload the voice list from the server"));
    connect(m_refresh, &QPushButton::clicked, this, &SendAssistSettingsDialog::refreshVoicesRequested);
    addButton(m_preview, tr("Preview"), tr("Hear a sample sentence in the selected voice"));
    connect(m_preview, &QPushButton::clicked, this, [this] {
        if (!selectedVoice().isEmpty()) {
            emit previewVoiceRequested(selectedVoice());
        }
    });
    addButton(m_design, tr("Design…"), tr("Invent a new voice from a written description"));
    connect(m_design, &QPushButton::clicked, this, &SendAssistSettingsDialog::onDesign);
    addButton(m_cloneFile, tr("Clone from file…"),
              tr("Clone a voice you have the right to use from a 10–30 s recording"));
    connect(m_cloneFile, &QPushButton::clicked, this, &SendAssistSettingsDialog::onCloneFile);
    addButton(m_record, tr("Record my voice…"),
              tr("Read a short passage into your microphone and clone your own voice"));
    connect(m_record, &QPushButton::clicked, this, &SendAssistSettingsDialog::onRecord);
    addButton(m_styledCopy, tr("Styled copy…"),
              tr("Same voice, different delivery: a named variant with its own style prompt"));
    connect(m_styledCopy, &QPushButton::clicked, this, &SendAssistSettingsDialog::onStyledCopy);
    addButton(m_delete, tr("Delete"), tr("Remove the selected voice from the library"));
    connect(m_delete, &QPushButton::clicked, this, &SendAssistSettingsDialog::onDelete);
    libButtons->addStretch(1);
    libLayout->addLayout(libButtons);
    m_libraryStatus = new QLabel(tr("Voices you clone must be your own or used with the "
                                    "speaker's permission."), this);
    m_libraryStatus->setWordWrap(true);
    m_libraryStatus->setAccessibleName(tr("Voice library status"));
    libOuter->addWidget(m_libraryStatus);
    root->addWidget(libBox);

    // --- Text preparation ---------------------------------------------------
    auto* textBox = new QGroupBox(tr("How text is spoken"), this);
    auto* textLayout = new QVBoxLayout(textBox);
    auto addCheck = [this, textLayout](QCheckBox*& slot, const QString& text, const QString& tip) {
        slot = new QCheckBox(text, this);
        slot->setAccessibleName(text);
        slot->setToolTip(tip);
        connect(slot, &QCheckBox::toggled, this, [this](bool) { emit phoneticsChanged(); });
        textLayout->addWidget(slot);
    };
    addCheck(m_phonetic, tr("Spell callsigns phonetically (W1AW → Whiskey One Alpha Whiskey)"),
             tr("Any upper-case token mixing letters and digits"));
    addCheck(m_digits, tr("Speak frequencies and reports digit by digit (7.188, 59)"),
             tr("Three or more digits, decimals, and two-digit signal reports"));
    addCheck(m_initialisms, tr("Spell Q-codes and initialisms (CQ, QSL, SSB); 73 as seventy-three"),
             tr("Common ham abbreviations read the way operators say them"));
    addCheck(m_niner, tr("Say “niner” for nine"), tr("Aviation-style nine"));
    auto* pronunciations = new QPushButton(tr("Pronunciation overrides…"), this);
    pronunciations->setObjectName(QStringLiteral("SendAssistPronunciations"));
    pronunciations->setAccessibleName(tr("Edit ham pronunciation overrides"));
    pronunciations->setToolTip(tr("Choose exactly how a token is spoken, for example QRZ = cue ar zet"));
    connect(pronunciations, &QPushButton::clicked, this, &SendAssistSettingsDialog::onPronunciations);
    textLayout->addWidget(pronunciations);
    m_pronunciationStatus = new QLabel(tr("QRZ uses cue ar zet by default. Callsign Z uses Zulu."), this);
    m_pronunciationStatus->setWordWrap(true);
    m_pronunciationStatus->setAccessibleName(tr("Pronunciation rules status"));
    textLayout->addWidget(m_pronunciationStatus);
    root->addWidget(textBox);

    // --- Output -------------------------------------------------------------
    auto* outBox = new QGroupBox(tr("Transmit"), this);
    auto* outForm = new QFormLayout(outBox);
    outForm->setLabelAlignment(Qt::AlignRight);
    auto* levelRow = new QHBoxLayout;
    m_level = new GuardedSlider(Qt::Horizontal, this);
    m_level->setObjectName(QStringLiteral("SendAssistLevel"));
    m_level->setAccessibleName(tr("Speech level into the transmit chain, dB"));
    m_level->setRange(-30, 0);
    m_level->setValue(-6);
    m_level->setFocusPolicy(Qt::TabFocus);
    levelRow->addWidget(m_level, 1);
    m_levelValue = new QLabel(tr("-6 dB"), this);
    m_levelValue->setFixedWidth(52);
    levelRow->addWidget(m_levelValue);
    connect(m_level, &QSlider::valueChanged, this, [this](int db) {
        m_levelValue->setText(tr("%1 dB").arg(db));
    });
    connect(m_level, &QSlider::sliderReleased, this, [this] { emit levelDbChanged(m_level->value()); });
    connect(m_level, &QSlider::actionTriggered, this, [this](int action) {
        if (action != QAbstractSlider::SliderMove) {
            emit levelDbChanged(m_level->value());
        }
    });
    outForm->addRow(tr("Level:"), levelRow);
    m_tail = new QSpinBox(this);
    m_tail->setObjectName(QStringLiteral("SendAssistTail"));
    m_tail->setAccessibleName(tr("Silence held after the last word before unkeying, milliseconds"));
    m_tail->setRange(0, 3000);
    m_tail->setSingleStep(50);
    m_tail->setValue(300);
    m_tail->setSuffix(tr(" ms"));
    connect(m_tail, &QSpinBox::editingFinished, this, [this] { emit tailMsChanged(m_tail->value()); });
    outForm->addRow(tr("Tail:"), m_tail);
    root->addWidget(outBox);

    // --- Macros -------------------------------------------------------------
    auto* macroBox = new QGroupBox(tr("Macros"), this);
    auto* macroForm = new QFormLayout(macroBox);
    macroForm->setLabelAlignment(Qt::AlignRight);
    for (int i = 0; i < kMacroCount; ++i) {
        auto* row = new QHBoxLayout;
        m_macroName[i] = new QLineEdit(this);
        m_macroName[i]->setObjectName(QStringLiteral("SendAssistMacroName%1").arg(i + 1));
        m_macroName[i]->setAccessibleName(tr("Macro %1 button label").arg(i + 1));
        m_macroName[i]->setPlaceholderText(tr("Label"));
        m_macroName[i]->setMaximumWidth(110);
        row->addWidget(m_macroName[i]);
        m_macroText[i] = new QLineEdit(this);
        m_macroText[i]->setObjectName(QStringLiteral("SendAssistMacroText%1").arg(i + 1));
        m_macroText[i]->setAccessibleName(tr("Macro %1 text to speak").arg(i + 1));
        m_macroText[i]->setPlaceholderText(tr("CQ CQ CQ this is …"));
        row->addWidget(m_macroText[i], 1);
        const auto emitMacro = [this, i] {
            emit macroChanged(i, m_macroName[i]->text().trimmed(), m_macroText[i]->text().trimmed());
        };
        connect(m_macroName[i], &QLineEdit::editingFinished, this, emitMacro);
        connect(m_macroText[i], &QLineEdit::editingFinished, this, emitMacro);
        macroForm->addRow(tr("M%1:").arg(i + 1), row);
    }
    root->addWidget(macroBox);

    refreshLibraryButtons();
}

// ---------------------------------------------------------------- server ---
void SendAssistSettingsDialog::setServerUrl(const QString& url)
{
    const QSignalBlocker block(m_serverUrl);
    m_serverUrl->setText(url);
}

QString SendAssistSettingsDialog::serverUrl() const
{
    return m_serverUrl->text().trimmed();
}

void SendAssistSettingsDialog::setServerStatus(const QString& text)
{
    m_serverStatus->setText(text);
}

// --------------------------------------------------------------- library ---
void SendAssistSettingsDialog::setVoices(const QList<TtsVoice>& voices)
{
    const QString keep = selectedVoice();
    const QSignalBlocker block(m_voices);
    m_voices->clear();
    for (const TtsVoice& v : voices) {
        QString kind = v.kind;
        if (!kind.isEmpty()) {
            kind[0] = kind[0].toUpper();
        }
        auto* item = new QListWidgetItem(QStringLiteral("%1  —  %2 (%3)")
                                             .arg(v.name, kind, v.engine));
        item->setData(Qt::UserRole, v.id);
        item->setData(kKindRole, v.kind);
        item->setData(kBuiltinRole, v.builtin);
        item->setData(kNameRole, v.name);
        QString tip = v.description;
        if (!v.style.isEmpty()) {
            tip += tr("\nStyle: %1").arg(v.style);
        }
        item->setToolTip(tip);
        m_voices->addItem(item);
        if (v.id == keep) {
            m_voices->setCurrentItem(item);
        }
    }
    refreshLibraryButtons();
}

QString SendAssistSettingsDialog::selectedVoice() const
{
    auto* item = m_voices->currentItem();
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void SendAssistSettingsDialog::setLibraryStatus(const QString& text)
{
    m_libraryStatus->setText(text);
}

void SendAssistSettingsDialog::refreshLibraryButtons()
{
    auto* item = m_voices->currentItem();
    const bool any = item != nullptr;
    const bool builtin = any && item->data(kBuiltinRole).toBool();
    m_preview->setEnabled(any);
    m_styledCopy->setEnabled(any);
    m_delete->setEnabled(any && !builtin);
}

bool SendAssistSettingsDialog::promptForm(const QString& title, const QStringList& labels,
                                          QStringList& values, const QList<bool>& multiline)
{
    PersistentDialog dialog(title, QString(), this);
    auto* layout = new QVBoxLayout(dialog.bodyWidget());
    auto* form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignRight);
    QList<QWidget*> editors;
    for (int i = 0; i < labels.size(); ++i) {
        const QString initial = i < values.size() ? values.at(i) : QString();
        if (i < multiline.size() && multiline.at(i)) {
            auto* edit = new QPlainTextEdit(&dialog);
            edit->setPlainText(initial);
            edit->setMinimumSize(360, 80);
            edit->setAccessibleName(labels.at(i));
            editors << edit;
            form->addRow(labels.at(i), edit);
        } else {
            auto* edit = new QLineEdit(initial, &dialog);
            edit->setMinimumWidth(360);
            edit->setAccessibleName(labels.at(i));
            editors << edit;
            form->addRow(labels.at(i), edit);
        }
    }
    layout->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted) {
        return false;
    }
    values.clear();
    for (QWidget* w : editors) {
        if (auto* line = qobject_cast<QLineEdit*>(w)) {
            values << line->text().trimmed();
        } else if (auto* text = qobject_cast<QPlainTextEdit*>(w)) {
            values << text->toPlainText().trimmed();
        }
    }
    return true;
}

void SendAssistSettingsDialog::setPronunciations(const QString& text)
{
    m_pronunciations = text;
}

void SendAssistSettingsDialog::onPronunciations()
{
    QStringList values{m_pronunciations};
    QString label = tr("One TOKEN = spoken words per line. Empty restores built-ins.\n"
                       "Example: QRZ = cue ar zet\n"
                       "Use Preview in the main panel to hear your text.");
    while (promptForm(tr("Ham pronunciations"), {label}, values, {true})) {
        QHash<QString, QString> parsed;
        QString error;
        if (!hamParsePronunciations(values.first(), &parsed, &error)) {
            label = tr("Not saved: %1\nCorrect the entry below or Cancel.").arg(error);
            continue;
        }
        m_pronunciations = values.first();
        m_pronunciationStatus->setText(tr("%1 custom pronunciation(s). QRZ defaults to cue ar zet.")
                                          .arg(parsed.size()));
        emit phoneticsChanged();
        break;
    }
}

void SendAssistSettingsDialog::onDesign()
{
    QStringList values{QString(), QString(), QString()};
    if (!promptForm(tr("Design a voice"),
                    {tr("Name:"), tr("Describe the voice:"), tr("Default style:")},
                    values, {false, true, false})) {
        return;
    }
    if (values.at(0).isEmpty() || values.at(1).isEmpty()) {
        setLibraryStatus(tr("A designed voice needs a name and a description."));
        return;
    }
    emit designVoiceRequested(values.at(0), values.at(1), values.at(2));
}

void SendAssistSettingsDialog::onCloneFile()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Reference recording (10–30 s of one speaker)"), QString(),
        tr("Audio files (*.wav *.flac *.ogg *.mp3);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QStringList values{QString(), QString()};
    if (!promptForm(tr("Clone a voice"),
                    {tr("Name:"), tr("What is said in the clip (optional, improves the clone):")},
                    values, {false, true})) {
        return;
    }
    if (values.at(0).isEmpty()) {
        setLibraryStatus(tr("A cloned voice needs a name."));
        return;
    }
    emit cloneFileRequested(values.at(0), path, values.at(1));
}

void SendAssistSettingsDialog::onRecord()
{
    QStringList values{
        tr("My voice"),
        tr("CQ CQ CQ, this is my station calling CQ and standing by. The weather here is "
           "fine today, the antenna is a dipole at forty feet, and the rig is running about "
           "a hundred watts into it. Thanks for the call, back to you."),
    };
    if (!promptForm(tr("Record my voice"),
                    {tr("Name:"), tr("Read this aloud when recording starts:")},
                    values, {false, true})) {
        return;
    }
    if (values.at(0).isEmpty()) {
        setLibraryStatus(tr("The recorded voice needs a name."));
        return;
    }
    emit recordVoiceRequested(values.at(0), values.at(1));
}

void SendAssistSettingsDialog::onStyledCopy()
{
    auto* item = m_voices->currentItem();
    if (item == nullptr) {
        return;
    }
    const QString base = item->data(kNameRole).toString();
    QStringList values{tr("%1 (contest)").arg(base), tr("Fast, crisp, energetic contest delivery.")};
    if (!promptForm(tr("Styled copy of %1").arg(base),
                    {tr("Name:"), tr("Style prompt:")}, values, {false, true})) {
        return;
    }
    if (values.at(0).isEmpty()) {
        return;
    }
    emit styledCopyRequested(selectedVoice(), values.at(0), values.at(1));
}

void SendAssistSettingsDialog::onDelete()
{
    const QString id = selectedVoice();
    if (!id.isEmpty()) {
        emit deleteVoiceRequested(id);
    }
}

// ------------------------------------------------------------ phonetics ---
void SendAssistSettingsDialog::setPhoneticCallsigns(bool on) { const QSignalBlocker b(m_phonetic); m_phonetic->setChecked(on); }
bool SendAssistSettingsDialog::phoneticCallsigns() const { return m_phonetic->isChecked(); }
void SendAssistSettingsDialog::setSpokenDigits(bool on) { const QSignalBlocker b(m_digits); m_digits->setChecked(on); }
bool SendAssistSettingsDialog::spokenDigits() const { return m_digits->isChecked(); }
void SendAssistSettingsDialog::setSpellInitialisms(bool on) { const QSignalBlocker b(m_initialisms); m_initialisms->setChecked(on); }
bool SendAssistSettingsDialog::spellInitialisms() const { return m_initialisms->isChecked(); }
void SendAssistSettingsDialog::setNiner(bool on) { const QSignalBlocker b(m_niner); m_niner->setChecked(on); }
bool SendAssistSettingsDialog::niner() const { return m_niner->isChecked(); }

// --------------------------------------------------------------- output ---
void SendAssistSettingsDialog::setLevelDb(int db)
{
    const QSignalBlocker block(m_level);
    m_level->setValue(db);
    m_levelValue->setText(tr("%1 dB").arg(m_level->value()));
}

int SendAssistSettingsDialog::levelDb() const { return m_level->value(); }

void SendAssistSettingsDialog::setTailMs(int ms)
{
    const QSignalBlocker block(m_tail);
    m_tail->setValue(ms);
}

int SendAssistSettingsDialog::tailMs() const { return m_tail->value(); }

// --------------------------------------------------------------- macros ---
void SendAssistSettingsDialog::setMacro(int idx, const QString& name, const QString& text)
{
    if (idx < 0 || idx >= kMacroCount) {
        return;
    }
    const QSignalBlocker b1(m_macroName[idx]);
    const QSignalBlocker b2(m_macroText[idx]);
    m_macroName[idx]->setText(name);
    m_macroText[idx]->setText(text);
}

QString SendAssistSettingsDialog::macroName(int idx) const
{
    return (idx >= 0 && idx < kMacroCount) ? m_macroName[idx]->text().trimmed() : QString();
}

QString SendAssistSettingsDialog::macroText(int idx) const
{
    return (idx >= 0 && idx < kMacroCount) ? m_macroText[idx]->text().trimmed() : QString();
}

} // namespace AetherSDR
