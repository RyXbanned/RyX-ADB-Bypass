param([string]$LogPath, [int]$LifeSeconds = 60)
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
$form = New-Object System.Windows.Forms.Form
$form.Text = 'RyX Test Window'
$form.ClientSize = New-Object System.Drawing.Size(400, 300)
$form.StartPosition = 'Manual'
$form.Location = New-Object System.Drawing.Point(150, 120)
$form.TopMost = $true
$form.KeyPreview = $true
$log = $LogPath
Set-Content -Path $log -Value 'start'
function W($s) { Add-Content -Path $log -Value $s }
$form.add_MouseDown({ param($s, $e) W "down $($e.X) $($e.Y)" })
$form.add_MouseUp({ param($s, $e) W "up $($e.X) $($e.Y)" })
$form.add_MouseMove({ param($s, $e) if ($e.Button -ne 'None') { W "drag $($e.X) $($e.Y)" } })
$form.add_KeyDown({ param($s, $e) W "keydown $($e.KeyValue)" })
$form.add_KeyUp({ param($s, $e) W "keyup $($e.KeyValue)" })
$form.add_Shown({ $form.WindowState = 'Normal'; $form.Visible = $true; $form.TopMost = $true; $form.Activate(); W 'shown' })
$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = $LifeSeconds * 1000
$timer.add_Tick({ $timer.Stop(); $form.Close() })
$timer.Start()
[System.Windows.Forms.Application]::Run($form)
