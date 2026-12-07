#!/usr/bin/env bash
# End-to-end `prompt yt`: a failed subtitle fetch fails the prompt by default
# (exit 1, nothing on stdout) and `--fallback` restores the old behaviour of
# handing the AI the bare URL. A yt-dlp run that writes a subtitle and then
# exits non-zero (one language failed, another succeeded) must still count.
set -u

prompt=$1

# The dispatcher reads stdin whenever it is not a terminal. These tests
# never feed the script's own stdin, so detach it: a caller with an open
# pipe (a harness, `... | bash`) would otherwise block every invocation.
exec </dev/null

tmp=$(mktemp -d "${TMPDIR:-/tmp}/prompt-yt.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

mkdir -p "$tmp/bin"

cat >"$tmp/bin/yt-dlp" <<'STUB'
#!/bin/sh
dir=$(dirname "$0")
out=""
prev=""
for a in "$@"; do
    if [ "$prev" = "-o" ]; then
        out=$a
    fi
    prev=$a
done

if [ -e "$dir/ytdlp.fail-all" ]; then
    echo "ERROR: all yt-dlp attempts failed" >&2
    exit 1
fi

case " $* " in
    *" --cookies-from-browser firefox "*)
        # Write a valid subtitle, then fail on the second requested language.
        file="${out%.*}.srt"
        printf '1\n00:00:00,000 --> 00:00:01,000\nSTUB SUBTITLE TEXT\n' >"$file"
        echo "ERROR: Unable to download video subtitles for 'en': HTTP Error 429: Too Many Requests" >&2
        exit 1
        ;;
    *" --cookies-from-browser "*)
        echo "ERROR: could not find cookies database" >&2
        exit 1
        ;;
    *)
        echo "ERROR: [youtube] TESTVIDEO01: Sign in to confirm you're not a bot" >&2
        exit 1
        ;;
esac
STUB

cat >"$tmp/bin/youtube_transcript_api" <<'STUB'
#!/bin/sh
dir=$(dirname "$0")
if [ -e "$dir/transcript.fail" ]; then
    printf '\nCould not retrieve a transcript for the video https://www.youtube.com/watch?v=TESTVIDEO01! This is most likely caused by:\n\nYouTube is blocking requests from your IP.\n'
    exit 0
fi
printf '1\n00:00:00,000 --> 00:00:01,000\nTRANSCRIPT TEXT\n'
STUB

cat >"$tmp/bin/ffmpeg" <<'STUB'
#!/bin/sh
dir=$(dirname "$0")
if [ -e "$dir/ffmpeg.no-subs" ]; then
    echo "Stream map '0:s:0' matches no streams." >&2
    exit 1
fi
printf '1\n00:00:00,000 --> 00:00:01,000\nEMBEDDED SUBTITLE TEXT\n'
STUB

cat >"$tmp/bin/ffprobe" <<'STUB'
#!/bin/sh
dir=$(dirname "$0")
if [ -e "$dir/ffprobe.meta" ]; then
    printf '%s\n' '{"format":{"tags":{"comment":"https://www.aparat.com/v/abc123"}},"streams":[]}'
    exit 0
fi
exit 1
STUB

chmod +x "$tmp/bin/yt-dlp" "$tmp/bin/youtube_transcript_api" "$tmp/bin/ffmpeg" "$tmp/bin/ffprobe"
PATH="$tmp/bin:$PATH"
export PATH

fail=0
check() {
    local what=$1 want=$2 got=$3
    if [ "$got" != "$want" ]; then
        echo "FAIL: $what (want $want, got $got)" >&2
        fail=1
    fi
}
contains() {
    local what=$1 needle=$2 haystack=$3
    case "$haystack" in
        *"$needle"*) ;;
        *)
            echo "FAIL: $what (missing '$needle')" >&2
            fail=1
            ;;
    esac
}
lacks() {
    local what=$1 needle=$2 haystack=$3
    case "$haystack" in
        *"$needle"*)
            echo "FAIL: $what (unexpected '$needle')" >&2
            fail=1
            ;;
    esac
}

url=https://www.youtube.com/watch?v=TESTVIDEO01

# 1. A yt-dlp run that writes a subtitle and then exits non-zero (the second
#    language hit HTTP 429) still succeeds: the written file wins over the exit
#    code. This is the regression that made a real video fail.
out=$(printf '%s\n' "$url" | "$prompt" .yt 2>"$tmp/err")
check "partial success: exit" 0 "$?"
contains "partial success: readable link" "Turn this [youtube video](https://youtu.be/TESTVIDEO01) into an article" "$out"
contains "partial success: subtitles" "STUB SUBTITLE TEXT" "$out"
lacks "partial success: no raw-URL request" "Turn this into an article" "$out"
check "partial success: stderr empty" "" "$(cat "$tmp/err")"

