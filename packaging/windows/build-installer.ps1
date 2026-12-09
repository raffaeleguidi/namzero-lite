<#
.SYNOPSIS
    Costruisce il pacchetto Windows di namzero-lite e l'installer Inno Setup.

.DESCRIPTION
    Prepara dist\win\app con il layout esatto che l'installer copia in
    %LOCALAPPDATA%\Programs\namzero-lite, poi chiama ISCC e stampa il percorso
    dell'output (dist\namzero-lite-<versione>-win64.exe).

    Il layout dello staging (vedi anche docs\windows.md):

        dist\win\app\
            namzero-lite.exe        motore (copiato da -EnginePath)
            web\                    UI, gli stessi file del pacchetto Debian
            python\                 launcher PyInstaller one-folder
            models\                 *.nam (esclusi con -SkipAssets)
            irs-factory\            *.wav (esclusi con -SkipAssets)
            config\                 factory della config, device = "default"
            VERSION

    Non compila il motore: prendi namzero-lite.exe da una build MSVC
    (cmake -S . -B build-win; cmake --build build-win --config Release, oppure
    il job windows.yml su GitHub) o dal ciclo mingw/Wine (scripts/build-win.sh).
    Se il binario non c'e', lo script si ferma e dice cosa manca invece di
    produrre un installer senza motore.

.PARAMETER Version
    Versione del pacchetto. Default: il contenuto di VERSION.

.PARAMETER EnginePath
    Percorso di namzero-lite.exe. Default: il primo fra
    build-win\Release\namzero-lite.exe, build-win\namzero-lite.exe,
    build\Release\namzero-lite.exe, build\namzero-lite.exe.

.PARAMETER IsccPath
    Percorso di ISCC.exe. Default: installazione standard di Inno Setup 6
    (Program Files, Program Files (x86), %LOCALAPPDATA%\Programs).

.PARAMETER PythonExe
    Interprete Python con PyInstaller e pywebview. Default: `python` nel PATH.

.PARAMETER SkipAssets
    Build "light": non copia models\ e irs-factory\ (circa 10 MB invece di
    25). Passa /DSkipAssets=1 a Inno, cosi' l'esclusione e' anche nel
    contenuto dell'installer, non solo nella cartella.

.PARAMETER SkipLauncher
    Riusa il python\ gia' presente in dist\win\app (iterazione sull'installer
    senza rifare PyInstaller, che richiede ~1 minuto).

.PARAMETER Clean
    Cancella dist\win prima di iniziare.

.EXAMPLE
    .\packaging\windows\build-installer.ps1

.EXAMPLE
    .\packaging\windows\build-installer.ps1 -SkipAssets -Version 0.2.1
#>

