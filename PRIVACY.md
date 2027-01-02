# HomRec Privacy Policy

Last updated: January 2, 2027

This policy applies to HomRec, a screen recorder published by homaaio (https://github.com/homaaio/HomRec),
including `hr.exe` and the `homrec` command-line tool.

## Summary

HomRec has no user accounts, advertising or telemetry. It does not upload your recordings, settings, logs or crash
dumps to the developer. It does connect to GitHub to check for updates, and plugins can access the network
(see "Network connections" and "Plugins").

## What HomRec captures and stores on your computer

Depending on the features you use, HomRec captures and saves:

- **Screen content**: the monitor, region or window you select. This includes anything visible there, such as
  messages, passwords shown on screen or notifications.
- **Audio**: system audio, application audio and microphone audio from the sources you enable.
- **Webcam video**, if you add a webcam.
- **Keyboard and mouse input**, if you add an input overlay: HomRec reads the state of the keys and buttons shown by
  the overlay and draws them into the video.
- **Hotkeys** you configure, used to control HomRec.
- **Clipboard text**, when you paste into the HomRec console or use a console command that reads the clipboard.

Recordings are saved to the output folder you choose (by default, your Videos folder). Instant Replay, when enabled,
keeps recent footage until you save it or it is discarded. HomRec also uses the Windows temporary folder for working
files.

## Settings, logs and crash dumps

On Windows these are stored in the HomRec program folder:

- **Settings**: `homrec.hrc`, `cfg\`, presets and plugin data. These can include folder paths, device names and the
  title and program name of a window you selected for capture.
- **Logs** (`logs\`): program events and errors. Logs can include file paths, window titles, program names and audio
  source names. System information logging (`pc.log`: CPU, memory, disk space and recording performance) and plugin
  logging are on by default and can be turned off in **Settings > Security**.
- **Crash dumps** (`crashes\`): written when HomRec crashes. A dump contains parts of the program's memory, which may
  include personal information.

The Linux version stores settings, data and logs in your user folders (`~/.config/homrec`, `~/.local/share/homrec`
and `~/.local/state/homrec` by default), or next to the program in portable mode.

Logs and crash dumps leave your computer only if you or a plugin send them. If you attach them to a bug report on
GitHub, they may be publicly visible, so check them first.

## Network connections

- **Update check**: the Windows version contacts the GitHub API (`api.github.com`) at startup and when you choose
  **Help > Check for Updates**. An update is downloaded from GitHub only after you agree.
- **hom package manager**: if `hom.exe` is in the HomRec folder, HomRec runs it at startup to look for plugin updates.
  Installing, upgrading or restoring through `hom` downloads files from GitHub or from the package sources you have
  configured.
- **Links**: documentation, changelog and GitHub links open in your web browser.

Servers you connect to receive your IP address and ordinary request data, such as the HomRec version in the update
check's user agent. GitHub handles this under the
[GitHub Privacy Statement](https://docs.github.com/en/site-policy/privacy-policies/github-general-privacy-statement).

## Plugins

Plugins are Lua scripts that can read and write files, run programs and send data over the network. Network access is
allowed unless a plugin's manifest turns it off, and the manifest permissions are not a security sandbox. Install only
plugins you trust. A third-party plugin's handling of data is the responsibility of its author and is not covered by
this policy.

## Windows integration

If you choose these options, HomRec or its installer adds entries for the current user to start HomRec with Windows
or to open `.hrc` and `.hrp` files, or creates shortcuts.

## Keeping and deleting your data

Your data stays on your computer until you delete it; some log files are limited in size and older entries are
removed. You can delete recordings, settings, logs and crash dumps at any time.

Uninstalling never removes your recordings. The uninstaller asks whether to keep settings and logs; a silent
uninstall keeps them. To remove everything, delete the remaining HomRec program folder (or the Linux folders listed
above) and any recordings you no longer want.

## Changes and contact

Changes to this policy are published in this file, with a new "Last updated" date. For questions, open an issue at
https://github.com/homaaio/HomRec/issues. Issues are public, so do not include private information.
