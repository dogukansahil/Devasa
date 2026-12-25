# Wire protocol

The page and the program talk over one WebSocket: `ws://<pc>:<port>/ws`. The QR code holds
only the address, `http://<pc>:<port>/`. There is no access code: anyone who can reach the
port can use the PC, so the program is meant for a home or office network you trust.

`src/core/proto.h` is the reference for the binary messages; this document adds the text
messages and explains the flow. All integers are little-endian.

## Server to page

### Text (JSON)

| `type` | Fields | When |
| --- | --- | --- |
| `hello` | `proto` (1), `version`, `name`, `host` (computer name), `monitors` (list), `monitor` (current id) | first message after the handshake |
| `monitors` | `monitors`, `monitor` | the list or the current monitor changed |
| `stream` | `gen`, `codec` (`"avc1.640028"`), `w`, `h`, `fps`, `srcW`, `srcH`, `kbps`, `encoder` | right before the init segment of a new generation |
| `stats` | `fps`, `kbps` | once a second while video flows |
| `pong` | `t` (echo of the page's `t`), `s` (server clock, ms, low 32 bits) | answer to `ping` |
| `bye` | `reason`: `"full"` (too many pages), `"quit"` | just before the server closes |

A monitor in a list: `{"id":0,"name":"Display 1 (2560 x 1440)","w":2560,"h":1440,"primary":true}`.

### Binary

| First byte | Message | Layout after the type byte |
| --- | --- | --- |
| `0x01` | video init | `u32 gen`, init segment (`ftyp` + `moov`) |
| `0x02` | video frame | `u32 gen`, `u8 flags` (bit 0 key), `u32 capture_ms`, media segment (`moof` + `mdat`) |
| `0x03` | audio | 480 stereo s16le frames at 48 kHz (10 ms) |
| `0x04` | pointer position | `u8 visible`, `u16 x`, `u16 y` (0..65535 over the streamed monitor) |
| `0x05` | pointer shape | `u16 hot_x`, `u16 hot_y`, `u16 w`, `u16 h`, PNG |

## Page to server

### Text (JSON)

| `type` | Fields | Meaning |
| --- | --- | --- |
| `view` | `w`, `h` | the page's video area in device pixels (CSS pixels times `devicePixelRatio`); sent first and on every resize or rotation |
| `config` | `quality` (`"auto"`, `"high"`, `"medium"`, `"low"`), `monitor` (id), `audio` (bool) | any field may be left out |
| `keyframe` | | the decoder lost its place (seek, error, tab came back) |
| `ping` | `t` (page clock) | every second; the answer gives the round trip and the clock offset |

### Binary input

| First byte | Message | Layout after the type byte |
| --- | --- | --- |
| `0x10` | move to | `u16 x`, `u16 y` (0..65535 over the streamed monitor) |
| `0x11` | move by | `i16 dx`, `i16 dy` (screen pixels; the page applies acceleration) |
| `0x12` | button | `u8 button` (0 left, 1 right, 2 middle, 3 back, 4 forward), `u8 down` |
| `0x13` | wheel | `i16 dy`, `i16 dx` (120 = one notch; positive dy scrolls content up) |
| `0x14` | key | `u16 hid` (USB HID usage, `src/core/hid_keys.h`), `u8 down` |
| `0x15` | text | UTF-8, 1..1024 bytes; typed as Unicode characters, any language |
| `0x16` | release all | nothing |

The server releases every key and button a page held when that page disconnects.

## Video

- Generation (`gen`): increases every time the encoder is (re)opened (monitor, quality or view
  size changed, encoder error). The page rebuilds its `MediaSource` when `gen` changes and ignores
  frames of an older generation.
- One sample per media segment; no B-frames, so decode order is display order.
- Decode time counts frames: frame *n* of a generation has `tfdt = n * 90000 / fps` and duration
  `90000 / fps`, whatever the wall-clock gap. The page plays at the live edge (see `web/client.html`),
  so a pause on a still screen does not build up delay.
- The server never sends half a generation: a page that falls behind skips to the next keyframe.

## Stream size (chosen by the pipeline)

| Quality | Longest side | Frame rate | Bits per pixel |
| --- | --- | --- | --- |
| auto | 1920 (1080p), never above the monitor | 30 | 0.11 |
| high | the monitor's, up to 2560 | 60 | 0.12 |
| medium | 1600 | 60 | 0.08 |
| low | 1280 | 30 | 0.10 |

Sizes are rounded down to even numbers and keep the monitor's aspect ratio. The bit rate is
`w * h * fps * bpp`.
