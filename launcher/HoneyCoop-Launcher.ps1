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

# Own taskbar identity: otherwise Windows groups the window under powershell.exe and shows its icon.
try {
    Add-Type -Namespace HC -Name Shell -MemberDefinition '[System.Runtime.InteropServices.DllImport("shell32.dll")] public static extern int SetCurrentProcessExplicitAppUserModelID([System.Runtime.InteropServices.MarshalAs(System.Runtime.InteropServices.UnmanagedType.LPWStr)] string id);'
    [void][HC.Shell]::SetCurrentProcessExplicitAppUserModelID('podselxd.HoneyCoop.Launcher')
} catch { }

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
        $splash.BackColor = [System.Drawing.Color]::FromArgb(28, 24, 34); $splash.ForeColor = [System.Drawing.Color]::FromArgb(240, 234, 245)
        $ico = Join-Path (Split-Path -Parent $PSCommandPath) 'logo.ico'
        if (Test-Path $ico) { $splash.Icon = New-Object System.Drawing.Icon($ico) }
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
    # 'proxy2' marks installs that load the mod through our version.dll (no Aurie, original exe).
    $stamp = "proxy2|$srcExe|$((Get-Item $srcExe).Length)|$((Get-Item $srcExe).LastWriteTimeUtc.Ticks)"
    $fresh = -not (Test-Path (Join-Path $GameDir 'data.win'))
    $needExe = $fresh -or -not (Test-Path $GameExe) -or -not (Test-Path $Marker) -or ((Get-Content $Marker -Raw).Trim() -ne $stamp)

    if ($fresh) {
        $status.Text = 'Copiando el juego (solo la primera vez, ~550 MB)...'; [System.Windows.Forms.Application]::DoEvents()
        New-Item -ItemType Directory -Force -Path $GameDir | Out-Null
        Invoke-Hidden 'robocopy.exe' @($src, $GameDir, '/E', '/NFL', '/NDL', '/NJH', '/NJS', '/NP', '/XD', 'mods') | Out-Null
    }
    if ($needExe) {
        $status.Text = 'Preparando el juego...'; [System.Windows.Forms.Application]::DoEvents()
        Set-Content -Path (Join-Path $GameDir 'steam_appid.txt') -Value $AppId -Encoding ascii -NoNewline
        Copy-Item $srcExe $GameExe -Force          # original, unpatched exe
        Remove-Item (Join-Path $GameDir 'AurieCore-x86.dll') -Force -ErrorAction SilentlyContinue
        Remove-Item (Join-Path $GameDir 'mods\aurie') -Recurse -Force -ErrorAction SilentlyContinue
        Set-Content -Path $Marker -Value $stamp -Encoding utf8
    }
    # The game loads version.dll from its folder: ours forwards to the system one and loads the mod.
    Copy-Item (Join-Path $env:WINDIR 'SysWOW64\version.dll') (Join-Path $GameDir 'version_orig.dll') -Force
    Copy-Item (Join-Path $Files 'version.dll') $GameDir -Force

    $status.Text = 'Instalando el mod...'; [System.Windows.Forms.Application]::DoEvents()
    New-Item -ItemType Directory -Force -Path $CfgDir | Out-Null
    New-Item -ItemType Directory -Force -Path $ModDir | Out-Null
    Copy-Item (Join-Path $Files 'honeycoop.dll') $ModDir -Force
    Copy-Item (Join-Path $Files 'globals.txt') $CfgDir -Force
    Copy-Item (Join-Path $Files 'handles.txt') $CfgDir -Force
    Copy-Item (Join-Path $Files 'engine_globals.txt') $CfgDir -Force
    Copy-Item (Join-Path $Files 'cursor.png') $CfgDir -Force
    Copy-Item (Join-Path $Files 'leader_look_vars.txt') $CfgDir -Force
}

