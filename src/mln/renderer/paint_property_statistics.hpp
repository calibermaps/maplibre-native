#pragma once

#include <optional>
#include <algorithm>

namespace mln {

/// Takes in the values that a numeric paint property's binder writes for its features, including on
/// a feature-state update.
class PaintPropertyRecorder {
public:
    virtual ~PaintPropertyRecorder() = default;

    /// Takes in every value from `a` to `b`: a feature's values at the two zooms a binder holds, or
    /// its one value twice.
    virtual void record(float a, float b) = 0;
};

template <class T>
class PaintPropertyStatistics {
public:
    std::optional<T> max() const { return std::nullopt; }
    void add(const T&) {}
    void add(const T&, const T&) {}
};

template <>
class PaintPropertyStatistics<float> {
public:
    std::optional<float> max() const { return _max; }

    void add(float value) { add(value, value); }

    /// Adds the values of a feature from `a` to `b`.
    void add(float a, float b) {
        _max = _max ? std::max({*_max, a, b}) : std::max(a, b);
        if (recorder) {
            recorder->record(a, b);
        }
    }

    /// Hands every value added from now on to `recorder`, which must outlive the statistics, or to
    /// none with `nullptr`.
    void setRecorder(PaintPropertyRecorder* recorder_) { recorder = recorder_; }

private:
    std::optional<float> _max;
    PaintPropertyRecorder* recorder = nullptr;
};

} // namespace mln
