// Parametri per variante di mod/drive/delay: default distinti, lettura del
// formato nuovo (params) e di quello storico (campi al primo livello),
// round-trip di salvataggio. Sono regole di configurazione, non di DSP: se
// saltano, un preset cambia suono quando si cambia tipo o si ricarica.

#include <cmath>
#include <cstdio>
#include <string>

#include "control/slot_params.h"

namespace {

int g_fail = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

#define CHECK_NEAR(a, b) CHECK(std::fabs((a) - (b)) < 1e-9)

void test_mod_defaults() {
    const auto& d = namzero::kModParamsDefaults;
    // Il punto della modifica: i tipi non condividono piu' un set solo.
    CHECK(d[0].rate_hz != d[1].rate_hz);
    CHECK(d[1].rate_hz != d[2].rate_hz);
    CHECK(d[2].rate_hz != d[3].rate_hz);
    CHECK(d[2].feedback != d[3].feedback);
    // Il tremolo si normalizza da solo: level 0. Gli altri recuperano la perdita.
    CHECK_NEAR(d[0].level_db, 0.0);
    CHECK_NEAR(d[1].level_db, 3.0);
    CHECK_NEAR(d[2].level_db, 3.0);
    CHECK_NEAR(d[3].level_db, 3.0);
    // chorus: in fondo alla tabella, con il rate lento del pedale e senza
    // retroazione (il CE-2 non ne ha).
    CHECK_NEAR(d[4].rate_hz, 0.6);
    CHECK_NEAR(d[4].feedback, 0.0);
    CHECK_NEAR(d[4].level_db, 3.0);
}

void test_mod_load_new_format() {
    const nlohmann::json block = {
        {"on", true},
        {"type", "flanger"},
        {"position", "post_ir"},
        {"params",
         {{"tremolo", {{"rate_hz", 6.0}, {"depth", 0.3}}},
          {"univibe", {{"rate_hz", 1.4}, {"fx_mix", 0.7}}},
          {"flanger", {{"rate_hz", 0.25}, {"feedback", 0.5}, {"level_db", 2.0}}},
          {"phaser", {{"rate_hz", 0.9}, {"feedback", 0.1}}}}},
    };
    std::array<namzero::ModParams, namzero::kModTypeCount> sets;
    namzero::load_mod_params(block, "flanger", sets);

    CHECK_NEAR(sets[0].rate_hz, 6.0);
    CHECK_NEAR(sets[0].depth, 0.3);
    // Non specificato: resta il default del tipo, non il valore di un altro.
    CHECK_NEAR(sets[0].fx_mix, namzero::kModParamsDefaults[0].fx_mix);
    CHECK_NEAR(sets[1].rate_hz, 1.4);
    CHECK_NEAR(sets[1].fx_mix, 0.7);
    CHECK_NEAR(sets[2].rate_hz, 0.25);
    CHECK_NEAR(sets[2].feedback, 0.5);
    CHECK_NEAR(sets[2].level_db, 2.0);
    CHECK_NEAR(sets[3].rate_hz, 0.9);
    CHECK_NEAR(sets[3].feedback, 0.1);
}

void test_mod_load_legacy() {
    // Preset di prima della modifica: un solo set, al primo livello.
    const nlohmann::json block = {
        {"on", true},
        {"type", "phaser"},
        {"rate_hz", 2.2},
        {"depth", 0.35},
        {"fx_mix", 0.65},
        {"feedback", 0.15},
        {"level_db", 4.0},
    };
    std::array<namzero::ModParams, namzero::kModTypeCount> sets;
    namzero::load_mod_params(block, "phaser", sets);

    CHECK_NEAR(sets[3].rate_hz, 2.2);
    CHECK_NEAR(sets[3].depth, 0.35);
    CHECK_NEAR(sets[3].fx_mix, 0.65);
    CHECK_NEAR(sets[3].feedback, 0.15);
    CHECK_NEAR(sets[3].level_db, 4.0);
    // Gli altri tipi non esistevano nel file: partono dai loro default.
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK_NEAR(sets[i].rate_hz, namzero::kModParamsDefaults[i].rate_hz);
    }
}

