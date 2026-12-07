#!/bin/sh
# make-media.sh - the HLS sample and cover the integration test plays.
set -e
cd "$(dirname "$0")"
mkdir -p media
if [ ! -f media/1.m3u8 ]; then
  ffmpeg -y -loglevel error \
    -f lavfi -i "testsrc2=size=640x360:rate=25" \
    -f lavfi -i "sine=frequency=440:sample_rate=48000" \
    -t 10 -c:v libx264 -preset veryfast -g 50 -c:a aac -b:a 96k \
    -f hls -hls_time 4 -hls_list_size 0 -hls_segment_filename "media/seg%d.ts" \
    media/1.m3u8
  # The second episode is the same stream, so play can start on either.
  cp media/1.m3u8 media/2.m3u8
fi
if [ ! -f media/pic.jpg ]; then
  ffmpeg -y -loglevel error -f lavfi -i "testsrc2=size=400x600" -frames:v 1 media/pic.jpg
fi
ls -la media
