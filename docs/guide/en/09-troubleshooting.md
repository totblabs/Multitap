# 9. Troubleshooting

[Guide index](README.md) · [Previous: Updates](08-updates.md) · [Next: Security](10-security.md) · [한국어](../09-문제-해결.md)

Find the item that matches the message on your screen.
After each fix, check the status again.

## Start with how far you got

Read from the top and follow the advice on the first row where you got stuck.
If there is an error message, look for the same message below.

| Where did you get stuck? | What to do first |
| --- | --- |
| Installing the server for the first time, and the admin console does not open | In [chapter 2](02-server-install.md#step-2-run-the-install-command), check the server IP, whether it is running, and the port. On the server, `sudo multitap status` shows the status and the address. |
| **Test connection** fails in the app | Check the address and certificate in [Server address and sign-in](#server-address-and-sign-in). |
| Apps and Hosts that worked can no longer connect, all of them | The administrator checks [When the saved access settings could not be read](#when-the-saved-access-settings-could-not-be-read). |
| The server connects but sign-in fails | Check that it is a Multitap account the administrator made. Keep it apart from your Windows and Proxmox passwords. |
| Signed in, but my desktops are empty | Ask the administrator to check your [desktop assignment](05-users-and-desktops.md). |
| The desktop card shows Host offline or a screen setup error | See [Host and virtual display](#host-is-offline-or-the-screen-is-not-ready). |
| The connection window opened but the screen is black | See [Black streaming screen](#the-streaming-screen-is-black). |
| The screen works, but only file copy or USB does not | Check the allowed features in **Guide** under **Settings** on the toolbar. |
| A desktop is locked | **Connect** as usual and unlock it on its lock screen. |
| The Windows of a VM is signed out | Sign in with **▾ → Console** on the card, or use **⏻ → Restart**. |
| You cannot click a security prompt (UAC) | See [Security prompts](#when-a-security-prompt-uac-appears). |
| Console does not open or is black | See [Console problems](#console-does-not-open-or-is-black). |

After changing the address settings, run **Test connection → Save** in the app again.

## Server address and sign-in

| Message you see | What to do first |
| --- | --- |
| **Couldn't find the server address.** | Check the spelling of the address and your internet connection. |
| **Couldn't connect securely over HTTPS.** | Check the server address. If it is right, tell the administrator (it may be a certificate problem). |
| **The server didn't respond in time.** | Check the address and port, then try again. |
| **This address isn't a Multitap server.** | Check that it is the server address the administrator gave you. |
| **This address isn't registered on the server.** (`origin_not_allowed`) | Check HTTP or HTTPS and the port in the address you were given. If they are right, tell the administrator. |
| **HTTP connections are turned off on the server.** | Use the HTTPS address or ask the administrator. |
| **This HTTP address is only for the server's first setup.** | You can connect after the administrator finishes **Server access**. |
| **This address doesn't match the server's settings.** | Check the address and port you were given again. If they are right, tell the administrator. |

### If you are the administrator

1. Open **Server access** in the left menu of the admin console.
2. Compare the address the user entered with the allowed addresses.
3. If the address is missing, add it on the same page, then click **Connection test** and **Save changes**.
4. Run **Test connection** again in the client.

If you use an HTTPS proxy and get `403 http_disabled`, the trusted proxy setting may be missing.
Check that **Trusted proxy IPs** in **Server access** lists the real proxy address. When the proxy runs on the same machine as the server, click **The proxy is on this server**.

If a save ends with **The server couldn't be reached on the new address, so the previous settings were restored**, the server could not connect to itself at that address.
Check the address, DNS, the proxy and the router's port forwarding. It also happens when the router does not pass connections from inside back to its own public address.

When the admin console cannot be reached, check and fix it on the **Linux server**.

```sh
sudo multitap status
sudo multitap address
sudo multitap address http://10.0.0.10:18480
```

`multitap status` shows whether the server answers, the current addresses and the free disk space, and the last lines of the server log when it does not answer.
`multitap address <address>` changes to that address and restarts the server ([chapter 2](02-server-install.md#step-2-check-the-address-hosts-and-apps-use)).

### When the saved access settings could not be read

No app or Host can connect, and **Server access** shows **The saved access settings couldn't be read, so the server started with only the admin console open.**
The server is running without addresses: only the admin console opens, and apps, Hosts and downloads are refused. Fix it in one of two ways.

1. Open `http://<server IP>:18480` in a browser, sign in, enter the addresses again in **Server access**, then click **Connection test** and **Save changes**.
2. Or remove the saved settings and set new ones on the **Linux server**.

   ```sh
   sudo multitap address --reset http://10.0.0.10:18480
   ```

`sudo multitap status` says the same and shows the console's address.
That console address does not open when Docker publishes the port on the server only (`MULTITAP_PUBLISH_PORT=127.0.0.1:18480`), or when a hand-written compose file has no `MULTITAP_SERVER_ADDRESS`. Use the command from step 2 there.

Do not connect by ignoring certificate errors.
To run over HTTP on the same internal network, read [Security](10-security.md) first.

## Host is offline or the screen is not ready

| Status | User | Administrator or whoever manages that Windows |
| --- | --- | --- |
| **Host disconnected** | Check the power state. | In Host settings, check the server connection and the service status. |
| **Awaiting administrator approval** | Ask the administrator to check the approval. | Compare the confirmation codes on both screens, then approve the Host connection request. |
| Host settings shows **This Windows looks like a copy of another registered desktop.** | Tell the administrator. | It is a copied VM. In Host settings, click **Connection request** in **Server connection**, and approve it like a new Host ([chapter 4](04-host-install.md#copied-vms)). |
| **Display not ready** | Ask the administrator to check the Host. | Check the status and the needed action in **Virtual display** in Host settings. |
| **Host setting up screen** | Connect again when setup is done. | If it stays stuck, check **Diagnostics** in Host settings. |
| **Check Windows account** | Ask the administrator to check the Windows account. | Check the saved account in **Windows sign-in** in Host settings. |
| **Windows sign-in needed** or **Windows is locked** | If the card shows **Connect**, connect and unlock it on its lock screen. If it doesn't, open a VM with **Console** on the card and sign in or unlock it. **Restart** signs in automatically. | Check that an account is saved in **Windows sign-in** on the Host. If the Windows password was changed, save the new one. |
| **Restart needed** | Save your open work, then **Restart**. | Check the cause shown, then restart that Windows. |
| **Cleaning up** | You can connect when it is done. Wait a moment. | If it keeps happening, check the screen recovery status in **Diagnostics** on the Host. |

If Host settings shows **Start service** and the service is stopped, start it with that button.
After the status changes, click **Refresh** in the client.

## A desktop keeps freezing

When Windows freezes or shows a blue screen, **Logs → Admin actions** in the admin console shows **Windows ended without shutting down** once it is back. A forced power-off in Proxmox is recorded here too.

- Records are kept for 180 days. Search for `without shutting down` and compare which desktops stop often.
- The record also shows the blue screen code, if there was one, and the version of the graphics driver. If the same code comes back, search for it on the web.
- If only one desktop stops, check the drivers and programs of that Windows first.
- If several stop, look for what only they have in common, such as the same graphics card or driver.

## A desktop does not turn on: no share of the graphics card

When several desktops share one graphics card (vGPU), only so many can be on at a time: the card's memory divided by the memory each desktop gets. A 16 GB card that gives 2 GB to each serves 8.
Turning on more shows **Couldn't turn on the desktop because the graphics card had no share for it**.

1. Shut down another desktop that uses the graphics card.
2. Turn on the desktop again.

If this happens often, choose a type with less memory in Proxmox under **Hardware → PCI Device → MDev Type** of the VM, or remove the device from VMs that do not need a graphics card.
**Logs → Admin actions** in the admin console shows which desktop could not be turned on, and when.

## Proxmox warnings in the admin console

If a Proxmox certificate or token warning appears at the top of the admin console and in **To do now** on **Home**, follow [Certificate and token warnings](03-connect-proxmox.md#certificate-and-token-warnings) in chapter 3.
With **The Proxmox certificate changed** or **The Proxmox certificate has expired**, power, Console and status checks have stopped. Fix it right away.

## The streaming screen is black

1. Check whether the desktop window shows an error message.
2. If it does, take the action for that message.
3. If the screen stays black, close the connection and click **Refresh**.
4. If it is the same after you connect again, ask the administrator to check **Virtual display** and **Diagnostics** on the Host.

A "service running" status alone does not mean screen streaming is ready.
If the screen shows no cause, check diagnostics instead of removing drivers on your own.

## A fast-changing screen freezes for a moment at a time

**Where: the admin console and the Linux server**

1. In the admin console, open **Screen streaming over UDP** in **Server access**.
2. If **Send picture and sound over UDP** is off, turn it on, click **Connection test**, then **Save changes**. Sessions that connect after that use UDP.
3. If it says "The UDP buffer is small", run `sudo multitap restart` on the Linux server. Connections end for a moment.
4. If the command says it cannot raise the limit, or the page still says "The UDP buffer is small" afterwards, raise it on the Proxmox node as in [the UDP buffer limit](02-server-install.md#the-udp-buffer-limit).

If it still freezes, check the path and the delay under **Connection quality** in the streaming window. If the path is TCP, check that UDP 18481 is open in the server firewall and on your router.

## Console does not open or is black

Console shows the QEMU screen, the default screen of a Proxmox VM.
While Console is open, only this basic display is on. When you close it, the other displays come back.
Local PCs have no Console.

| Message in Console | What to do |
| --- | --- |
| **There is no picture for the Console** | The VM's Proxmox display is none or a serial terminal, or a passed-through GPU is the primary VGA. The administrator sets **Hardware → Display** of the VM to **Standard VGA** in Proxmox and restarts the VM. |
| **The sign-in screen may be on a display the Console can't show.** | The VM has a PCI device (such as a GPU) and is signed out. **Restart** the desktop. It signs in automatically. |
| **The lock screen may be on a display the Console can't show.** | The VM has a PCI device (such as a GPU) and is locked. Close the Console, then **Connect** in the app and unlock it on its lock screen. |
| **Another remote connection is in use** | Someone is connected by streaming. **End streaming and connect** ends that connection and connects right away. |
| **(account) is using it in the Console**, **The Console is open somewhere else** | **End Console and connect** ends that connection and connects right away. |
| **Cleaning up the previous connection** | It connects by itself when that is done. If **Reconnect** appears, select it. |
| **The desktop is restarting**, **A task is changing the desktop's screen**, **The desktop's Host is being updated** | It connects by itself when that is done. If **Try again** appears, select it. |
| **The desktop is off** | Start the desktop in the app, then select **Reconnect**. |
| **The Proxmox server isn't responding** | Select **Reconnect** in a moment. If it keeps happening, ask the administrator to check the Proxmox server and the network. |
| **Closed after an hour without input** | To go on, select **Reconnect**. The desktop and your work are as they were. |
| **The desktop's own screen is off** | Ask the administrator to check the screen recovery result. |
| **There is no recovery record for the original screen** | Ask the administrator to check the VM display status. |
| **The desktop's screen layout changed** | Ask the administrator to check the VM display settings. |
| **The desktop's Console is off** | Ask the administrator to check the QEMU console settings. |
| **You don't have permission to connect to the Console** | Ask the administrator to check your desktop assignment and **Emergency Console permission** in **Proxmox connection**. |
| **The Console sign-in ended** | Close the window and open Console again from the card in the app. |
| **The screen isn't showing yet. If it stays black, reconnect.** | Connect Console again. |

**Console connected** does not guarantee a Windows sign-in or a normal screen.
If the screen is still black after you connect again, ask the administrator to check the QEMU screen and the GPU setup.

## When a security prompt (UAC) appears

Security prompts on the normal desktop and windows run as administrator can be seen and used inside the stream.
This also works on desktops used with a standard Windows account. Windows UAC settings are not changed.

These cases do not work yet or have not been checked:

| Case | What to do |
| --- | --- |
| A prompt that dims the screen (the secure desktop, Windows' default setting) | Not yet checked in a real environment. If you cannot use it, follow the advice below. |
| The **A security prompt is open on the desktop** screen | On a VM, disconnect, open it with **Console** on the card, and respond there. On a local PC, the picture comes back when the prompt closes. |
| The Windows of a VM is signed out | It does not stream. Use **Console** or **Restart**. |

## No sound

The desktop's sound always plays.

1. Check the volume on your PC or phone.
2. Check the sound output and the volume in the desktop's Windows.
3. If the card of a running desktop shows **No sound**, or the connected screen says **This desktop has no sound device**, tell the administrator.

Sound works even on a desktop without a sound device (Host 1.1.123 or later, on Windows 10 (1809) or later, not Server). Administrators check this:

- If the Host is older, update it.
- If **USB** shows **Needs check** under **Devices** in Host settings, follow its advice first.
- If a VM still has no sound, add a sound device in the Proxmox web interface: **Hardware → Add → Audio Device**.

A **Restart needed** badge means the added device is not applied yet.
Shut down the VM in Proxmox, then start it again.
Restarting from inside Windows does not apply the new device.

For the sound device of a local PC, check Windows on that PC.

## Mouse lock and game input

| Symptom | What to do |
| --- | --- |
| The mouse is locked to the desktop screen | Press **Ctrl+Shift+Alt+Z** in the Windows client. |
| The lock is off in a new connection | New connections always start with it off. Turn it on with the same shortcut or in **Settings** on the toolbar when you need it. |
| The mouse does not move in a game | Ask the administrator to check the Host's USB status. With **All monitors**, USB sharing permission for that user and desktop is needed too. |
| Host USB status: **In use by another program** | See **Devices → Switch to Multitap** in Host settings. |
| The cursor position is off | Update the server, Host and client to the latest version. |
| The Android app says **Mouse not captured · used as a pointer** | The device did not hand the mouse to the app. You can go on using the mouse, and a press inside the screen with the mouse tries again. |

Switching the controller can affect other programs' USB connections.
Read the confirmation window before you go ahead.

Games get a USB mouse only when the Host's USB connection feature is ready.
Turning on **Mouse lock** alone does not guarantee that every game works.

## Korean input and the Han/Eng (한/영) key

1. Click the desktop screen to choose where keyboard input goes.
2. In the Windows client, press the **Han/Eng (한/영)** key on your real keyboard.
3. On Android, tap **Han/Eng** in the key row above the keyboard.
4. If you still get only English letters, check the Windows Korean input method on the desktop.

### Korean input in Console

In Console on a PC, click the screen and press the **Han/Eng (한/영)** key on your keyboard. The **Hanja (한자)** key works too.
In Console on a phone or tablet, Korean and English letters typed with the **Keyboard** button follow the VM's real Korean/English (한/영) mode.

| Message | What to do |
| --- | --- |
| **Korean text can be sent only while the desktop is signed in.** | On the sign-in and lock screens, only English letters, digits and symbols are sent. Sign in to Windows, then type. If it appears while signed in, update the Host. |
| **The Korean/English switch wasn't confirmed, so typing stopped.** | Type the same letters again. |

The Console text clipboard does not send characters such as Korean. For longer text, connect by **Streaming** and copy there.

## Copy and paste does not work

While you stream, the clipboard reconnects by itself for as long as the connection lives.

| Message | What to do |
| --- | --- |
| **Reconnecting the clipboard** | Wait. The screen and input keep working. |
| **Clipboard connected again** | Copy and paste again. |
| **The clipboard connection dropped, so it wasn't transferred.** | What you were pasting or copying at that moment does not go on. Copy and paste again. |
| **Your administrator changed the clipboard permission.** | Reconnect to apply the new permission. |

If no message appears and it still does not work, ask your administrator whether the clipboard is allowed for this desktop.

## Defender or SmartScreen blocks the install

1. Write down the file name and the detection or block message in the warning window.
2. Check the item in **Windows Security → Protection history**.
3. Send the administrator the file version and the warning details, with private parts hidden.
4. Stop installing until the administrator checks the download source and the latest file.

A warning alone does not mean it is a false positive.
Do not turn off Defender or SmartScreen, and do not add the whole Multitap folder as an exclusion.
The project's release signature and Windows publisher trust are different things ([Security](10-security.md)).

To check protection history, see the [Microsoft support page](https://support.microsoft.com/en-us/windows/security/windows-security/protection-history-in-the-windows-security-app).

## What to send when you ask for help

1. Write down the server, Host and client versions.
2. Write down when the problem happened and the button you clicked just before.
3. Write down the error message exactly.
4. Hide addresses, user names, setup codes, passwords and tokens in screenshots and logs.

Microphone and camera forwarding is not supported.
There are no clients for Mac, iOS or Linux, and Android cannot use USB devices.
Do not write anything that looks like a security vulnerability in a public issue. Follow [private reporting](10-security.md#reporting-security-problems) instead.

[Next: Security](10-security.md)
