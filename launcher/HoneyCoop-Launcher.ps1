# HoneyCoop launcher: sets up a private modded copy of "Honey, I Joined a Cult" (the Steam install is never
# modified) and starts it as co-op host or client.
# -Headless host|client [-Ip x.x.x.x]: same setup without the window, and without starting the game.
# -Version / -ExePath: passed by HoneyCoop.exe; used to update itself from the GitHub releases.
param([ValidateSet('', 'host', 'client')][string]$Headless = '', [string]$Ip = '127.0.0.1',
      [string]$Version = '0.0.0', [string]$ExePath = '')
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

$ErrorLog = Join-Path $env:LOCALAPPDATA 'HoneyCoop\launcher-error.log'
trap {
    $msg = "$(Get-Date -Format s)  $($_.Exception.Message)`n$($_.ScriptStackTrace)`n"
    Add-Content -Path $ErrorLog -Value $msg -ErrorAction SilentlyContinue
    [System.Windows.Forms.MessageBox]::Show("Algo falló en HoneyCoop:`n`n$($_.Exception.Message)`n`n(detalles en $ErrorLog)", 'HoneyCoop', 'OK', 'Error') | Out-Null
    exit 1
}

$Repo = 'podselxd/HoneyCoop'

# Newer release on GitHub? Download its HoneyCoop.exe over this one and start it. Any failure (offline,
# rate limit...) just continues with the installed version.
function Update-Self {
    if (-not $ExePath -or $Headless) { return }
    try {
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -TimeoutSec 6 -Headers @{ 'User-Agent' = 'HoneyCoop-Launcher' }
        $latest = [version](($rel.tag_name -replace '^v', '') -replace '[^0-9\.].*$', '')
        if ($latest -le [version]$Version) { return }
        $asset = $rel.assets | Where-Object { $_.name -eq 'HoneyCoop.exe' } | Select-Object -First 1
        if (-not $asset) { return }

        $splash = New-Object System.Windows.Forms.Form
        $splash.Text = 'HoneyCoop'; $splash.Size = New-Object System.Drawing.Size(360, 110)
        $splash.StartPosition = 'CenterScreen'; $splash.FormBorderStyle = 'FixedDialog'; $splash.ControlBox = $false
        $lbl = New-Object System.Windows.Forms.Label
        $lbl.Text = "Actualizando HoneyCoop a la versión $latest..."; $lbl.AutoSize = $true; $lbl.Location = '20,25'
        $lbl.Font = New-Object System.Drawing.Font('Segoe UI', 10)
        $splash.Controls.Add($lbl); $splash.Show(); [System.Windows.Forms.Application]::DoEvents()

        $new = "$ExePath.new"
        Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $new -UseBasicParsing -TimeoutSec 120
        $old = "$ExePath.old"
        Remove-Item $old -Force -ErrorAction SilentlyContinue
        Move-Item $ExePath $old -Force
        Move-Item $new $ExePath -Force
        $splash.Close()
        Start-Process $ExePath
        exit
    } catch {
        if ($splash) { $splash.Close() }
    }
}
Update-Self

$AppId     = 841190
$Here      = Split-Path -Parent $MyInvocation.MyCommand.Path
$Files     = Join-Path $Here 'files'
$Home_     = Join-Path $env:LOCALAPPDATA 'HoneyCoop'
$GameDir   = Join-Path $Home_ 'game'
$GameExe   = Join-Path $GameDir 'Honey, I Joined a Cult.exe'
$Marker    = Join-Path $Home_ 'installed-from.txt'
$ModDir    = Join-Path $GameDir 'mods\native'
$CfgDir    = Join-Path $ModDir 'honeycoop'
$Ini       = Join-Path $CfgDir 'honeycoop.ini'
$Settings  = Join-Path $Home_ 'launcher.txt'