# The IP to invite with: a VPN one (Radmin 26.x, Tailscale 100.x), else the home network's (the adapter with
# the internet route, 192.168.x / 10.x), never a virtual adapter (WSL, Hyper-V, VirtualBox, VMware).
function Get-BestIP {
    $gw = @(Get-NetRoute -DestinationPrefix '0.0.0.0/0' -ErrorAction SilentlyContinue | ForEach-Object { $_.InterfaceIndex })
    $cands = @()
    foreach ($a in Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue) {
        $ip = $a.IPAddress
        if ($ip -like '127.*' -or $ip -like '169.254.*') { continue }
        $score = 0
        if ($ip -like '26.*') { $score = 100 }
        elseif ($ip -like '100.*') { $score = 90 }
        else {
            if ($a.InterfaceAlias -match 'vEthernet|WSL|Hyper-V|VirtualBox|VMware|Loopback|Bluetooth') { $score = 1 }
            else {
                $score = 10
                if ($ip -like '192.168.*') { $score += 30 } elseif ($ip -like '10.*') { $score += 20 }
                if ($gw -contains $a.InterfaceIndex) { $score += 40 }
            }
        }
        $cands += [pscustomobject]@{ IP = $ip; Score = $score }
    }
    $top = $cands | Sort-Object Score -Descending | Select-Object -First 1
    if ($top) { return $top.IP }
    return $null
}

function Write-Config([bool]$isHost, [string]$ip, [string]$name, [string]$color) {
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
        'receive_save_as=SaveGame5.sav',
        "player_name=$name"
    )
    if ($color) { $lines += "cursor_color=$color" }
    $utf8 = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllLines($Ini, [string[]]$lines, $utf8)
    [System.IO.File]::WriteAllLines($Settings, [string[]]@($role, $ip, $name, $color), $utf8)
}

