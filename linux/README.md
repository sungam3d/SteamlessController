# SteamlessController for Linux

Use a **Steam Controller (2026)** as a standard Xbox 360 controller on Linux, without Steam running.

This is a small native program, not a build of the Windows app. It uses the same controller protocol, but Linux's own `usbfs` and `uinput` take the place of ViGEmBus and HidHide, so there is no driver to install and it does not run as root.

## What works

| | |
|---|---|
| Buttons, sticks, triggers, D-pad, Steam button (Guide) | Yes |
| Rumble | Yes |
| Original controller hidden from games | Yes |
| Back buttons as A/B/X/Y | With `--paddles` |
| USB cable (`28de:1302`) | Yes |
| Puck (`28de:1304`) and Steam Machine receiver (`28de:1305`) | Implemented, not yet tested on hardware |
| Bluetooth | No |
| Trackpads, gyro, quick-access button | No |
| Tray app, remapping, profiles, PlayStation mode | No |

## Requirements

- 64-bit Linux with systemd
- `gcc` and `make`
- Access to `/dev/uinput` and the controller for your user. Steam's udev rules provide this; they come with Steam, or in a package usually called `steam-devices`.

## Install

```sh
cd linux
./install.sh
```

This installs for your user only. Use **Steam Controller Xbox Mode** in the application menu to switch it on and off. Turn it on before starting a game. Nothing starts automatically.

To use the back buttons, run `systemctl --user edit steamless-xpad` and add:

```ini
[Service]
ExecStart=
ExecStart=%h/.local/bin/steamless-xpad --paddles
```

Run `./uninstall.sh` to remove it.

## Troubleshooting

- **Log:** `journalctl --user -u steamless-xpad`
- **Controller unresponsive after a crash:** `steamless-xpad --restore`, or replug it.
- **Double input in a Steam game:** turn off Steam Input for that game.

## How it works

The program detaches the controller's USB interface from the kernel driver and claims it, so Steam and games no longer see the original. It turns off lizard mode, reads the state reports documented in [`SteamController.h`](../src/steam/SteamController.h), and mirrors them to a `uinput` device with the identity of a wired Xbox 360 controller. On exit it restores lizard mode and gives the interface back.

## Testing

- `make test` runs the unit tests, which need no hardware.
- `make live-test && ./live-test` finds the virtual controller, rumbles it and prints its input. Run it while Xbox mode is on.
