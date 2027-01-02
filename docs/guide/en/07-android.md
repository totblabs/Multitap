# 7. Android client

[Guide contents](README.md) · [Previous: Windows client](06-windows-client.md) · [Next: Updates](08-updates.md) · [한국어](../07-Android.md)

Use the Android client to connect to the desktops assigned to you (Proxmox VMs or local PCs).
This chapter describes the touch screen of a phone or tablet.

> USB devices cannot be connected on Android. Use the Windows client for USB devices.

## Your first connection

**Where: the Android phone or tablet you will use**

First get the **server address, Multitap username and password** from your administrator.

1. Follow [Install and sign in](#install-and-sign-in).
2. Tap [Stream on an assigned desktop](#choose-a-desktop-and-connect).
3. Tap [Keyboard on the amber buttons](#three-amber-buttons) and try typing.

**How to check:** the desktop screen appears in the app, and touch and typing work.
Start with the default **Pointer** mode, and try **Touch** once you are used to it.

## Install and sign in

1. On your Android device, open `https://vdi.example.com/get/android`, the address your administrator gave you.
2. Install the downloaded APK.
3. Start the Multitap app.
4. On the sign-in screen, tap **Server setup needed**.
5. Choose **HTTPS**, or **HTTP** if your administrator told you to.
6. In **Server address**, enter `https://vdi.example.com`.
7. Tap **Test connection**.
8. When the connection is confirmed, tap **Save**.
9. Enter the **Username** your administrator created.
10. Enter your **Password**.
11. If you want, turn on **Remember password**.
12. Tap **Sign in**.

You can check yourself that the downloaded APK is the published one ([Security](10-security.md#checking-a-downloaded-installer-yourself)).

The first time you sign in with a password an administrator set, **Set a new password** opens. Enter the password you will use from now on twice and tap **Change and sign in**.

To change the server, tap the address at the top of the sign-in screen.
After you change the address or the connection type, run the test again.
If the APK installation is blocked, check Android's prompt to allow installs from this source.

An APK is an Android app installation file.
Make sure the file came from the server your administrator gave you before you install it.
It works on Android 8.0 or later.

Replace `vdi.example.com` in the example with the real server address.
For an HTTP server, download from `http://<server IP>:18480/get/android`.

> **HTTP warning:** your sign-in details, screen and input are not encrypted. Use it only on a trusted internal network.

For HTTP, also enter the port your administrator gave you. Example: `http://vdi.example.com:18480`.
Read the warning, then tap **Use HTTP for this address**.

## Choose a desktop and connect

It uses the same card design as Windows.
The number of card columns changes automatically to fit the screen width.

1. In **Type**, choose **VM** or **Local PC**.
2. In **Status**, choose the power state you need.
3. Use search to find a name, number or category.
4. Tap **Stream** on the card you want.
5. Check the target in the connection confirmation window.
6. Tap **Connect**.

**Type** appears when you are assigned both VMs and local PCs.
On a narrow screen, the connect button shows **Connect**.
Tapping other parts of the card does not connect.
If you tap **Cancel** in the confirmation window, no request is sent.

**Previews** turns the recent screen pictures on or off.
On a small screen it shows a preview icon instead of text.

Use **⏻** on the card to choose an allowed power action (**Start**, **Shut down**, **Restart**, **Stop**).
When you start a desktop, **Start and connect** connects you as soon as it is ready. Keep the app open until then.
A local PC that is on also has **Keep awake**. While it is on, the PC does not go to sleep by itself.
**▾** has **Streaming settings…** and **Console**, and **⋯** has Host update and more.
If you **Stop** a VM, unsaved work can be lost.
If somebody is using the desktop, the first line of the confirmation window says whose connection will end.
When an action does not work, the card keeps a note such as **Couldn't start**. Tap **Details** beside it for the reason.

When a card says **Windows seems frozen**, tap **Restart**. If Windows does not shut down within a minute, its power is cut and turned back on. If it is still working, for example installing updates, Multitap waits up to 5 minutes.

The desktop's sound always plays. Set the volume on your device.
The resolution is set automatically to fit the device screen.

**How to check:** after you connect, the desktop screen appears in the app.
If the list is empty, ask your administrator for a desktop assignment. If you see a readiness error, follow the notice on the card.

![My desktops list on Android](../images/en/android-launcher.webp)

### Open a desktop from the Home screen

Press and hold the app's icon to see up to four of your desktops: your favourites first, then the ones used last. Choose one and the app opens with the same question as the connect button on its card.

You can also put a single desktop on the Home screen as an icon of its own.

1. Tap **⋯** on the card.
2. Tap **Add to Home screen**.
3. Confirm in the window Android shows.

If you are signed out, the question comes after you sign in. If you are connected to another desktop, you are asked once whether to disconnect it and connect.
If a Console is open, choosing a desktop closes the Console screen. Windows stays on.
With **Remember password** off, the list on the app's icon is emptied when you sign out. Icons on the Home screen stay.
If your Home app does not take icons from apps, **Add to Home screen** is not shown.

## Three amber buttons

A small group of amber (yellow) buttons floats on the desktop screen.
From the top, they are **Menu**, **Input mode** and **Keyboard**.

| Button | One tap |
| --- | --- |
| **Menu** | Opens the session menu next to the button. |
| **Input mode** | Switches between **Pointer** and **Touch**. The button shows the current mode. |
| **Keyboard** | Opens or closes the on-screen keyboard. |

Drag the button group to move it where you want.
When you let go, it sticks to the edge of the screen, and it fades when you do not use it for a while.
You can use **Input mode** and **Keyboard** directly without opening the menu.

![The three amber buttons on the Android desktop screen, with the session menu open](../images/en/android-session.webp)

### Session menu

Tap **Menu** to see the same items as the Windows session toolbar, as rows.
Tap a row to open its panel in the same place, and tap **Back** at the top to return.

| Row | What it has |
| --- | --- |
| **Connection quality** | Round-trip latency, screen frames, received video, resolution and video path. **Show connection stats** shows Host processing and **Processing on this device** (time spent decoding and so on). |
| **Screen** | **Whole screen** and **Pan**, Windows **Scale** (five steps from 100 to 200%), **Resolution** (**Auto (recommended)**, **A bit sharper**, **Sharp** or a fixed size) |
| **Shared folder** | Connects a folder on this device to the desktop. It appears only on connections that allow it. See [Shared folders](#shared-folders). |
| **Settings** | **Picture quality**, **Input mode** (including pointer speed), **Guide** |
| **Another desktop** | Your other desktops by name. Choose one and, after one question, this connection ends and the other one opens. A desktop you cannot connect to right now is listed with the reason. Not shown if you have only one desktop. |
| **Disconnect** | Ends the connection. |

The Android menu has **Shared folder**, but no USB devices.

### Screen and quality

The desktop's resolution adjusts automatically to fit the device screen.
Spreading two fingers enlarges only the picture shown on this device.
**Scale** changes the size of text and icons in Windows, at once and without reconnecting. New connections start at 100%.
**Sharp** receives the device screen's own pixels and raises the scale to match, so everything keeps its size and only gets crisper. It uses more data and battery. If the device cannot handle it, the picture shows at the auto size.
**A bit sharper** is the step between: it receives up to one and a half times the pixels and raises the scale to 150% at most. It is less crisp than Sharp, uses less data and battery, and fewer programs look odd at that scale.
The resolution choice is remembered separately for **Phone**, **Foldable inner screen** and **Tablet**. When you turn the device or unfold a foldable, the size is decided again for the screen.

1. Open **Menu → Settings → Picture quality**.
2. Choose a quality mode, or the frame rate and bitrate.
3. Tap **Reconnect**.

For a desktop you connect to for the first time, the defaults are **60 fps** and an **Auto** bitrate.
If you saved settings, those values are used.
Check the frame rate and bitrate of the video you actually receive in **Connection quality**.

## Pointer and touch

**Pointer** moves a cursor, like a laptop trackpad.
It is the default input mode the first time you use the app.
**Touch** controls the spot you tap on the screen directly.

1. Tap the middle **Input mode** button to switch modes.
2. To change the pointer speed, press and hold the same button.

### Pointer: use it like a trackpad

Slide a finger on an empty part of the screen to move the cursor.
Move the cursor over a button, then tap once to click.

| Gesture | Result |
| --- | --- |
| Slide one finger | Moves the cursor. |
| Tap once | Clicks at the cursor. |
| Tap twice | Double-clicks at the cursor. |
| Tap twice, hold the second tap and move | Drags a file or window, or selects a range. |
| Move two fingers up or down | Scrolls. |
| Press and hold, or two-finger tap | Right-clicks. |

### Touch: control where you tap

| Gesture | Result |
| --- | --- |
| Tap once | Acts on the spot you tap. |
| Tap twice | Double-clicks the spot you tap. |
| Move one finger up or down | Scrolls. |
| Tap twice, hold the second tap and move | Starts a drag from the spot you tap. |
| Press and hold, or two-finger tap | Right-clicks. |

If the Host supports Windows touch input, your touches are sent as real touch.
On connections that do not support it, you control the desktop with mouse input.
In programs that behave differently, try switching to **Pointer** mode.
A single tap can reach the desktop slightly late, because the app waits to tell it apart from a double tap.

### Gestures in both modes

| Gesture | Result |
| --- | --- |
| Spread or pinch two fingers | Enlarges the picture, or shrinks it back to the whole screen. |
| Three-finger tap | Opens or closes the keyboard. |
| Four-finger tap | Switches between **Pointer** and **Touch**. |

In **Touch** mode on a connection where the Host accepts Windows touch, two fingers zoom and scroll inside apps instead of enlarging the picture. To zoom the picture itself, switch to **Pointer**.

A mark appears where you touch.
When you press and hold, a circular progress mark appears, and the device vibrates when it becomes a right-click.
Depending on your device's support and settings, you may not feel the vibration.

## Keyboard and the PC key row

1. Tap **Keyboard** at the bottom of the button group.
2. Select an input field on the desktop.
3. Type with the Android keyboard.
4. When you are done, tap **Keyboard** again.

A row of PC keys appears above the keyboard.
Swipe it sideways to see the other keys.

When you first try it, open **Notepad** on the desktop and type a few characters.
Checking that you selected the input field helps you avoid typing into another window by mistake.

| Key | How to use it |
| --- | --- |
| **Ctrl**, **Alt**, **Shift** | Tap once, then type the next key to send them together as a key combination. |
| Press and hold a modifier key | Locks the key. Tap the same key again to release it. |
| Windows icon | Opens the Start menu on the desktop. |
| **Han/Eng** (한/영) | Switches the desktop between Korean and English input. |
| **Esc**, **Tab**, arrow keys, **Del**, **Home**, **End** | Send that PC key to the desktop. |
| **Fn** | Switches to the **F1–F12**, **Ins**, **Home**, **End**, **PgUp** and **PgDn** keys. |

For example, tap **Ctrl** once and then type `C` to send `Ctrl+C`.
If you type Korean and get English letters, tap **Han/Eng** and check again.

**Ctrl+Alt+Del** cannot be sent over streaming.
Open Task Manager with `Ctrl+Shift+Esc`.

## External mouse

When you connect an external mouse, you can control the desktop with it. There is nothing to turn on.
From Android 12 on, while a desktop is shown, Android's status and navigation bars do not come out when the mouse reaches the edge of the screen; from Android 17 on, the same is true for the touchpad of a keyboard cover. If you need them, swipe from the edge with a finger. Use a finger for the bars and for notifications, too. In split screen and while Android's on-screen keyboard is open, Android's own pointer is used.
From Android 17 on, a touchpad moves, clicks, scrolls with two fingers and right-clicks with a two-finger tap. While a desktop is shown, pinching and three-finger swipes do nothing on the touchpad. To zoom, use your fingers on the screen.
In a game that hides its cursor and reads the mouse's movement, the app takes the mouse by itself once the mouse moves and sends its movement, and lets it go when the game shows its cursor again or a security prompt (UAC) appears.

| To do this | Do this |
| --- | --- |
| Use the app's buttons during a game | Touch the screen with a finger, or press Android's **Back**. |
| Go back to the game | After **Back**, press inside the screen with the mouse. After a finger, move the mouse. |

**Mouse not captured · used as a pointer** means the device did not hand the mouse to the app.
You can go on using the mouse, but the view may not move in such a game.

If the mouse does nothing in a game, ask your administrator to check the Host's USB status.

## External keyboard, pen and game controller

| Device | What it does |
| --- | --- |
| Bluetooth or USB keyboard | Keys go straight to the desktop, including Ctrl and Alt combinations, F keys, the numeric keypad, and the **Han/Eng** and **Hanja** keys. Alt+Tab and the Windows key go to the desktop from Android 16 QPR2 on. On Samsung devices before that only the Windows key does; otherwise they stay on the device. To use these keys on the device, open the app's menu or press **Ctrl+Alt+Shift+F12**; touch the desktop's picture and they go to the desktop again. Android's Back, Home and volume keys and Windows+H stay on the device. While the on-screen keyboard is open, typing goes through it instead. |
| Pen | It is a Windows pen. A tap clicks, a drag scrolls, a drag with the pen button selects, and a tap with the pen button is a right click. Holding the pen still and lifting it is a right click too. Drawing programs get pressure and the eraser, and the pen's tilt from devices with Android 14 or later. A security prompt (UAC) is pressed with the pen as with a mouse. Where the device supports it, the cursor follows the pen while it hovers. While the pen touches or is near the screen, finger touches are ignored. On a desktop whose Windows takes no pen it works like a mouse (the tip is a left click and drag, the pen button a right click). |
| Game controller | On desktops whose Host supports it, it becomes a virtual controller on the desktop. During a connection the controller's B button is not used as Back. |

## Copy and paste, and printing

- **Copy and paste**: while the app is on screen, text goes both ways automatically. Files, folders and pictures do not cross by themselves. [Send photos and files](#send-photos-and-files) of the phone with Share, and take those of the desktop with [Get copied files](#get-files-from-the-desktop). To use a whole folder on both, attach a [shared folder](#shared-folders).
- **Printing**: choose the **Multitap** printer on the desktop. The device receives the document and opens Android's print screen, where you pick a printer or save as PDF. Documents open one at a time while the app is on screen.

**Menu → Settings → Guide** shows whether the printer, shared folders and copy and paste work on this connection.

## Send photos and files

Put photos and files from the phone where you want them on the desktop's picture.
It works on connections with the file permission (PC → desktop).

1. In the gallery or the file manager, choose what to send and tap **Share → Multitap**. You can choose several.
2. If a desktop is open, tap **Choose where**. If not, open the desktop from the list first; the files wait.
3. Tap the place on the picture. An open folder, the desktop and the window of a program that takes files all work.

While connected, **Menu → Shared folder → Send photos and videos** lets you pick them directly.
The app shows the progress, and the button beside it cancels. Stay connected until everything has gone.
Text you share is copied; paste it on the desktop.

## Get files from the desktop

Save files and folders copied on the desktop on the phone.
It works on connections with the file permission (desktop → PC).

1. On the desktop, copy files or folders (Ctrl+C, or right-click → **Copy**). You can choose several.
2. Tap **Menu → Shared folder → Get copied files**.
3. When they are here, tap **Open**, or the share button beside it to hand them to another app.

Files go to **Multitap** in the phone's **Downloads**. A picture that was copied itself, such as a screenshot, goes to **Multitap** in **Pictures**.
A file of the same name is kept, and the new one gets a number. You can use the desktop meanwhile.

## Shared folders

Attach a folder on this device to the desktop as a drive to exchange files.
It appears in the menu only on connections where your administrator allows shared folders.

1. Open **Menu → Shared folder**.
2. Tap **Add folder…**.
3. The first time, **Allow access to all files?** appears. In **Open settings**, allow Multitap access to all files, then return to the app.
4. In the app's folder list, go into the folder you want to share and tap **Share this folder**.
5. Check the new drive in File Explorer on the desktop.

On Android 10 and older, Android's own folder picker opens instead of the app's list.
Programs on the desktop can read and change the files in the folder you choose, so choose only the folders you need.
Sharing ends when you disconnect. If the connection is lost and comes back, sharing goes on.

## Settings

Change the app settings with **⚙** (Settings) at the top of your desktop list.

| Item | What it does |
| --- | --- |
| **Language** | Choose **Auto**, **한국어** or **English**. **Auto** follows the device's system language. |
| **Two-step verification** | Also asks for an authenticator app code when you sign in. |
| **Change password** | Changes your Multitap sign-in password. |

### Use a PC and a phone together

You can stay signed in with the same account on one PC and one phone or tablet. An Android TV counts as a phone or tablet.
While the other one is signed in too, **Also signed in on a PC** appears above the list.
Tap **Sign out PC** next to it to sign out there and close the desktop screens open there. Work running on the desktops stays as it is.

- On two PCs or two phones, only the later sign-in stays. You are asked once before the earlier one is signed out.
- A desktop is shown in one place at a time. When you open it on the other device, you are asked once and it moves there.
- Auto sign-out counts for each device on its own.

### Auto sign-out

With no input for 30 minutes you are signed out, with a warning 1 minute before.
**Auto sign-out** is at the top of the desktop list with the time left and its switch. With the phone on its side there may be no room for the time. Turned off, you stay signed in this time; it is on again the next time you sign in. When you touch the screen after the notice of the last minute, a **Turn off** button is in its place for ten seconds.

## Android TV

Install the same app on the TV. Move the pointer with the remote's direction keys and click with **OK**. Hold **OK** for a right-click.
Press **Menu** or **Back** to open the **Remote screen menu**. There you open the keyboard, **Screen settings** and **Shortcuts** (Windows key, switch apps, Task Manager, copy, paste, select all, undo), and choose pointer, drag or scroll.
The TV's **Screen settings** have fill, zoom, orientation, scale (auto, 100–300%) and pointer speed.

## Disconnect and Console

1. Open **Menu**.
2. Tap **Disconnect**.
3. Confirm once more in the confirmation window.

When you disconnect, the desktop's power and running work stay as they are.
While you are connected, a notification stays, so even after you leave the app you can use **Back to app** or **Disconnect** in the notification.

For a locked desktop, tap **Connect** as usual. You see its lock screen, and once you unlock it you go on in the same connection.

For a VM that cannot stream because Windows is signed out, open **Console** from **▾** on the card.
It opens as a screen inside the app, and you do not sign in again.
Console is for Proxmox VMs and is not available for local PCs.

### Menu and Keyboard in Console

Console has **Menu** and **Keyboard** buttons at the lower right of the screen.

| Button | What it does |
| --- | --- |
| **Menu** | Opens the Console tools as a list, such as **Send Ctrl+Alt+Del**, **Text clipboard** and **Help**. Tap it again to fold them. |
| **Keyboard** | Opens the device keyboard. What you type goes to the VM. |

When the keyboard opens, the VM picture keeps its size, and the keyboard covers the lower part of the screen.

Korean and English letters follow the VM's real Korean/English (한/영) mode.
To send Korean, Windows on the desktop must be signed in.
On the sign-in screen and the lock screen, only English letters, digits and symbols are sent.

While Console is open, only the VM's basic (Proxmox) display is on. When you close Console, the other displays come back.
Console closes after an hour without input. Tap **Reconnect** to open it again.
If there is no picture, see [Troubleshooting](09-troubleshooting.md#console-does-not-open-or-is-black).

[Guide contents](README.md)
