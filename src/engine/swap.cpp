#include "engine/swap.h"

namespace namzero {

void ChainSwap::set_fade(std::size_t samples) {
    // Prima del primo uso: solo il controllo scrive, il thread audio copia il
    // valore al momento della promozione.
    fade_total_.store(samples > 0 ? samples : 1, std::memory_order_relaxed);
}

void ChainSwap::install(std::unique_ptr<Chain> next) {
    Chain* raw = next.get();
    owned_.push_back(std::move(next));
    // La lunghezza della rampa prima del puntatore: chi legge il puntatore
    // con acquire vede anche la rampa giusta.
    fade_len_ = fade_total_.load(std::memory_order_relaxed);
    next_.store(raw, std::memory_order_release);
}

void ChainSwap::install_immediate(std::unique_ptr<Chain> next) {
    Chain* raw = next.get();
    owned_.push_back(std::move(next));
    if (active_ != nullptr) push_retired(active_);
    active_ = raw;
    old_ = nullptr;
    fading_ = false;
    fade_pos_ = 0;
    next_.store(nullptr, std::memory_order_release);
}

Chain* ChainSwap::audio_promote() {
    Chain* nxt = next_.exchange(nullptr, std::memory_order_acq_rel);
    if (nxt == nullptr) return nullptr;
    Chain* prev = active_;
    active_ = nxt;
    fade_len_ = fade_total_.load(std::memory_order_relaxed);
    if (prev == nullptr) return nullptr;  // primo install: niente da sfumare
    if (old_ != nullptr) {
        // Transizione precedente non finita: la vecchia va in pensione ora.
        push_retired(old_);
    }
    old_ = prev;
    fading_ = true;
    fade_pos_ = 0;
    return prev;
}

Chain* ChainSwap::audio_current() const { return active_; }
Chain* ChainSwap::audio_old() const { return old_; }

void ChainSwap::fade_advance(std::size_t frames) {
    if (!fading_) return;
    fade_pos_ += frames;
    if (fade_pos_ >= fade_len_) {
        if (old_ != nullptr) push_retired(old_);
        old_ = nullptr;
        fading_ = false;
    }
}

void ChainSwap::push_retired(Chain* c) {
    if (c == nullptr) return;
    // Anello a 8 posti: il controllo lo svuota a ogni giro del suo thread
    // (~centinaia di ms), il riempimento richiederebbe altrettanti cambi di
    // preset SENZA che il controllo legga mai. Se capitasse, la catena
    // piu' vecchia si perde (distrutta alla chiusura di Engine insieme a
    // owned_): meglio che bloccare il thread audio.
    const std::size_t head = retired_head_.load(std::memory_order_relaxed);
    retired_[head % kRetiredSlots] = c;
    retired_head_.store(head + 1, std::memory_order_release);
}

std::unique_ptr<Chain> ChainSwap::collect_retired() {
    for (;;) {
        const std::size_t tail = retired_tail_.load(std::memory_order_relaxed);
        const std::size_t head = retired_head_.load(std::memory_order_acquire);
        if (tail == head) return nullptr;  // vuoto
        Chain* c = retired_[tail % kRetiredSlots];
        std::size_t expected = tail;
        if (retired_tail_.compare_exchange_strong(expected, tail + 1,
                                                  std::memory_order_release,
                                                  std::memory_order_relaxed)) {
            for (auto it = owned_.begin(); it != owned_.end(); ++it) {
                if (it->get() == c) {
                    std::unique_ptr<Chain> out = std::move(*it);
                    owned_.erase(it);
                    return out;
                }
            }
            // Non in owned_: install_immediate gia' sostituito? Non dovrebbe;
            // si continua a spolare.
        }
    }
}

}  // namespace namzero
