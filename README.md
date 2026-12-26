# ScreenPan

ScreenPan makes each Windows app sound like it's coming from the screen it's on. Pick a center screen where sound stays even, and apps on your other screens lean toward their side.

## Use it

Download `ScreenPan-Setup.exe` from the [latest release](../../releases/latest) and run it. It installs for your Windows account only, so it doesn't need admin rights. It isn't code-signed, so Windows may warn you before it opens.

Closing the window leaves it running in the tray; right-click the tray icon to quit, which puts every app's sound back to normal.

| Setting | What it does |
| --- | --- |
| Center screen | Where sound is even. Your primary screen unless you click another one. |
| Side screen strength | How far sound leans toward a side screen. |
| Movement within a screen | At 0%, only the screen matters. Raise it to also follow a window's position on the screen. |
| Glide | How gradually sound follows a window. |
| Apps | Turn an app off to leave its sound alone. |
| Stay with one window | For apps with several windows, such as browsers: follow the window that was in front when sound started. When off, follow the front-most one. |
| Start with Windows | Opens in the tray when you sign in. |

Settings are saved in `%APPDATA%\ScreenPan\settings.ini`. Uninstall from Windows' **Installed apps** page, which removes them too.

## Limits

- It turns down the far ear rather than creating true 3D sound, so anything recorded only for that ear gets quieter too.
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
