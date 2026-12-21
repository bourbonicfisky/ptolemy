#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Mount the resulting CHECK image alongside PTTOOLS in a disposable guest.
# Run sh /Volumes/CHECK/run from the guest Terminal.
set -eu
cd "$(dirname "$0")"
: "${PT_SNOW_SDK:?Set PT_SNOW_SDK to the Snow Leopard SDK}"
w=$(mktemp -d)
mkdir "$w/test"
clang -target i386-apple-macos10.6 -isysroot "$PT_SNOW_SDK" -O2 -Wno-deprecated-declarations -c test-snow-video.c -o "$w/test.o"
xcrun ld-classic -arch i386 -platform_version macos 10.6 10.6 -syslibroot "$PT_SNOW_SDK" -o "$w/test/check" "$w/test.o" -framework QuickTime -framework Carbon -lSystem -lcrt1.10.6.o
cd "$w/test"
ffmpeg -v error -y -f lavfi -i color=c=red:s=1920x1080 -vf "drawbox=color=blue:t=fill:enable='gte(mod(n,30),15)'" -frames:v 60 -g 30 -bf 0 -c:v libx264 -profile:v baseline -pix_fmt yuv420p "$w/frame.mp4"
python3 - "$w/frame.mp4" <<'PY'
import pathlib,sys,subprocess,json
b=pathlib.Path(sys.argv[1]).read_bytes()
for tag,name in [(b'avcC','avcc')]:
 i=b.index(tag)
 n=int.from_bytes(b[i-4:i],'big')
 pathlib.Path(name).write_bytes(b[i+4:i+n-4])
packets=json.loads(subprocess.check_output(['ffprobe','-v','error','-show_packets','-of','json',sys.argv[1]]))['packets']
assert len(packets)==60
for i,p in enumerate(packets):
 start,size=int(p['pos']),int(p['size'])
 assert 4<size<65536
 pathlib.Path('sample%d'%i).write_bytes(b[start:start+size])
PY
cat >run <<'SH'
cd /volumes/check
touch /tmp/ptvideo.log
/bin/sh /Volumes/PTTOOLS/Video.command
./check
tail -12 /tmp/ptvideo.log
SH
hdiutil create -quiet -fs HFS+ -format UDZO -volname CHECK -srcfolder "$w/test" "$w/check.dmg"
echo "$w/check.dmg"
