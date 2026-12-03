# Application icons

Edit [icon.svg](icon.svg) in Inkscape and export each PNG at its target size.
Run the commands below from this directory.

## Windows and Linux

Use ImageMagick on Linux to assemble the Windows icon and generate the XPM
embedded in the client.

```bash
convert icon_{256x256,128x128,96x96,64x64,48x48,32x32,16x16}.png icon.ico
convert icon_48x48.png appicon.xpm
sed -i 's/^static char /static const char /' appicon.xpm
```

## macOS

Create the standard and Retina icon pairs, then build the ICNS file with
`iconutil` on macOS.

```sh
mkdir -p icon.iconset
for size in 16 32 128 256 512; do
    retina=$((size * 2))
    cp "icon_${size}x${size}.png" "icon.iconset/icon_${size}x${size}.png"
    cp "icon_${retina}x${retina}.png" "icon.iconset/icon_${size}x${size}@2x.png"
done
iconutil --convert icns icon.iconset -o icon.icns
```
