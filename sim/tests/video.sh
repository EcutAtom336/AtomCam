#!/bin/bash
set -eu
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
# Only replace the physical ALSA input. Run the real encoder, muxer and player.
export REAL_FFMPEG=$(command -v ffmpeg)
printf '%s\n' '#!/bin/bash' '
args=()
while (($#)); do
    if [[ $1 == -f && $2 == alsa ]]; then
        args+=(-re -f lavfi -i sine=frequency=440:sample_rate=16000)
        shift 4
    else
        args+=("$1")
        shift
    fi
done
exec "$REAL_FFMPEG" "${args[@]}"' >ffmpeg
chmod +x ffmpeg
PATH="$work:$PATH" SDL_AUDIODRIVER=dummy "$1"
file=(.int_disk/photo/*.mp4)
probe() { ffprobe -v error -select_streams "$1" -show_entries "stream=$2" -of csv=p=0 "${file[0]}"; }
[[ $(probe v codec_name) == mjpeg ]]
[[ $(probe a codec_name,sample_rate,channels) == aac,16000,1 ]]
ffmpeg -v error -xerror -i "${file[0]}" -map 0:v -map 0:a -f null -
