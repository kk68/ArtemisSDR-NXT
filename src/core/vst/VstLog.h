#pragma once

#include <QLoggingCategory>

// "aether.vst" — plug-in loads, faults, slow-block warnings. Defined in
// VstChain.cpp; shared by every translation unit under src/core/vst/.
Q_DECLARE_LOGGING_CATEGORY(lcVst)
