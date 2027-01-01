# minutes: 75
# modern standby
# no pictures
# job-crash.ps1: rounds,device, full page heap.
$crashName = 'rounds-heap'; $crashHeap = $true; $crashMinutes = 28; $crashSeed = 4; $crashWays = 'rounds,device'; . "$here\job-crash.ps1"
