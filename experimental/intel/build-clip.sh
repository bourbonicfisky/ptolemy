#!/bin/sh
# Build a read-only Snow Leopard clipboard disc. Keep the CLI entry
# for the installer, where Launch Services may not be available.
set -eu
src=$(dirname "$0")
out=${1:?output directory required}
disc="$out/clip"
app="$disc/Ptolemy Clipboard.app/Contents"
mkdir -p "$app/MacOS"
clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
    -Wall -Werror -O2 -lSystem -framework Cocoa -lobjc "$src/pt-clip.m" "$src/guest-start.s" -o "$disc/pt-clip"
cp -X "$disc/pt-clip" "$app/MacOS/pt-clip"
cat > "$app/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>org.ptolemy.SnowClipboard</string>
<key>CFBundleName</key><string>Ptolemy Clipboard</string>
<key>CFBundleExecutable</key><string>pt-clip</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleVersion</key><string>1</string>
<key>LSMinimumSystemVersion</key><string>10.6</string>
<key>LSBackgroundOnly</key><true/>
</dict></plist>
PLIST
login="$disc/Enable Sharing at Login.app/Contents"
mkdir -p "$login/MacOS"
clang -arch x86_64 -mmacosx-version-min=10.6 -nostdlib -Wl,-e,_start -Wl,-no_pie \
    -Wall -Werror -Wno-deprecated-declarations -O2 -lSystem -framework Cocoa -framework CoreServices -lobjc \
    "$src/pt-login.m" "$src/guest-start.s" -o "$login/MacOS/pt-login"
cat > "$login/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>org.ptolemy.SnowLogin</string>
<key>CFBundleName</key><string>Enable Sharing at Login</string>
<key>CFBundleExecutable</key><string>pt-login</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleVersion</key><string>1</string>
<key>LSMinimumSystemVersion</key><string>10.6</string>
</dict></plist>
PLIST
hdiutil makehybrid -o "$out/clip.iso" "$disc" -hfs -iso -joliet -default-volume-name PTCLIP