# 2. Every source failing fails the prompt: exit 1, no stdout, the real reasons
#    and the --fallback hint on stderr.
: >"$tmp/bin/ytdlp.fail-all"
: >"$tmp/bin/transcript.fail"
out=$(printf '%s\n' "$url" | "$prompt" .yt 2>"$tmp/err")
check "failure: exit" 1 "$?"
check "failure: no stdout" "" "$out"
contains "failure: names the url" "https://www.youtube.com/watch?v=TESTVIDEO01" "$(cat "$tmp/err")"
contains "failure: yt-dlp reason" "all yt-dlp attempts failed" "$(cat "$tmp/err")"
contains "failure: transcript reason" "YouTube is blocking requests from your IP" "$(cat "$tmp/err")"
contains "failure: hint" "--fallback" "$(cat "$tmp/err")"

# 3. --fallback keeps the pre-change behaviour: the raw URL under the article
#    request, exit 0, with a warning (including the reason) on stderr.
out=$(printf '%s\n' "$url" | "$prompt" .yt --fallback 2>"$tmp/err")
check "fallback: exit" 0 "$?"
contains "fallback: raw-URL request" "Turn this into an article" "$out"
contains "fallback: the url itself" "https://www.youtube.com/watch?v=TESTVIDEO01" "$out"
lacks "fallback: no subtitles" "STUB SUBTITLE TEXT" "$out"
contains "fallback: warning" "falling back to the raw URL" "$(cat "$tmp/err")"
contains "fallback: warning reason" "all yt-dlp attempts failed" "$(cat "$tmp/err")"

# 4. When yt-dlp fails completely, youtube_transcript_api is still a source.
rm -f "$tmp/bin/transcript.fail"
out=$(printf '%s\n' "$url" | "$prompt" .yt 2>"$tmp/err")
check "transcript fallback: exit" 0 "$?"
contains "transcript fallback: subtitles" "TRANSCRIPT TEXT" "$out"
contains "transcript fallback: readable link" "Turn this [youtube video](https://youtu.be/TESTVIDEO01) into an article" "$out"
check "transcript fallback: stderr empty" "" "$(cat "$tmp/err")"

# 5. Non-URL input is not a failure: it is the article request over the text.
rm -f "$tmp/bin/ytdlp.fail-all"
text='Some pasted article body.'
out=$(printf '%s\n' "$text" | "$prompt" .yt 2>"$tmp/err")
check "text input: exit" 0 "$?"
contains "text input: request" "Turn this into an article" "$out"
contains "text input: the text" "$text" "$out"
check "text input: stderr empty" "" "$(cat "$tmp/err")"

# 6. A downloaded media file: the embedded subtitle track wins over the network.
: >"$tmp/video.mp4"
out=$(printf '%s\n' "$tmp/video.mp4" | "$prompt" .yt 2>"$tmp/err")
check "file embedded: exit" 0 "$?"
contains "file embedded: subtitles" "EMBEDDED SUBTITLE TEXT" "$out"
contains "file embedded: request" "Turn this into an article" "$out"
check "file embedded: stderr empty" "" "$(cat "$tmp/err")"

# A file:// URL is the same file.
out=$(printf '%s\n' "file://$tmp/video.mp4" | "$prompt" .yt 2>"$tmp/err")
check "file url: exit" 0 "$?"
contains "file url: subtitles" "EMBEDDED SUBTITLE TEXT" "$out"

# 7. Without an embedded track, the id in the file name is used to fetch subtitles.
: >"$tmp/bin/ffmpeg.no-subs"
: >"$tmp/My Video [TESTVIDEO01].mp4"
out=$(printf '%s\n' "$tmp/My Video [TESTVIDEO01].mp4" | "$prompt" .yt 2>"$tmp/err")
check "file id fallback: exit" 0 "$?"
contains "file id fallback: subtitles" "STUB SUBTITLE TEXT" "$out"
contains "file id fallback: readable link" "Turn this [youtube video](https://youtu.be/TESTVIDEO01) into an article" "$out"
check "file id fallback: stderr empty" "" "$(cat "$tmp/err")"

# 8. A non-YouTube file recovers the source URL from metadata.
: >"$tmp/bin/ffprobe.meta"
: >"$tmp/aparat.mp4"
out=$(printf '%s\n' "$tmp/aparat.mp4" | "$prompt" .yt 2>"$tmp/err")
check "file metadata: exit" 0 "$?"
contains "file metadata: subtitles" "STUB SUBTITLE TEXT" "$out"
contains "file metadata: readable link" "Turn this [video](https://www.aparat.com/v/abc123) into an article" "$out"
check "file metadata: stderr empty" "" "$(cat "$tmp/err")"
rm -f "$tmp/bin/ffmpeg.no-subs" "$tmp/bin/ffprobe.meta"

# 9. Only --fallback is accepted; anything else is a usage error.
printf '%s\n' "$url" | "$prompt" .yt --nope >/dev/null 2>"$tmp/err"
check "unknown flag: exit" 2 "$?"
contains "unknown flag: message" "unexpected argument '--nope'" "$(cat "$tmp/err")"

# 10. The flag is offered by completion (derived from the Options: block).
out=$("$prompt" yt --complete -- 2>/dev/null)
contains "completion: --fallback" "--fallback" "$out"

if [ "$fail" -ne 0 ]; then
    exit 1
fi
echo "yt: ok"