#Requires -Version 5.1
[CmdletBinding()]
param(
    [string]$Version = "",
    [string]$EnginePath = "",
    [string]$IsccPath = "",
    [string]$PythonExe = "",
    [switch]$SkipAssets,
    [switch]$SkipLauncher,
    [switch]$Clean
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

function Step([string]$Text) {
    Write-Host ""
    Write-Host "== $Text" -ForegroundColor Cyan
}

function Note([string]$Text) {
    Write-Host "   $Text"
}

function Warn([string]$Text) {
    Write-Host "   ATTENZIONE: $Text" -ForegroundColor Yellow
}

function Fail([string]$Text) {
    Write-Host ""
    Write-Host "errore: $Text" -ForegroundColor Red
    exit 1
}

# ── posizioni ──────────────────────────────────────────────────────────────

$Repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Stage = Join-Path $Repo "dist\win"
$AppRoot = Join-Path $Stage "app"
$Iss = Join-Path $Repo "packaging\windows\namzero-lite.iss"

Note "repo: $Repo"

# ── prerequisiti: file del repo ────────────────────────────────────────────

Step "verifico i file del repo"

$required = @(
    "VERSION",
    "web\server.py",
    "config\presets.json",
    "config\midi.json",
    "packaging\launcher\namzero-lite-gui.py",
    "packaging\windows\namzero-lite-win.py",
    "packaging\windows\namzero-lite.iss"
)
foreach ($rel in $required) {
    $full = Join-Path $Repo $rel
    if (-not (Test-Path -LiteralPath $full)) {
        Fail "manca $rel nel repo ($full)"
    }
    Note "ok  $rel"
}

# ── versione ──────────────────────────────────────────────────────────────

Step "versione"

if (-not $Version) {
    $Version = (Get-Content -LiteralPath (Join-Path $Repo "VERSION") -Raw).Trim()
}
# VersionInfoVersion dell'installer vuole numeri: "0.2.1" va bene, "0.2.1-rc1"
# no. Meglio fermarsi qui che vedere ISCC fallire con un messaggio oscuro.
if ($Version -notmatch '^[0-9]+(\.[0-9]+){0,3}$') {
    Fail "versione non numerica: '$Version' (serve x.y[.z])"
}
Note "versione: $Version"

# ── prerequisiti: Python + PyInstaller ────────────────────────────────────

Step "verifico Python, PyInstaller e pywebview"

if (-not $PythonExe) {
    $cmd = Get-Command python -ErrorAction SilentlyContinue
    if ($null -eq $cmd) {
        Fail "python non e' nel PATH: installa Python 3.11+ x64 oppure passa -PythonExe"
    }
    $PythonExe = $cmd.Source
}
Note "python: $PythonExe"

& $PythonExe -c "import sys; sys.exit(0 if sys.version_info >= (3, 9) else 1)"
if ($LASTEXITCODE -ne 0) {
    Fail "$PythonExe e' troppo vecchio (serve Python 3.9+; consigliato 3.11 x64)"
}

& $PythonExe -c "import PyInstaller; print(PyInstaller.__version__)" | Out-Null
if ($LASTEXITCODE -ne 0) {
    Fail "PyInstaller assente: $PythonExe -m pip install --upgrade pyinstaller"
}
Note "PyInstaller: ok"

# find_spec non importa il pacchetto: un errore di import qui sporcherebbe
# l'output con un traceback che sembra un guasto, mentre stiamo solo
# controllando che ci sia.
$hasWebview = & $PythonExe -c "import importlib.util as u; print('yes' if u.find_spec('webview') else 'no')"
if ($hasWebview -ne "yes") {
    Fail "pywebview assente: $PythonExe -m pip install pywebview (su Windows tira dentro anche pythonnet)"
}
Note "pywebview: ok"

$hasClr = & $PythonExe -c "import importlib.util as u; print('yes' if u.find_spec('clr') else 'no')"
if ($hasClr -ne "yes") {
    Warn "pythonnet non installato: pywebview ha bisogno di pythonnet su Windows ($PythonExe -m pip install pythonnet)"
}

# ── prerequisiti: Inno Setup ──────────────────────────────────────────────

Step "verifico Inno Setup 6"

if (-not $IsccPath) {
    $candidates = New-Object System.Collections.Generic.List[string]
    $bases = New-Object System.Collections.Generic.List[string]
    if ($env:ProgramFiles) { $bases.Add($env:ProgramFiles) }
    if (${env:ProgramFiles(x86)}) { $bases.Add(${env:ProgramFiles(x86)}) }
    if ($env:LOCALAPPDATA) { $bases.Add((Join-Path $env:LOCALAPPDATA "Programs")) }
    foreach ($base in $bases) {
        $candidates.Add((Join-Path $base "Inno Setup 6\ISCC.exe"))
    }
    $found = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($null -ne $found) {
        $candidates.Add($found.Source)
    }
    foreach ($cand in $candidates) {
        if (Test-Path -LiteralPath $cand) {
            $IsccPath = $cand
            break
        }
    }
}
if (-not $IsccPath -or -not (Test-Path -LiteralPath $IsccPath)) {
    Fail ("ISCC.exe (Inno Setup 6) non trovato. Installa Inno Setup 6.3+:" + [Environment]::NewLine +
        "  winget install JRSoftware.InnoSetup" + [Environment]::NewLine +
        "oppure passa -IsccPath 'C:\Program Files (x86)\Inno Setup 6\ISCC.exe'")
}
Note "ISCC: $IsccPath"
# x64compatible (usato dal .iss) esiste da Inno Setup 6.3: con 6.2 la
# compilazione fallirebbe con "unknown architecture". Meglio dirlo qui.
$isccVersion = (Get-Item -LiteralPath $IsccPath).VersionInfo.FileVersion
Note "versione ISCC: $isccVersion"
if ($isccVersion -match '^(\d+)\.(\d+)' ) {
    $major = [int]$Matches[1]
    $minor = [int]$Matches[2]
    if ($major -lt 6 -or ($major -eq 6 -and $minor -lt 3)) {
        Fail "serve Inno Setup 6.3 o successivo (trovato $isccVersion): il .iss usa ArchitecturesAllowed=x64compatible"
    }
} else {
    Warn "versione di ISCC non riconosciuta ('$isccVersion'): se la compilazione si lamenta di x64compatible, aggiorna Inno Setup"
}

# ── staging ───────────────────────────────────────────────────────────────

Step "preparo lo staging in dist\win\app"

if ($Clean -and (Test-Path -LiteralPath $Stage)) {
    Note "cancello $Stage"
    Remove-Item -LiteralPath $Stage -Recurse -Force
}
foreach ($sub in @("", "web", "python", "models", "irs-factory", "config")) {
    $dir = if ($sub) { Join-Path $AppRoot $sub } else { $AppRoot }
    if (-not (Test-Path -LiteralPath $dir)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
}

# ── motore ────────────────────────────────────────────────────────────────

Step "copio il motore"

if (-not $EnginePath) {
    foreach ($rel in @("build-win\Release\namzero-lite.exe",
                       "build-win\namzero-lite.exe",
                       "build\Release\namzero-lite.exe",
                       "build\namzero-lite.exe")) {
        $cand = Join-Path $Repo $rel
        if (Test-Path -LiteralPath $cand) {
            $EnginePath = $cand
            break
        }
    }
}
if (-not $EnginePath -or -not (Test-Path -LiteralPath $EnginePath)) {
    Fail ("namzero-lite.exe non trovato. Compila prima il motore e passa il binario:" + [Environment]::NewLine +
        "  cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release; cmake --build build-win" + [Environment]::NewLine +
        "  (MSVC: cmake --build build-win --config Release; ciclo mingw/Wine: .\scripts\build-win.sh)" + [Environment]::NewLine +
        "oppure -EnginePath <percorso\namzero-lite.exe> (WIN_PLAN.md, fase F1)")
}
$engineTarget = Join-Path $AppRoot "namzero-lite.exe"
Copy-Item -LiteralPath $EnginePath -Destination $engineTarget -Force
Note "motore: $EnginePath"
Note ("dimensione: {0:N1} MB" -f ((Get-Item -LiteralPath $engineTarget).Length / 1MB))

# ── web UI ────────────────────────────────────────────────────────────────

Step "copio la web UI"

Copy-Item -Path (Join-Path $Repo "web\*") -Destination (Join-Path $AppRoot "web") -Recurse -Force
# Bytecode di una run precedente e residui di sviluppo: nell'installer non
# servono e confondono un confronto fra versioni.
Get-ChildItem -LiteralPath (Join-Path $AppRoot "web") -Recurse -Directory -Filter "__pycache__" |
    Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
Get-ChildItem -LiteralPath (Join-Path $AppRoot "web") -Recurse -File -Include "*.pyc", "*.pyo" |
    Remove-Item -Force -ErrorAction SilentlyContinue
Note "web: ok"

# ── config di fabbrica ────────────────────────────────────────────────────

Step "copio la config di fabbrica"

Copy-Item -Path (Join-Path $Repo "config\*") -Destination (Join-Path $AppRoot "config") -Recurse -Force

# Il preset di fabbrica nasce sul Raspberry, dove il device e' "hw:XTONE".
# Su Windows quel nome non esiste (i device sono endpoint WASAPI) e un primo
# avvio con quel valore produrrebbe un tentativo fallito e una riga d'errore
# nel log. "default" e' il primo candidato del fallback del motore.
# Stessa scelta di scripts\build-mac.sh. La config per-utente gia' esistente
# non viene toccata: il launcher non sovrascrive.
$presetsFile = Join-Path $AppRoot "config\presets.json"
& $PythonExe -c "import json,sys; p=sys.argv[1]; d=json.load(open(p, encoding='utf-8')); d.setdefault('audio', {})['device']='default'; f=open(p, 'w', encoding='utf-8'); json.dump(d, f, indent=2); f.write('\n'); f.close()" $presetsFile
if ($LASTEXITCODE -ne 0) {
    Fail "non riesco a impostare audio.device=default in $presetsFile"
}
Note "config\presets.json: audio.device = default"
Note "config\midi.json: lasciato com'e' (i nomi dei device WinMM sono quelli veri, vedi docs\windows.md)"

# ── modelli e IR ──────────────────────────────────────────────────────────

if ($SkipAssets) {
    Step "modelli e IR: esclusi (-SkipAssets, build light)"
} else {
    Step "copio modelli e IR di fabbrica"

    $models = @(Get-ChildItem -LiteralPath (Join-Path $Repo "models") -Filter "*.nam" -File)
    if ($models.Count -eq 0) {
        Warn "nessun modello .nam in models\: il pacchetto si installa ma i preset non trovano l'amplificatore"
    } else {
        Copy-Item -Path (Join-Path $Repo "models\*.nam") -Destination (Join-Path $AppRoot "models") -Force
        Note ("modelli: {0} file" -f $models.Count)
    }

    $irs = @(Get-ChildItem -LiteralPath (Join-Path $Repo "irs") -Filter "*.wav" -File)
    if ($irs.Count -eq 0) {
        Warn "nessuna IR .wav in irs\: lo slot IR restera' spento al primo avvio"
    } else {
        Copy-Item -Path (Join-Path $Repo "irs\*.wav") -Destination (Join-Path $AppRoot "irs-factory") -Force
        Note ("IR: {0} file" -f $irs.Count)
    }
}

# ── VERSION ───────────────────────────────────────────────────────────────

$versionFile = Join-Path $AppRoot "VERSION"
[System.IO.File]::WriteAllText($versionFile, $Version + "`n", (New-Object System.Text.UTF8Encoding($false)))
Note "VERSION: $Version"

# ── icona (opzionale) ─────────────────────────────────────────────────────

Step "icona"

$Icon = Join-Path $Repo "packaging\windows\namzero-lite.ico"
if (-not (Test-Path -LiteralPath $Icon)) {
    $png = Join-Path $Repo "packaging\desktop\icons\hicolor\256x256\apps\namzero-lite.png"
    if (Test-Path -LiteralPath $png) {
        $generated = Join-Path $Stage "namzero-lite.ico"
        & $PythonExe -c "import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2], sizes=[(16,16),(24,24),(32,32),(48,48),(64,64),(128,128),(256,256)])" $png $generated 2>$null
        if ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $generated)) {
            $Icon = $generated
            Note "icona generata da $png (Pillow)"
        } else {
            Warn "Pillow assente: installer con l'icona predefinita ($PythonExe -m pip install pillow)"
            $Icon = ""
        }
    } else {
        Warn "nessuna icona (ne' packaging\windows\namzero-lite.ico ne' il PNG 256x256)"
        $Icon = ""
    }
} else {
    Note "icona: $Icon"
}
# ISCC separa i parametri /D sullo spazio: un percorso con spazi renderebbe
# ambiguo /DMyIcon=... Meglio rinunciare all'icona che compilare per sbaglio
# con un percorso troncato.
if ($Icon -and ($Icon -match '\s')) {
    Warn "il percorso dell'icona contiene spazi: installer senza icona"
    $Icon = ""
}

