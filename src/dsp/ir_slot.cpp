#include "dsp/ir_slot.h"

#include <algorithm>
#include <cmath>

#include "dsp/wav.h"

namespace namzero {

bool IrSlot::load(const std::string& path, std::size_t max_taps, std::string& err) {
    AudioFile f = load_ir_mono(path);
    if (!f.ok) {
        err = f.error;
        return false;
    }
    if (f.samples.empty()) {
        err = "IR vuota";
        return false;
    }
    // Il rate del file e' accettato qualunque: la conversione avviene in
    // prepare(), dove si conosce il rate del motore. Prima si rifiutava
    // tutto cio' che non fosse 48 kHz, e in un DAW a 44,1 kHz l'IR non
    // partiva mai (PIANO_PLUGIN.md 2.3/I2).
    if (f.sample_rate > 0) source_rate_ = f.sample_rate;
    if (max_taps > 0 && f.samples.size() > max_taps) {
        f.samples.resize(max_taps);
    }
    source_ = std::move(f.samples);
    // taps_ sara' sovrascritto dalla preparazione; finche' non si prepara, il
    // valore del file e' quello onesto da mostrare.
    taps_ = source_.size();
    prepared_rate_ = 0.0;  // forza il ricampionamento al prossimo prepare
    reset();
    return true;
}

void IrSlot::prepare(double sample_rate, std::size_t max_frames) {
    if (max_frames > capacity_) {
        capacity_ = max_frames;
        in_l_.resize(capacity_);
        in_r_.resize(capacity_);
        out_l_.resize(capacity_);
        out_r_.resize(capacity_);
    }
    // Il convolutore si costruisce qui, non in load: solo ora si conosce il
    // rate del motore. Con rate cambiato (o primo prepare) si ricampiona.
    if (prepared_rate_ != sample_rate && !source_.empty()) {
        prepared_rate_ = sample_rate;
        if (std::fabs(sample_rate - source_rate_) < 1.0) {
            left_.init(source_, kBlock);
            right_.init(source_, kBlock);
            taps_ = source_.size();
        } else {
            // Ricampionamento lineare: per un nucleo di IR e' accettabile
            // (smear leggero sulle alte); il resampling rigoroso e' I2.
            const double ratio = source_rate_ / sample_rate;
            const std::size_t out_n = static_cast<std::size_t>(
                static_cast<double>(source_.size()) / ratio);
            std::vector<float> resampled(out_n);
            for (std::size_t i = 0; i < out_n; ++i) {
                const double pos = static_cast<double>(i) * ratio;
                const auto i0 = static_cast<std::size_t>(pos);
                const std::size_t i1 = std::min(i0 + 1, source_.size() - 1);
                const float frac = static_cast<float>(pos - static_cast<double>(i0));
                resampled[i] = source_[i0] + (source_[i1] - source_[i0]) * frac;
            }
            left_.init(resampled, kBlock);
            right_.init(resampled, kBlock);
            taps_ = out_n;
        }
        block_ = left_.block_size();
    }
    reset();
}

void IrSlot::reset() {
    left_.reset();
    right_.reset();
}

void IrSlot::process(float* interleaved, std::size_t frames) {
    if (!left_.ready() || frames > capacity_) return;

    for (std::size_t i = 0; i < frames; ++i) {
        in_l_[i] = interleaved[i * 2 + 0];
        in_r_[i] = interleaved[i * 2 + 1];
    }

    left_.process(in_l_.data(), out_l_.data(), frames);
    right_.process(in_r_.data(), out_r_.data(), frames);

    const float g = static_cast<float>(std::pow(10.0, output_db_ / 20.0));
    for (std::size_t i = 0; i < frames; ++i) {
        interleaved[i * 2 + 0] = out_l_[i] * g;
        interleaved[i * 2 + 1] = out_r_[i] * g;
    }
}

}  // namespace namzero
