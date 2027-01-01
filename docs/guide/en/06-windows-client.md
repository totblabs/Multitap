# 6. Windows client

[Guide contents](README.md) · [Previous: Users and desktop assignment](05-users-and-desktops.md) · [Next: Android](07-android.md) · [한국어](../06-Windows-클라이언트.md)

The Windows client is the app you use on your PC to connect to the desktops assigned to you.
A **desktop** is the Windows you use remotely (a Proxmox VM or a local PC), and your **PC** is the computer in front of you.
The desktop must have the Host installed.

## Your first connection

**Where: the Windows PC you will use**

First get the **server address, Multitap username and password** from your administrator.

| Step | What to do | How to check |
| --- | --- | --- |
| 1 | [Install the app](#install-and-sign-in) | The Multitap client opens on your PC |
| 2 | [Test and save the server address](#save-the-server-address) | The connection is confirmed and the address is saved |
| 3 | [Sign in with your account](#sign-in-with-your-account) | Your assigned desktops appear in **My desktops** |
| 4 | [Connect via streaming](#connect-via-streaming) | The desktop screen appears in a separate window |

For the first connection, leave the quality, scale and USB settings as they are.
Once you see the screen, try the features you need one at a time.

## Install and sign in

1. Open `https://vdi.example.com/get/client`, the address your administrator gave you.
2. Run the downloaded installer and approve the Windows administrator prompt.
3. When the installation finishes, start Multitap.

Replace `vdi.example.com` in the example with the real server address from your administrator.
For an HTTP server, download from `http://<server IP>:18480/get/client`.

Windows may show a **Windows protected your PC** or **Unknown publisher** warning, because the installer has no purchased code signing certificate ([Troubleshooting](09-troubleshooting.md#defender-or-smartscreen-blocks-the-install)).
You can check yourself that the downloaded installer is the published one ([Security](10-security.md#checking-a-downloaded-installer-yourself)).

The app runs without administrator rights.
Windows asks for administrator approval only when you install, update or install the USB driver.
Clicking X on the window hides the app in the tray. Right-click the tray icon and your desktops are listed under **Connect to**: choose one, confirm, and it connects. A desktop that is already open comes to the front.
To close it completely, click **Quit** in the account menu. On the sign-in screen it is the power button right of the theme button in the top corner.

### Save the server address

1. On the sign-in screen, click **Server setup needed**.
2. Choose **HTTPS**, or **HTTP** if your administrator told you to.
3. In **Server address**, enter `https://vdi.example.com`.
4. Click **Test connection**.
5. When **Connection confirmed** appears, click **Save**.

If an address is already set, click the server address at the top of the sign-in screen to change it.
After you change the address or the connection type, run **Test connection** again.

Include the leading `https://` or `http://` and the port if one is needed.
Leave out any path such as the browser's `/admin/`, and use **only the server address part**.

> **HTTP warning:** your sign-in details, screen and input are not encrypted. Use it only on a trusted internal network.

For HTTP, also enter the port your administrator gave you. Example: `http://vdi.example.com:18480`.
Read the warning, then click **Use HTTP for this address**.

### Sign in with your account

1. Enter the **Username** your administrator created.
2. Enter your **Password**.
3. To save the password on your PC, turn on **Remember password**.
4. Click **Sign in**.

The username is remembered per server.
The password is saved in the credentials of the current Windows user. On a shared PC, turn **Remember password** off.
A saved password is filled in on the sign-in screen even after you sign out. After an update of the app, it signs you in again.

The first time you sign in with a password an administrator set, **Set a new password** opens. Enter the password you will use from now on twice and click **Change and sign in**.

Accounts with two-step verification are asked once more for the 6-digit code from the authenticator app or a recovery code.

**How to check:** the **My desktops** list appears instead of the sign-in screen.
If the password does not work, ask your administrator about your account. If the list is empty, ask for a desktop assignment.

![Windows client sign-in and server setup](../images/en/client-signin.webp)

## Find your desktops

After you sign in, only the desktops assigned to you appear as cards. Administrator accounts see every desktop.

| Item | How to use it |
| --- | --- |
| **Type** | Choose **All**, **VM** or **Local PC**. It appears when you are assigned both kinds. |
| **Status** | Choose **All**, **Running** or **Off**. |
| Search | Find by name, number or category. `Ctrl+F` opens the search. |
| **Previews** | Turns the screen pictures on the cards on or off. |
| **Refresh** | Checks the list and connection readiness again. |
| **▾** | Opens the connection mode (**Windowed**, **Full screen**, **All monitors**), **Streaming settings…** and **Console**. |
| **⋯** | Opens favorites, **Check readiness** and Host update. The available items differ per desktop. |
| **⏻** | Opens the power actions you are allowed to use. |

Cards are laid out automatically to fit the window width.

A preview is a recent screen and may differ from the current one.
The lock screen and the Windows sign-in screen are never captured for previews.

![My desktops list in the Windows client](../images/en/client-launcher.webp)

### Start and shut down

1. Click **⏻** on the card.
2. Choose the action you need.
3. In the confirmation window, check the target and the effect, then run it.

| Action | What it does |
| --- | --- |
| **Start** | Starts the desktop. With **Start and connect** in the confirmation window, you are connected as soon as Windows is ready. A local PC can be started only when Wake-on-LAN is set up. |
| **Shut down** | Asks Windows to shut down normally. |
| **Restart** | Restarts Windows. The connection is closed. |
| **Stop** | Cuts the VM's power at once. Not available for local PCs. |
| **Keep awake** | Keeps a local PC that is on from going to sleep by itself. While it is on the row shows **On**; press it again and the PC sleeps as Windows is set to. It changes at once, with no confirmation window. |

If somebody is using the desktop, the first line of the confirmation window says whose connection will end. It also tells you about your own connection or Console that is open elsewhere.

> **Stop warning:** unsaved work can be lost. Use it only when Windows does not respond.

When a card says **Windows seems frozen**, the desktop has not answered for over 3 minutes.
**Restart** first asks Windows to shut down. If it does not shut down within a minute, its power is cut and turned back on.
If Windows is still working, for example installing updates, its power is not cut and Multitap waits up to 5 minutes.
If it is still on after that, the restart has failed. When Windows then turns itself off within 30 minutes, the server turns it back on.
Nothing happens until you run it in the confirmation window.

On a card that is off, the power symbol in the middle of the picture and the **Start** button below do the same thing.
If a power action is disabled, check the reason shown.
When an action does not work, the card keeps a note such as **Couldn't start**. Click **Details** beside it for the reason.

## Connect via streaming

If the card is **Off**, click **Start** and choose **Start and connect**. You are connected as soon as Windows is ready, without another question.
While you wait, the card shows how far it has come. Click **Cancel** there and the desktop only starts, without connecting.
If you see a readiness error, read that message first ([Troubleshooting](09-troubleshooting.md)).

1. Click **Stream** on the card. The **▶** on the card picture does the same.
2. In the **"Connect to <name>?"** confirmation window, check the target and the connection mode.
3. Click **Connect**.
4. When the screen appears, click inside it.

A connection starts only from **the connect button and ▶**. Clicking the card body or pressing Enter on the keyboard does not connect.
The confirmation window appears before every new connection, and if you click **Cancel**, no request is sent.
In a narrow window, the button is shortened to **Connect**.

The desktop screen opens in a separate window, and the list stays open.
Each desktop's window opens where you left it, at the size it had. A desktop you used in full screen opens in full screen, and the button on its card reads **Streaming · full screen**.
To open it in a window, choose **Windowed** from **▾**. Switching to **Windowed** in **Screen** during a connection also makes it open in a window from then on.
When you close the window, you are asked **Disconnect?**. Only the connection is closed; the desktop's power and work stay as they are.

### When someone else is using it

If the desktop is assigned to you, the **Connected somewhere else** notice shows the connected account and the time it started.
After you check it, click **Disconnect and connect here**. The other connection is closed at once and you are connected.
The desktop and the work running on it stay as they are.

### Things to try on the first screen

1. Open the Start menu on the desktop.
2. Run **Notepad**.
3. Type a few characters.
4. Drag the Notepad window by its title bar.

**How to check:** the characters appear in Notepad, and the window follows when you drag it.
If you need Korean input, click the screen and check the **Han/Eng** (한/영) key as well.

The basic connection is now done.
For text size use [scale](#resolution-and-scale), for copying files use [copy and paste](#copy-and-paste), and to finish use **Disconnect** on the toolbar.

### Windows key and the Han/Eng key

While input goes to the desktop after you click inside the screen, the Windows key, `Alt+Tab` and similar keys are sent to the desktop.
The keyboard's **Han/Eng** (한/영) key also switches the desktop's input language.
The numeric keypad follows the **NumLock** of your own keyboard: with its light on, it types digits.

1. To return keyboard input to your PC, press `Ctrl+Alt+Shift+F12`.
2. To send it to the desktop again, click inside the screen.

Opening the toolbar or moving to another window also returns input to your PC.
When you come back to the desktop window from another program, you can type at once without a click. A window whose input you gave back with `Ctrl+Alt+Shift+F12`, or that has mouse lock on, needs a click inside the screen. In **All monitors** you can type at once even after that key.
The mouse wheel scrolls what is under the pointer even while the desktop window is not in front, and the keyboard stays with the program you are using. A window with mouse lock on scrolls after a click inside the screen.
With several desktops open, `Ctrl+Alt+Shift+Tab` goes to the next desktop window. The keyboard goes along, so you can type at once without a click. With only one open, the desktop list comes up, and the same keys take you back from the list to that desktop.
`Ctrl+Alt+Del` cannot be sent over streaming. Open Task Manager with `Ctrl+Shift+Esc`.

## Session toolbar

The toolbar opens when you click the small handle at the top center of the desktop window.
The handle shows the latency. There are five items.

![Windows session toolbar, and the five scale steps in the panel opened from Screen](../images/en/client-toolbar.webp)

| Item | What it does |
| --- | --- |
| **Connection quality** (shows latency) | Shows round-trip latency, screen frames, received video and the video path (UDP/TCP). **Show connection stats** is here too. |
| **Screen** | Choose **Windowed**, **Full screen** or **All monitors**, and change **Scale** in the same panel. |
| **Folders·USB** | Has the **Shared folder** and **USB devices** tabs. Only what is allowed appears. |
| **Settings** | Has **Picture quality**, **Mouse lock**, **Guide** and **Keep toolbar open**. |
| **Disconnect** | Ends the current connection. The desktop's power and work stay as they are. |

The toolbar folds when you use an item or click the desktop screen. `Esc` folds it too.
To keep it open, turn on **Keep toolbar open** in **Settings**. You can drag the handle left or right. Both stay as they are for the next connection.
In full screen there is no window title bar, so the toolbar also shows **Minimize** and **Windowed** buttons. While another desktop is open, a **Next desktop** button comes before them.
In a narrow window, the middle items are grouped into one **Menu**.

For a grayed-out item, hover over it to see the reason.

### Resolution and scale

The resolution follows the size of the desktop window automatically.
To change the resolution, resize the window.

1. Click **Screen** on the toolbar.
2. Under **Scale**, choose **100%**, **125%**, **150%**, **175%** or **200%**.
3. Check the current scale and resolution shown at the bottom of the panel.

Scale changes the size of text and icons in Windows. New connections start at 100%.
The scales Windows allows can depend on the screen size.

### Using two monitors

1. Connect two monitors to your PC.
2. Click **Screen** on the toolbar.
3. Choose **All monitors**.

Your PC must have exactly two monitors, and the Host must support it.
Each monitor shows a different screen. The toolbar and panels appear on the main monitor.
`Ctrl+Alt+Shift+F12` returns only the keyboard to your PC, and both screens stay as they are. To go back to a window, choose **Windowed** in **Screen** on the toolbar.
If one monitor is disconnected while you work, a notice appears on the other one. Choose **Continue in full screen** to go on with that monitor alone, or connect the other one again to get both screens back.

Streaming uses the Host's Multitap virtual display.
While you are connected, the desktop's other displays are turned off, and when the connection ends, the original display layout comes back.

### Picture quality

1. In **Settings** on the toolbar, open **Picture quality**.
2. Choose a **Quality mode**, or change **Target frame rate**, **Video bitrate** and **Hardware decoding** in **Advanced settings**.
3. Click **Reconnect** to apply.

New connections default to **60 fps** and a bitrate of **Auto (recommended)**. If you saved your own settings, those values are used.
The automatic bitrate adjusts to the connection. You can see how much you are receiving now in **Connection quality**.
With **Hardware decoding** on, the app uses the GPU or the CPU, whichever gets a picture ready sooner on your PC. It decides after a few minutes of a fast-moving connection, and the decision applies from the next connection.
If the screen looks broken, turn **Hardware decoding** off and check again. Off uses the CPU only.

![The Picture quality panel opened from Settings on the toolbar, with the quality mode, Advanced settings and Reconnect](../images/en/client-quality.webp)

### Sound

The desktop's sound always plays on your PC's speakers. Set the volume on your PC.
Sound works even if the desktop has no sound device (Host 1.1.123 or later, not on Windows Server).
If the card of a running desktop shows **No sound**, tell your administrator. [No sound](09-troubleshooting.md#no-sound) says what to do.

### Mouse lock

Use it in programs where the mouse must not leave the desktop's screen, such as games.
Keep it off for everyday use.

1. Click **Mouse lock** in **Settings** on the toolbar, or press `Ctrl+Shift+Alt+Z`.
2. To release it, press `Ctrl+Shift+Alt+Z` again.

Every new connection starts with mouse lock off.

- While locked you still use your PC's own cursor, so it is never later than your hand. It stays inside the desktop's screen.
- Games that hide the cursor, such as first-person games, get the mouse's movement. This changes by itself, and goes back when the cursor returns.
- With **All monitors**, and in games that move the cursor themselves, the desktop draws the cursor and it appears slightly late.

The desktop gets the mouse as the Host's USB mouse, so it also moves in games that ignore input from other programs.
If the cursor moves but a game does not take the mouse, ask your administrator to check the Host's USB status.

## Copying and sharing devices

Your administrator decides, per user and per desktop, what can be exchanged.
A new assignment starts as **Basic**, which exchanges nothing.
First check the features allowed for the current connection in **Guide** under **Settings** on the toolbar.

### Copy and paste

1. Select the source file or text.
2. Copy it with `Ctrl+C`.
3. Open the target folder or input field on the other side.
4. Paste it with `Ctrl+V`.

Text and images, and files, are allowed separately for each direction (PC → desktop, desktop → PC).
Files are transferred when you paste, not when you copy.
While large files are on their way, the lower right corner shows the progress and you can keep using the desktop. Cancel the transfer there.
Pasting an image also needs the file permission for that direction.

With two desktops open at once, you can paste in one what you copied in the other. The files are not stored on your PC.
Keep the window of the desktop you copied from open until the paste has finished.
For files, the desktop you copy from needs the desktop → PC file permission, and the one you paste in needs PC → desktop.

When you first try it, start by copying a few characters.
If a file does not paste, check the file permission and direction in **Guide**.

### Drag and drop files

Drag files or folders from File Explorer on your PC onto the desktop's picture, and they are copied to that place.
You can drop them on an open folder, a folder icon or the desktop's background. The originals stay on your PC.
You can also drop them on the window of a program that takes files. Many programs cannot take more than 16 MB in all or more than 256 files; drop those in a folder and open them there.

This needs the file permission for PC → desktop. If files cannot be dropped, the reason appears next to the mouse.

It works the other way round too.
Hold a file on the desktop, leave the window and let go over a folder, the Windows desktop or a mail on your PC: the file is copied there. The original on the desktop stays.
Files are sent after you let go. Go back into the window and the drag continues on the desktop; press **Esc** to cancel.
This needs the file permission for desktop → PC. With one monitor in full screen there is nowhere to go: switch to a window, or use copy and paste.

With two desktops open side by side, you can also drag files straight from one window into the other.
The desktop they leave needs the file permission for desktop → PC, the one that takes them the one for PC → desktop. The files are not stored on your PC; keep both windows open until they have arrived.

### Shared folders

1. In **Folders·USB** on the toolbar, open the **Shared folder** tab.
2. Click **Add folder…** and choose a folder on your PC to share.
3. In the confirmation window, click **Share**.
4. Click **Open** to check it in File Explorer on the desktop.

The folder is attached to the desktop as a drive.
Programs on the desktop can read and change the files in the folder, so choose only the folders you need.
Sharing ends when you disconnect. If the connection is lost and comes back in the same window, sharing goes on.

### Printer

1. Open the print window on the desktop.
2. Choose **Multitap Printer** and print.
3. Check the preview that appears on your PC.
4. Choose a printer and the number of copies, then click **Print**. `Enter` prints too, and `Esc` cancels. Canceling while it prints stops before the next page.

To keep it as a file, click **Save as PDF**.

### USB devices

1. In **Folders·USB** on the toolbar, open the **USB devices** tab.
2. If a driver notice appears, click **Install USB driver…** and confirm the Windows administrator prompt.
3. Click **Connect** for the device you want.
4. Use the device on the desktop.
5. When you are done, click **Disconnect** for the device.

While it is connected, you cannot use the device on your PC.
For a storage device, use **Safely Remove Hardware** on the desktop before you disconnect it.

If a device on your PC could not be read, the tab shows a line such as **1 USB device(s) could not be read. Unplug and plug in again.**
Unplug that device from your PC and plug it in again.

## When locked or signed out — Connect and Console

For a locked desktop, click **Connect** as usual. You see its lock screen, and once you unlock it you go on in the same connection.
If Windows locks while you stream, the connection stays. If it locks while you use two monitors, the connection ends; connect again.
A desktop whose lock screen asks for Ctrl+Alt+Del first cannot be connected to. Unlock a VM in its Console.

If the Windows of a **VM** is signed out, you cannot connect by streaming. The sign-in screen is not streamed.
In that case, use Console or restart.

- **Console:** opens the Proxmox VM's built-in screen inside the app. Sign in to Windows or unlock it there.
- **Restart:** **⏻ → Restart** on the card. If a Windows account is saved in the Host, it signs in automatically.

1. Click **▾** on the card.
2. Choose **Console**.
3. In the confirmation window, click **Open in Console**.

It connects with your current sign-in, so you do not enter your username and password again.
Console opens even when the Host is off. It is not available for local PCs.
If Windows asks you to install WebView2, install it as shown, then open Console again.

The Console tools hang from the small grip at the top center of the screen.
Click the grip for **Send Ctrl+Alt+Del**, **Text clipboard**, **Full screen** and **Help**.
The text clipboard works only in the directions your administrator allows, and it does not send characters such as Korean.

While Console is open, only the VM's basic (Proxmox) display is on. When you close Console, the other displays come back.
You can restart or shut down from **⏻** on the card with Console still open. After a restart, Console shows the desktop again by itself once it is on.
Console closes after an hour without keyboard or mouse input. Select **Reconnect** to open it again.
If you see **There is no picture for the Console**, tell your administrator. [Troubleshooting](09-troubleshooting.md#console-does-not-open-or-is-black) has what to do.

## Settings

Change the app settings with **⚙** (Settings) at the top of the desktop list.

| Item | What it does |
| --- | --- |
| **Language** | Choose **Auto**, **한국어** or **English**. **Auto** follows the Windows language. |
| **Two-step verification** | Also asks for an authenticator app code when you sign in. |
| **Change password** | Changes your Multitap sign-in password. |

### Use a PC and a phone together

You can stay signed in with the same account on one PC and one phone or tablet. An Android TV counts as a phone or tablet.
While the other one is signed in too, **Also signed in on a phone or tablet** appears above the list.
Click **Sign out phone or tablet** next to it to sign out there and close the desktop screens open there. Work running on the desktops stays as it is.

- On two PCs or two phones, only the later sign-in stays. You are asked once before the earlier one is signed out.
- A desktop is shown in one place at a time. When you open it on the other device, you are asked once and it moves there.
- Auto sign-out counts for each device on its own.

### Auto sign-out

With no keyboard, mouse or gamepad input for 30 minutes, you are signed out automatically and the connection is closed.
A warning appears 1 minute before; click **Keep using** to stay.
The time left and the **Auto sign-out** switch are at the top of the desktop list. Turned off, you stay signed in this time; it is on again the next time you sign in. When you come back after the notice of the last minute, a **Turn off** button is in its place for ten seconds, in the window of a desktop too.
In a narrow window it is on a line of its own below the buttons.

[Guide contents](README.md)
