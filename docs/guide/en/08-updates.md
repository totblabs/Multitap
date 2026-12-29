# 8. Updates

[Guide contents](README.md) · [Previous: Android](07-android.md) · [Next: Troubleshooting](09-troubleshooting.md) · [한국어](../08-업데이트.md)

The server, the Host and the clients are updated separately.
A badge only tells you a new version exists; the install starts when you choose it.
With [automatic server updates](#automatic-server-updates) or [automatic Host updates](#automatic-host-updates) turned on by an administrator, the server does them by itself.
When you sign in and a newer app exists, the app opens the update window once. Closing it keeps only the badge for the rest of that sign-in.

## What do you update?

| What to update | Where | Section of this chapter |
| --- | --- | --- |
| The Multitap app on your PC | Windows PC | [Windows client](#windows-client) |
| The Multitap app on your phone | Android device | [Android client](#android-client) |
| The Host on a desktop | **⋯** on the desktop card in the app | [One Host at a time](#host--from-the-windows-client-one-at-a-time) |
| The relay and sign-in server | Admin console | [Server update](#server--installed-with-the-install-command) |

The app, the Host and the server are separate programs.
Updating the app does not update the others.

> **Before you start:** save your work. During a server update open desktops pause for a moment; a Host update ends the connection to that desktop for a moment.

## Server — installed with the install command

**Where: the admin console**

1. Open **Updates** in the left menu of the admin console.
2. Click **Check for updates**.
3. Read the new version's changes and click **Update**.
4. Click **Update** again in the window that asks. While people are signed in, **Notify first** sends a notice before it starts.
5. The page shows each step. At the end it reloads with the new version.

Open desktops pause while the server changes over, and go on.

**Check:** **Version** in the admin console is the new one, and existing users and desktop assignments are still there.
Also connect once to a desktop you use every day.

### Updating with the command

If the page shows a command instead of the button, or you cannot open the admin console, run this on the **Linux server**.

```sh
sudo multitap update
```

After you have run it once, the button in the admin console works from then on.
To update to a version other than the newest, add the version. For example: `sudo multitap update 1.2.3`
It ends with **✔ Updated to (version). Your data is unchanged.**

### What an update does

The button and the command work in the same order.

1. While the server keeps running, the new version is prepared (the server image, the app and Host setup files, `compose.yaml`). If that fails, the current server stays as it is.
2. The server stops and the data volume is copied to `/opt/multitap/backups` (`…-before-update.tar.gz`). The app and Host setup files stay on the server, so this copy leaves them out.
3. The server starts with the new version. It is usually away for about a second, and longer with a lot of data or a slow disk.
4. The new version has to answer. If it does not, or stops again soon after, the server goes back to the previous version.
5. The 3 most recent pre-update copies are kept, and the server images of the current and the previous version. Of the app and Host setup files, the 10 newest versions of each product stay (about 2 GB in all). Release notes all stay.

Copies you made yourself with `sudo multitap backup` and the safety backups of a restore hold all setup files too, about 2 GB each, and are never removed automatically. Delete them from `/opt/multitap/backups` when you no longer need them.
An update needs a little over 1 GB of free disk space. When there is less, **To do now** on the admin console's **Home** says so, and `sudo multitap status` shows how much the setup files and the backups take.

Accounts, desktop assignments, the server's secret key and downloads stay in the data volume.
**Do not run `docker compose down -v` or delete the data volume.**

If the server does not come up, check its status and recent log with these commands.

```sh
sudo multitap status
sudo multitap logs
```

Before you share a log, hide the setup code, addresses and secrets.
For details on proxy and HTTP settings and on backups, see the [Docker deployment guide](../../docker-deployment.md).

<details>
<summary>Server update on an install that uses Docker Compose directly</summary>

Work in the folder with `compose.yaml` and `.env`.

1. Under **Updates** in the admin console, check the new version and its commands.
2. Keep `.env` and the data volume with the [backup steps below](#backup-before-a-server-update).
3. Open `nano .env` and change `MULTITAP_VERSION` to the version shown.
4. In the same Compose folder, run this command.

   ```sh
   sudo docker compose pull && sudo docker compose up -d
   ```

5. Open the admin console again and check the running version.

In the editor, save and close with `Ctrl+O`, Enter, `Ctrl+X`.
Use the version exactly as the admin console shows it.
For status and logs, use `sudo docker compose ps` and `sudo docker compose logs --tail=50 broker`.

</details>

### Automatic server updates

With the **Automatic server updates** switch on the admin console's **Updates** page turned on, the server updates itself when a new version is out.
It is off at first. It does the same as the **Update** button.

- It updates once the new version has been out for 30 minutes and nobody has been connected, by streaming or Console, for 5 minutes.
- After a day without such a time it updates with people connected. Open desktops pause and go on.
- It waits for a Host update, a desktop power action, a backup or restore, and a change of the server access settings to end.
- A version that did not run properly, so that the server went back to the previous one, is not tried again. Neither is one that you took the server back from yourself.
- After putting the whole server back from a Proxmox backup or snapshot, turn the switch off to keep the new version from being installed again. Nothing on that server says that it ever ran there.
- When it fails before anything was changed, for example during the download, it tries again an hour later, and stops after three times.
- After an update that you started and that did not finish, it waits for a day so that you can see the result. **Check for updates** lets it go on at once.
- When it has stopped, the reason is beside the switch. Check it, then turn the switch off and on to try again. A newer version also starts it again.

The switch is there only on a server whose **Update** button works on this page.
Turning the switch on and off, each update the server made by itself, and a stop are listed under **Logs → Admin actions**.

### Backup before a server update

On a server installed with the install command, every update makes a backup first.
To make one yourself, run this on the **Linux server**.

```sh
sudo multitap backup
```

It stops the server, copies the whole data volume to `/opt/multitap/backups/multitap-data-(version)-(date).tar.gz` and starts it again. The setup files are compressed too, so the server is away longer than in an update.
Tell users first and let them save their open work.

**Check:** **✔ Data backed up:** is followed by the file path.
The backup holds the secret key (`vault.key`) and account details. Only root can read it; do not publish it or share it with regular users.
`.env` is not in the backup file. Keep `/opt/multitap/.env` as well.

Including this server's CT or VM in a Proxmox backup job is the complete backup: data, settings and Docker come back in one step.

### Restore from a backup

A `.mtbk` backup file from the admin console is put back in the admin console ([chapter 2: backup and restore](02-server-install.md#backup-and-restore--server-data-in-one-file)).
`multitap restore` puts back a copy made by `multitap backup` or `multitap update`. Run it on the **Linux server**.

```sh
sudo multitap restore /opt/multitap/backups/multitap-data-(version)-(date).tar.gz
```

The whole data volume goes back to the time the copy was made.
A copy made by `multitap update` (`…-before-update.tar.gz`) is for going back on that same server. To move to another server, use a `multitap backup` copy or a backup file from the admin console.
If you cannot open the admin console, the same command also puts a `.mtbk` backup file back; it then asks for the backup password.

1. It checks the file and shows when it was made, the server version and the numbers of accounts, desktops and assignments. Nothing changes yet.
2. Answer `y` to **Restore? [y/N]**. Enter alone cancels.
3. It stops the server and keeps the current data as a `…-before-restore.tar.gz` safety backup.
4. It restores, starts the server and waits for it to answer. If anything fails, it puts the safety backup back and shows the reason. It does not try again by itself.

**Check:** **✔ Restored.** appears and the server answers. Tell users first: connections end during the restore.
A backup made by a newer server version is not restored. Update first with `sudo multitap update`.
`.env` does not change, and the addresses stay as this server has them now.
In scripts, `--yes` skips the question, and the backup password of a `.mtbk` file comes from the `MULTITAP_BACKUP_PASSPHRASE` environment variable.

<details>
<summary>Backup steps for an install that uses Docker Compose directly</summary>

Work in the folder with the Compose files (for example `~/multitap`).
This stops the server for a moment, so tell users first and let them save their open work.

Follow the steps in order **in the same terminal on the Linux server**.

1. Go to the Compose folder.

   ```sh
   cd ~/multitap
   ```

2. Check that there is enough space for the backup.

   ```sh
   df -h .
   ```

3. Make a new backup folder that other users cannot read.

   ```sh
   MULTITAP_BACKUP_DIR=$(mktemp -d "$HOME/multitap-backup-XXXXXXXX")
   ```

   If you see an error, stop here. Do not stop the server before the backup folder exists.

4. Stop the server for a moment.

   ```sh
   sudo docker compose stop broker
   ```

5. Copy all data to the backup folder.

   ```sh
   sudo docker compose cp broker:/var/lib/multitap "${MULTITAP_BACKUP_DIR:?}/data"
   ```

6. Copy the install settings too.

   ```sh
   cp .env compose.yaml "${MULTITAP_BACKUP_DIR:?}/"
   ```

7. Check that the files are there.

   ```sh
   sudo ls -la "${MULTITAP_BACKUP_DIR:?}" "${MULTITAP_BACKUP_DIR:?}/data"
   ```

8. Start the server again.

   ```sh
   sudo docker compose start broker
   ```

9. Show the backup folder and note it down.

   ```sh
   printf '%s\n' "$MULTITAP_BACKUP_DIR"
   ```

**Check:** there are the two settings files and, in `data`, the data including `broker.sqlite` and `vault.key`.
If you back up only the database, the saved Proxmox token may not be recoverable. Keep the whole data folder.

If an error appears while copying, stop the update.
Start the old server with `sudo docker compose start broker` and find the cause.

The backup holds the secret key and account details. Do not publish it or share it with regular users.
Seeing the folder is not the same as testing a restore. For an important server, also test the restore somewhere else.

This copy uses Docker's [Compose cp](https://docs.docker.com/reference/cli/docker/compose/cp/).
It can copy files from a stopped container too ([Docker documentation](https://docs.docker.com/reference/cli/docker/container/cp/)).

</details>

## Host — from the Windows client, one at a time

You can update the Host of a desktop assigned to you.
Regular users can also install the newest Host on desktops assigned to them.

1. Open **⋯ → Host update** on the desktop card.
2. Check the current version, the new version and **What's new in this version**.
3. If no one is connected, click **Update**.

If someone is connected, you get two choices.

| Choice | What happens |
| --- | --- |
| **Update when done** | Starts after all connections end. |
| **Update now** | Starts at once. The picture stays while the Host downloads; the connection drops for a moment during the install and comes back. |

Regular users can end only their own connection.
If another user is connected, choose **Update when done** or ask an administrator.

If another program is being installed on that desktop, the Host waits up to 2 minutes for that to finish and then updates. The picture stays while it waits.
If it still isn't done, the Host is not updated and you are told so. Update again when that installation is done.

## Host — from the Windows client and Android, several at once

The way in appears while at least one desktop assigned to you has a Host that can be updated.

| App | Where |
| --- | --- |
| Windows client | The blue **Host updates: N** button at the top of the window. A narrow window shows only its server icon. |
| Android | The update button at the top (it carries a dot) → **Host bulk update** under **N Host updates available** |

1. Use the button in the table to open **Host bulk update**.
2. Choose the desktops to update. **Select all** chooses every desktop that can be updated.
3. To leave out the desktops in use, press **Only N idle**. It appears while some desktops are in use and some are not.
4. Read the notice about ending connections.
5. Click **Update N selected**.
6. Check the progress and the install result for each one.

Desktops you are connected to are updated at once too. The connection drops for a moment during the install and comes back.
If another user is connected to a desktop assigned to a regular user, it waits until that connection ends.
A request from an admin account can end every connection to the desktop.

**Stop remaining requests** stops only the requests not sent yet.
Updates already accepted continue.

## Host — Android and the admin console

| Where | Choice | When the desktop is in use |
| --- | --- | --- |
| Android desktop card **⋯ → Host update** | **Update** after reading the changes | Starts after the connection ends. |
| Admin console **Desktops → the desktop**, **Host update** | **Update**, or **Update after disconnect** | The **Update now (disconnects)** button is also available. |
| Admin console **Updates**, **Update all N** (or the **Update** mark under **Desktops**) | **Disconnect and update N** after checking who is connected | Choosing **Only N idle** disconnects no one. |

The Android update window also lists each desktop with its own **Update**, for one at a time.
For desktops not assigned to you, use the admin console.

### Automatic Host updates

With the **Automatic Host updates** switch on the admin console's **Updates** page turned on, the server updates the Hosts of VMs by itself when a new Host is out.
It is off at first.

- Only a VM whose Host has been connected, with nobody connected to it, for 10 minutes is updated. A VM that was just started waits its 10 minutes too. No connection is ended, and a VM in use is skipped.
- One desktop is updated first. Once its Host has stayed connected on the new version for 2 minutes without a break, the rest follow three at a time. If that does not happen within 10 minutes, it stops.
- If the first desktop fails, it stops. After that, one failure slows it to one desktop at a time and a second one stops it. A stop names the failed desktop beside the switch.
- Check it, then turn the switch off and on to go on with the rest. A failed desktop is not tried again: update it yourself.
- One desktop is asked at most twice. A desktop that was in use both times, was installing another program or whose Host did not answer, and an old Host that cannot be updated remotely, are counted beside the switch: update them yourself.
- There is no need to turn on a VM just to update it. It is updated the next time it is on and nobody has been connected to it for 10 minutes. The app's **Host bulk update** window says so beside such a desktop.
- The Host of a PC that is not a VM is never updated automatically.

Turning the switch on and off, each update the server asked for, and a stop are listed under **Logs → Admin actions**.

### Reconnecting after a Host update

A Host update does not restart Windows by itself.
If you see **Windows restart needed** or another notice, read it.

A Windows or Android streaming screen dropped by the update waits up to 10 minutes for the Host to come back and tries to reconnect by itself.
Keep the desktop window open while it waits.
If the time ran out, or you clicked **Stop waiting**, click **Reconnect** after the update.

## Windows client

1. Continue in the update window that opened at sign-in, or click the **New version** mark above the list or the check for updates button.
2. Read the changes.
3. Click **Download update**.
4. When the file check is done, click **Restart to update**.
5. Choose **Yes** in the Windows administrator prompt. With a standard account, an administrator of your PC has to approve it.

If a connection is open, you are asked to confirm **Disconnect and update**.
Once the prompt is approved, all connections end, but the desktops and the work running on them stay.
If it is not approved, the connections and the app stay as they are.
When the app opens again after the update, check the new version.

If **Remember password** is on, the app also signs you in again.
With two-step verification, or if you were signed out before the update or signed in on another PC meanwhile, the sign-in screen appears with the password filled in. Click **Sign in**.

## Android client

1. Continue in the update window that opened at sign-in, or tap **Check for updates** above the list.
2. Read the changes and tap **Update**. The download starts at once.
3. If you see a notice about allowing installs, tap **Open settings**.
4. In Android settings, allow **Install unknown apps** for Multitap and return to the app. The download then starts.
5. On the Android install screen, tap **Update**.
6. When the install finishes, open the app again.

The screen stays on while the file downloads. If the network drops, the download goes on from where it stopped; after a longer break, **Try again** does that.
App data and sign-in settings stay.
If the downloaded file fails its check, or the app signature does not match, the install stops.
If the error keeps coming back, tell your administrator before you delete the app.

If **Remember password** is on, the app signs you in again when you open it.
With two-step verification, or if you were signed out before the update, signed in on another phone or tablet meanwhile, or open the app more than 15 minutes after the install started, the sign-in screen appears with the password filled in. Tap **Sign in**.

[Next: Troubleshooting](09-troubleshooting.md)
