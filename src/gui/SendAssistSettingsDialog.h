#pragma once

#include "PersistentDialog.h"

#include <QList>
#include <QString>

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSlider;
class QSpinBox;

namespace AetherSDR {

struct TtsVoice;

// Modeless settings dialog for Send Assist: the speech server, the voice
// library (preview / design / clone / styled copy / delete), the ham text
// preparation switches, output level and tail, and the eight macros.
//
// Like the panel it is ThemeManager-free and knows nothing about the
// network: it emits requests and shows what the controller hands back.
class SendAssistSettingsDialog : public PersistentDialog {
    Q_OBJECT
public:
    static constexpr int kMacroCount = 8;

    explicit SendAssistSettingsDialog(QWidget* parent = nullptr);

    // Server
    void setServerUrl(const QString& url);
    QString serverUrl() const;
    void setServerStatus(const QString& text);

    // Voice library
    void setVoices(const QList<TtsVoice>& voices);
    QString selectedVoice() const;
    void setLibraryStatus(const QString& text);

    // Text preparation
    void setPhoneticCallsigns(bool on); bool phoneticCallsigns() const;
    void setSpokenDigits(bool on);      bool spokenDigits() const;
    void setSpellInitialisms(bool on);  bool spellInitialisms() const;
    void setNiner(bool on);             bool niner() const;
    void setPronunciations(const QString& text);
    QString pronunciations() const { return m_pronunciations; }

    // Output
    void setLevelDb(int db); int levelDb() const;
    void setTailMs(int ms);  int tailMs() const;

    // Macros
    void setMacro(int idx, const QString& name, const QString& text);
    QString macroName(int idx) const;
    QString macroText(int idx) const;

signals:
    void serverUrlChanged(const QString& url);
    void startServiceRequested();
    void refreshVoicesRequested();
    void previewVoiceRequested(const QString& voiceId);
    void designVoiceRequested(const QString& name, const QString& description, const QString& style);
    void cloneFileRequested(const QString& name, const QString& filePath, const QString& transcript);
    void recordVoiceRequested(const QString& name, const QString& transcript);
    void styledCopyRequested(const QString& voiceId, const QString& name, const QString& style);
    void deleteVoiceRequested(const QString& voiceId);
    void phoneticsChanged();
    void levelDbChanged(int db);
    void tailMsChanged(int ms);
    void macroChanged(int idx, const QString& name, const QString& text);

private:
    // Small modal form: returns false on cancel. `values` carries defaults in
    // and the entries out; `multiline` marks the fields that get a text box.
    bool promptForm(const QString& title, const QStringList& labels, QStringList& values,
                    const QList<bool>& multiline);
    void onPronunciations();
    void onDesign();
    void onCloneFile();
    void onRecord();
    void onStyledCopy();
    void onDelete();
    void refreshLibraryButtons();

    QLineEdit*   m_serverUrl{nullptr};
    QPushButton* m_startService{nullptr};
    QLabel*      m_serverStatus{nullptr};

    QListWidget* m_voices{nullptr};
    QLabel*      m_libraryStatus{nullptr};
    QPushButton* m_refresh{nullptr};
    QPushButton* m_preview{nullptr};
    QPushButton* m_design{nullptr};
    QPushButton* m_cloneFile{nullptr};
    QPushButton* m_record{nullptr};
    QPushButton* m_styledCopy{nullptr};
    QPushButton* m_delete{nullptr};

    QCheckBox* m_phonetic{nullptr};
    QCheckBox* m_digits{nullptr};
    QCheckBox* m_initialisms{nullptr};
    QCheckBox* m_niner{nullptr};
    QString m_pronunciations;
    QLabel* m_pronunciationStatus{nullptr};

    QSlider* m_level{nullptr};
    QLabel*  m_levelValue{nullptr};
    QSpinBox* m_tail{nullptr};

    QLineEdit* m_macroName[kMacroCount]{};
    QLineEdit* m_macroText[kMacroCount]{};
};

} // namespace AetherSDR
