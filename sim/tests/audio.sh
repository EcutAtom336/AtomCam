#!/bin/sh
set -eu
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
mkdir -p .int_disk/music/dir.wav
touch .int_disk/music/backup.mp3.txt
ln -s 3.wav .int_disk/music/link.wav
for name in 1.Mp3 2.OGG 3.wav 4.FlAc; do
    ffmpeg -v error -f lavfi -i anullsrc=r=44100:cl=stereo -t 3 ".int_disk/music/$name"
done
SDL_AUDIODRIVER=dummy "$1"