# ── launcher PyInstaller ──────────────────────────────────────────────────

if ($SkipLauncher) {
    Step "launcher: riuso quello gia' in dist\win\app\python (-SkipLauncher)"
    if (-not (Test-Path -LiteralPath (Join-Path $AppRoot "python\namzero-lite-win.exe"))) {
        Fail "manca dist\win\app\python\namzero-lite-win.exe: togli -SkipLauncher"
    }
} else {
    Step "costruisco il launcher (PyInstaller one-folder)"

    $pyDist = Join-Path $Stage "launcher"
    $pyWork = Join-Path $Stage "pyinstaller-work"
    $pyArgs = @(
        "-m", "PyInstaller",
        "--noconfirm", "--clean",
        "--onedir",
        "--name", "namzero-lite-win",
        "--distpath", $pyDist,
        "--workpath", $pyWork,
        "--specpath", $pyWork,
        # namzero-lite-gui.py viene caricato a runtime da importlib (non e' un
        # modulo importabile per nome): va impacchettato come dato, e il
        # launcher lo cerca in sys._MEIPASS (cioe' python\_internal).
        "--add-data", "$Repo\packaging\launcher\namzero-lite-gui.py;.",
        # Exe "senza console": l'unica finestra e' quella WebView2. Il ruolo
        # web server gira nello stesso exe con --web-server.
        "--windowed"
    )
    if ($Icon) {
        $pyArgs += @("--icon", $Icon)
    }
    $pyArgs += (Join-Path $Repo "packaging\windows\namzero-lite-win.py")

    & $PythonExe @pyArgs
    if ($LASTEXITCODE -ne 0) {
        Fail "PyInstaller ha fallito (codice $LASTEXITCODE)"
    }

    $built = Join-Path $pyDist "namzero-lite-win"
    $exe = Join-Path $built "namzero-lite-win.exe"
    if (-not (Test-Path -LiteralPath $exe)) {
        Fail "PyInstaller non ha prodotto $exe"
    }
    Copy-Item -Path (Join-Path $built "*") -Destination (Join-Path $AppRoot "python") -Recurse -Force
    Note "launcher: $exe"
    Note ("dimensione: {0:N1} MB" -f ((Get-ChildItem -LiteralPath (Join-Path $AppRoot "python") -Recurse -File |
        Measure-Object -Property Length -Sum).Sum / 1MB))
}

