# Two games of other makers for the test of the whole chain (chain.mjs), from their makers' own releases, that run without a graphics card:
# Chocolate Doom with Freedoom's levels (its demo file holds what it understood of the keys and the mouse, 35 times a second), and Luanti with
# Minetest Game, drawn by Mesa on the processor (a mod of ours writes down what the game says of the player).   games.ps1 -To <folder>
param([Parameter(Mandatory)][string]$To)
$ErrorActionPreference = 'Stop'; New-Item -ItemType Directory -Force $To | Out-Null; $To = (Resolve-Path $To).Path
$files = [ordered]@{
  'doom.zip' = 'https://github.com/chocolate-doom/chocolate-doom/releases/download/chocolate-doom-3.1.1/chocolate-doom-3.1.1-win64.zip'
  'freedoom.zip' = 'https://github.com/freedoom/freedoom/releases/download/v0.13.0/freedoom-0.13.0.zip'
  'luanti.zip' = 'https://github.com/luanti-org/luanti/releases/download/5.18.1/luanti-5.18.1-win64.zip'
  'game.zip' = 'https://github.com/luanti-org/minetest_game/archive/refs/tags/5.8.0.zip'
  'mesa.7z' = 'https://github.com/pal1000/mesa-dist-win/releases/download/26.3.3/mesa3d-26.3.3-release-msvc.7z' }
foreach ($f in $files.GetEnumerator()) { curl.exe -fsSL --retry 3 -o "$To\$($f.Key)" $f.Value; if ($LASTEXITCODE) { throw "download $($f.Key) $LASTEXITCODE" }; "$($f.Key) $((Get-FileHash "$To\$($f.Key)").Hash)" }
foreach ($name in 'doom', 'freedoom', 'luanti', 'game') { Expand-Archive "$To\$name.zip" "$To\$name" }
& 7z x "$To\mesa.7z" "-o$To\mesa" -y | Select-Object -Last 3
$doom = (Get-ChildItem "$To\doom" -Recurse -Filter chocolate-doom.exe)[0].DirectoryName; $wad = (Get-ChildItem "$To\freedoom" -Recurse -Filter freedoom1.wad)[0].FullName
$luanti = (Get-ChildItem "$To\luanti" -Recurse -Filter luanti.exe)[0].DirectoryName; Copy-Item "$To\mesa\x64\*.dll" $luanti; New-Item -ItemType Directory -Force "$luanti\..\games" | Out-Null
Move-Item (Get-ChildItem "$To\game" -Directory)[0].FullName "$luanti\..\games\minetest_game"
# Both in small windows: the emulator beside them needs a tenth of a second to show a whole new picture, and with a game over the whole screen seven
# seconds of pictures stood in the way of the hand.
# Doom: W, A, S, D by their places on the keyboard (the numbers are DOS scan codes), E to use, Ctrl fires, Shift runs; the mouse turns, eight steps for a count.
[IO.File]::WriteAllText("$doom\qa.cfg", (@{ key_up = 17; key_down = 31; key_strafeleft = 30; key_straferight = 32; key_use = 18; key_fire = 29; key_speed = 54; use_mouse = 1; mouse_sensitivity = 5; mouseb_fire = 0; mouseb_strafe = -1; mouseb_forward = -1; sfx_volume = 0; music_volume = 0 }.GetEnumerator() | ForEach-Object { "$($_.Key) $($_.Value)" }) -join "`r`n")
[IO.File]::WriteAllText("$doom\qa-more.cfg", (@{ fullscreen = 0; window_width = 400; window_height = 300; grabmouse = 1; novert = 1; mouse_acceleration = '1.000000'; mouse_threshold = 0; show_endoom = 0; startup_delay = 0; vanilla_demo_limit = 0; vanilla_keyboard_mapping = 1; force_software_renderer = 1 }.GetEnumerator() | ForEach-Object { "$($_.Key) $($_.Value)" }) -join "`r`n")
$world = "$To\world"; New-Item -ItemType Directory -Force "$world\worldmods\watcher" | Out-Null
[IO.File]::WriteAllText("$world\world.mt", "gameid = minetest`nbackend = sqlite3`nplayer_backend = sqlite3`nauth_backend = sqlite3`nmod_storage_backend = sqlite3`nload_mod_watcher = true`ncreative_mode = true`nenable_damage = false`nserver_announce = false`n")
[IO.File]::WriteAllText("$world\worldmods\watcher\mod.conf", "name = watcher`n")
[IO.File]::WriteAllText("$world\worldmods\watcher\init.lua", @'
-- What the game itself says of its player: a line when anything of it changes, and one each quarter of a second.
local file = assert(io.open(core.get_worldpath() .. "/watch.jsonl", "w")); local last, told = "", 0
core.register_on_newplayer(function(p) p:set_pos({ x = 0, y = 12, z = 0 }) end)
core.register_globalstep(function()
  for _, p in ipairs(core.get_connected_players()) do
    local c, at, held = p:get_player_control(), p:get_pos(), {}
    for name, down in pairs(c) do if down == true then held[#held + 1] = name end end
    table.sort(held); local now, key = core.get_us_time() / 1000, table.concat(held, " ") .. " " .. p:get_wield_index()
    if key ~= last or now - told > 250 then
      last, told = key, now
      file:write(core.write_json({ at = math.floor(now), held = table.concat(held, " "), item = p:get_wield_index(), x = at.x, y = at.y, z = at.z, yaw = p:get_look_horizontal(), pitch = p:get_look_vertical() }), "\n"); file:flush()
    end
  end
end)
'@)
[IO.File]::WriteAllText("$To\luanti.conf", "enable_sound = false`nvideo_driver = opengl`nviewing_range = 24`nfps_max = 20`nfullscreen = false`nwindow_maximized = false`nscreen_w = 400`nscreen_h = 300`nmg_name = flat`nmgflat_spflags = nolakes,nohills,nocaverns`nmg_flags = nocaves,nodungeons,nodecorations,nobiomes`ntime_speed = 0`nworld_start_time = 12000`ndedicated_server_step = 0.05`nenable_client_modding = false`nshow_debug = false`nenable_shaders = true`nenable_dynamic_shadows = false`nenable_clouds = false`nsmooth_lighting = false`ncheck_for_updates = false`nupdate_last_checked = disabled`nautojump = false`nmovement_speed_walk = 4`nenable_fog = false`n")
[ordered]@{ doom = "$doom\chocolate-doom.exe"; wad = $wad; doomConfig = "$doom\qa.cfg"; doomMore = "$doom\qa-more.cfg"; luanti = "$luanti\luanti.exe"; luantiConfig = "$To\luanti.conf"; world = $world } | ConvertTo-Json | Set-Content "$To\games.json" -Encoding ASCII
Get-Content "$To\games.json"; Get-ChildItem "$To\mesa\x64" | Select-Object Name, Length | Format-Table
