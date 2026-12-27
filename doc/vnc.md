# VNC server

On Linux and Windows, scrcpy can expose the device screen as a VNC server, to view and
control the device from another computer with any VNC client.

This feature requires `libvncserver`, and must be enabled at build time.

The Windows build script enables it (see [build](build.md#windows)):

```bash
release/build_windows.sh 64
```

On Linux:

```bash
sudo apt install libvncserver-dev libswscale-dev   # Debian/Ubuntu
meson setup x --buildtype=release --strip -Db_lto=true -Dvnc=true
```

To start the server:

```bash
scrcpy --vnc-server                          # on 127.0.0.1:5900
scrcpy --vnc-server --no-window --no-audio   # without any local window
scrcpy --vnc-server=:5901                    # on another port
scrcpy --vnc-server --no-control             # view-only
```


## Remote access

By default, the VNC server has no password, and only accepts connections from the
local computer.

To require a password (8 characters at most, this is a limit of the protocol):

```bash
scrcpy --vnc-server --vnc-password=secret
```

The password only protects the access: the connection is **not encrypted**. Note
that the password is visible in the list of running processes.

To access it from another computer, prefer an SSH tunnel:

```bash
ssh -L 5900:localhost:5900 user@computer-running-scrcpy
# then connect the VNC client to localhost:5900
```

On a trusted network, it is possible to listen on all interfaces:

```bash
scrcpy --vnc-server=0.0.0.0 --vnc-password=secret
```


## Limitations

 - Only the left mouse button is supported (it is injected as a finger).
   Keyboard, scroll and clipboard are not forwarded.
 - The audio is not forwarded.
 - Hardware decoding is disabled when the VNC server is enabled.


## License

`libvncserver` is licensed under the GPL version 2 or later, and scrcpy under
the Apache License 2.0. The two are compatible under the GPL version 3, so a
scrcpy binary built with `-Dvnc=true` may be distributed under the GPLv3 (the
corresponding source code must be made available). Binaries built without VNC
are not impacted.
