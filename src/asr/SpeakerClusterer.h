#pragma once

#include <vector>

namespace AetherSDR {

// Online speaker clustering (RFC #4333 follow-up). Assigns each utterance's
// L2-normalized speaker embedding to a speaker index (0 = A, 1 = B, …): the
// nearest existing centroid if cosine similarity clears the threshold, else a
// new speaker. Centroids are running means, renormalized to stay unit vectors.
//
// Suited to half-duplex radio (one transmitter at a time → each utterance is a
// single speaker), so no overlap handling is needed. Session-relative labels,
// reset per listening session. Pure C++, unit-testable.
class SpeakerClusterer {
public:
    explicit SpeakerClusterer(float threshold = 0.50f, int maxSpeakers = 16);

    // Speaker index for this embedding (adds a speaker if none is close enough).
    // Returns -1 for an empty embedding (embedder unavailable).
    // `similarity` (optional out) receives the cosine to the centroid the
    // embedding was matched or compared against (-2 when there was none).
    int assign(const std::vector<float>& embedding, float* similarity = nullptr);

    // Non-mutating lookup: the nearest existing speaker when its cosine
    // similarity clears the threshold, else -1. Labels live (still-open)
    // utterances without letting a partial recording create or shift a
    // centroid; assign() on the closed utterance remains the decision.
    int nearest(const std::vector<float>& embedding, float* similarity = nullptr) const;

    // Cosine similarity of `embedding` to one particular speaker's centroid
    // (-2 for an unknown speaker or a dimension mismatch).
    float similarityTo(int speaker, const std::vector<float>& embedding) const;
    // Fold `embedding` into an existing speaker's running centroid — the
    // caller has decided the attribution (e.g. by the continuation prior).
    void fold(int speaker, const std::vector<float>& embedding);

    int speakerCount() const { return static_cast<int>(m_centroids.size()); }
    int maxSpeakers() const { return m_maxSpeakers; }
    void setThreshold(float t) { m_threshold = t; }
    float threshold() const { return m_threshold; }
    void reset();

private:
    // Index and cosine similarity of the closest centroid (-1 when none).
    int closest(const std::vector<float>& embedding, float* similarity) const;

    float m_threshold;
    int m_maxSpeakers;
    std::vector<std::vector<float>> m_centroids; // unit-norm running centroids
    std::vector<int> m_counts;
};

} // namespace AetherSDR