function Find-SteamGame {
    $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if (-not $steam) { return $null }
    $steam = $steam -replace '/', '\'
    $libs = @($steam)
    $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
    if (Test-Path $vdf) {
        foreach ($m in [regex]::Matches((Get-Content $vdf -Raw), '"path"\s+"([^"]+)"')) { $libs += ($m.Groups[1].Value -replace '\\\\', '\') }
    }
    foreach ($lib in $libs | Select-Object -Unique) {
        $acf = Join-Path $lib "steamapps\appmanifest_$AppId.acf"
        if (Test-Path $acf) {
            $dir = [regex]::Match((Get-Content $acf -Raw), '"installdir"\s+"([^"]+)"').Groups[1].Value
            $full = Join-Path $lib "steamapps\common\$dir"
            if (Test-Path (Join-Path $full 'Honey, I Joined a Cult.exe')) { return $full }
        }
    }
    return $null
}

function Get-SteamExe {
    $p = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamExe
    if ($p) { return ($p -replace '/', '\') }
    return $null
}

function Get-MyIPs {
    $out = @()
    foreach ($a in Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue) {
        if ($a.IPAddress -like '127.*' -or $a.IPAddress -like '169.254.*') { continue }
        $tag = ''
        if ($a.IPAddress -like '26.*') { $tag = '  (Radmin VPN)' }
        elseif ($a.IPAddress -like '100.*') { $tag = '  (Tailscale)' }
        elseif ($a.InterfaceAlias) { $tag = "  ($($a.InterfaceAlias))" }
        $out += "$($a.IPAddress)$tag"
    }
    return $out
}

# Runs a console program without ever showing a console window (the launcher itself has none, so Windows
# would otherwise open a black window for each one), keeping the launcher window responsive meanwhile.
function Invoke-Hidden([string]$exe, [string[]]$arguments) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = ($arguments | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
    $psi.CreateNoWindow = $true
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.EnvironmentVariables['PATH'] = $env:PATH
    $p = [System.Diagnostics.Process]::Start($psi)
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()
    while (-not $p.WaitForExit(100)) { [System.Windows.Forms.Application]::DoEvents() }
    return $outTask.Result + $errTask.Result
}

function Install-Or-Update([System.Windows.Forms.Label]$status) {
    New-Item -ItemType Directory -Force -Path $Home_ | Out-Null
    $src = Find-SteamGame
    if (-not $src) { throw "No encontré 'Honey, I Joined a Cult' en tu Steam. ¿Está instalado?" }
    $srcExe = Join-Path $src 'Honey, I Joined a Cult.exe'
    $stamp = "$srcExe|$((Get-Item $srcExe).Length)|$((Get-Item $srcExe).LastWriteTimeUtc.Ticks)"
    $needCopy = -not (Test-Path $GameExe) -or -not (Test-Path $Marker) -or ((Get-Content $Marker -Raw).Trim() -ne $stamp)

    if ($needCopy) {
        $status.Text = 'Copiando el juego (solo la primera vez, ~550 MB)...'; [System.Windows.Forms.Application]::DoEvents()
        New-Item -ItemType Directory -Force -Path $GameDir | Out-Null
        Invoke-Hidden 'robocopy.exe' @($src, $GameDir, '/E', '/NFL', '/NDL', '/NJH', '/NJS', '/NP', '/XD', 'mods') | Out-Null
        Set-Content -Path (Join-Path $GameDir 'steam_appid.txt') -Value $AppId -Encoding ascii -NoNewline
        Copy-Item (Join-Path $Files 'AurieCore-x86.dll') $GameDir -Force

        $status.Text = 'Aplicando el parche...'; [System.Windows.Forms.Application]::DoEvents()
        Copy-Item $srcExe $GameExe -Force
        $env:PATH = "$Files;$env:PATH"   # AurieDeploy32 needs libc++.dll / libunwind.dll from here
        $out = Invoke-Hidden (Join-Path $Files 'AurieDeploy32.exe') @($GameExe, (Join-Path $GameDir 'AurieCore-x86.dll'), 'install')
        if ($out -notmatch 'File saved successfully') { throw "El parche falló:`n$out" }
        Set-Content -Path $Marker -Value $stamp -Encoding utf8
    }

    $status.Text = 'Instalando el mod...'; [System.Windows.Forms.Application]::DoEvents()
    New-Item -ItemType Directory -Force -Path $CfgDir | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $GameDir 'mods\aurie') | Out-Null
    Copy-Item (Join-Path $Files 'honeycoop.dll') $ModDir -Force
    Copy-Item (Join-Path $Files 'globals.txt') $CfgDir -Force
    Copy-Item (Join-Path $Files 'handles.txt') $CfgDir -Force
    Copy-Item (Join-Path $Files 'engine_globals.txt') $CfgDir -Force
    Copy-Item (Join-Path $Files 'cursor.png') $CfgDir -Force
    Copy-Item (Join-Path $Files 'leader_look_vars.txt') $CfgDir -Force
}

function Write-Config([bool]$isHost, [string]$ip) {
    $role = if ($isHost) { 'host' } else { 'client' }
    $lines = @(
        '[coop]',
        "role=$role",
        "host_ip=$ip",
        'port=27777',
        'client_freeze=1',
        'sync_globals=1',
        'sync_instances=1',
        'client_destroy_extra=1',
        'auto_sync=1',
        'share_save=auto',
        'receive_save_as=SaveGame5.sav'
    )
    Set-Content -Path $Ini -Value $lines -Encoding ascii
    Set-Content -Path $Settings -Value "$role`n$ip" -Encoding utf8
}

function Start-SteamIfNeeded([System.Windows.Forms.Label]$status) {
    if (Get-Process steam -ErrorAction SilentlyContinue) { return }
    $steamExe = Get-SteamExe
    if (-not $steamExe) { throw 'No encontré Steam. Ábrelo y vuelve a intentar.' }
    $status.Text = 'Abriendo Steam...'; [System.Windows.Forms.Application]::DoEvents()
    Start-Process $steamExe -ArgumentList '-silent'
    for ($i = 0; $i -lt 60 -and -not (Get-Process steamwebhelper -ErrorAction SilentlyContinue); $i++) { Start-Sleep 1 }
    Start-Sleep 10
}

if ($Headless) {
    $s = New-Object System.Windows.Forms.Label
    Install-Or-Update $s
    Write-Config ($Headless -eq 'host') $(if ($Headless -eq 'host') { '0.0.0.0' } else { $Ip })
    "installed to $GameDir as $Headless"
    return
}

# ------------------------------------------------------------------ window

$form = New-Object System.Windows.Forms.Form
$form.Text = "HoneyCoop $Version - Honey, I Joined a Cult cooperativo"
$form.Size = New-Object System.Drawing.Size(520, 430)
$form.StartPosition = 'CenterScreen'
$form.FormBorderStyle = 'FixedDialog'
$form.MaximizeBox = $false
$font = New-Object System.Drawing.Font('Segoe UI', 10)
$form.Font = $font

$title = New-Object System.Windows.Forms.Label
$title.Text = 'Una sola secta, dos jugadores'
$title.Font = New-Object System.Drawing.Font('Segoe UI', 14, [System.Drawing.FontStyle]::Bold)
$title.Location = '20,15'; $title.AutoSize = $true
$form.Controls.Add($title)

$rbHost = New-Object System.Windows.Forms.RadioButton
$rbHost.Text = 'Ser anfitrión (mi partida, yo invito)'
$rbHost.Location = '20,60'; $rbHost.AutoSize = $true
$form.Controls.Add($rbHost)

$rbJoin = New-Object System.Windows.Forms.RadioButton
$rbJoin.Text = 'Unirme a la partida de otra persona'
$rbJoin.Location = '20,90'; $rbJoin.AutoSize = $true
$form.Controls.Add($rbJoin)

$ipLabel = New-Object System.Windows.Forms.Label
$ipLabel.Text = 'IP del anfitrión:'
$ipLabel.Location = '40,125'; $ipLabel.AutoSize = $true
$form.Controls.Add($ipLabel)

$ipBox = New-Object System.Windows.Forms.TextBox
$ipBox.Location = '160,122'; $ipBox.Width = 200
$form.Controls.Add($ipBox)

$info = New-Object System.Windows.Forms.TextBox
$info.Multiline = $true; $info.ReadOnly = $true; $info.ScrollBars = 'Vertical'
$info.Location = '20,160'; $info.Size = New-Object System.Drawing.Size(465, 150)
$form.Controls.Add($info)

$status = New-Object System.Windows.Forms.Label
$status.Location = '20,320'; $status.Size = New-Object System.Drawing.Size(465, 22)
$form.Controls.Add($status)

$play = New-Object System.Windows.Forms.Button
$play.Text = 'Jugar'
$play.Location = '385,350'; $play.Size = New-Object System.Drawing.Size(100, 32)
$form.Controls.Add($play)
$form.AcceptButton = $play

# Invite: copies a ready-to-paste message with the best IP (VPN first) for the host to send.
$invite = New-Object System.Windows.Forms.Button
$invite.Text = 'Invitar (copiar mi IP)'
$invite.Location = '20,350'; $invite.Size = New-Object System.Drawing.Size(190, 32)
$form.Controls.Add($invite)
$invite.Add_Click({
    $ips = @(Get-MyIPs | ForEach-Object { ($_ -split ' ')[0] })
    $best = $ips | Where-Object { $_ -like '26.*' } | Select-Object -First 1
    if (-not $best) { $best = $ips | Where-Object { $_ -like '100.*' } | Select-Object -First 1 }
    if (-not $best) { $best = $ips | Select-Object -First 1 }
    if (-not $best) {
        [System.Windows.Forms.MessageBox]::Show('No encontré ninguna IP de red.', 'HoneyCoop', 'OK', 'Warning') | Out-Null
        return
    }
    $msg = "¡Únete a mi secta en Honey, I Joined a Cult! Abre HoneyCoop, elige «Unirme a la partida de otra persona» y escribe esta IP: $best`r`nDescarga: https://github.com/podselxd/HoneyCoop/releases/latest"
    [System.Windows.Forms.Clipboard]::SetText($msg)
    $status.Text = "Invitación copiada (IP $best): pégala en el chat con Ctrl+V."
})

$hostHelp = @(
    'Como anfitrión:',
    '1. Pásale a tu compañera una de estas IPs (la de Radmin VPN o Tailscale si las usan):',
    ''
) + (Get-MyIPs | ForEach-Object { "      $_" }) + @(
    '',
    '2. Cuando Windows pregunte por el firewall, permite el acceso.',
    '3. Quédate en el menú del juego hasta que tu compañero/a se conecte: tu partida',
    '   más reciente se le envía sola (el título de la ventana te va diciendo qué pasa).',
    '4. Carga tu partida con "Continuar". La sincronización arranca sola.'
)
$joinHelp = @(
    'Para unirte:',
    '1. Escribe arriba la IP que te pasó el anfitrión.',
    '2. Espera en el menú: cuando el título de la ventana diga "partida recibida",',
    '   entra a "Cargar partida" y elige la ranura 5.',
    '3. La sincronización arranca sola cuando los dos estén dentro.',
    'Tu cámara es independiente: puedes moverte por donde quieras.'
)
$update = {
    $ipBox.Enabled = $rbJoin.Checked
    $invite.Visible = $rbHost.Checked
    $info.Lines = if ($rbHost.Checked) { $hostHelp } else { $joinHelp }
}
$rbHost.Add_CheckedChanged($update)
$rbJoin.Add_CheckedChanged($update)

if (Test-Path $Settings) {
    $saved = Get-Content $Settings
    if ($saved[0] -eq 'client') { $rbJoin.Checked = $true } else { $rbHost.Checked = $true }
    if ($saved.Count -gt 1) { $ipBox.Text = $saved[1] }
} else { $rbJoin.Checked = $true }
& $update

$play.Add_Click({
    try {
        $play.Enabled = $false
        if ($rbJoin.Checked -and -not ($ipBox.Text.Trim() -match '^[\w\.\-]+$')) {
            throw 'Escribe la IP del anfitrión.'
        }
        Install-Or-Update $status
        Write-Config $rbHost.Checked $(if ($rbHost.Checked) { '0.0.0.0' } else { $ipBox.Text.Trim() })
        Start-SteamIfNeeded $status
        $status.Text = 'Abriendo el juego...'; [System.Windows.Forms.Application]::DoEvents()
        Start-Process $GameExe -WorkingDirectory $GameDir
        $form.Close()
    } catch {
        $status.Text = ''
        [System.Windows.Forms.MessageBox]::Show($_.Exception.Message, 'HoneyCoop', 'OK', 'Error') | Out-Null
        $play.Enabled = $true
    }
})

[void]$form.ShowDialog()
