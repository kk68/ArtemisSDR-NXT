#include "EqualizerModel.h"
#include "core/AppSettings.h"

#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

namespace AetherSDR {

// Band key strings used in protocol messages (e.g. "63Hz", "1000Hz")
static constexpr const char* kBandKeys[] = {
    "63", "125", "250", "500", "1000", "2000", "4000", "8000"
};

// Short labels for the UI
static constexpr const char* kBandLabels[] = {
    "63", "125", "250", "500", "1k", "2k", "4k", "8k"
};

EqualizerModel::EqualizerModel(QObject* parent)
    : QObject(parent)
{
    m_txBands.fill(0);
    m_rxBands.fill(0);
}

QString EqualizerModel::bandKey(Band b)
{
    return kBandKeys[b];
}

QString EqualizerModel::bandLabel(Band b)
{
    return kBandLabels[b];
}

// ── Status parsing ──────────────────────────────────────────────────────────

void EqualizerModel::applyTxEqStatus(const QMap<QString, QString>& kvs)
{
    applyEqStatus(kvs, true);
}

void EqualizerModel::applyRxEqStatus(const QMap<QString, QString>& kvs)
{
    applyEqStatus(kvs, false);
}

void EqualizerModel::applyEqStatus(const QMap<QString, QString>& kvs, bool isTx)
{
    auto& bands   = isTx ? m_txBands : m_rxBands;
    bool& enabled = isTx ? m_txEnabled : m_rxEnabled;

    if (kvs.contains("mode"))
        enabled = (kvs["mode"] == "1");

    for (int i = 0; i < BandCount; ++i) {
        const QString key = QString("%1Hz").arg(kBandKeys[i]);
        if (kvs.contains(key))
            bands[i] = kvs[key].toInt();
    }

    if (isTx)
        emit txStateChanged();
    else
        emit rxStateChanged();
}

// ── Commands ────────────────────────────────────────────────────────────────

void EqualizerModel::setTxEnabled(bool on)
{
    m_txEnabled = on;
    emit commandReady(QString("eq TXsc mode=%1").arg(on ? "True" : "False"));
    emit txStateChanged();
}

void EqualizerModel::setRxEnabled(bool on)
{
    m_rxEnabled = on;
    emit commandReady(QString("eq RXsc mode=%1").arg(on ? "True" : "False"));
    emit rxStateChanged();
}

void EqualizerModel::setTxBand(Band b, int dB)
{
    m_txBands[b] = dB;
    emit commandReady(QString("eq TXsc %1Hz=%2").arg(kBandKeys[b]).arg(dB));
    emit txStateChanged();
}

void EqualizerModel::setRxBand(Band b, int dB)
{
    m_rxBands[b] = dB;
    emit commandReady(QString("eq RXsc %1Hz=%2").arg(kBandKeys[b]).arg(dB));
    emit rxStateChanged();
}

bool EqualizerModel::restoreHostState()
{
    const QString raw = AppSettings::instance().value(
        QStringLiteral("HostVoiceGraphicEq"), QString()).toString();
    if (raw.isEmpty()) {
        return false;
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(raw.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return false;
    }
    const QJsonObject object = document.object();
    const QJsonArray tx = object.value(QStringLiteral("txBands")).toArray();
    const QJsonArray rx = object.value(QStringLiteral("rxBands")).toArray();
    if (tx.size() != BandCount || rx.size() != BandCount) {
        return false;
    }
    m_txEnabled = object.value(QStringLiteral("txEnabled")).toBool(false);
    m_rxEnabled = object.value(QStringLiteral("rxEnabled")).toBool(false);
    for (int index = 0; index < BandCount; ++index) {
        m_txBands[index] = std::clamp(tx.at(index).toInt(), -10, 10);
        m_rxBands[index] = std::clamp(rx.at(index).toInt(), -10, 10);
    }
    emit txStateChanged();
    emit rxStateChanged();
    return true;
}

void EqualizerModel::saveHostState() const
{
    QJsonArray tx;
    QJsonArray rx;
    for (int index = 0; index < BandCount; ++index) {
        tx.append(m_txBands[index]);
        rx.append(m_rxBands[index]);
    }
    const QJsonObject object{
        {QStringLiteral("version"), 1},
        {QStringLiteral("txEnabled"), m_txEnabled},
        {QStringLiteral("rxEnabled"), m_rxEnabled},
        {QStringLiteral("txBands"), tx},
        {QStringLiteral("rxBands"), rx},
    };
    auto& settings = AppSettings::instance();
    settings.setValue(QStringLiteral("HostVoiceGraphicEq"), QString::fromUtf8(
        QJsonDocument(object).toJson(QJsonDocument::Compact)));
    settings.save();
}

} // namespace AetherSDR
