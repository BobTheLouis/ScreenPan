# ScreenPan

ScreenPan makes each Windows app sound like it's coming from the screen it's on. Pick a center screen where sound stays even, and apps on your other screens sound like they're over there.

It does that with the cues your ears use: sound reaches the far ear slightly later, quieter and more muffled, and screens above or below the center sound a little brighter or duller. This works best on headphones.

## Use it

Download `ScreenPan-Setup.exe` from the [latest release](../../releases/latest) and run it. It installs for your Windows account only, so it doesn't need admin rights. It isn't code-signed, so Windows may warn you before it opens.

Closing the window leaves it running in the tray; right-click the tray icon to quit, which puts every app's sound back to normal.

| Setting | What it does |
| --- | --- |
| Center screen | Where sound is even. Your primary screen unless you click another one. |
| Side screen strength | How far sound leans toward a side screen. |
| Movement within a screen | At 0%, only the screen matters. Raise it to also follow a window's position on the screen. |
| Glide | How gradually sound follows a window. |
| 3D sound | Adds the timing and tone cues. When off, only the volume of each ear changes. |
| Apps | Turn an app off to leave its sound alone. |
| Stay with one window | For apps with several windows, such as browsers: follow the window that was in front when sound started. When off, follow the front-most one. |
| Start with Windows | Opens in the tray when you sign in. |

Settings are saved in `%APPDATA%\ScreenPan\settings.ini`. Uninstall from Windows' **Installed apps** page, which removes them too.

## Limits

- 3D sound needs Windows 10 version 2004 or later and a stereo output. Otherwise ScreenPan changes only each ear's volume, which also makes anything recorded just for the far ear quieter.
- 3D sound plays an app roughly 50 to 60 ms late. If that bothers you in a game, turn off 3D sound. Apps that stay on the center screen aren't delayed.
- To do this, ScreenPan turns the original app down and plays a processed copy, so in the volume mixer some of its sound shows up under ScreenPan. If ScreenPan is killed, a small helper copy turns apps back up.
- The cues are based on an average head, so above and below are subtler than left and right.
- A launcher gets volume-only panning while a game it started is using sound.
- Windows gives a browser one volume for all its windows, so two videos in two windows of the same browser move together.
- Mono audio in Windows' accessibility settings cancels the effect.
- Don't run it next to another window-panning app.

## Build

It's C++ with no dependencies beyond Windows itself. On Ubuntu:

```sh
sudo apt install make g++-mingw-w64-x86-64-posix nsis
make             # builds ScreenPan.exe
make installer   # builds ScreenPan-Setup.exe
make test        # checks the panning maths
```

## License

[MIT](LICENSE)
