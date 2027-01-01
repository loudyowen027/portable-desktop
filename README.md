# Portable Desktop

A small, clean full-screen clock for Windows with a timer, stopwatch, focus timer and alarm. It also holds shortcuts to your apps, files and folders, on more than one desktop. In full screen it can take the place of your Windows desktop, with a glass dock instead of the taskbar. It can show your Windows notifications as cards and control the music that is playing. It is a native C++ app in a single exe of about 1 MB, with nothing to install.

<a href="https://github.com/loudyowen027/portable-desktop/releases/latest/download/Portable.Desktop.exe"><img src="docs/download.png" width="440" alt="Download Portable Desktop for Windows"></a>

Up to version 2 this app was called **Digital Clock**.

![Clock with a wallpaper and notification cards](docs/notifications.png)

## Features

- **Large clock** with optional seconds, date, and 12-hour or 24-hour format
- **Shortcuts**: drag apps, files or folders into the window, or pick them from your Windows desktop in settings. Double-click to open, drag to arrange. Removing one never touches the original
- **Several desktops**: up to nine, each with its own shortcuts, name, background and clock color
- **Timer**: pick a time with the buttons or type it (`130` is 1:30)
- **Stopwatch** with laps
- **Focus timer**: work and break rounds with a longer break after every fourth round; you choose the lengths
- **Alarm**: once, every day, or on weekdays, with snooze
- **Your style**: any installed font, any color, adjustable size, and nine positions
- **Backgrounds**: dark, light, or your own image with dim and blur
- **Notification cards** in any corner, with adjustable duration and count. Click one to go to its app
- **Media player** for whatever is playing (Spotify, a browser, most other players): cover, title, previous, play/pause, next and a time slider. It sits directly on the background, can be resized from 70 to 300 %, and can stay visible, hide by itself, or be turned off. It stays with the app that is playing, so a short video elsewhere does not replace your music. The same goes for a video in another tab of the same browser: the clock stays on the music while its tab still plays (in Firefox it sees which tab makes sound, in other browsers it goes by the window titles). For YouTube Music and YouTube in Firefox, previous, play/pause and next keep working meanwhile: they press the buttons in the page itself, without bringing the browser to the front. On other sites and in other browsers the buttons are unavailable until the browser reports the music again
- **Audio visualizer** along the bottom of the window, as bars or a wave, with adjustable height
- **Album art background**: the cover of the current song fills the whole window, with its own dim and blur
- **Desktop mode**: in full screen the app takes the place of your Windows desktop. A glass dock at the bottom shows your pinned and open apps, together with your tray icons, and the Windows taskbar is hidden. The dock slides away when an app needs the space, so apps get the whole screen, and comes back when you move the mouse to the bottom edge. That is **Auto-hide**, one of three dock styles. With **Floating** the dock always stays in view as a rounded capsule, and with **Full Bar** as a sheet of glass across the whole screen, with the app shining through it. Floating has the size of the auto-hide dock and lies on top of your apps, which get the whole screen. With Full Bar, apps end above the dock, and it has its own size. A dock that stays in view stands on every screen that you turned on. It stays away while a game or video fills the screen. With more than one screen, only the screen of the app changes, unless you turn on others
- **Start that you arrange yourself**: a home page with folders, a list of all apps from A to Z, categories, and tabs of your own (up to eight tabs in all). Drag apps to reorder them, onto each other to make a folder, or onto another tab. Select several at once to move, group or remove them together, and undo what you did not mean. Drag an edge or corner to make it larger or smaller
- **Live glass**: Start, the panels, the menus and the floating or auto-hide dock show what moves behind them, such as a video. You set how much they blur and darken it
- **Window previews**: rest the mouse on an app in the dock to see its open windows, and click the one you want
- **Corner clock**: while the dock is away, a small glass clock stays in a corner of the screen. It grows into a banner when a notification arrives and then keeps a count of what you have not seen. It steps aside when the mouse comes near and stays away from full screen games and videos
- **Several screens**: turn desktop mode on or off for each screen, on a small map in the settings or in the menu of the dock
- **Its own glass panels**: Start with search, a control center (Wi-Fi, Bluetooth, volume, sound output, brightness, keep awake, settings, leaving full screen), and a calendar with your latest notifications
- **A glass task manager**: processes grouped by app, with search, sorting, **End Task**, and graphs for CPU, memory, disk, network and GPU. Drag its edges to resize it, and set how see-through it is
- **Desktop menu**: right-click for refresh, sorting, icon size, new folder, paste as shortcut, tools, desktops and wallpaper
- **Start with Windows** (optional), straight into desktop mode
- **Updates**: look for a newer version on GitHub from the settings, and install it with a click
- **Full screen**, with the top bar and mouse pointer hidden when idle. Turn off **Desktop Mode in Full Screen** in settings for a plain full-screen clock
- **Keeps the screen awake** while it is running (optional)

