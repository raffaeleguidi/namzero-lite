#pragma once

// Cambio preset in-process (E6 di PIANO_PLUGIN.md): la catena si sostituisce
// sotto il thread audio senza fermarlo. Il thread di controllo costruisce la
// catena nuova in pace (allocazioni ammesse: non e' il thread audio) e la
// pubblica con install(); il thread audio la promuove al blocco dopo e, per
// una finestra breve, processa ENTRAMBE le catene e le miscela con una rampa
// lineare (stesso coefficente del bypass degli slot). Al termine la vecchia
// finisce in un anello di "pensione" che il thread di controllo svuota e
// distrugge: il thread audio non dealloca mai.
//
// Realtime: nessun lock condiviso col controllo. Le uniche comunicazioni sono
// atomiche: next_ (controllo -> audio), l'anello retired_ (audio -> controllo)
// e la lunghezza della rampa (controllo -> audio, scritta prima di next_).
// Il resto (stato del fade) e' toccato dal solo thread audio.

#include <atomic>
#include <memory>
#include <vector>

#include "dsp/chain.h"

namespace namzero {

class ChainSwap {
public:
    // Lunghezza del crossfade in campioni. Da chiamarsi prima del primo uso
    // (prepare_for della Engine, che conosce il rate).
    void set_fade(std::size_t samples);

    // ── lato controllo ──
    // Pubblica la catena nuova: il thread audio la promuove al prossimo
    // blocco e sfuma. Install a transizione in corso: la nuova anticipa la
    // vecchia (l'ultima richiesta vince, come le manopole).
    void install(std::unique_ptr<Chain> next);
    // Primo install o ricostruzione al cambio rate: sostituzione secca, che
    // e' il caso in cui non c'e' audio che attraversa la svolta.
    void install_immediate(std::unique_ptr<Chain> next);
    // Ritira UNA catena finita per distruggerla fuori dal thread audio.
    std::unique_ptr<Chain> collect_retired();

    // ── lato audio (solo thread audio) ──
    // Promuove il pending se c'e'. Ritorna la catena da sfumare (nullptr se
    // non c'era niente di nuovo o se era la prima).
    Chain* audio_promote();
    // La catena da processare adesso.
    Chain* audio_current() const;
    // La catena in sfumatura (nullptr se fuori transizione).
    Chain* audio_old() const;
    bool fade_active() const { return fading_; }
    std::size_t fade_len() const { return fade_len_; }
    std::size_t fade_pos() const { return fade_pos_; }
    // Avanza la rampa; al termine mette la vecchia in pensione.
    void fade_advance(std::size_t frames);

private:
    static constexpr std::size_t kRetiredSlots = 8;

    void push_retired(Chain* c);

    // Pubblicati col release, letti con acquire.
    std::atomic<Chain*> next_{nullptr};
    std::atomic<std::size_t> fade_total_{1};
    // Possesso delle catene: SOLO thread di controllo.
    std::vector<std::unique_ptr<Chain>> owned_;

    // Stato del thread audio (mai toccato dal controllo).
    Chain* active_ = nullptr;
    Chain* old_ = nullptr;
    bool fading_ = false;
    std::size_t fade_pos_ = 0;
    std::size_t fade_len_ = 1;

    // Anello di pensione: audio scrive (head), controllo legge (tail).
    Chain* retired_[kRetiredSlots] = {};
    std::atomic<std::size_t> retired_head_{0};
    std::atomic<std::size_t> retired_tail_{0};
};

}  // namespace namzero