function Start-SteamIfNeeded([System.Windows.Forms.Label]$status) {
    $running = Get-Process steam -ErrorAction SilentlyContinue
    if ($running) {
        # The game (outside Steam's own launch) finds Steam through this registry pid. If Steam didn't
        # refresh it (seen after Windows restarts), the game closes at once: tell the player.
        $regPid = (Get-ItemProperty 'HKCU:\Software\Valve\Steam\ActiveProcess' -ErrorAction SilentlyContinue).pid
        if ($regPid -and -not ($running | Where-Object { $_.Id -eq $regPid })) {
            # Steam left a stale pid (seen after Windows restarts): point it at the running Steam, as Steam would.
            Set-ItemProperty 'HKCU:\Software\Valve\Steam\ActiveProcess' -Name pid -Value ($running | Select-Object -First 1).Id -Type DWord
        }
        return
    }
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

[System.Windows.Forms.Application]::EnableVisualStyles()
$cBg     = [System.Drawing.Color]::FromArgb(28, 24, 34)
$cPanel  = [System.Drawing.Color]::FromArgb(40, 34, 48)
$cCard   = [System.Drawing.Color]::FromArgb(52, 44, 62)
$cHoney  = [System.Drawing.Color]::FromArgb(245, 168, 30)
$cHoneyD = [System.Drawing.Color]::FromArgb(200, 130, 15)
$cText   = [System.Drawing.Color]::FromArgb(240, 234, 245)
$cMuted  = [System.Drawing.Color]::FromArgb(170, 160, 185)
$cDark   = [System.Drawing.Color]::FromArgb(30, 20, 10)
function New-Font([float]$size, [System.Drawing.FontStyle]$style = 'Regular') { New-Object System.Drawing.Font('Segoe UI', $size, $style) }
$logoIco = Join-Path $Here 'logo.ico'
$logoPng = Join-Path $Here 'logo.png'

$form = New-Object System.Windows.Forms.Form
$form.Text = "HoneyCoop $Version"
$form.ClientSize = New-Object System.Drawing.Size(560, 600)
$form.StartPosition = 'CenterScreen'
$form.FormBorderStyle = 'FixedSingle'
$form.MaximizeBox = $false
$form.BackColor = $cBg; $form.ForeColor = $cText
$form.Font = New-Font 10
if (Test-Path $logoIco) { $form.Icon = New-Object System.Drawing.Icon($logoIco) }

# header
$header = New-Object System.Windows.Forms.Panel
$header.Location = '0,0'; $header.Size = New-Object System.Drawing.Size(560, 110); $header.BackColor = $cPanel
$form.Controls.Add($header)
if (Test-Path $logoPng) {
    $pic = New-Object System.Windows.Forms.PictureBox
    $pic.Image = [System.Drawing.Image]::FromFile($logoPng)
    $pic.SizeMode = 'Zoom'; $pic.Location = '20,13'; $pic.Size = New-Object System.Drawing.Size(84, 84)
    $header.Controls.Add($pic)
}
$title = New-Object System.Windows.Forms.Label
$title.Text = 'HoneyCoop'; $title.Font = New-Font 24 'Bold'; $title.ForeColor = $cHoney
$title.Location = '115,16'; $title.AutoSize = $true
$header.Controls.Add($title)
$sub = New-Object System.Windows.Forms.Label
$sub.Text = 'Honey, I Joined a Cult  ·  una sola secta, dos jugadores'
$sub.Font = New-Font 10; $sub.ForeColor = $cMuted; $sub.Location = '119,62'; $sub.AutoSize = $true
$header.Controls.Add($sub)
$ver = New-Object System.Windows.Forms.Label
$ver.Text = "v$Version"; $ver.Font = New-Font 9; $ver.ForeColor = $cMuted
$ver.Location = '500,10'; $ver.AutoSize = $true
$header.Controls.Add($ver)
$bar = New-Object System.Windows.Forms.Panel
$bar.Location = '0,110'; $bar.Size = New-Object System.Drawing.Size(560, 3); $bar.BackColor = $cHoney
$form.Controls.Add($bar)

# role cards (radio buttons drawn as toggle buttons)
function New-RoleCard([string]$head, [string]$text, [int]$x) {
    $rb = New-Object System.Windows.Forms.RadioButton
    $rb.Appearance = 'Button'; $rb.FlatStyle = 'Flat'; $rb.TextAlign = 'MiddleCenter'
    $rb.Text = "$head`n$text"; $rb.Font = New-Font 10.5 'Bold'
    $rb.Location = "$x,130"; $rb.Size = New-Object System.Drawing.Size(250, 72)
    $rb.BackColor = $cCard; $rb.ForeColor = $cText; $rb.Cursor = 'Hand'
    $rb.FlatAppearance.BorderSize = 2; $rb.FlatAppearance.BorderColor = $cCard
    $rb.FlatAppearance.CheckedBackColor = $cHoney
    $rb.FlatAppearance.MouseOverBackColor = [System.Drawing.Color]::FromArgb(70, 60, 82)
    $form.Controls.Add($rb)
    return $rb
}
$rbHost = New-RoleCard 'Ser anfitrión' 'mi partida, yo invito' 20
$rbJoin = New-RoleCard 'Unirme' 'a la partida de otra persona' 290

# your name and cursor colour, as your partner sees them
$nameLabel = New-Object System.Windows.Forms.Label
$nameLabel.Text = 'Tu nombre'; $nameLabel.ForeColor = $cMuted
$nameLabel.Location = '22,222'; $nameLabel.AutoSize = $true
$form.Controls.Add($nameLabel)
$nameBox = New-Object System.Windows.Forms.TextBox
$nameBox.Location = '110,218'; $nameBox.Width = 170; $nameBox.Font = New-Font 11; $nameBox.MaxLength = 20
$nameBox.BackColor = $cCard; $nameBox.ForeColor = $cText; $nameBox.BorderStyle = 'FixedSingle'
$form.Controls.Add($nameBox)
$colLabel = New-Object System.Windows.Forms.Label
$colLabel.Text = 'Cursor'; $colLabel.ForeColor = $cMuted
$colLabel.Location = '296,222'; $colLabel.AutoSize = $true
$form.Controls.Add($colLabel)
$script:cursorColor = ''
$swatches = @()
$palette = @('FFA040', '78C8FF', 'FF6EB4', '7CE07C', 'B48CFF', 'FF5050')
for ($i = 0; $i -lt $palette.Count; $i++) {
    $hex = $palette[$i]
    $sw = New-Object System.Windows.Forms.Button
    $sw.Location = "$(352 + $i * 32),217"; $sw.Size = New-Object System.Drawing.Size(28, 28)
    $sw.FlatStyle = 'Flat'; $sw.Cursor = 'Hand'; $sw.Tag = $hex
    $sw.BackColor = [System.Drawing.Color]::FromArgb([Convert]::ToInt32($hex, 16) -bor 0xFF000000)
    $sw.FlatAppearance.BorderSize = 2; $sw.FlatAppearance.BorderColor = $cBg
    $sw.Add_Click({ $script:cursorColor = $this.Tag; & $paintSwatches })
    $form.Controls.Add($sw)
    $swatches += $sw
}
$paintSwatches = {
    foreach ($b in $swatches) {
        $b.FlatAppearance.BorderColor = if ($b.Tag -eq $script:cursorColor) { $cText } else { $cBg }
    }
}

$ipLabel = New-Object System.Windows.Forms.Label
$ipLabel.Text = 'IP del anfitrión'; $ipLabel.ForeColor = $cMuted
$ipLabel.Location = '22,262'; $ipLabel.AutoSize = $true
$form.Controls.Add($ipLabel)
$ipBox = New-Object System.Windows.Forms.TextBox
$ipBox.Location = '140,258'; $ipBox.Width = 400; $ipBox.Font = New-Font 11
$ipBox.BackColor = $cCard; $ipBox.ForeColor = $cText; $ipBox.BorderStyle = 'FixedSingle'
$form.Controls.Add($ipBox)

$info = New-Object System.Windows.Forms.TextBox
$info.Multiline = $true; $info.ReadOnly = $true; $info.ScrollBars = 'Vertical'; $info.TabStop = $false
$info.BorderStyle = 'None'; $info.BackColor = $cPanel; $info.ForeColor = $cText; $info.Font = New-Font 9.5
$infoBox = New-Object System.Windows.Forms.Panel
$infoBox.Location = '20,298'; $infoBox.Size = New-Object System.Drawing.Size(520, 196); $infoBox.BackColor = $cPanel
$infoBox.Padding = New-Object System.Windows.Forms.Padding(12, 10, 6, 10)
$info.Dock = 'Fill'
$infoBox.Controls.Add($info)
$form.Controls.Add($infoBox)

$status = New-Object System.Windows.Forms.Label
$status.Location = '20,504'; $status.Size = New-Object System.Drawing.Size(520, 22); $status.ForeColor = $cHoney
$form.Controls.Add($status)

function Set-FlatButton($b, $back, $fore, $hover) {
    $b.FlatStyle = 'Flat'; $b.FlatAppearance.BorderSize = 0; $b.Cursor = 'Hand'
    $b.BackColor = $back; $b.ForeColor = $fore; $b.FlatAppearance.MouseOverBackColor = $hover
}
$play = New-Object System.Windows.Forms.Button
$play.Text = 'JUGAR'; $play.Font = New-Font 13 'Bold'
$play.Location = '360,536'; $play.Size = New-Object System.Drawing.Size(180, 46)
Set-FlatButton $play $cHoney $cDark $cHoneyD
$form.Controls.Add($play)
$form.AcceptButton = $play

# Invite: copies a ready-to-paste message with the best IP (VPN first) for the host to send.
$invite = New-Object System.Windows.Forms.Button
$invite.Text = 'Invitar  (copiar mi IP)'; $invite.Font = New-Font 10.5 'Bold'
$invite.Location = '20,536'; $invite.Size = New-Object System.Drawing.Size(210, 46)
Set-FlatButton $invite $cCard $cHoney ([System.Drawing.Color]::FromArgb(70, 60, 82))
$form.Controls.Add($invite)
$invite.Add_Click({
    $best = Get-BestIP
    if (-not $best) {
        [System.Windows.Forms.MessageBox]::Show('No encontré ninguna IP de red.', 'HoneyCoop', 'OK', 'Warning') | Out-Null
        return
    }
    $msg = "¡Únete a mi secta en Honey, I Joined a Cult! Abre HoneyCoop, elige «Unirme» y escribe esta IP: $best`r`nDescarga: https://github.com/podselxd/HoneyCoop/releases/latest"
    [System.Windows.Forms.Clipboard]::SetText($msg)
    $status.Text = "Invitación copiada (IP $best): pégala en el chat con Ctrl+V."
})

$hostHelp = @(
    'CÓMO SER ANFITRIÓN',
    '',
    '1. Pulsa «Invitar» y pégale el mensaje a tu compañero/a (lleva tu IP).',
    '    Tus IPs:'
) + (Get-MyIPs | ForEach-Object { "      $_" }) + @(
    '',
    '2. Si Windows pregunta por el firewall, permite el acceso.',
    '3. Quédate en el menú del juego hasta que se conecte: tu partida más',
    '    reciente se le envía sola (el título de la ventana dice qué pasa).',
    '4. Carga tu partida con «Continuar». La sincronización arranca sola.',
    '    ¿Secta nueva? «Nueva partida»: tu compañero/a entra a la pantalla de',
    '    creación y la diseñan juntos (cada quien su propio líder).'
)
$joinHelp = @(
    'CÓMO UNIRTE',
    '',
    '1. Escribe arriba la IP que te pasó el anfitrión y pulsa JUGAR.',
    '2. La primera vez diseñas tu líder: pulsa «Atrás» para guardarlo',
    '    (F6 en el menú para cambiarlo después).',
    '3. Cuando el título diga «partida recibida», entra a «Cargar partida»',
    '    y elige la ranura 5.',
    '4. La sincronización arranca sola cuando los dos estén dentro.',
    '',
    'Tu cámara es independiente: muévete por donde quieras.'
)
$update = {
    $ipBox.Enabled = $rbJoin.Checked
    $ipLabel.Visible = $rbJoin.Checked; $ipBox.Visible = $rbJoin.Checked
    $invite.Visible = $rbHost.Checked
    foreach ($rb in $rbHost, $rbJoin) {
        $rb.ForeColor = if ($rb.Checked) { $cDark } else { $cText }
        $rb.FlatAppearance.BorderColor = if ($rb.Checked) { $cHoney } else { $cCard }
    }
    $info.Lines = if ($rbHost.Checked) { $hostHelp } else { $joinHelp }
}
$rbHost.Add_CheckedChanged($update)
$rbJoin.Add_CheckedChanged($update)

if (Test-Path $Settings) {
    $saved = Get-Content $Settings
    if ($saved[0] -eq 'client') { $rbJoin.Checked = $true } else { $rbHost.Checked = $true }
    if ($saved.Count -gt 1) { $ipBox.Text = $saved[1] }
    if ($saved.Count -gt 2) { $nameBox.Text = $saved[2] }
    if ($saved.Count -gt 3) { $script:cursorColor = $saved[3] }
} else { $rbJoin.Checked = $true }
if (-not $nameBox.Text) { $nameBox.Text = $env:USERNAME }
& $paintSwatches
& $update
$form.Add_Shown({ $play.Focus() })
# Dark title bar to match the window (Windows 10 20H1+ / 11); ignored elsewhere.
$form.Add_HandleCreated({
    try {
        Add-Type -Namespace HC -Name Dwm -MemberDefinition '[System.Runtime.InteropServices.DllImport("dwmapi.dll")] public static extern int DwmSetWindowAttribute(System.IntPtr h, int a, ref int v, int s);' -ErrorAction SilentlyContinue
        $on = 1; [void][HC.Dwm]::DwmSetWindowAttribute($form.Handle, 20, [ref]$on, 4)
        $cap = 0x00302228; [void][HC.Dwm]::DwmSetWindowAttribute($form.Handle, 35, [ref]$cap, 4)   # caption colour (Win11)
    } catch { }
})

$play.Add_Click({
    try {
        $play.Enabled = $false
        if ($rbJoin.Checked -and -not ($ipBox.Text.Trim() -match '^[\w\.\-]+$')) {
            throw 'Escribe la IP del anfitrión.'
        }
        Install-Or-Update $status
        $ipArg = if ($rbHost.Checked) { '0.0.0.0' } else { $ipBox.Text.Trim() }
        Write-Config $rbHost.Checked $ipArg ($nameBox.Text.Trim() -replace '[=\r\n]', '') $script:cursorColor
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