Timer, stopwatch, focus timer and alarm keep running while you look at the clock or another tool, and they are kept when you close and reopen the app. They can only ring **while the app is open** (minimized is fine) and the PC is not asleep. While one of them is running or set, the app keeps the PC from going to sleep by itself; the screen may still turn off.

## Screenshots

**Desktop mode**, with the dock and the settings

![Desktop mode](docs/desktop.png)

**Timer**

![Timer](docs/timer.png)

| Dark | Light |
| --- | --- |
| ![Dark theme](docs/dark.png) | ![Light theme](docs/light.png) |

**Settings panel**

![Settings panel](docs/settings.png)

The names and messages in these screenshots are made-up samples.

## Download and run

1. Download **[Portable.Desktop.exe](https://github.com/loudyowen027/portable-desktop/releases/latest/download/Portable.Desktop.exe)**. Older versions are on the [Releases](https://github.com/loudyowen027/portable-desktop/releases) page.
2. Put it in any folder and double-click it.

From version 3.7.0 on, the app can update itself: open the settings and click **Check for Updates**. Older versions do not have this button, so download the new exe by hand once.

Coming from Digital Clock 2? Your settings and wallpaper are taken over the first time you start Portable Desktop.

The app requires 64-bit Windows 10 or 11. The exe is not code-signed, so Windows SmartScreen may show a warning the first time you open it.

## Controls

| Action | How |
| --- | --- |
| Enter or leave full screen | `F11`, or the first button in the top bar |
| Leave full screen or close settings | `Esc`. In desktop mode: **Exit Full Screen** in the control center |
| Open, switch to or minimize an app | Click it in the dock. With several windows open you see them all and pick one |
| See the windows of an app | Rest the mouse on it in the dock. The cross on a picture closes that window |
| Change the brightness | The brightness slider in the control center, for monitors and the built-in screen of a laptop |
| Select several shortcuts | Drag a box on the empty desktop, Ctrl + click, or Ctrl + A |
| Change the Wi-Fi network or Bluetooth device | Click the name next to its button in the control center. The round arrow (or `F5`) searches for networks again |
| Pin or unpin an app | Right-click it in the dock, or drag a shortcut from the desktop onto the dock |
| Rearrange pinned apps | Drag them along the dock |
| Show the dock while an app covers it | Move the mouse to the bottom edge of the screen |
| Go back to the Windows desktop, or close the app | **Close Portable** in the control center, or `Alt`+`F4` on the desktop |
| Use the tray icons | They work as usual in the dock: left-click, right-click, double-click. The icons you keep in view in Windows are in the dock itself, the others are behind `^` |
| Move a tray icon in or out of the dock | Drag it from the dock onto `^`, or from the `^` panel into the dock. Or click `^`, then **Edit**, and click the icon |
| Change the dock (style, size, magnifying) | **App Settings** in the control center, then **Dock**, or right-click an empty part of the dock |
| Use another screen too | The same places: click the screen on the map, or choose **Use on Screen 2** |
| Choose between **Auto-hide**, **Floating** and **Full Bar** | The **Dock** switch in the control center, or right-click an empty part of the dock, then **Dock Style** |
| Move the corner clock, choose what it shows, or turn it off | **App Settings** in the control center, then **Dock** (with an auto-hide dock) |
| Go to the app of a banner in the corner | Click it. Its cross, or a right-click, closes it |
| Find the file behind an app or shortcut | Right-click it in the dock, in Start or on the desktop, then **Open File Location**. Apps from the Microsoft Store do not have one |
| Find and open any app | Start in the dock or the `Windows` key, then type. Right-click an app to keep it in the dock or add it to the desktop |
| Resize Start | Drag its edge or corner, or use the size button at its top right |
| Arrange Start | Drag an app or folder along the home page, or an app onto another one to make a folder. Click the name of an open folder to go back, and right-click a folder or its name to rename it. Drag an app onto the arrow to take it out |
| Select several apps in Start | The check button at the top right, `Ctrl` or `Shift` + click, or drag a box from an empty spot. Then use the bar at the bottom, or drag them together |
| Remove a folder from Start | Right-click it: **Remove Folder, Keep Apps** or **Remove Folder and Its Apps**. This never uninstalls anything. **Undo** or `Ctrl` + `Z` brings it back |
| Add, rename, move or remove a tab in Start | **+** next to the tabs, right-click a tab, or drag it |
| Change the blur and darkness of the glass | **App Settings**, then **Dock**: **Blur Behind the Glass** and **Darken the Glass** |
| Hide an app from Start, or move it to another category | Right-click it in Start. Hidden apps are at the end of **Categories** |
| Switch between light and dark | Sun or moon button |
| Open settings | Gear button. In desktop mode: **App Settings** in the control center, or right-click an empty part of the dock. They open on the screen you are on, next to your apps |
| Update the app | **Check for Updates** at the end of the settings, then **Update** and **Restart to Update**. Your settings stay as they are |
| Minimize, maximize or restore, close | Buttons at the top right |
| Go to the app of a notification | Click the card, or the line in the calendar |
| Dismiss a notification card | Its cross, or right-click it |
| Switch between clock, timer, stopwatch, focus and alarm | Clock button at the top right, or right-click the desktop, then **Tools**. `Esc` goes back to the clock |
| Add shortcuts | Drag them into the window, or right-click the background, or **Shortcuts and Desktops** in settings |
| Open a shortcut | Double-click, or `Enter` when selected |
| Move a shortcut | Drag it to another place, or onto the tab of another desktop |
| Rename or remove a shortcut | Right-click it, or `F2` and `Del` when selected |
| Switch desktops | Tabs at the bottom, the mouse wheel over those tabs, `Ctrl` with the mouse wheel anywhere, or `Ctrl`+`1` to `9` |
| New desktop | `+` next to the tabs |
| Rename or delete a desktop | Right-click its tab |
| Start or pause the open tool | `Space` or `Enter` |
| Stop the ringing | `Space`, `Enter` or `Esc`, or the button |
| Type a time for the timer or alarm | Number keys and `Backspace` |
| Add a lap, reset | `L`, `R` |
| Previous, play or pause, next | Buttons on the player, or `←`, `Space` (while the clock is shown), `→` |
| Jump to another moment in the song | Click or drag the time slider, if the player app allows it |
| Use the song cover as the background | Picture button on the player, or **Album Art** in settings |

If the top bar is hidden, move the mouse to bring it back.

## Privacy

- The app goes online for one thing only: when you click **Check for Updates**, it asks GitHub for the latest release, and when you click **Update**, it downloads that release. GitHub sees your IP address, as with any download; the app sends nothing about you or your PC. It never checks by itself. A download is only used when its SHA-256 checksum matches the one GitHub gives.
- To show notification cards, it reads the Windows notification database and notification popups on your own PC. Turn off **Show Windows Notifications** in settings to stop this.
- To show the media player, it asks Windows what is playing. Turn off **Show Player** and the visualizer, and use a background other than **Album Art**, to stop this. In desktop mode it always asks, for the player in the control center.
- The visualizer listens to the sound this PC plays (not the microphone) while a song or video is playing. Nothing is recorded or stored. Set **Audio Visualizer** to **Off** to stop this.
- Settings, your desktops, copies of the shortcut files you add and a copy of each wallpaper are stored in `%APPDATA%\PortableDesktop`. Other files and folders are not copied: the app only remembers where they are. The older `%APPDATA%\DigitalClock` folder is only read once, to take over your settings, and is left as it is.
- Desktop mode looks at which windows are open, their titles and icons, to show them in the dock. Nothing of that is stored except the apps you pin.
- Start reads the list of installed apps, and the control center reads and changes Wi-Fi, Bluetooth, volume and brightness through Windows. Windows only shows the Wi-Fi networks around you while its Location setting is on. If it is off, the Wi-Fi page has a **Show Available Networks** button that turns it on after Windows asks you to confirm. If you said no to location before, Windows only lets you change that yourself, and the button opens the right page. This also lets your other desktop apps use your location; you can turn it off again in Windows Settings. Networks of schools and companies that ask for a user name and a password (802.1X with PEAP) can be joined here too; give the server name if you have it, so that Windows only sends your password to the right server. Windows keeps the password, not this app. Networks that need a certificate or another kind of sign-in have to be added in Windows Settings first.
- **New Folder** makes a real folder on your Windows desktop. Removing its shortcut here does not delete the folder.
- In desktop mode the `Windows` key opens the Start of this app. It does so without listening to your keyboard: it notices that the Windows Start menu opens and takes its place, so you may see that one for a moment. Turn off **Windows Key Opens This Start** in the settings to keep the Windows one. While a game or video fills the screen, the Windows one opens as usual.
- **Start with Windows** adds one task for this app to the Task Scheduler of Windows, for your account only and without administrator rights, so the app does not wait behind your other startup apps. If your PC does not allow that, it uses your own startup list in the registry. Turning it off removes both.
- To show the tray icons, desktop mode receives what apps tell the Windows tray and passes it on to Windows. Nothing of that is stored. Apps that do not put their icon back when Windows asks for it are missing until you restart them.
- Desktop mode hides the Windows taskbar and puts it back when you leave or close the app. A second small process of the app waits in the background to put it back if the app is ended by force.
- If the app crashes, it writes a technical `crash.txt` next to the exe.

## Build from source

You need either MinGW-w64 (`g++` and `windres` in `PATH`) or the Visual Studio Build Tools with the C++ workload. Close the app, then run:

```bat
source\build.cmd
```

This creates `Portable Desktop.exe` in the main folder.

| File | Purpose |
| --- | --- |
| `source/main.cpp` | Window, settings, clock, and notification cards |
| `source/desk.cpp` | Shortcuts and desktops: storage, icons, and opening |
| `source/dock.cpp` | Desktop mode: the dock, open apps, and the Windows taskbar |
| `source/island.cpp` | The clock in the corner and its notification banner |
| `source/glass.cpp` | The glass look and the menus |
| `source/live.cpp` | The live glass behind the dock and the panels |
| `source/panel.cpp` | Start, the control center, the calendar and the tray panel |
| `source/tray.cpp` | Receives the tray icons of other apps |
| `source/tools.cpp` | Timer, stopwatch, focus timer, and alarm |
| `source/draw.cpp` | Software renderer for shapes, text, blur, and images |
| `source/notify.cpp` | Reads Windows notifications on a background thread |
| `source/media.cpp` | Shows and controls the current song on a background thread |
| `source/startup.cpp` | Starting with Windows |
| `source/update.cpp` | Finds, checks and installs a newer release from GitHub |
| `source/audio.cpp` | Turns the sound being played into visualizer levels |