# ── controllo finale dello staging ────────────────────────────────────────

Step "controllo lo staging"

$must = @("namzero-lite.exe", "VERSION", "web\server.py", "python\namzero-lite-win.exe",
          "config\presets.json")
foreach ($rel in $must) {
    $full = Join-Path $AppRoot $rel
    if (-not (Test-Path -LiteralPath $full)) {
        Fail "staging incompleto: manca $rel"
    }
    Note "ok  $rel"
}
if (-not $SkipAssets) {
    foreach ($pair in @(@("models", "*.nam"), @("irs-factory", "*.wav"))) {
        $n = @(Get-ChildItem -LiteralPath (Join-Path $AppRoot $pair[0]) -Filter $pair[1] -File).Count
        if ($n -eq 0) {
            Warn "staging: $($pair[0]) e' vuota (l'installer si compila lo stesso)"
        } else {
            Note "ok  $($pair[0]): $n file"
        }
    }
}

# ── installer ─────────────────────────────────────────────────────────────

Step "compilo l'installer"

$defines = @("/DMyAppVersion=$Version")
if ($SkipAssets) {
    # Esclusione in compilazione, non solo a runtime: cosi' i modelli e le IR
    # non entrano proprio nel .exe e la build light resta piccola.
    $defines += "/DSkipAssets=1"
}
if ($Icon) {
    $defines += "/DMyIcon=$Icon"
}

