# ps5-remote-monitor

A small payload for a jailbroken PS5 that serves the console's CPU and SoC temperatures as JSON over HTTP. It reads
them every 30 seconds in the background and caches the answer, so a request never samples or blocks.

```
GET  http://<console-ip>:18999/temps      (or /)
     -> {"cpu":40,"soc":38,"cpu_mhz":800,"time":1764373200,"interval":30}

POST http://<console-ip>:18999/stop       stops the payload
```

| Field | Meaning |
|---|---|
| `cpu`, `soc` | temperatures in degrees Celsius |
| `cpu_mhz` | current CPU clock |
| `time` | when the sample was taken (Unix time) |
| `interval` | seconds between samples (30) |

A failed sensor read shows as a missing or `null` value rather than an error.

## Build

Needs the [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk).

```
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
make
```

## Run

Copy `remote-monitor.elf` to the console and launch it with your ELF loader. Only one copy runs at a time (a lock
file in `/data/remote-monitor/`). It also exits when `/data/remote-monitor/temps.stop` is created, or on `POST /stop`.

It writes no files: the JSON is kept in memory and served on the port. Nothing is logged to the console's stdout.

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE).
