# minutes: 60
# modern standby
# A part of job-stream.ps1: a stream that nobody touches for 17 minutes, with "Don't lock automatically" on (lock-stream.mjs).
$parts = 'still-on'; . "$here\job-stream.ps1"