Note "ISCC $($defines -join ' ') $Iss"
& $IsccPath @defines $Iss
if ($LASTEXITCODE -ne 0) {
    Fail "ISCC ha fallito (codice $LASTEXITCODE)"
}

$out = Join-Path $Repo "dist\namzero-lite-$Version-win64.exe"
if (-not (Test-Path -LiteralPath $out)) {
    Fail "ISCC non ha prodotto $out (controlla OutputDir nel .iss)"
}

Write-Host ""
Write-Host "pronto: $out" -ForegroundColor Green
Write-Host ("   dimensione: {0:N1} MB" -f ((Get-Item -LiteralPath $out).Length / 1MB))
Write-Host "   installa:   avvia il .exe (nessun amministratore richiesto)"
Write-Host "   percorso:   %LOCALAPPDATA%\Programs\namzero-lite"
Write-Host "   dati:       %APPDATA%\namzero (config), %LOCALAPPDATA%\namzero (modelli, IR, log)"
if ($SkipAssets) {
    Write-Host "   build light: senza modelli e IR (i preset useranno quelli che carichi tu)"
}
Write-Host ""
Write-Host "Nota: l'installer non e' firmato (Authenticode fuori perimetro): al primo"
Write-Host "avvio Windows mostrera' SmartScreen. Si prosegue con 'Ulteriori"
Write-Host "informazioni' -> 'Esegui comunque'."
