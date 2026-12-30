cmake_minimum_required(VERSION 3.16)
project(namzero-lite CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# MSVC non conosce -Wall/-Wextra/-Wpedantic: /W4 e' l'equivalente pratico
# (e /utf-8 serve perche' i commenti e qualche stringa sono in UTF-8).
if(MSVC)
  add_compile_options(/W4 /utf-8)
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()
# Su aarch64 Linux char e' unsigned per default: l'header WDL del
# ResamplingContainer (NAM) contiene un'asserzione che non compila in quel
# caso. -fsigned-char allinea l'ABI del compilatore a x86/macOS; il codice
# non dipende dalla signedness di char.
if(UNIX AND NOT APPLE)
  add_compile_options(-fsigned-char)
endif()

find_package(Threads REQUIRED)

# Backend della piattaforma. L'interfaccia audio e il MIDI sono gli unici due
# pezzi che devono cambiare da un sistema all'altro; il resto del motore e'
# identico. Su macOS i framework sono di sistema (niente da installare), su
# Linux serve libasound.
if(APPLE)
  set(NAMZERO_AUDIO_SOURCES src/audio/coreaudio_io.cpp)
  set(NAMZERO_MIDI_SOURCES src/control/coremidi.cpp)
  find_library(COREAUDIO_FRAMEWORK CoreAudio REQUIRED)
  find_library(AUDIOTOOLBOX_FRAMEWORK AudioToolbox REQUIRED)
  find_library(COREMIDI_FRAMEWORK CoreMIDI REQUIRED)
  find_library(COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
  set(NAMZERO_PLATFORM_LIBS
    ${COREAUDIO_FRAMEWORK} ${AUDIOTOOLBOX_FRAMEWORK}
    ${COREMIDI_FRAMEWORK} ${COREFOUNDATION_FRAMEWORK})
  set(NAMZERO_AUDIO_INCLUDES "")
  # Apple clang non accetta -flto=1, solo -flto.
  set(NAMZERO_LTO_FLAG "-flto")
elseif(WIN32)
  # Windows: WASAPI per l'audio, WinMM per il MIDI. Nessun find_package: le
  # librerie sono di sistema (Windows SDK con MSVC, mingw-w64 col toolchain).
  set(NAMZERO_AUDIO_SOURCES src/audio/wasapi_io.cpp)
  set(NAMZERO_MIDI_SOURCES src/control/winmm_midi.cpp)
  set(NAMZERO_AUDIO_INCLUDES "")
  # ws2_32 serve al socket di controllo (AF_UNIX da Win10 1803).
  set(NAMZERO_PLATFORM_LIBS ole32 oleaut32 uuid mmdevapi winmm ws2_32)
  # IAudioClient3 (periodo breve in shared) c'e' dal Windows 10 SDK e in
  # mingw-w64. Se un SDK vecchio non lo espone si compila senza: il backend
  # usa il periodo dell'engine, che e' il comportamento di ripiego previsto.
  include(CheckCXXSourceCompiles)
  check_cxx_source_compiles("
    #include <windows.h>
    #include <audioclient.h>
    int main() { IAudioClient3* p = nullptr; return p == nullptr ? 0 : 1; }
  " NAMZERO_HAVE_IAUDIOCLIENT3)
  # MSVC fa LTO con /GL + /LTCG; mingw usa -flto come Linux. Un flag unico
  # valido sia in compilazione sia in link non esiste per MSVC: si applica
  # dove serve (vedi nam_core).
  set(NAMZERO_LTO_FLAG "")
else()
  find_package(ALSA REQUIRED)
  set(NAMZERO_AUDIO_SOURCES src/audio/alsa_io.cpp)
  set(NAMZERO_MIDI_SOURCES src/control/midi.cpp src/control/midi_output.cpp)
  set(NAMZERO_PLATFORM_LIBS ${ALSA_LIBRARIES})
  set(NAMZERO_AUDIO_INCLUDES ${ALSA_INCLUDE_DIRS})
  set(NAMZERO_LTO_FLAG "-flto=1")
endif()

set(NAM_DIR "" CACHE PATH "Checkout di NeuralAmpModelerCore (abilita lo slot amp)")
set(NAMZERO_PYTHON_RUNTIME "" CACHE PATH "Runtime Python portabile da includere nel bundle del plugin (es. python-build-standalone)")

# Motore separato dalla shell del standalone (PIANO_PLUGIN.md, passo 1):
# catena, stato del preset e comandi. Nessuna dipendenza dai backend
# audio/MIDI: il plugin linkera' la stessa libreria.
add_library(namzero_engine STATIC
  src/engine/preset_io.cpp
  src/engine/chain_build.cpp
  src/engine/engine.cpp
  src/engine/data_root.cpp
  src/engine/gui_client.cpp
  src/engine/swap.cpp
  src/control/presets_config.cpp
  # Catena DSP: la Engine costruisce e processa, quindi gli slot compilati
  # stanno qui (il plugin li riceve con la libreria; nam_slot.cpp resta nel
  # target che lo usa perche' dipende da NAM_DIR).
  src/dsp/chain.cpp
  src/dsp/ir_slot.cpp
  src/dsp/partitioned_convolver.cpp
  src/dsp/wav.cpp
  # Il dispatcher usa la socket di controllo e la config MIDI: vivono qui,
  # cosi' il plugin linka la libreria e basta.
  src/control/control_socket.cpp
  src/control/midi_config.cpp
)
target_include_directories(namzero_engine PUBLIC src third_party)
target_compile_features(namzero_engine PRIVATE cxx_std_17)

add_executable(namzero-lite
  src/main.cpp
  ${NAMZERO_AUDIO_SOURCES}
  ${NAMZERO_MIDI_SOURCES}
  src/audio/rt.cpp
  src/dsp/nam_slot.cpp
  src/control/midi_socket.cpp
)

target_include_directories(namzero-lite PRIVATE src third_party ${NAMZERO_AUDIO_INCLUDES})
target_link_libraries(namzero-lite PRIVATE ${NAMZERO_PLATFORM_LIBS} Threads::Threads namzero_engine)

# ── Plugin VST3/AU (PIANO_PLUGIN.md, passo 2) ───────────────────────────────
# Presente solo se third_party/JUCE c'e' (clonato una volta, branch 8.x): il
# build del resto del progetto non deve richiederlo. GarageBand parla solo AU;
# il VST3 esce dallo stesso target per Reaper e il debug.
if(APPLE AND EXISTS "${CMAKE_SOURCE_DIR}/third_party/JUCE/CMakeLists.txt")
  add_subdirectory(third_party/JUCE)

  # JUCE vuole una versione per il bundle; e' quella del progetto.
  file(READ "${CMAKE_SOURCE_DIR}/VERSION" NAMZERO_VERSION)
  string(STRIP "${NAMZERO_VERSION}" NAMZERO_VERSION)

  juce_add_plugin(namzero_plugin
    VERSION "${NAMZERO_VERSION}"
    COMPANY_NAME "namzero"
    PLUGIN_MANUFACTURER_CODE Nmzr
    PLUGIN_CODE Nzr0
    FORMATS AU VST3 Standalone
    PRODUCT_NAME "namzero-lite"
    DESCRIPTION "namzero-lite: catena NAM per chitarra"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    COPY_PLUGIN_AFTER_BUILD TRUE   # in ~/Library/Audio/Plug-Ins/Components: auval
    VST3_CATEGORIES Fx Instrument
    AU_MAIN kAudioUnitType_Effect)

  target_sources(namzero_plugin PRIVATE
    src/plugin/PluginProcessor.cpp
    src/plugin/PluginProcessor.h
    src/plugin/PluginServer.cpp
    src/plugin/PluginServer.h
    # Come per lo standalone: nam_slot compila sempre (senza NAM_DIR resta
    # uno stub che porta lo slot amp in bypass).
    src/dsp/nam_slot.cpp)
  set_source_files_properties(src/dsp/nam_slot.cpp PROPERTIES CXX_STANDARD 20)

  target_include_directories(namzero_plugin PRIVATE src third_party)
  target_compile_definitions(namzero_plugin PUBLIC
    JUCE_WEB_BROWSER=1
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)
  target_compile_features(namzero_plugin PRIVATE cxx_std_17)
  # NAM nello slot amp: come per lo standalone (nam_core con A2 fast).
  if(NAM_DIR)
    target_link_libraries(namzero_plugin PRIVATE nam_core)
    target_compile_definitions(namzero_plugin PRIVATE NAMZERO_HAVE_NAM=1)
    target_include_directories(namzero_plugin PRIVATE "${NAM_DIR}")
    # I parser del core si registrano con inizializzatori statici: serve
    # tenere tutto (--whole-archive/force_load, come nel target standalone).
    # Il flag va sui target FINALI (AU/VST3/Standalone): su namzero_plugin,
    # che e' una STATIC library, le opzioni di link vengono scartate — e i
    # generator expression verrebbero avvolti in $<LINK_ONLY> e non evalua
    # (errore visto in configurazione).
    foreach(_fmt AU VST3 Standalone)
      if(TARGET namzero_plugin_${_fmt})
        if(APPLE)
          target_link_libraries(namzero_plugin_${_fmt} PRIVATE
            "-Wl,-force_load,$<TARGET_FILE:nam_core>")
        elseif(MSVC)
          target_link_options(namzero_plugin_${_fmt} PRIVATE
            "/WHOLEARCHIVE:$<TARGET_FILE:nam_core>")
        else()
          target_link_libraries(namzero_plugin_${_fmt} PRIVATE
            "-Wl,--whole-archive" nam_core "-Wl,--no-whole-archive")
        endif()
      endif()
    endforeach()
  endif()

  target_link_libraries(namzero_plugin PRIVATE
    namzero_engine
    juce::juce_audio_utils
    juce::juce_audio_processors
    juce::juce_gui_extra)
  if(APPLE)
    find_library(WEBKIT_FRAMEWORK WebKit)
    if(WEBKIT_FRAMEWORK)
      target_link_libraries(namzero_plugin PRIVATE ${WEBKIT_FRAMEWORK})
    endif()
  endif()

  # Il server Python e le pagine web viaggiano dentro il bundle del plugin
  # (Contents/Resources/server/web): l'editor embedded carica la web UI dal
  # server figlio, senza app desktop esterna. Per l'interprete Python si usa
  # Resources/python/bin/python3 se presente (runtime incluso), altrimenti il
  # python di sistema (vedi PluginServer::find_python).
  foreach(_fmt AU VST3 Standalone)
    if(TARGET namzero_plugin_${_fmt})
      add_custom_command(TARGET namzero_plugin_${_fmt} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
          "$<TARGET_BUNDLE_DIR:namzero_plugin_${_fmt}>/Contents/Resources/server/web"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_SOURCE_DIR}/web"
          "$<TARGET_BUNDLE_DIR:namzero_plugin_${_fmt}>/Contents/Resources/server/web"
        COMMENT "copio server web nel bundle ${_fmt}")
      if(NAMZERO_PYTHON_RUNTIME AND EXISTS "${NAMZERO_PYTHON_RUNTIME}/bin/python3")
        add_custom_command(TARGET namzero_plugin_${_fmt} POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${NAMZERO_PYTHON_RUNTIME}"
            "$<TARGET_BUNDLE_DIR:namzero_plugin_${_fmt}>/Contents/Resources/python"
          COMMENT "copio il runtime Python nel bundle ${_fmt}")
      endif()
      if(APPLE)
        # Le risorse aggiunte dopo la firma JUCE invalidano la firma ad-hoc:
        # si rifirma il bundle (per la distribuzione servira' l'identita'
        # dello sviluppatore, non questa).
        add_custom_command(TARGET namzero_plugin_${_fmt} POST_BUILD
          COMMAND codesign --force --deep --sign - "$<TARGET_BUNDLE_DIR:namzero_plugin_${_fmt}>"
          COMMENT "firmo il bundle ${_fmt} con le risorse")
        if(_fmt STREQUAL "AU")
          add_custom_command(TARGET namzero_plugin_${_fmt} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
              "$<TARGET_BUNDLE_DIR:namzero_plugin_${_fmt}>"
              "$ENV{HOME}/Library/Audio/Plug-Ins/Components/namzero-lite.component"
            COMMENT "installo AU con il server web")
        elseif(_fmt STREQUAL "VST3")
          add_custom_command(TARGET namzero_plugin_${_fmt} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
              "$<TARGET_BUNDLE_DIR:namzero_plugin_${_fmt}>"
              "$ENV{HOME}/Library/Audio/Plug-Ins/VST3/namzero-lite.vst3"
            COMMENT "installo VST3 con il server web")
        endif()
      endif()
    endif()
  endforeach()
  message(STATUS "plugin abilitato (JUCE in third_party/JUCE)")
endif()
if(WIN32 AND NAMZERO_HAVE_IAUDIOCLIENT3)
  target_compile_definitions(namzero-lite PRIVATE NAMZERO_HAVE_IAUDIOCLIENT3=1)
endif()

if(NAM_DIR)
  file(GLOB NAM_CORE_SOURCES "${NAM_DIR}/NAM/*.cpp" "${NAM_DIR}/NAM/*/*.cpp")
  add_library(nam_core STATIC ${NAM_CORE_SOURCES})
  target_include_directories(nam_core PUBLIC
    "${NAM_DIR}"
    "${NAM_DIR}/Dependencies/eigen"
    "${NAM_DIR}/Dependencies/nlohmann"
    # Il ResamplingContainer (Lanczos) di AudioDSPTools: nam_slot lo usa per
    # far girare il modello al suo rate di training (I2 di PIANO_PLUGIN.md).
    "${NAM_DIR}/Dependencies/AudioDSPTools/dsp/ResamplingContainer")
  target_compile_features(nam_core PUBLIC cxx_std_20)
  # Stessi flag del build ufficiale: con Eigen e le espressioni template,
  # -Ofast e LTO valgono molto piu' dei punti percentuali.
  # Percorso veloce dedicato ai modelli A2 (a2_fast.cpp): senza questa define
  # i modelli A2 passano dal WaveNet generico e costano ~6x di piu'.
  target_compile_definitions(nam_core PRIVATE NAM_ENABLE_A2_FAST)
  if(MSVC)
    # Stessi obiettivi di -Ofast -flto, con i flag che MSVC capisce.
    target_compile_options(nam_core PRIVATE /O2 /GL)
    target_link_options(nam_core PRIVATE /LTCG)
  else()
    target_compile_options(nam_core PRIVATE -Ofast ${NAMZERO_LTO_FLAG})
    target_link_options(nam_core PRIVATE ${NAMZERO_LTO_FLAG})
  endif()
  # I parser del core si registrano con inizializzatori statici: in una
  # libreria statica gli oggetti non referenziati non vengono estratti e il
  # registro resterebbe vuoto ("No config parser registered"). Serve tenere
  # tutto: --whole-archive con GNU ld, -force_load con il linker Mach-O.
  if(APPLE)
    # Il link per percorso non basta: serve anche il link come target, che e'
    # quello che propaga gli include PUBBLICI di nam_core (Eigen, nlohmann)
    # a nam_slot.cpp.
    target_link_libraries(namzero-lite PRIVATE nam_core)
    target_link_libraries(namzero-lite PRIVATE "-Wl,-force_load,$<TARGET_FILE:nam_core>")
  elseif(MSVC)
    target_link_libraries(namzero-lite PRIVATE nam_core)
    # /WHOLEARCHIVE e' il --whole-archive di MSVC.
    target_link_options(namzero-lite PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:nam_core>")
  else()
    target_link_libraries(namzero-lite PRIVATE
      -Wl,--whole-archive nam_core -Wl,--no-whole-archive)
  endif()
  target_link_options(namzero-lite PRIVATE ${NAMZERO_LTO_FLAG})
  target_compile_definitions(namzero-lite PRIVATE NAMZERO_HAVE_NAM=1)
  target_include_directories(namzero-lite PRIVATE "${NAM_DIR}")
  # Solo lo slot amp parla C++20 (Eigen + core NAM).
  set_source_files_properties(src/dsp/nam_slot.cpp PROPERTIES CXX_STANDARD 20)
  add_executable(bench_nam_slot test/bench_nam_slot.cpp src/dsp/nam_slot.cpp)
  target_include_directories(bench_nam_slot PRIVATE src "${NAM_DIR}")
  if(APPLE)
    target_link_libraries(bench_nam_slot PRIVATE nam_core Threads::Threads)
    target_link_libraries(bench_nam_slot PRIVATE "-Wl,-force_load,$<TARGET_FILE:nam_core>")
  elseif(MSVC)
    target_link_libraries(bench_nam_slot PRIVATE nam_core Threads::Threads)
    target_link_options(bench_nam_slot PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:nam_core>")
  else()
    target_link_libraries(bench_nam_slot PRIVATE
      -Wl,--whole-archive nam_core -Wl,--no-whole-archive Threads::Threads)
  endif()
  target_link_options(bench_nam_slot PRIVATE ${NAMZERO_LTO_FLAG})
  target_compile_definitions(bench_nam_slot PRIVATE NAMZERO_HAVE_NAM=1)
  target_compile_features(bench_nam_slot PRIVATE cxx_std_20)
  message(STATUS "NAM abilitato da ${NAM_DIR}")
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Release")
  if(MSVC)
    target_compile_options(namzero-lite PRIVATE /O2)
  else()
    target_compile_options(namzero-lite PRIVATE -O3)
  endif()
endif()

# Test senza dipendenze audio: girano anche su un host senza ALSA.
enable_testing()
add_executable(wah_autoengage_test test/wah_autoengage_test.cpp)
target_include_directories(wah_autoengage_test PRIVATE src)
add_test(NAME wah_autoengage COMMAND wah_autoengage_test)

add_executable(drive_klon_test test/drive_klon_test.cpp)
target_include_directories(drive_klon_test PRIVATE src)
add_test(NAME drive_klon COMMAND drive_klon_test)

add_executable(switch_debounce_test test/switch_debounce_test.cpp)
target_include_directories(switch_debounce_test PRIVATE src)
add_test(NAME switch_debounce COMMAND switch_debounce_test)

add_executable(mod_fx_test test/mod_fx_test.cpp)
target_include_directories(mod_fx_test PRIVATE src)
add_test(NAME mod_fx COMMAND mod_fx_test)

add_executable(delay_level_test test/delay_level_test.cpp)
target_include_directories(delay_level_test PRIVATE src)
add_test(NAME delay_level COMMAND delay_level_test)

# Set di parametri per variante degli slot multi effetto (mod/drive/delay):
# default distinti, formato nuovo e storico, round-trip di salvataggio.
add_executable(slot_params_test test/slot_params_test.cpp)
target_include_directories(slot_params_test PRIVATE src third_party)
add_test(NAME slot_params COMMAND slot_params_test)

add_executable(wah_tone_test test/wah_tone_test.cpp)
target_include_directories(wah_tone_test PRIVATE src)
add_test(NAME wah_tone COMMAND wah_tone_test)

add_executable(filter_test test/filter_test.cpp)
target_include_directories(filter_test PRIVATE src)
add_test(NAME filter COMMAND filter_test)

add_executable(eq_test test/eq_test.cpp src/dsp/chain.cpp)
target_include_directories(eq_test PRIVATE src)
add_test(NAME eq COMMAND eq_test)

# Looper: autostart con attesa della prima nota, oltre alla non regressione di
# rec/play/dub/stop/clear. Header-only, nessuna dipendenza audio.
add_executable(looper_slot_test test/looper_slot_test.cpp)
target_include_directories(looper_slot_test PRIVATE src)
add_test(NAME looper_slot COMMAND looper_slot_test)

# Il convolutore promette "nessuna latenza aggiuntiva": se non fosse vero, il
# ritardo dichiarato dalla catena sarebbe sbagliato di un blocco intero.
add_executable(convolver_latency_test test/convolver_latency_test.cpp
  src/dsp/partitioned_convolver.cpp)
target_include_directories(convolver_latency_test PRIVATE src)
add_test(NAME convolver_latency COMMAND convolver_latency_test)

# Anello del device: il riallineamento (discard) e' quello che impedisce a un
# accumulo di diventare latenza permanente.
add_executable(frame_ring_test test/frame_ring_test.cpp)
target_include_directories(frame_ring_test PRIVATE src)
add_test(NAME frame_ring COMMAND frame_ring_test)

# Periodi NON multipli del blocco interno: e' il caso normale su WASAPI (il
# periodo lo impone il sistema, 480 frame = 7,5 blocchi da 64). Con la versione
# precedente l'uscita perdeva campioni li' e l'IR faceva click a ogni periodo.
add_executable(convolver_blocks_test test/convolver_blocks_test.cpp
  src/dsp/partitioned_convolver.cpp)
target_include_directories(convolver_blocks_test PRIVATE src)
add_test(NAME convolver_blocks COMMAND convolver_blocks_test)

# Meter: scala in dBFS, decadimento del picco, fondo scala.
add_executable(meter_test test/meter_test.cpp)
target_include_directories(meter_test PRIVATE src)
add_test(NAME meter COMMAND meter_test)

add_executable(tuner_test test/tuner_test.cpp)
target_include_directories(tuner_test PRIVATE src)
add_test(NAME tuner COMMAND tuner_test)

# Benchmark manuale (non ctest): si misura sul Pi con ./build/tuner_bench.
add_executable(tuner_bench test/tuner_bench.cpp)
target_include_directories(tuner_bench PRIVATE src)

add_executable(midi_parser_test test/midi_parser_test.cpp)
target_include_directories(midi_parser_test PRIVATE src)
add_test(NAME midi_parser COMMAND midi_parser_test)

# Canale di controllo su TCP loopback: e' il percorso usato su Windows, dove
# il Python della UI non ha AF_UNIX. Il test gira anche su POSIX apposta (stesso
# codice, quindi il ramo Windows si collauda senza Windows).
add_executable(control_socket_test test/control_socket_test.cpp
  src/control/control_socket.cpp)
target_include_directories(control_socket_test PRIVATE src)
if(WIN32)
  target_link_libraries(control_socket_test PRIVATE ws2_32)
endif()
add_test(NAME control_socket COMMAND control_socket_test)

# AF_UNIX e sys/un.h sono POSIX: su Windows il test non compila, e in ogni caso
# la classe e' uno stub (il bridge BLE e' rimandato, vedi WIN_PLAN.md F7).
if(NOT WIN32)
  add_executable(midi_socket_test test/midi_socket_test.cpp src/control/midi_socket.cpp)
  target_include_directories(midi_socket_test PRIVATE src)
  add_test(NAME midi_socket COMMAND midi_socket_test)
endif()

add_executable(midi_config_test test/midi_config_test.cpp src/control/midi_config.cpp)
target_include_directories(midi_config_test PRIVATE src third_party)
add_test(NAME midi_config COMMAND midi_config_test)

add_executable(data_root_test test/data_root_test.cpp src/engine/data_root.cpp)
target_include_directories(data_root_test PRIVATE src)
add_test(NAME data_root COMMAND data_root_test)

add_executable(engine_swap_test test/engine_swap_test.cpp src/dsp/nam_slot.cpp)
target_include_directories(engine_swap_test PRIVATE src third_party)
target_link_libraries(engine_swap_test PRIVATE namzero_engine)
set_source_files_properties(src/dsp/nam_slot.cpp PROPERTIES CXX_STANDARD 20)
if(WIN32)
  target_link_libraries(engine_swap_test PRIVATE ws2_32)
elseif(UNIX)
  target_link_libraries(engine_swap_test PRIVATE Threads::Threads)
endif()
add_test(NAME engine_swap COMMAND engine_swap_test)

# I2: modello al rate di training con il host a un rate diverso. Richiede un
# modello .nam reale (i test girano dalla root del repository) e NAM abilitato.
if(NAM_DIR)
  add_executable(nam_resample_test test/nam_resample_test.cpp src/dsp/nam_slot.cpp)
  target_include_directories(nam_resample_test PRIVATE src third_party "${NAM_DIR}")
  target_link_libraries(nam_resample_test PRIVATE Threads::Threads)
  target_compile_definitions(nam_resample_test PRIVATE NAMZERO_HAVE_NAM=1)
  target_compile_features(nam_resample_test PRIVATE cxx_std_20)
  if(APPLE)
    target_link_libraries(nam_resample_test PRIVATE nam_core
      "-Wl,-force_load,$<TARGET_FILE:nam_core>")
  elseif(MSVC)
    target_link_libraries(nam_resample_test PRIVATE nam_core)
    target_link_options(nam_resample_test PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:nam_core>")
  else()
    target_link_libraries(nam_resample_test PRIVATE
      -Wl,--whole-archive nam_core -Wl,--no-whole-archive)
  endif()
  add_test(NAME nam_resample
           COMMAND nam_resample_test
           WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endif()

# API di configurazione MIDI lato server (web/server.py): validazione dei CC e
# fusione del patch nel midi.json. Non serve il motore: si importano le
# funzioni e la config e' puntata a una directory temporanea.
# I test Python delle API usano percorsi POSIX (/tmp, PATH, nomi di file) e su
# Windows non sono portabili: la CI li esclude con lo stesso criterio.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  # Canale di controllo via TCP loopback: file-porta, riconnessione, errori
  # chiari. Portabile (tempfile + socket TCP), quindi gira anche su Windows,
  # dove e' il percorso in produzione. Inserito prima del blocco POSIX qui
  # sotto proprio perche' non ha i vincoli di percorso degli altri.
  add_test(NAME ctl_tcp
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/ctl_tcp_test.py)
  # Protocollo end-to-end col motore vero: spawn offline, socket Unix,
  # snapshot e comandi (set/param/eq) oltre alla sopravvivenza ai comandi
  # sconosciuti. E' il gate del dispatcher estratto in Engine (E2 di
  # PIANO_PLUGIN.md) e resterà il test della socket del plugin (E4/I3).
  add_test(NAME ctl_protocol
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/ctl_protocol_test.py
                   $<TARGET_FILE:namzero-lite>)
  # Le liste dei tipi (mod/drive/delay) vivono in tre posti: motore, menu
  # della UI e validazione del server. Il test li confronta leggendo i file.
  add_test(NAME web_types
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/web_types_coherence_test.py)
endif()
if(Python3_Interpreter_FOUND AND NOT WIN32)
  add_test(NAME midi_api
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/midi_api_test.py)
  # Opzione globale "Run A2 Full" e cancellazione di modelli/IR: validazione
  # dei percorsi, 409 quando il file e' citato da un preset, merge che non
  # perde il resto di presets.json.
  add_test(NAME nam_api
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/nam_api_test.py)
endif()

# E2E del canale GUI client (porta fissa 51717): richiede il target
# Standalone del plugin (esiste solo con JUCE in third_party) e macOS.
if(TARGET namzero_plugin_Standalone AND APPLE)
  # Il percorso del bundle va passato esplicito: il test non puo' indovinare
  # la directory di build (build/ in locale, build-mac/ su macOS/CI).
  add_test(NAME gui_client_e2e
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/gui_client_e2e.py
                   $<TARGET_BUNDLE_DIR:namzero_plugin_Standalone>)
endif()

# Componente manopola (web/knob.js): geometria (angoli, arco, taper) e contratto
# con il resto della pagina (k.input.value si legge e si scrive come su un
# range nativo). Gira in node con un DOM finto: niente browser, niente GUI.
# Se node non c'e' il test si salta, come fa scripts/check-web-js.sh.
find_program(NODE_EXECUTABLE node)
if(NODE_EXECUTABLE)
  add_test(NAME web_knob
           COMMAND ${NODE_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/knob_test.js)
  # Rotella -> scorrimento orizzontale della pedaliera, con le eccezioni
  # (trackpad, modificatori, contenuto che ci sta tutto).
  add_test(NAME web_scroll
           COMMAND ${NODE_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/scroll_test.js)
  # Rotella condivisa (web/ui.js): un <a download> non e' una navigazione.
  # Mostrava la rotella al click su Esporta e nessuno la toglieva.
  add_test(NAME web_spinner
           COMMAND ${NODE_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/ui_spinner_test.js)
  # Colori della vista stomp: spento = stessa tinta, molto desaturata.
  add_test(NAME web_views
           COMMAND ${NODE_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/views_test.js)
endif()
