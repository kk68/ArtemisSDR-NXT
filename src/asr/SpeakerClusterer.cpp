#include "asr/SpeakerClusterer.h"

#include <cmath>

namespace AetherSDR {

SpeakerClusterer::SpeakerClusterer(float threshold, int maxSpeakers)
    : m_threshold(threshold)
    , m_maxSpeakers(maxSpeakers > 0 ? maxSpeakers : 1)
{
}

void SpeakerClusterer::reset()
{
    m_centroids.clear();
    m_counts.clear();
}

int SpeakerClusterer::closest(const std::vector<float>& embedding, float* similarity) const
{
    // Best cosine similarity (embeddings + centroids are unit vectors, so a dot).
    int best = -1;
    float bestSim = -2.0f;
    for (int i = 0; i < static_cast<int>(m_centroids.size()); ++i) {
        const std::vector<float>& c = m_centroids[i];
        if (c.size() != embedding.size()) {
            continue;
        }
        float dot = 0.0f;
        for (size_t k = 0; k < c.size(); ++k) {
            dot += c[k] * embedding[k];
        }
        if (dot > bestSim) {
            bestSim = dot;
            best = i;
        }
    }
    if (similarity != nullptr) {
        *similarity = bestSim;
    }
    return best;
}

int SpeakerClusterer::nearest(const std::vector<float>& embedding, float* similarity) const
{
    if (similarity != nullptr) {
        *similarity = -2.0f;
    }
    if (embedding.empty()) {
        return -1;
    }
    float sim = -2.0f;
    const int best = closest(embedding, &sim);
    if (similarity != nullptr) {
        *similarity = sim;
    }
    return (best >= 0 && sim >= m_threshold) ? best : -1;
}

float SpeakerClusterer::similarityTo(int speaker, const std::vector<float>& embedding) const
{
    if (speaker < 0 || speaker >= static_cast<int>(m_centroids.size())
        || m_centroids[speaker].size() != embedding.size()) {
        return -2.0f;
    }
    float dot = 0.0f;
    for (size_t k = 0; k < embedding.size(); ++k) {
        dot += m_centroids[speaker][k] * embedding[k];
    }
    return dot;
}

void SpeakerClusterer::fold(int speaker, const std::vector<float>& embedding)
{
    if (speaker < 0 || speaker >= static_cast<int>(m_centroids.size())
        || m_centroids[speaker].size() != embedding.size()) {
        return;
    }
    std::vector<float>& c = m_centroids[speaker];
    const float n = static_cast<float>(m_counts[speaker]);
    double norm = 0.0;
    for (size_t k = 0; k < c.size(); ++k) {
        c[k] = (c[k] * n + embedding[k]) / (n + 1.0f);
        norm += static_cast<double>(c[k]) * c[k];
    }
    norm = std::sqrt(norm);
    if (norm > 0.0) {
        for (float& v : c) {
            v = static_cast<float>(v / norm);
        }
    }
    ++m_counts[speaker];
}

int SpeakerClusterer::assign(const std::vector<float>& embedding, float* similarity)
{
    if (similarity != nullptr) {
        *similarity = -2.0f;
    }
    if (embedding.empty()) {
        return -1;
    }

    float bestSim = -2.0f;
    const int best = closest(embedding, &bestSim);
    if (similarity != nullptr) {
        *similarity = bestSim;
    }

    const bool matched = best >= 0 && bestSim >= m_threshold;
    if (!matched && static_cast<int>(m_centroids.size()) < m_maxSpeakers) {
        m_centroids.push_back(embedding); // already unit-norm
        m_counts.push_back(1);
        return static_cast<int>(m_centroids.size()) - 1;
    }
    if (best < 0) {
        return -1; // dimension mismatch across the board — shouldn't happen
    }

    // Fold into the matched (or, if full, nearest) centroid as a running mean,
    // then renormalize to keep it a unit vector.
    std::vector<float>& c = m_centroids[best];
    const float n = static_cast<float>(m_counts[best]);
    double norm = 0.0;
    for (size_t k = 0; k < c.size(); ++k) {
        c[k] = (c[k] * n + embedding[k]) / (n + 1.0f);
        norm += static_cast<double>(c[k]) * c[k];
    }
    norm = std::sqrt(norm);
    if (norm > 0.0) {
        for (float& v : c) {
            v = static_cast<float>(v / norm);
        }
    }
    ++m_counts[best];
    return best;
}

} // namespace AetherSDR
