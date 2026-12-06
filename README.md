# Plainroot RSS

Plainroot RSS is a Wayland feed reader built on the Plainroot toolkit. It reads
RSS and Atom, stores entries locally, and uses the active desktop theme.

Open **Feeds** to subscribe by URL, rename or remove a subscription, or turn on
**Notify about new entries** for a selected feed. Feeds start with notifications
off. The first successful refresh establishes a baseline. Later refreshes send
one notification per approved feed that contains new entries. The notification
links to the first new article in the feed and shows a thumbnail from its first
image enclosure when available.
The HTTP client follows redirects on the same origin. Use the final feed URL
when a redirect changes the host or scheme.

Open **Entries** to search titles and previews or filter by source and unread
status. Entry rows show their source and publication date when available.
Wide windows show the entry list beside the reader. At 1200 logical units
or wider, the application menu can show or hide the **Subscriptions** pane.
In compact windows, opening an article replaces the list. **Back to entries**
or Escape returns focus to the selected entry when it is still in the list.

Entries with a publication date appear newest first by default. Use
the sort menu to see the oldest first. **Mark all as read** applies to all
entries matching the current source and search, including entries beyond the
first page. You can also select **Show feed entries** from **Feeds** to filter
by that subscription. Opening an entry marks it as read and loads up to four
attached PNG, JPEG, GIF, or WebP images from RSS 2.0 or Atom enclosures. Use the
carousel to browse multiple images with its buttons, arrow keys, or a
horizontal touchpad gesture. Animated images show their first frame.
**Open original** opens the article in the browser.

The application refreshes on startup and every 15 minutes. The application
menu offers **Refresh feeds**, **Minimize to tray** when a StatusNotifier host
is available, and **Toggle floating mode** on supported Hyprland sessions.
Select the tray icon to restore the reader. **Close RSS** exits the application.

Subscriptions, cached entries, read state, and notification preferences live
in `$XDG_DATA_HOME/plainroot/rss/reader.sqlite3`.

The reader and Feeds layouts follow the [RSS v1.0 design studies](https://github.com/LineageWorks/plainroot-art/tree/261134c/design-system/applications/rss/v1.0).

## Build and run

From the `plainroot-desktop-consumers` workspace root:

```sh
just run-rss
meson test -C build/plainroot-rss --print-errorlogs
just stage
```

A Wayland session is required. Tray support and desktop notifications use
the session's StatusNotifier host and notification service.

For a standalone build, install the Plainroot development packages and the
system dependencies listed in [meson.build](meson.build), then run:

```sh
meson setup build
meson compile -C build
meson test -C build --print-errorlogs
```

## License

Plainroot RSS is licensed under the GNU General Public License, version 3 or
any later version. See [LICENSE](LICENSE).
