# Browser for FOS TV

A web browser made for the remote control, with films in mind. It draws pages with [WPE WebKit](https://wpewebkit.org) and shows them inside FOS TV.

- The arrow keys move from link to link, also through frames and the hidden trees of web components. OK opens. A pointer is there for pages that need one.
- A film fills the screen as soon as it is started. OK pauses, left and right seek, Back returns to the page.
- Windows that a page opens by itself stay closed. The menu can still open the last one. Known networks for ads and programs that follow visitors are blocked, which makes many pages faster and can be switched off.
- Pages are drawn in 1280x720, because the Pi 4 scrolls them about twice as smoothly as in 1920x1080. A film in full screen gets the full 1920x1080.
- YouTube opens in its light pages (`m.youtube.com`), chosen through the address, because the desktop ones keep a Raspberry Pi 4 busy for half a minute.
- H.264 is decoded by the hardware, and pages are asked to send it. Live streams (HLS) play as well.
- Services with copy protection (Netflix, Disney+ and others) do not play: they need Widevine, which is not part of this browser.

An app for [FOS TV](https://github.com/ferdisahin/fos-tv), installed from *Uygulamalar* on the home screen. [How apps work](https://github.com/ferdisahin/fos-tv/blob/main/docs/apps.md).

## Build

It needs Docker on a machine with arm64, and the `sdk` folder of FOS TV, by default in `../fos-tv/sdk`.

```
docker build -t fos-browser-build .
docker run --rm -v "$PWD:/a" -v "$PWD/../fos-tv/sdk:/sdk:ro" -w /a fos-browser-build make SDK=/sdk build/system.img
```

`build/system.img` holds the program, WPE WebKit and the libraries they need, unchanged from Debian. `/usr/share/doc` in the image has their licences, and `PACKAGES` there names the source package and version of each, which Debian keeps at [snapshot.debian.org](https://snapshot.debian.org).

## Files

| File | |
| --- | --- |
| `main.c` | The engine, its pictures, and the words that FOS and the pages exchange |
| `page.js` | Runs beside every page: focus, films, full screen, fields |
| `audio.c` | Hands the sound to FOS |
| `bundle.py` | Collects the system of the app |
