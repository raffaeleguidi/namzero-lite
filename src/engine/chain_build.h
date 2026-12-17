#pragma once

// Costruzione della catena a slot fissi da un Config. E' la parte della
// fabbrica che stava inline in main.cpp: il standalone e il plugin costruiscono
// la stessa catena con la stessa funzione.

#include <cstddef>
#include <string>

#include "dsp/chain.h"
#include "dsp/comp_slot.h"
#include "dsp/drive_slot.h"
#include "dsp/eq_slot.h"
#include "dsp/gain_slot.h"
#include "dsp/gate_slot.h"
#include "dsp/ir_slot.h"
#include "dsp/looper_slot.h"
#include "dsp/nam_slot.h"
#include "dsp/reverb_slot.h"
#include "engine/config.h"

// Il mod sta in dsp/mod_slot.h: arriva via config.h. Il delay via dsp/chain.h
// non c'e': lo includo esplicitamente.
#include "dsp/delay_slot.h"

namespace namzero {

// Indici e puntatori degli slot costruiti. I puntatori restano validi finche'
// la Chain vive: gli slot sono posseduti dalla catena. amp_gear punta alla
// stringa posseduta dallo slot ampli, quindi nullptr quando l'ampli non e'
// caricato; ha_amp/ha_ir dicono se lo slot era richiesto dal preset (usati
// per l'enable iniziale e la descrizione della catena).
struct ChainWiring {
    std::size_t i_gate = 0;
    std::size_t i_comp = 0;
    std::size_t i_filter = 0;
    std::size_t i_drive = 0;
    std::size_t i_mod = kNoSlot;
    std::size_t i_amp = 0;
    std::size_t i_ir = kNoSlot;
    std::size_t i_delay = 0;
    std::size_t i_reverb = 0;
    std::size_t i_eq = 0;

    GateSlot* gate = nullptr;
    CompSlot* comp = nullptr;
    ModSlot* filter = nullptr;
    DriveSlot* drive = nullptr;
    ModSlot* mod = nullptr;
    NamSlot* amp = nullptr;
    IrSlot* ir = nullptr;
    DelaySlot* delay = nullptr;
    ReverbSlot* reverb = nullptr;
    LooperSlot* looper = nullptr;
    EqSlot* eq = nullptr;

    const std::string* amp_gear = nullptr;
    bool has_amp = false;
    bool has_ir = false;
};

// Costruisce la catena e applica i parametri del Config agli slot. Un modello
// o una IR mancanti non fanno fallire la costruzione: lo slot va in bypass e
// il motivo sta in err (comportamento del motore dal 0.2.x).
// data_root: dove risolvere i percorsi relativi di modelli e IR. Nel
// standalone e' "." (cwd = root dati, com'era prima dell'estrazione); nel
// plugin e' la root per-utente, perche' la cwd e' quella dell'host e non c'è
// niente di nostro. I percorsi assoluti passano inalterati.
void build_chain(const Config& cfg, Chain& chain, ChainWiring& w, std::string& err,
                 const std::string& data_root = ".");

}  // namespace namzero
