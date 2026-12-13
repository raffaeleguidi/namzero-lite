#include "dsp/partitioned_convolver.h"

#include <algorithm>

namespace namzero {

bool PartitionedConvolver::init(const std::vector<float>& ir, std::size_t block) {
    if (ir.empty()) return false;
    if (block < 2 || (block & (block - 1)) != 0) return false;

    block_ = block;
    nfft_ = 2 * block;
    parts_ = (ir.size() + block - 1) / block;
    cur_ = 0;

    h_.assign(parts_ * nfft_, std::complex<float>(0.0f, 0.0f));
    x_.assign(parts_ * nfft_, std::complex<float>(0.0f, 0.0f));
    frame_.assign(nfft_, std::complex<float>(0.0f, 0.0f));
    acc_.assign(nfft_, std::complex<float>(0.0f, 0.0f));

    prev_.assign(block_, 0.0f);
    in_buf_.assign(block_, 0.0f);
    out_buf_.assign(block_, 0.0f);
    in_count_ = 0;

    // Coda di uscita, piena di un blocco di silenzio: e' la latenza
    // dichiarata. Serve perche' con `frames` non multiplo di `block` (480 =
    // 7,5 blocchi) non si possono produrre tanti campioni quanti se ne
    // consumano: senza questo cuscino l'uscita andrebbe in deficit ogni
    // periodo e i campioni mancanti diventerebbero zeri (o buchi).
    outq_.assign(2 * block_, 0.0f);
    outq_head_ = 0;
    outq_count_ = block_;

    for (std::size_t p = 0; p < parts_; ++p) {
        std::fill(frame_.begin(), frame_.end(), std::complex<float>(0.0f, 0.0f));
        const std::size_t base = p * block;
        for (std::size_t i = 0; i < block_; ++i) {
            const std::size_t idx = base + i;
            if (idx < ir.size()) {
                frame_[i] = std::complex<float>(ir[idx], 0.0f);
            }
        }
        fft(frame_, false);
        std::copy(frame_.begin(), frame_.end(), h_.begin() + p * nfft_);
    }
    return true;
}

void PartitionedConvolver::reset() {
    std::fill(x_.begin(), x_.end(), std::complex<float>(0.0f, 0.0f));
    std::fill(prev_.begin(), prev_.end(), 0.0f);
    std::fill(in_buf_.begin(), in_buf_.end(), 0.0f);
    std::fill(out_buf_.begin(), out_buf_.end(), 0.0f);
    in_count_ = 0;
    cur_ = 0;
    // Si torna alla condizione di partenza: la coda di nuovo piena di un
    // blocco di silenzio (la latenza dichiarata), non vuota. Svuotarla
    // cambierebbe la latenza dopo un reset, e il primo blocco dopo il reset
    // andrebbe in deficit.
    std::fill(outq_.begin(), outq_.end(), 0.0f);
    outq_head_ = 0;
    outq_count_ = block_;
}

void PartitionedConvolver::step() {
    // Framing overlap-save: [blocco precedente, blocco corrente].
    for (std::size_t i = 0; i < block_; ++i) {
        frame_[i] = std::complex<float>(prev_[i], 0.0f);
        frame_[i + block_] = std::complex<float>(in_buf_[i], 0.0f);
    }
    fft(frame_, false);

    // Salva lo spettro nel ritardo circolare.
    std::copy(frame_.begin(), frame_.end(), x_.begin() + cur_ * nfft_);

    std::fill(acc_.begin(), acc_.end(), std::complex<float>(0.0f, 0.0f));
    for (std::size_t p = 0; p < parts_; ++p) {
        const std::size_t idx = (cur_ + parts_ - p) % parts_;
        const std::complex<float>* h = h_.data() + p * nfft_;
        const std::complex<float>* x = x_.data() + idx * nfft_;
        for (std::size_t k = 0; k < nfft_; ++k) {
            acc_[k] += h[k] * x[k];
        }
    }
    fft(acc_, true);

    // Overlap-save: la parte valida e' la seconda meta'.
    for (std::size_t i = 0; i < block_; ++i) {
        out_buf_[i] = acc_[i + block_].real();
    }

    std::copy(in_buf_.begin(), in_buf_.end(), prev_.begin());
    cur_ = (cur_ + 1) % parts_;
}

void PartitionedConvolver::process(const float* in, float* out, std::size_t frames) {
    if (!ready()) {
        std::fill(out, out + frames, 0.0f);
        return;
    }
    if (frames == 0) return;

    const std::size_t qcap = outq_.size();
    const auto push_block = [&]() {
        // La coda non puo' traboccare: si emette un campione per ognuno
        // consumato, quindi il livello oscilla fra 1 e 2 blocchi. Se un giorno
        // gli invarianti cambiassero, meglio perdere l'uscita che corrompere
        // la memoria: si scarta il campione eccedente.
        for (std::size_t i = 0; i < block_; ++i) {
            if (outq_count_ >= qcap) break;
            outq_[(outq_head_ + outq_count_) % qcap] = out_buf_[i];
            ++outq_count_;
        }
    };

    std::size_t in_i = 0;
    std::size_t out_i = 0;

    while (out_i < frames) {
        if (outq_count_ > 0) {
            out[out_i++] = outq_[outq_head_];
            outq_head_ = (outq_head_ + 1) % qcap;
            --outq_count_;
            continue;
        }
        // Coda vuota: serve un blocco nuovo, quindi si consuma ingresso.
        while (in_count_ < block_ && in_i < frames) {
            in_buf_[in_count_++] = in[in_i++];
        }
        if (in_count_ < block_) {
            // Nessun ingresso e nessuna uscita: puo' succedere solo se il
            // chiamante passa meno di un blocco dopo un reset. Si chiude il
            // periodo con silenzio (l'alternativa sarebbe non riempire `out`).
            out[out_i++] = 0.0f;
            continue;
        }
        step();
        in_count_ = 0;
        push_block();
    }

    // Tutto l'ingresso va consumato, anche l'avanzo che non completa un
    // blocco: resta in `in_buf_` per la chiamata dopo. Prima veniva buttato,
    // ed era il click.
    while (in_i < frames) {
        in_buf_[in_count_++] = in[in_i++];
        if (in_count_ == block_) {
            step();
            in_count_ = 0;
            push_block();
        }
    }
}

}  // namespace namzero