void test_mod_roundtrip() {
    std::array<namzero::ModParams, namzero::kModTypeCount> sets =
        namzero::kModParamsDefaults;
    sets[0].rate_hz = 5.5;
    sets[2].feedback = 0.6;
    sets[3].level_db = -1.5;

    const nlohmann::json block = {{"type", "tremolo"},
                                  {"params", namzero::save_mod_params(sets)}};
    std::array<namzero::ModParams, namzero::kModTypeCount> back;
    namzero::load_mod_params(block, "tremolo", back);

    for (std::size_t i = 0; i < namzero::kModTypeCount; ++i) {
        CHECK_NEAR(back[i].rate_hz, sets[i].rate_hz);
        CHECK_NEAR(back[i].depth, sets[i].depth);
        CHECK_NEAR(back[i].fx_mix, sets[i].fx_mix);
        CHECK_NEAR(back[i].feedback, sets[i].feedback);
        CHECK_NEAR(back[i].level_db, sets[i].level_db);
    }
}

void test_drive() {
    const auto& d = namzero::kDriveParamsDefaults;
    CHECK(d[0].amount != d[1].amount);  // fuzz e klon non partono uguali
    CHECK_NEAR(d[1].low_db, 0.0);       // le basse sono del fuzz
    CHECK_NEAR(d[0].low_db, 5.0);

    const nlohmann::json block = {
        {"type", "klon"},
        {"params",
         {{"fuzz", {{"amount", 0.4}, {"low_db", 7.0}}},
          {"klon", {{"amount", 0.2}, {"blend", 0.55}, {"mid_db", 6.0}}},
          {"tubescreamer", {{"tone", 0.7}}}}},
    };
    std::array<namzero::DriveParams, namzero::kDriveTypeCount> sets;
    namzero::load_drive_params(block, "klon", sets);
    CHECK_NEAR(sets[0].amount, 0.4);
    CHECK_NEAR(sets[0].low_db, 7.0);
    CHECK_NEAR(sets[1].amount, 0.2);
    CHECK_NEAR(sets[1].blend, 0.55);
    CHECK_NEAR(sets[1].mid_db, 6.0);
    CHECK_NEAR(sets[2].tone, 0.7);

    const nlohmann::json saved = namzero::save_drive_params(sets);
    CHECK(saved.contains("fuzz") && saved.contains("klon") &&
          saved.contains("tubescreamer"));
}

void test_delay() {
    const auto& d = namzero::kDelayParamsDefaults;
    CHECK(d[0].time_ms != d[1].time_ms);
    CHECK(d[1].feedback != d[2].feedback);

    // Formato storico: i campi stanno nel blocco e valgono per il modo attivo.
    const nlohmann::json legacy = {
        {"mode", "ping_pong"},
        {"time_ms", 520.0},
        {"feedback", 0.6},
        {"mix", 0.3},
        {"tone", 0.4},
    };
    std::array<namzero::DelayParams, namzero::kDelayModeCount> sets;
    namzero::load_delay_params(legacy, "ping_pong", sets);
    CHECK_NEAR(sets[1].time_ms, 520.0);
    CHECK_NEAR(sets[1].feedback, 0.6);
    CHECK_NEAR(sets[1].mix, 0.3);
    CHECK_NEAR(sets[1].tone, 0.4);
    CHECK_NEAR(sets[0].time_ms, namzero::kDelayParamsDefaults[0].time_ms);
    CHECK_NEAR(sets[2].time_ms, namzero::kDelayParamsDefaults[2].time_ms);

    const nlohmann::json saved = namzero::save_delay_params(sets);
    std::array<namzero::DelayParams, namzero::kDelayModeCount> back;
    namzero::load_delay_params({{"params", saved}}, "stereo", back);
    CHECK_NEAR(back[1].time_ms, 520.0);
    CHECK_NEAR(back[1].tone, 0.4);
}

}  // namespace

int main() {
    test_mod_defaults();
    test_mod_load_new_format();
    test_mod_load_legacy();
    test_mod_roundtrip();
    test_drive();
    test_delay();

    if (g_fail != 0) {
        std::fprintf(stderr, "slot_params: %d controlli falliti\n", g_fail);
        return 1;
    }
    std::printf("slot_params: default per tipo e set salvati/rileggibili\n");
    return 0;
}
