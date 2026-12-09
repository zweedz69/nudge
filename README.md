# Nudge

Reminders in plain words, sent to your phone through [ntfy](https://ntfy.sh).

![Nudge](docs/screenshot.png)

Say what and when ("tomorrow at 8am", "in 20 minutes", "December 3rd at 2am"). Nudge shows what it understood
before anything is added, keeps the reminder on this computer, and schedules a notification for that moment on
your ntfy topic. Check a reminder off once you've seen to it; remove one and its notification is cancelled.

## Setting up ntfy

Press `Ctrl+,` and give the server (`https://ntfy.sh`, or your own), a topic, and an access token if the server
asks for one. Subscribe to the same topic in the ntfy app on your phone. "Send a test" tells you whether it works.
On a public server the topic name is the only secret, so pick one nobody would guess.

Two things about ntfy shape how Nudge works:

- **It schedules three days ahead at most** (the server's `message-delay-limit`). A reminder further out waits on
  this computer and is handed over once it is in range, by the window or by `nudge-sync.timer`, a systemd user
  timer that runs `nudge sync` every hour. Enable it once with `systemctl --user enable --now nudge-sync.timer`.
  The computer has to be on at some point in the three days before the reminder for it to arrive on time. If your
  server allows more, set `"delay_limit_hours"` in `~/.config/nudge/config.json`.
- **Cancelling a scheduled notification needs ntfy 2.16 or newer.** On an older server Nudge says that the
  notification may still arrive.

The times are read in English, whatever language the window is in.

## Shortcuts

| Key | Action |
| --- | --- |
| `Enter` | Add the reminder |
| `↑` `↓` | Move through the reminders |
| `Ctrl+D` | Check the reminder off, or put it back |
| `Ctrl+R` | Remove the reminder and cancel its notification |
| `Ctrl+H` | Show or hide what's done |
| `Ctrl+N` | Write a new reminder |
| `Ctrl+,` | Set the ntfy server and topic |
| `F1` | Show or hide the shortcuts |
| `Ctrl+Q` | Quit |

## From a terminal

These need no display, take `--json`, and exit 1 with the reason on stderr when something fails.

```sh
nudge add "Water the plants" --when "tomorrow at 8am"
nudge list            # --all includes the done ones
nudge done <id>
nudge rm <id>
nudge sync
```

## Files

- `~/.local/share/nudge/reminders.json`: the reminders.
- `~/.config/nudge/config.json`: the server, topic and token, readable by you only.

## Building

```sh
bin/test                                   # build, then run the tests offscreen
cmake --install build --prefix ~/.local    # into the app launcher
```
