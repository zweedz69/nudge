# Nudge

Reminders in plain words, shown on this computer, sent to your phone through [ntfy](https://ntfy.sh), or both.

![Nudge](docs/screenshot.png)

Say what and when ("tomorrow at 8am", "in 20 minutes", "December 3rd at 2am"). Nudge shows what it understood
before anything is added, keeps the reminder on this computer, and notifies you at that moment. Check a reminder
off once you've seen to it; remove one and its notification is cancelled. The times are read in English, whatever
language the window is in.

`Ctrl+,` chooses how you are notified. Out of the box it is on this computer only, with no ntfy and no account.

## Installing

Nudge runs on Linux with systemd. Paste this into a terminal:

```sh
curl -fsSL https://raw.githubusercontent.com/zweedz69/nudge/master/install.sh | bash
```

Or run `./install.sh` from a copy of this repository.

That installs what the build needs (with pacman, apt, dnf or zypper, asking for your password), builds Nudge,
puts it under `~/.local` and in the app launcher, and turns on `nudge-sync.timer`. It needs Qt 6.5 or newer, so
Arch, Fedora, Debian 13 and the like; Ubuntu 24.04's Qt is too old. `./install.sh --uninstall` takes it out again
and keeps your reminders.

## On this computer

Each reminder gets a systemd user timer for its moment, which shows a desktop notification whether or not the
window is open. Nothing of Nudge stays running in between.

Those timers don't outlive a logout or reboot. They are set again the next time Nudge runs: when you open it, or
by `nudge-sync.timer`, which runs `nudge sync` shortly after login and every hour. Enable that once, and a
reminder that came due while the computer was off shows as "Missed reminder" when it is back:

```sh
systemctl --user enable --now nudge-sync.timer
```

## Through ntfy

Give the server (`https://ntfy.sh`, or your own), a topic, and an access token if the server asks for one, and
subscribe to the same topic in the ntfy app on your phone. "Send a test" tells you whether it works. On a public
server the topic name is the only secret, so pick one nobody would guess. Leave the topic empty for no ntfy.

**When the server is down**, the reminder is kept and its row says why it wasn't sent, and that this computer
will still notify you if that is on. An open window offers it again after a minute, then less and less often, and
whenever you come back to the window; `nudge-sync.timer` does the same every hour.

**A fallback server** is optional: a second server and topic that get any reminder the first didn't take.
Subscribe to that topic on your phone as well. A reminder stays with whichever server took it, and is cancelled
there. A fallback that asks for a token takes it from `"fallback_token"` in `~/.config/nudge/config.json`.

Two things about ntfy shape how Nudge works:

- **It schedules three days ahead at most** (the server's `message-delay-limit`). A reminder further out waits on
  this computer and is handed over once it is in range, by the window or by `nudge-sync.timer` above. The
  computer has to be on at some point in the three days before the reminder for it to arrive on time. If your
  server allows more, set `"delay_limit_hours"` in `~/.config/nudge/config.json`.
- **Cancelling a scheduled notification needs ntfy 2.16 or newer.** On an older server Nudge says that the
  notification may still arrive.

## In the Omarchy bar

[omarchy-nudge](https://github.com/zweedz69/omarchy-nudge) is Nudge as an Omarchy shell plugin: a bell in the bar
that opens a panel to add reminders and check them off. With this app installed it shows the same reminders and
leaves the notifying to the app; without it, it keeps its own.

```sh
omarchy plugin add https://github.com/zweedz69/omarchy-nudge.git --enable
omarchy bar put zack.nudge --section right
```

## Shortcuts

The keys are vim's: the window opens ready to type, `Esc` leaves the fields for the single keys, and `Esc` again or `i` goes back.

| Key | Action |
| --- | --- |
| `Enter` | Add the reminder |
| `Esc` | Switch between typing and the single keys |
| `j` `k` | Move through the reminders |
| `Ctrl+J` `Ctrl+K` | The same, while typing |
| `g` `G` | Go to the first or last reminder |
| `x`, `Ctrl+D` | Check the reminder off, or put it back |
| `d`, `Ctrl+R` | Remove the reminder and cancel its notification (`y` or `Enter` removes, `n` or `Esc` keeps) |
| `i`, `Ctrl+N` | Write a new reminder |
| `Ctrl+H` | Show or hide what's done |
| `Ctrl+,` | Choose how you are notified |
| `?`, `F1` | Show or hide the shortcuts |
| `q`, `Ctrl+Q` | Quit |

## From a terminal

These need no display, take `--json`, and exit 1 with the reason on stderr when something fails.

```sh
nudge add "Water the plants" --when "tomorrow at 8am"
nudge list            # --all includes the done ones
nudge done <id>
nudge undo <id>       # put a checked-off reminder back
nudge rm <id>
nudge sync            # set this computer's timers, hand reminders to ntfy
nudge notify          # show the desktop notification of what is due
```

## Files

- `~/.local/share/nudge/reminders.json`: the reminders.
- `~/.config/nudge/config.json`: how you are notified, and the ntfy server, topic and token; readable by you only.

## Building

```sh
bin/test                                   # build, then run the tests offscreen
cmake --install build --prefix ~/.local    # into the app launcher
```
