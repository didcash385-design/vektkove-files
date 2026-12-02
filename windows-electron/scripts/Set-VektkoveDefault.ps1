# Makes this Vektkove folder the default app for .vk files for the current user.
# Double-clicking a .vk file then runs it in the Vektkove launcher.
$ErrorActionPreference = 'Stop'
$app = Join-Path $PSScriptRoot 'Vektkove.exe'
if (!(Test-Path -LiteralPath $app)) { throw "Vektkove.exe was not found next to this script." }
$classes = 'HKCU:\Software\Classes'
New-Item -Path "$classes\.vk" -Force | Out-Null
Set-ItemProperty -Path "$classes\.vk" -Name '(default)' -Value 'Vektkove.Source'
New-Item -Path "$classes\Vektkove.Source" -Force | Out-Null
Set-ItemProperty -Path "$classes\Vektkove.Source" -Name '(default)' -Value 'Vektkove Source'
New-Item -Path "$classes\Vektkove.Source\DefaultIcon" -Force | Out-Null
Set-ItemProperty -Path "$classes\Vektkove.Source\DefaultIcon" -Name '(default)' -Value "`"$app`",0"
New-Item -Path "$classes\Vektkove.Source\shell\open\command" -Force | Out-Null
Set-ItemProperty -Path "$classes\Vektkove.Source\shell\open\command" -Name '(default)' -Value "`"$app`" `"%1`""
Add-Type -Namespace Vektkove -Name Shell -MemberDefinition '[System.Runtime.InteropServices.DllImport("shell32.dll")] public static extern void SHChangeNotify(int eventId, int flags, System.IntPtr item1, System.IntPtr item2);'
[Vektkove.Shell]::SHChangeNotify(0x08000000, 0, [System.IntPtr]::Zero, [System.IntPtr]::Zero)
Write-Host "Vektkove is now registered for .vk files. If Windows still asks, choose Vektkove under Open with > Choose another app."
